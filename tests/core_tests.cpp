#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stop_token>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>

#include <nlohmann/json.hpp>

#include "core/Config.h"
#include "core/Display.h"
#include "core/FakeProvider.h"
#include "core/FreeWebProviders.h"
#include "core/OpenAiProvider.h"
#include "core/ProviderFactory.h"
#include "core/TranslationProvider.h"
#include "core/TranslationService.h"
#include "core/Types.h"
#include "core/Utf8.h"

using namespace chattranslate::core;
using namespace std::chrono_literals;

namespace {

struct TestFailure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

[[noreturn]] void fail(char const* expression, char const* file, int line, std::string const& detail = {}) {
    auto message = std::string(file) + ":" + std::to_string(line) + ": check failed: " + expression;
    if (!detail.empty()) {
        message += " (" + detail + ")";
    }
    throw TestFailure(message);
}

#define CHECK_TRUE(expression)                                                                                        \
    do {                                                                                                              \
        if (!(expression)) {                                                                                          \
            fail(#expression, __FILE__, __LINE__);                                                                    \
        }                                                                                                             \
    } while (false)

#define CHECK_EQ(actual, expected)                                                                                    \
    do {                                                                                                              \
        auto const actualValue   = (actual);                                                                          \
        auto const expectedValue = (expected);                                                                        \
        if (!(actualValue == expectedValue)) {                                                                        \
            fail(#actual " == " #expected, __FILE__, __LINE__);                                                      \
        }                                                                                                             \
    } while (false)

using TestFunction = void (*)();
struct TestEntry final {
    std::string name;
    TestFunction function;
};

std::vector<TestEntry>& registry() {
    static std::vector<TestEntry> tests;
    return tests;
}

struct TestRegistrar final {
    TestRegistrar(char const* name, TestFunction function) {
        registry().push_back({name, function});
    }
};

#define TEST_CASE(name)                                                                                               \
    static void name();                                                                                               \
    static TestRegistrar const name##Registrar{#name, &name};                                                         \
    static void name()

template <class Predicate>
bool waitUntil(Predicate&& predicate, std::chrono::milliseconds timeout = 3000ms) {
    auto const deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        if (predicate()) {
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            return predicate();
        }
        std::this_thread::sleep_for(2ms);
    }
}

std::filesystem::path findProjectFile(std::string_view relative) {
    auto directory = std::filesystem::current_path();
    for (;;) {
        auto candidate = directory / std::string{relative};
        if (std::filesystem::is_regular_file(candidate)) {
            return candidate;
        }
        auto const parent = directory.parent_path();
        if (parent.empty() || parent == directory) {
            throw TestFailure("project file not found: " + std::string{relative});
        }
        directory = parent;
    }
}

std::string readTextFile(std::filesystem::path const& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        throw TestFailure("could not read: " + path.string());
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

bool containsCjk(std::string_view text) {
    for (unsigned char const c : text) {
        if (c >= 0xE4 && c <= 0xE9) {
            return true;
        }
    }
    return false;
}

class ManualClientQueue final {
public:
    void post(std::function<void()> function) {
        {
            std::lock_guard const lock(mMutex);
            mQueue.push_back(std::move(function));
        }
        mCondition.notify_all();
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard const lock(mMutex);
        return mQueue.size();
    }

    bool waitForWork(std::chrono::milliseconds timeout = 3000ms) {
        std::unique_lock lock(mMutex);
        return mCondition.wait_for(lock, timeout, [this] { return !mQueue.empty(); });
    }

    bool runOne(std::chrono::milliseconds timeout = 3000ms) {
        std::function<void()> function;
        {
            std::unique_lock lock(mMutex);
            if (!mCondition.wait_for(lock, timeout, [this] { return !mQueue.empty(); })) {
                return false;
            }
            function = std::move(mQueue.front());
            mQueue.pop_front();
        }
        function();
        return true;
    }

    void drainAll() {
        for (;;) {
            std::function<void()> function;
            {
                std::lock_guard const lock(mMutex);
                if (mQueue.empty()) {
                    return;
                }
                function = std::move(mQueue.front());
                mQueue.pop_front();
            }
            function();
        }
    }

private:
    mutable std::mutex           mMutex;
    std::condition_variable      mCondition;
    std::deque<std::function<void()>> mQueue;
};

class ResultInbox final {
public:
    void push(ChatJobResult&& result) {
        std::lock_guard const lock(mMutex);
        mResults.push_back(std::move(result));
    }

    [[nodiscard]] std::size_t size() const {
        std::lock_guard const lock(mMutex);
        return mResults.size();
    }

    [[nodiscard]] bool empty() const { return size() == 0; }

    std::vector<ChatJobResult> take() {
        std::lock_guard const lock(mMutex);
        std::vector<ChatJobResult> output;
        output.swap(mResults);
        return output;
    }

private:
    mutable std::mutex        mMutex;
    std::vector<ChatJobResult> mResults;
};

class TestHarness final {
public:
    TestHarness(
        TranslationServiceOptions              options,
        std::shared_ptr<ITranslationProvider>  provider
    ) {
        TranslationServiceCallbacks callbacks;
        callbacks.postToClient = [this](std::function<void()> function) {
            client.post(std::move(function));
        };
        callbacks.deliverOnClient = [this](ChatJobResult&& result) {
            inbox.push(std::move(result));
        };
        callbacks.onFailure = [this](ChatJobFailure const& failure) {
            std::lock_guard const lock(mFailureMutex);
            mFailures.push_back(failure);
        };
        service = std::make_shared<TranslationService>(options, std::move(provider), std::move(callbacks));
        if (!service->start()) {
            throw TestFailure("service start failed");
        }
    }

    ~TestHarness() {
        service->stop();
    }

    void pump() { client.drainAll(); }

    template <class Predicate>
    bool waitFor(Predicate&& predicate, std::chrono::milliseconds timeout = 3000ms) {
        return waitUntil(
            [&] {
                pump();
                return predicate();
            },
            timeout
        );
    }

    std::vector<ChatJobFailure> failures() const {
        std::lock_guard const lock(mFailureMutex);
        return mFailures;
    }

    ManualClientQueue               client;
    ResultInbox                     inbox;
    std::shared_ptr<TranslationService> service;

private:
    mutable std::mutex          mFailureMutex;
    std::vector<ChatJobFailure> mFailures;
};

ChatInput input(std::string message, std::string author = "Alice", std::string xuid = {}) {
    ChatInput value;
    value.author  = std::move(author);
    value.message = std::move(message);
    value.xuid    = std::move(xuid);
    return value;
}

std::shared_ptr<const ChatEvent> standaloneEvent(std::string message) {
    auto event        = std::make_shared<ChatEvent>();
    event->seq        = 1;
    event->author     = "Alice";
    event->message    = std::move(message);
    event->source     = ChatSource::PlayerChat;
    event->receivedAt = std::chrono::system_clock::now();
    event->sessionId  = 1;
    return event;
}

TranslationRequest translationRequest(std::string message, std::chrono::milliseconds timeout = 3000ms) {
    TranslationRequest request;
    request.event          = standaloneEvent(std::move(message));
    request.sourceLanguage = "auto";
    request.targetLanguage = "zh-CN";
    request.timeout        = timeout;
    return request;
}

Config fakeConfig() {
    Config config;
    config.provider = ProviderKind::Fake;
    return config;
}

// A provider whose running calls hold until released or cancelled.  It makes queue
// and concurrency assertions deterministic without sleeping for arbitrary periods.
class GateProvider final : public ITranslationProvider {
public:
    TranslationResult translate(TranslationRequest const& request, std::stop_token token) override {
        mInvocations.fetch_add(1, std::memory_order_relaxed);
        auto const active = mActive.fetch_add(1, std::memory_order_acq_rel) + 1;
        auto       peak   = mPeak.load(std::memory_order_relaxed);
        while (active > peak && !mPeak.compare_exchange_weak(peak, active, std::memory_order_relaxed)) {
        }
        mStarted.fetch_add(1, std::memory_order_acq_rel);

        bool released = false;
        {
            std::unique_lock lock(mMutex);
            mCondition.notify_all();
            released = mCondition.wait_for(lock, token, 5000ms, [this] { return mReleased; });
        }
        mActive.fetch_sub(1, std::memory_order_acq_rel);
        {
            std::lock_guard const lock(mMutex);
            mCondition.notify_all();
        }
        if (token.stop_requested()) {
            return {TranslationError::Cancelled, {}, "gate cancelled"};
        }
        if (!released) {
            return {TranslationError::Timeout, {}, "gate timed out"};
        }
        return {TranslationError::None, "T:" + request.event->message, {}};
    }

    void waitStarted(int expected, std::chrono::milliseconds timeout = 3000ms) {
        std::unique_lock lock(mMutex);
        if (!mCondition.wait_for(lock, timeout, [this, expected] { return mStarted.load() >= expected; })) {
            throw TestFailure("GateProvider start wait timed out");
        }
    }

    void releaseAll() {
        {
            std::lock_guard const lock(mMutex);
            mReleased = true;
        }
        mCondition.notify_all();
    }

    [[nodiscard]] int invocations() const { return mInvocations.load(); }
    [[nodiscard]] int peakActive() const { return mPeak.load(); }
    [[nodiscard]] int active() const { return mActive.load(); }

    [[nodiscard]] std::string describe() const override { return "gate"; }

private:
    mutable std::mutex        mMutex;
    std::condition_variable_any mCondition;
    bool                      mReleased{false};
    std::atomic<int>          mStarted{0};
    std::atomic<int>          mActive{0};
    std::atomic<int>          mPeak{0};
    std::atomic<int>          mInvocations{0};
};

// ---------------------------------------------------------------------------
// Pure core tests
// ---------------------------------------------------------------------------

TEST_CASE(scope_gate_accepts_standard_and_opt_in_raw_forwarded_only) {
    std::size_t acceptedDefault = 0;
    std::size_t acceptedWithRaw = 0;
    for (int type = 0; type <= 11; ++type) {
        for (auto const body : {TextBodyKind::MessageOnly, TextBodyKind::AuthorAndMessage, TextBodyKind::MessageAndParams}) {
            auto const kind      = static_cast<TextPacketKind>(type);
            bool const standard  = type == 1 && body == TextBodyKind::AuthorAndMessage;
            bool const forwarded = type == 0 && body == TextBodyKind::MessageOnly;
            CHECK_EQ(isSupportedInbound(kind, body), standard);
            CHECK_EQ(isSupportedInbound(kind, body, true), standard || forwarded);
            acceptedDefault += isSupportedInbound(kind, body) ? 1 : 0;
            acceptedWithRaw += isSupportedInbound(kind, body, true) ? 1 : 0;
        }
    }
    CHECK_EQ(acceptedDefault, std::size_t{1});
    CHECK_EQ(acceptedWithRaw, std::size_t{2});
    CHECK_TRUE(isSupportedInbound(TextPacketKind::Chat, TextBodyKind::AuthorAndMessage));
    CHECK_TRUE(isSupportedInbound(TextPacketKind::Raw, TextBodyKind::MessageOnly, true));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::Raw, TextBodyKind::MessageOnly));
    CHECK_TRUE(isSupportedInbound(
        TextPacketKind::SystemMessage,
        TextBodyKind::MessageOnly,
        false,
        true
    ));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::SystemMessage, TextBodyKind::MessageOnly));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::JukeboxPopup, TextBodyKind::MessageAndParams, true, true));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::SystemMessage, TextBodyKind::MessageOnly, true));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::Translate, TextBodyKind::MessageAndParams, true));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::Translate, TextBodyKind::MessageAndParams));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::SystemMessage, TextBodyKind::MessageOnly));
    CHECK_TRUE(!isSupportedInbound(TextPacketKind::Chat, TextBodyKind::MessageOnly));
}

TEST_CASE(utf8_validation_rejects_malformed_sequences) {
    CHECK_TRUE(isValidUtf8(""));
    CHECK_TRUE(isValidUtf8("plain ascii"));
    CHECK_TRUE(isValidUtf8("你好，世界 😀"));
    CHECK_TRUE(!isValidUtf8(std::string("\xC0\xAF", 2)));
    CHECK_TRUE(!isValidUtf8(std::string("\xE0\x80\xAF", 3)));
    CHECK_TRUE(!isValidUtf8(std::string("\xED\xA0\x80", 3)));
    CHECK_TRUE(!isValidUtf8(std::string("\xF4\x90\x80\x80", 4)));
    CHECK_TRUE(!isValidUtf8(std::string("\xE4\xBD", 2)));
    CHECK_TRUE(!isValidUtf8(std::string("\x80", 1)));
    CHECK_TRUE(isBlank(" \t\r\n"));
    CHECK_TRUE(!isBlank(" \t x "));
    CHECK_EQ(trimAsciiWhitespace(" \tvalue\r\n"), std::string_view("value"));
}

TEST_CASE(config_defaults_are_safe_and_disable_provider) {
    auto const config = defaultConfig();
    CHECK_EQ(config.provider, ProviderKind::None);
    CHECK_TRUE(config.enabled);
    CHECK_EQ(config.targetLanguage, std::string("zh-CN"));
    CHECK_EQ(config.timeoutMs, std::uint32_t{8000});
    CHECK_EQ(config.concurrency, std::uint32_t{2});
    CHECK_EQ(config.queueCapacity, std::uint32_t{64});
    CHECK_TRUE(!config.debugLogging);
    CHECK_TRUE(!config.acceptRawForwardedChat);
    CHECK_TRUE(!config.acceptSystemMessageForwardedChat);
    CHECK_TRUE(!config.showAuthor);
    CHECK_EQ(config.prefix, std::string("[译] "));
}

TEST_CASE(config_parses_valid_fields_and_preserves_defaults) {
    auto const result = parseConfigJson(R"json({
        "enabled": false,
        "targetLanguage": "en-US",
        "sourceLanguage": "ja",
        "provider": "openai-compatible",
        "endpoint": "http://127.0.0.1:9999/v1/chat/completions",
        "model": "local-test-model",
        "apiKeyEnv": "CT_TEST_KEY",
        "timeoutMs": 1234,
        "concurrency": 3,
        "queueCapacity": 17,
        "maxPendingPerSession": 23,
        "maxMessageBytes": 100,
        "maxTranslationBytes": 120,
        "maxDisplayBytes": 300,
        "showAuthor": true,
        "prefix": "[译]",
        "debugLogging": true,
        "acceptRawForwardedChat": true,
        "acceptSystemMessageForwardedChat": true,
        "fake": {"mode": "delay", "delayMs": 55, "failuresBeforeSuccess": 2, "label": "D:"}
    })json");
    CHECK_TRUE(result.syntaxValid);
    CHECK_TRUE(result.warnings.empty());
    CHECK_TRUE(!result.config.enabled);
    CHECK_EQ(result.config.targetLanguage, std::string("en-US"));
    CHECK_EQ(result.config.sourceLanguage, std::string("ja"));
    CHECK_EQ(result.config.provider, ProviderKind::OpenAiCompatible);
    CHECK_EQ(result.config.endpoint, std::string("http://127.0.0.1:9999/v1/chat/completions"));
    CHECK_EQ(result.config.model, std::string("local-test-model"));
    CHECK_EQ(result.config.apiKeyEnv, std::string("CT_TEST_KEY"));
    CHECK_EQ(result.config.timeoutMs, std::uint32_t{1234});
    CHECK_EQ(result.config.concurrency, std::uint32_t{3});
    CHECK_EQ(result.config.maxMessageBytes, std::uint32_t{100});
    CHECK_TRUE(result.config.showAuthor);
    CHECK_EQ(result.config.prefix, std::string("[译]"));
    CHECK_TRUE(result.config.debugLogging);
    CHECK_TRUE(result.config.acceptRawForwardedChat);
    CHECK_TRUE(result.config.acceptSystemMessageForwardedChat);
    CHECK_EQ(result.config.fake.mode, FakeMode::Delay);
    CHECK_EQ(result.config.fake.delayMs, std::uint32_t{55});
    CHECK_EQ(result.config.fake.failuresBeforeSuccess, std::uint32_t{2});
}

TEST_CASE(config_invalid_values_fall_back_per_field_with_warnings) {
    auto const result = parseConfigJson(R"json({
        "enabled": "yes",
        "targetLanguage": 42,
        "sourceLanguage": "not a language!",
        "provider": "totally-unknown",
        "endpoint": "ftp://bad",
        "model": "",
        "apiKeyEnv": "BAD-NAME",
        "timeoutMs": 1,
        "concurrency": 999,
        "queueCapacity": -1,
        "maxPendingPerSession": "many",
        "maxMessageBytes": 5,
        "maxTranslationBytes": 99999,
        "maxDisplayBytes": 0,
        "showAuthor": 1,
        "prefix": "line\nbreak",
        "debugLogging": 0,
        "fake": {"mode": "bogus", "delayMs": -3, "label": "ok\nno"}
    })json");
    CHECK_TRUE(result.syntaxValid);
    auto const defaults = defaultConfig();
    CHECK_TRUE(result.config.enabled == defaults.enabled);
    CHECK_EQ(result.config.targetLanguage, defaults.targetLanguage);
    CHECK_EQ(result.config.sourceLanguage, defaults.sourceLanguage);
    CHECK_EQ(result.config.provider, ProviderKind::None);
    CHECK_EQ(result.config.endpoint, defaults.endpoint);
    CHECK_EQ(result.config.model, defaults.model);
    CHECK_EQ(result.config.apiKeyEnv, defaults.apiKeyEnv);
    CHECK_EQ(result.config.timeoutMs, defaults.timeoutMs);
    CHECK_EQ(result.config.concurrency, defaults.concurrency);
    CHECK_EQ(result.config.queueCapacity, defaults.queueCapacity);
    CHECK_EQ(result.config.maxPendingPerSession, defaults.maxPendingPerSession);
    CHECK_EQ(result.config.maxMessageBytes, defaults.maxMessageBytes);
    CHECK_EQ(result.config.maxTranslationBytes, defaults.maxTranslationBytes);
    CHECK_EQ(result.config.maxDisplayBytes, defaults.maxDisplayBytes);
    CHECK_TRUE(result.config.showAuthor == defaults.showAuthor);
    CHECK_EQ(result.config.prefix, defaults.prefix);
    CHECK_TRUE(result.config.debugLogging == defaults.debugLogging);
    CHECK_TRUE(result.config.acceptRawForwardedChat == defaults.acceptRawForwardedChat);
    CHECK_TRUE(
        result.config.acceptSystemMessageForwardedChat == defaults.acceptSystemMessageForwardedChat
    );
    CHECK_EQ(result.config.fake.mode, FakeMode::Prefix);
    CHECK_EQ(result.config.fake.delayMs, std::uint32_t{0});
    CHECK_EQ(result.config.fake.label, defaults.fake.label);
    CHECK_TRUE(result.warnings.size() >= 18);
    auto const hasWarning = [&](std::string_view key) {
        return std::any_of(result.warnings.begin(), result.warnings.end(), [&](std::string const& warning) {
            return warning.find(key) != std::string::npos;
        });
    };
    CHECK_TRUE(hasWarning("enabled"));
    CHECK_TRUE(hasWarning("provider"));
    CHECK_TRUE(hasWarning("timeoutMs"));
    CHECK_TRUE(hasWarning("queueCapacity"));
    CHECK_TRUE(hasWarning("fake.mode"));
}

TEST_CASE(config_missing_file_is_created_and_invalid_json_falls_back) {
    auto const invalid = parseConfigJson("{ not-json");
    CHECK_TRUE(!invalid.syntaxValid);
    CHECK_EQ(invalid.config.provider, ProviderKind::None);
    CHECK_TRUE(!invalid.warnings.empty());

    auto const array = parseConfigJson("[]");
    CHECK_TRUE(!array.syntaxValid);
    CHECK_EQ(array.config.provider, ProviderKind::None);

    auto const tempRoot = std::filesystem::temp_directory_path() /
                          ("chattranslate-config-autogen-" +
                           std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto const autoPath = tempRoot / "nested" / "config.json";
    std::error_code cleanupEc;
    std::filesystem::remove_all(tempRoot, cleanupEc);

    auto const created = loadConfigFile(autoPath);
    CHECK_TRUE(created.fileFound);
    CHECK_TRUE(created.createdDefault);
    CHECK_TRUE(created.syntaxValid);
    CHECK_TRUE(created.warnings.empty());
    CHECK_EQ(created.config.provider, ProviderKind::None);
    CHECK_EQ(created.config.timeoutMs, defaultConfig().timeoutMs);
    CHECK_TRUE(std::filesystem::is_regular_file(autoPath));

    std::ifstream generated(autoPath, std::ios::binary);
    std::ostringstream generatedText;
    generatedText << generated.rdbuf();
    CHECK_TRUE(generatedText.str().find("\"provider\": \"none\"") != std::string::npos);
    CHECK_TRUE(generatedText.str().find("\"enabled\": true") != std::string::npos);
    CHECK_TRUE(generatedText.str().find("\"apiKeyEnv\": \"CHATTRANSLATE_API_KEY\"") != std::string::npos);
    CHECK_TRUE(generatedText.str().find("sk-") == std::string::npos);
    auto const parsedGenerated = parseConfigJson(generatedText.str());
    CHECK_TRUE(parsedGenerated.syntaxValid);
    CHECK_TRUE(parsedGenerated.warnings.empty());
    CHECK_EQ(parsedGenerated.config.provider, ProviderKind::None);

    auto const secondLoad = loadConfigFile(autoPath);
    CHECK_TRUE(secondLoad.fileFound);
    CHECK_TRUE(!secondLoad.createdDefault);
    CHECK_TRUE(secondLoad.syntaxValid);
    CHECK_TRUE(secondLoad.warnings.empty());
    CHECK_EQ(secondLoad.config.provider, ProviderKind::None);

    auto const blocker = tempRoot / "blocker";
    {
        std::ofstream blockingFile(blocker, std::ios::binary);
        blockingFile << "not a directory";
    }
    auto const failedCreation = loadConfigFile(blocker / "config.json");
    CHECK_TRUE(!failedCreation.fileFound);
    CHECK_TRUE(!failedCreation.createdDefault);
    CHECK_EQ(failedCreation.config.provider, ProviderKind::None);
    CHECK_TRUE(!failedCreation.warnings.empty());
    std::filesystem::remove_all(tempRoot, cleanupEc);

    auto const path = std::filesystem::temp_directory_path() /
                      ("chattranslate-config-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
                       ".json");
    {
        std::ofstream out(path, std::ios::binary);
        out << R"({"provider":"fake","timeoutMs":2500,"targetLanguage":"zh-TW"})";
    }
    auto const loaded = loadConfigFile(path);
    std::error_code ec;
    std::filesystem::remove(path, ec);
    CHECK_TRUE(loaded.fileFound);
    CHECK_TRUE(loaded.migrated);
    CHECK_TRUE(loaded.syntaxValid);
    CHECK_TRUE(loaded.warnings.empty());
    CHECK_EQ(loaded.config.provider, ProviderKind::Fake);
    CHECK_EQ(loaded.config.timeoutMs, std::uint32_t{2500});
    CHECK_EQ(loaded.config.targetLanguage, std::string("zh-TW"));
}

TEST_CASE(provider_factory_never_silently_selects_fake_or_leaks_keys) {
    Config config;
    auto none = createProvider(config, [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
    CHECK_TRUE(!none.ready);
    CHECK_TRUE(none.provider == nullptr);
    CHECK_TRUE(none.warning.find("provider=none") != std::string::npos);
    CHECK_TRUE(none.warning.find("fake") != std::string::npos);

    config = fakeConfig();
    auto fake = createProvider(config);
    CHECK_TRUE(fake.ready);
    CHECK_TRUE(fake.provider != nullptr);
    CHECK_TRUE(fake.warning.empty());

    Config openai;
    openai.provider = ProviderKind::OpenAiCompatible;
    openai.apiKeyEnv = "CT_TEST_API_KEY";
    auto missing = createProvider(openai, [](std::string_view) -> std::optional<std::string> { return std::nullopt; });
    CHECK_TRUE(!missing.ready);
    CHECK_TRUE(missing.provider == nullptr);
    CHECK_TRUE(missing.warning.find("CT_TEST_API_KEY") != std::string::npos);
    CHECK_TRUE(missing.warning.find("original chat") != std::string::npos);

    std::string const secret = "super-secret-test-key-value";
    auto present = createProvider(openai, [&](std::string_view name) -> std::optional<std::string> {
        if (name == "CT_TEST_API_KEY") {
            return secret;
        }
        return std::nullopt;
    });
    CHECK_TRUE(present.ready);
    CHECK_TRUE(present.provider != nullptr);
    CHECK_TRUE(present.warning.empty());
    CHECK_TRUE(present.description.find(secret) == std::string::npos);
    CHECK_TRUE(present.provider->describe().find(secret) == std::string::npos);

    std::string const inlineSecret = "inline-local-secret-value";
    Config inlineConfig             = openai;
    inlineConfig.apiKey             = "  " + inlineSecret + "  ";
    auto local = createProvider(inlineConfig, [](std::string_view) -> std::optional<std::string> {
        return std::nullopt;
    });
    CHECK_TRUE(local.ready);
    CHECK_TRUE(local.provider != nullptr);
    CHECK_TRUE(local.warning.empty());
    CHECK_EQ(local.keySource, std::string("config"));
    CHECK_TRUE(local.description.find(inlineSecret) == std::string::npos);
    CHECK_TRUE(local.provider->describe().find(inlineSecret) == std::string::npos);
    CHECK_TRUE(local.description.find("apiKey=configured") != std::string::npos);

    Config bothKeys = openai;
    bothKeys.apiKey = inlineSecret;
    auto both = createProvider(bothKeys, [&](std::string_view) -> std::optional<std::string> {
        return secret;
    });
    CHECK_TRUE(both.ready);
    CHECK_EQ(both.keySource, std::string("config"));
    CHECK_TRUE(both.description.find(inlineSecret) == std::string::npos);
    CHECK_TRUE(both.description.find(secret) == std::string::npos);

    auto badKey = createProvider(openai, [&](std::string_view) -> std::optional<std::string> {
        return std::string{"bad\r\nkey"};
    });
    CHECK_TRUE(!badKey.ready);
    CHECK_TRUE(badKey.warning.find("CT_TEST_API_KEY") != std::string::npos);
}

TEST_CASE(config_migrates_key_like_apiKeyEnv_into_local_apiKey_without_logging_it) {
    auto const root = std::filesystem::temp_directory_path() /
                      ("chattranslate-config-legacy-" +
                       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    auto const path = root / "config.json";
    std::string const legacyValue = "sk-legacy-test-placeholder-not-a-real-key";
    {
        std::ofstream out(path, std::ios::binary);
        out << R"({"provider":"openai-compatible","apiKeyEnv":")" << legacyValue << R"(","endpoint":"https://example.invalid/v1/chat/completions"})";
    }

    auto const migrated = loadConfigFile(path);
    CHECK_TRUE(migrated.fileFound);
    CHECK_TRUE(migrated.syntaxValid);
    CHECK_TRUE(migrated.migrated);
    CHECK_EQ(migrated.config.provider, ProviderKind::OpenAiCompatible);
    CHECK_EQ(migrated.config.apiKey, legacyValue);
    CHECK_EQ(migrated.config.apiKeyEnv, std::string("CHATTRANSLATE_API_KEY"));
    CHECK_TRUE(!migrated.config.acceptRawForwardedChat);
    CHECK_TRUE(!migrated.config.acceptSystemMessageForwardedChat);
    CHECK_TRUE(migrated.warnings.size() == 1);
    CHECK_TRUE(migrated.warnings.front().find("moved to the local apiKey") != std::string::npos);
    CHECK_TRUE(migrated.warnings.front().find(legacyValue) == std::string::npos);

    auto const persisted = nlohmann::json::parse(readTextFile(path));
    CHECK_EQ(persisted.at("apiKey").get<std::string>(), legacyValue);
    CHECK_EQ(persisted.at("apiKeyEnv").get<std::string>(), std::string("CHATTRANSLATE_API_KEY"));
    CHECK_TRUE(!persisted.at("acceptRawForwardedChat").get<bool>());
    CHECK_TRUE(!persisted.at("acceptSystemMessageForwardedChat").get<bool>());

    auto const second = loadConfigFile(path);
    CHECK_TRUE(second.fileFound);
    CHECK_TRUE(second.syntaxValid);
    CHECK_TRUE(!second.migrated);
    CHECK_TRUE(second.warnings.empty());
    CHECK_EQ(second.config.apiKey, legacyValue);
    CHECK_EQ(second.config.apiKeyEnv, std::string("CHATTRANSLATE_API_KEY"));
    std::filesystem::remove_all(root, ec);
}

TEST_CASE(sanitize_endpoint_removes_query_fragment_and_user_info) {
    CHECK_EQ(
        sanitizeEndpoint("https://user:pass@example.com/v1/chat?api_key=secret#frag"),
        std::string("https://example.com")
    );
    CHECK_EQ(sanitizeEndpoint("https://example.com/v1/chat?api_key=secret"), std::string("https://example.com"));
    CHECK_EQ(sanitizeEndpoint("http://127.0.0.1:8080/x"), std::string("http://127.0.0.1:8080"));
}

TEST_CASE(config_accepts_keyless_provider_selections) {
    auto const defaults = defaultConfig();
    CHECK_EQ(defaults.googleEndpoint, std::string("https://translate.googleapis.com/translate_a/single"));
    CHECK_EQ(defaults.myMemoryEndpoint, std::string("https://api.mymemory.translated.net/get"));
    CHECK_EQ(defaults.edgeEndpoint, std::string("https://edge.microsoft.com/translate/translatetext"));

    auto const google = parseConfigJson(
        R"({"provider":"google-free","googleEndpoint":"http://127.0.0.1:18081/translate_a/single"})"
    );
    CHECK_TRUE(google.syntaxValid);
    CHECK_TRUE(google.warnings.empty());
    CHECK_EQ(google.config.provider, ProviderKind::GoogleFree);
    CHECK_EQ(google.config.googleEndpoint, std::string("http://127.0.0.1:18081/translate_a/single"));
    auto const googleProvider = createProvider(google.config, [](std::string_view) -> std::optional<std::string> {
        return std::nullopt;
    });
    CHECK_TRUE(googleProvider.ready);
    CHECK_TRUE(googleProvider.provider != nullptr);
    CHECK_EQ(googleProvider.keySource, std::string("not-required"));
    CHECK_TRUE(googleProvider.description.find("google-free") != std::string::npos);

    auto const memory = parseConfigJson(
        R"({"provider":"mymemory","myMemoryEndpoint":"http://127.0.0.1:18082/get"})"
    );
    CHECK_TRUE(memory.syntaxValid);
    CHECK_TRUE(memory.warnings.empty());
    CHECK_EQ(memory.config.provider, ProviderKind::MyMemory);
    auto const memoryProvider = createProvider(memory.config, [](std::string_view) -> std::optional<std::string> {
        return std::nullopt;
    });
    CHECK_TRUE(memoryProvider.ready);
    CHECK_TRUE(memoryProvider.provider != nullptr);
    CHECK_EQ(memoryProvider.keySource, std::string("not-required"));

    auto const edge = parseConfigJson(
        R"({"provider":"edge-free","edgeEndpoint":"http://127.0.0.1:18083/translate/translatetext"})"
    );
    CHECK_TRUE(edge.syntaxValid);
    CHECK_TRUE(edge.warnings.empty());
    CHECK_EQ(edge.config.provider, ProviderKind::MicrosoftEdgeFree);
    auto const edgeProvider = createProvider(edge.config, [](std::string_view) -> std::optional<std::string> {
        return std::nullopt;
    });
    CHECK_TRUE(edgeProvider.ready);
    CHECK_TRUE(edgeProvider.provider != nullptr);
    CHECK_EQ(edgeProvider.keySource, std::string("not-required"));
}

TEST_CASE(modmenu_adapter_exposes_every_config_field_with_chinese_labels_and_safe_ranges) {
    auto const adapter = nlohmann::json::parse(readTextFile(findProjectFile("modmenu.json")));
    auto const example = nlohmann::json::parse(readTextFile(findProjectFile("config/config.example.json")));
    CHECK_TRUE(adapter.is_object());
    CHECK_TRUE(adapter.value("description", std::string{}).find("聊天") != std::string::npos);
    auto const files = adapter.at("config").at("files");
    CHECK_EQ(files.size(), std::size_t{1});
    auto const& file = files.at(0);
    CHECK_EQ(file.at("path").get<std::string>(), std::string("config/config.json"));
    CHECK_TRUE(file.value("listedOnly", false));
    CHECK_TRUE(file.value("restartRequired", false));
    CHECK_TRUE(containsCjk(file.at("title").get<std::string>()));
    CHECK_TRUE(file.at("hidden").is_array());
    CHECK_TRUE(std::find(file.at("hidden").begin(), file.at("hidden").end(), "_comment") != file.at("hidden").end());

    std::set<std::string> listedKeys;
    std::size_t            optionCount = 0;
    for (auto const& section : file.at("sections")) {
        CHECK_TRUE(containsCjk(section.at("title").get<std::string>()));
        if (section.contains("description")) {
            CHECK_TRUE(containsCjk(section.at("description").get<std::string>()));
        }
        for (auto const& option : section.at("options")) {
            ++optionCount;
            auto const key = option.at("key").get<std::string>();
            CHECK_TRUE(listedKeys.insert(key).second);
            CHECK_TRUE(option.at("label").is_string());
            CHECK_TRUE(containsCjk(option.at("label").get<std::string>()));
            CHECK_TRUE(option.at("description").is_string());
            CHECK_TRUE(containsCjk(option.at("description").get<std::string>()));
            if (option.contains("choices")) {
                CHECK_TRUE(option.at("choices").is_array());
                for (auto const& choice : option.at("choices")) {
                    CHECK_TRUE(choice.at("value").is_string());
                    CHECK_TRUE(choice.at("label").is_string());
                    CHECK_TRUE(containsCjk(choice.at("label").get<std::string>()));
                }
            }
        }
    }

    std::set<std::string> configKeys;
    std::function<void(nlohmann::json const&, std::string const&)> flatten =
        [&](nlohmann::json const& node, std::string const& prefix) {
            for (auto const& [key, value] : node.items()) {
                auto path = prefix.empty() ? key : prefix + "." + key;
                if (value.is_object()) {
                    flatten(value, path);
                } else if (path != "_comment") {
                    configKeys.insert(path);
                }
            }
        };
    flatten(example, {});
    CHECK_EQ(optionCount, configKeys.size());
    CHECK_TRUE(listedKeys == configKeys);

    std::map<std::string, std::pair<int, int>> const ranges{
        {"timeoutMs", {250, 60000}},
        {"concurrency", {1, 4}},
        {"queueCapacity", {1, 128}},
        {"maxPendingPerSession", {1, 256}},
        {"maxMessageBytes", {16, 1024}},
        {"maxTranslationBytes", {16, 1024}},
        {"maxDisplayBytes", {32, 2048}},
        {"fake.delayMs", {0, 60000}},
        {"fake.failuresBeforeSuccess", {0, 100}},
    };
    std::set<std::string> providerChoices;
    std::set<std::string> fakeModeChoices;
    for (auto const& section : file.at("sections")) {
        for (auto const& option : section.at("options")) {
            auto const key = option.at("key").get<std::string>();
            if (auto const range = ranges.find(key); range != ranges.end()) {
                CHECK_TRUE(option.at("min").is_number_integer());
                CHECK_TRUE(option.at("max").is_number_integer());
                CHECK_EQ(option.at("min").get<int>(), range->second.first);
                CHECK_EQ(option.at("max").get<int>(), range->second.second);
                CHECK_TRUE(option.value("step", 0) > 0);
            }
            if (key == "provider" || key == "fake.mode") {
                auto& target = key == "provider" ? providerChoices : fakeModeChoices;
                for (auto const& choice : option.at("choices")) {
                    target.insert(choice.at("value").get<std::string>());
                }
            }
        }
    }
    std::set<std::string> const expectedProviders{
        "none",
        "fake",
        "openai-compatible",
        "google-free",
        "mymemory",
        "edge-free",
    };
    std::set<std::string> const expectedFakeModes{
        "prefix",
        "delay",
        "timeout",
        "rateLimited",
        "networkError",
        "exception",
    };
    CHECK_TRUE(providerChoices == expectedProviders);
    CHECK_TRUE(fakeModeChoices == expectedFakeModes);
}

TEST_CASE(display_formats_only_extra_lines_and_rejects_bad_output) {
    DisplayOptions options;
    options.prefix         = "[译] ";
    options.showAuthor     = false;
    options.maxTranslationBytes = 32;
    options.maxDisplayBytes     = 64;

    auto const event = standaloneEvent("hello world");
    auto const formatted = formatForDisplay(options, *event, "  你好，世界  ");
    CHECK_TRUE(formatted.ready());
    CHECK_EQ(formatted.outcome, DisplayOutcome::Ready);
    CHECK_EQ(formatted.text, std::string("[译] 你好，世界"));
    CHECK_TRUE(formatted.text.find("Hello World") == std::string::npos);

    options.showAuthor = true;
    auto const withAuthor = formatForDisplay(options, *event, "你好");
    CHECK_TRUE(withAuthor.ready());
    CHECK_EQ(withAuthor.text, std::string("Alice: [译] 你好"));
    options.showAuthor = false;

    auto const empty = formatForDisplay(options, *event, " \t\r\n");
    CHECK_EQ(empty.outcome, DisplayOutcome::EmptyTranslation);
    CHECK_TRUE(empty.text.empty());
    auto const same = formatForDisplay(options, *event, "hello world");
    CHECK_EQ(same.outcome, DisplayOutcome::SameAsOriginal);
    auto const sameTrimmed = formatForDisplay(options, *event, "  hello world\n");
    CHECK_EQ(sameTrimmed.outcome, DisplayOutcome::SameAsOriginal);
    auto const invalid = formatForDisplay(options, *event, std::string("\xFF\xFE", 2));
    CHECK_EQ(invalid.outcome, DisplayOutcome::InvalidUtf8);
    auto const tooLongTranslation = formatForDisplay(options, *event, std::string(33, 'x'));
    CHECK_EQ(tooLongTranslation.outcome, DisplayOutcome::TranslationTooLong);

    options.showAuthor = true;
    options.maxDisplayBytes = 20;
    auto const tooLongLine = formatForDisplay(options, *event, "123456789012345");
    CHECK_EQ(tooLongLine.outcome, DisplayOutcome::DisplayTooLong);
    CHECK_TRUE(tooLongLine.text.empty());

    options.showAuthor = false;
    options.maxDisplayBytes = 64;
    options.prefix = "";
    auto const noPrefix = formatForDisplay(options, *event, "😀 译文");
    CHECK_TRUE(noPrefix.ready());
    CHECK_EQ(noPrefix.text, std::string("😀 译文"));
}

TEST_CASE(fake_provider_supports_success_delay_timeout_errors_and_cancel) {
    auto const event = standaloneEvent("hello");

    FakeProvider success({}, FakeAction{FakeBehavior::Success, 0ms, std::nullopt}, "F:");
    auto const ok = success.translate(translationRequest("hello"), {});
    CHECK_TRUE(ok.ok());
    CHECK_EQ(ok.text, std::string("F:hello"));

    FakeProvider timeout({}, FakeAction{FakeBehavior::Timeout}, "F:");
    auto const timedOut = timeout.translate(translationRequest("hello", 40ms), {});
    CHECK_EQ(timedOut.error, TranslationError::Timeout);

    FakeProvider rate({}, FakeAction{FakeBehavior::RateLimited}, "F:");
    CHECK_EQ(rate.translate(translationRequest("hello"), {}).error, TranslationError::RateLimited);
    FakeProvider network({}, FakeAction{FakeBehavior::NetworkError}, "F:");
    CHECK_EQ(network.translate(translationRequest("hello"), {}).error, TranslationError::Network);
    FakeProvider exception({}, FakeAction{FakeBehavior::Exception}, "F:");
    bool threw = false;
    try {
        (void)exception.translate(translationRequest("hello"), {});
    } catch (std::exception const&) {
        threw = true;
    }
    CHECK_TRUE(threw);

    FakeProvider delayed({}, FakeAction{FakeBehavior::Delay, 30ms, std::nullopt}, "D:");
    auto const delayedResult = delayed.translate(translationRequest("hello", 500ms), {});
    CHECK_TRUE(delayedResult.ok());
    CHECK_EQ(delayedResult.text, std::string("D:hello"));

    FakeProvider cancelled({}, FakeAction{FakeBehavior::CancelWait}, "C:");
    std::stop_source stop;
    std::stop_callback callback(stop.get_token(), [] {});
    stop.request_stop();
    auto const cancelledResult = cancelled.translate(translationRequest("hello", 500ms), stop.get_token());
    CHECK_EQ(cancelledResult.error, TranslationError::Cancelled);
}

// ---------------------------------------------------------------------------
// Scheduler and session tests
// ---------------------------------------------------------------------------

TEST_CASE(service_pairs_results_and_never_deduplicates_same_content) {
    auto provider = std::make_shared<FakeProvider>();
    TestHarness harness({}, provider);
    CHECK_TRUE(harness.service->beginSession(42));

    auto const first  = harness.service->submit(42, input("same", "Alice", "1001"));
    auto const second = harness.service->submit(42, input("same", "Bob", "1002"));
    CHECK_TRUE(first.accepted());
    CHECK_TRUE(second.accepted());
    CHECK_EQ(first.seq, std::uint64_t{1});
    CHECK_EQ(second.seq, std::uint64_t{2});
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 2; }));

    auto results = harness.inbox.take();
    std::sort(results.begin(), results.end(), [](auto const& a, auto const& b) { return a.event->seq < b.event->seq; });
    CHECK_EQ(results.size(), std::size_t{2});
    CHECK_EQ(results[0].event->seq, std::uint64_t{1});
    CHECK_EQ(results[0].event->author, std::string("Alice"));
    CHECK_EQ(results[0].event->message, std::string("same"));
    CHECK_EQ(results[0].event->xuid, std::string("1001"));
    CHECK_EQ(results[0].event->source, ChatSource::PlayerChat);
    CHECK_EQ(results[0].event->sessionId, std::uint64_t{42});
    CHECK_EQ(results[0].translatedText, std::string("Fake译: same"));
    CHECK_EQ(results[1].event->seq, std::uint64_t{2});
    CHECK_EQ(results[1].event->author, std::string("Bob"));
    CHECK_EQ(results[1].event->xuid, std::string("1002"));
    CHECK_EQ(results[1].translatedText, std::string("Fake译: same"));
    CHECK_EQ(provider->requestCount(), std::uint64_t{2});
    auto const stats = harness.service->stats();
    CHECK_EQ(stats.scheduled, std::uint64_t{2});
    CHECK_EQ(stats.translated, std::uint64_t{2});
    CHECK_EQ(stats.delivered, std::uint64_t{2});
}

TEST_CASE(service_preserves_forwarded_raw_source_and_server_formatted_text) {
    auto provider = std::make_shared<FakeProvider>();
    TestHarness harness({}, provider);
    CHECK_TRUE(harness.service->beginSession(43));
    auto forwarded = input("[会员] Alice: hello from the server-formatted line", "", "");
    forwarded.source = ChatSource::ForwardedRaw;
    auto const submitted = harness.service->submit(43, std::move(forwarded));
    CHECK_TRUE(submitted.accepted());
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 1; }));
    auto const results = harness.inbox.take();
    CHECK_EQ(results.size(), std::size_t{1});
    CHECK_EQ(results[0].event->source, ChatSource::ForwardedRaw);
    CHECK_EQ(results[0].event->sessionId, std::uint64_t{43});
    CHECK_TRUE(results[0].event->author.empty());
    CHECK_EQ(
        results[0].event->message,
        std::string("[会员] Alice: hello from the server-formatted line")
    );
    CHECK_EQ(
        results[0].translatedText,
        std::string("Fake译: [会员] Alice: hello from the server-formatted line")
    );
    auto systemMessage = input("[会员] Carol: system-formatted chat line", "", "");
    systemMessage.source = ChatSource::ForwardedSystem;
    auto const systemSubmitted = harness.service->submit(43, std::move(systemMessage));
    CHECK_TRUE(systemSubmitted.accepted());
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 1; }));
    auto const systemResults = harness.inbox.take();
    CHECK_EQ(systemResults.size(), std::size_t{1});
    CHECK_EQ(systemResults[0].event->source, ChatSource::ForwardedSystem);
    CHECK_EQ(systemResults[0].event->seq, std::uint64_t{2});
    CHECK_TRUE(systemResults[0].event->author.empty());
    CHECK_EQ(systemResults[0].translatedText, std::string("Fake译: [会员] Carol: system-formatted chat line"));
}

TEST_CASE(service_rejects_empty_long_invalid_wrong_session_and_missing_provider) {
    TranslationServiceOptions options;
    options.maxMessageBytes = 16;
    auto provider = std::make_shared<FakeProvider>();
    TestHarness harness(options, provider);

    auto const beforeSession = harness.service->submit(5, input("hello"));
    CHECK_EQ(beforeSession.status, SubmitStatus::StaleSession);
    CHECK_TRUE(harness.service->beginSession(5));
    CHECK_EQ(harness.service->submit(5, input("")).status, SubmitStatus::EmptyMessage);
    CHECK_EQ(harness.service->submit(5, input(" \t\r\n")).status, SubmitStatus::EmptyMessage);
    CHECK_EQ(harness.service->submit(5, input(std::string(17, 'x'))).status, SubmitStatus::TooLong);
    CHECK_EQ(harness.service->submit(5, input(std::string("\xFF", 1))).status, SubmitStatus::InvalidText);
    CHECK_EQ(harness.service->submit(6, input("wrong-session")).status, SubmitStatus::StaleSession);
    CHECK_EQ(provider->requestCount(), std::uint64_t{0});
    harness.pump();
    CHECK_TRUE(harness.inbox.empty());

    auto const stats = harness.service->stats();
    CHECK_EQ(stats.emptySkipped, std::uint64_t{2});
    CHECK_EQ(stats.tooLongSkipped, std::uint64_t{1});
    CHECK_EQ(stats.invalidSkipped, std::uint64_t{1});
    CHECK_EQ(stats.staleRejected, std::uint64_t{2});
    CHECK_EQ(stats.scheduled, std::uint64_t{0});

    TestHarness noProvider({}, nullptr);
    CHECK_TRUE(noProvider.service->beginSession(1));
    auto const unavailable = noProvider.service->submit(1, input("hello"));
    CHECK_EQ(unavailable.status, SubmitStatus::ProviderUnavailable);
    CHECK_EQ(noProvider.service->stats().providerUnavailable, std::uint64_t{1});
    noProvider.pump();
    CHECK_TRUE(noProvider.inbox.empty());
}

TEST_CASE(service_enforces_queue_and_concurrency_limits_then_recovers) {
    TranslationServiceOptions options;
    options.concurrency           = 2;
    options.queueCapacity         = 2;
    options.maxPendingPerSession  = 100;
    options.timeout               = 5000ms;
    auto gate = std::make_shared<GateProvider>();
    TestHarness harness(options, gate);
    CHECK_TRUE(harness.service->beginSession(7));

    CHECK_TRUE(harness.service->submit(7, input("one")).accepted());
    CHECK_TRUE(harness.service->submit(7, input("two")).accepted());
    gate->waitStarted(2);
    CHECK_TRUE(harness.service->submit(7, input("three")).accepted());
    CHECK_TRUE(harness.service->submit(7, input("four")).accepted());
    auto const dropped = harness.service->submit(7, input("five"));
    CHECK_EQ(dropped.status, SubmitStatus::QueueFull);
    CHECK_EQ(gate->peakActive(), 2);
    CHECK_EQ(gate->active(), 2);
    CHECK_EQ(gate->invocations(), 2);

    gate->releaseAll();
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 4; }));
    auto const results = harness.inbox.take();
    CHECK_EQ(results.size(), std::size_t{4});
    CHECK_EQ(gate->peakActive(), 2);
    CHECK_EQ(harness.service->stats().queueFullDropped, std::uint64_t{1});
    CHECK_EQ(harness.service->stats().scheduled, std::uint64_t{4});

    auto const after = harness.service->submit(7, input("after-recovery"));
    CHECK_TRUE(after.accepted());
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 1; }));
    CHECK_EQ(harness.inbox.take().front().translatedText, std::string("T:after-recovery"));
}

TEST_CASE(service_enforces_per_session_pending_limit) {
    TranslationServiceOptions options;
    options.concurrency          = 1;
    options.queueCapacity        = 8;
    options.maxPendingPerSession = 2;
    options.timeout              = 5000ms;
    auto gate = std::make_shared<GateProvider>();
    TestHarness harness(options, gate);
    CHECK_TRUE(harness.service->beginSession(70));

    CHECK_TRUE(harness.service->submit(70, input("one")).accepted());
    gate->waitStarted(1);
    CHECK_TRUE(harness.service->submit(70, input("two")).accepted());
    auto const rejected = harness.service->submit(70, input("three"));
    CHECK_EQ(rejected.status, SubmitStatus::SessionLimit);
    CHECK_EQ(harness.service->stats().sessionLimitDropped, std::uint64_t{1});

    gate->releaseAll();
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 2; }));
    CHECK_EQ(gate->invocations(), 2);
}

TEST_CASE(service_timeout_exception_rate_limit_do_not_retry_and_recover) {
    std::vector<FakeAction> script{
        {FakeBehavior::Delay, 300ms, std::nullopt},
        {FakeBehavior::RateLimited, 0ms, std::nullopt},
        {FakeBehavior::Exception, 0ms, std::nullopt},
        {FakeBehavior::Success, 0ms, std::string("recovered")},
    };
    auto provider = std::make_shared<FakeProvider>(std::move(script));
    TranslationServiceOptions options;
    options.concurrency = 1;
    options.timeout     = 60ms;
    TestHarness harness(options, provider);
    CHECK_TRUE(harness.service->beginSession(9));

    auto const timedOut = harness.service->submit(9, input("slow"));
    CHECK_TRUE(timedOut.accepted());
    CHECK_TRUE(waitUntil([&] {
        harness.pump();
        return harness.service->stats().timedOut == 1;
    }));
    CHECK_EQ(provider->requestCount(), std::uint64_t{1});
    CHECK_TRUE(harness.inbox.empty());
    std::this_thread::sleep_for(120ms);
    CHECK_EQ(provider->requestCount(), std::uint64_t{1});
    CHECK_EQ(harness.service->stats().timedOut, std::uint64_t{1});

    CHECK_TRUE(harness.service->submit(9, input("limited")).accepted());
    CHECK_TRUE(waitUntil([&] {
        harness.pump();
        return harness.service->stats().failed == 1;
    }));
    CHECK_EQ(harness.service->stats().rateLimited, std::uint64_t{1});
    CHECK_TRUE(harness.inbox.empty());

    CHECK_TRUE(harness.service->submit(9, input("throws")).accepted());
    CHECK_TRUE(waitUntil([&] {
        harness.pump();
        return harness.service->stats().failed == 2;
    }));
    CHECK_EQ(harness.service->stats().exceptions, std::uint64_t{1});
    CHECK_TRUE(harness.inbox.empty());
    CHECK_EQ(provider->requestCount(), std::uint64_t{3});

    auto const recovered = harness.service->submit(9, input("works"));
    CHECK_TRUE(recovered.accepted());
    CHECK_EQ(recovered.seq, std::uint64_t{4});
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 1; }));
    auto const results = harness.inbox.take();
    CHECK_EQ(results.size(), std::size_t{1});
    CHECK_EQ(results[0].event->seq, std::uint64_t{4});
    CHECK_EQ(results[0].translatedText, std::string("recovered"));
    CHECK_EQ(provider->requestCount(), std::uint64_t{4});
    CHECK_EQ(harness.service->stats().translated, std::uint64_t{1});
    auto const failures = harness.failures();
    CHECK_TRUE(std::any_of(failures.begin(), failures.end(), [](auto const& f) {
        return f.error == TranslationError::Timeout;
    }));
    CHECK_TRUE(std::any_of(failures.begin(), failures.end(), [](auto const& f) {
        return f.error == TranslationError::RateLimited;
    }));
    CHECK_TRUE(std::any_of(failures.begin(), failures.end(), [](auto const& f) {
        return f.error == TranslationError::Exception;
    }));
}

TEST_CASE(service_discards_a_late_success_returned_after_the_deadline) {
    class LateSuccessProvider final : public ITranslationProvider {
    public:
        TranslationResult translate(TranslationRequest const& request, std::stop_token) override {
            ++mInvocations;
            std::this_thread::sleep_for(140ms);
            return {TranslationError::None, "late:" + request.event->message, {}};
        }
        std::string describe() const override { return "late-success-test"; }
        std::atomic<int> mInvocations{0};
    };

    auto provider = std::make_shared<LateSuccessProvider>();
    TranslationServiceOptions options;
    options.concurrency = 1;
    options.timeout     = 40ms;
    TestHarness harness(options, provider);
    CHECK_TRUE(harness.service->beginSession(19));
    CHECK_TRUE(harness.service->submit(19, input("late")).accepted());
    CHECK_TRUE(waitUntil([&] {
        harness.pump();
        return harness.service->stats().timedOut == 1;
    }));
    // The provider ignored the deadline and returned success too late.  That
    // success must not be delivered, and no second request may be made.
    CHECK_TRUE(harness.inbox.empty());
    CHECK_EQ(harness.service->stats().translated, std::uint64_t{0});
    CHECK_EQ(harness.service->stats().delivered, std::uint64_t{0});
    CHECK_EQ(provider->mInvocations.load(), 1);
    std::this_thread::sleep_for(80ms);
    harness.pump();
    CHECK_TRUE(harness.inbox.empty());
    CHECK_EQ(provider->mInvocations.load(), 1);
}

TEST_CASE(service_delivers_out_of_order_results_with_correct_pairing) {
    std::vector<FakeAction> script{
        {FakeBehavior::Delay, 160ms, std::nullopt},
        {FakeBehavior::Success, 0ms, std::nullopt},
    };
    auto provider = std::make_shared<FakeProvider>(std::move(script), FakeAction{}, "T:");
    TranslationServiceOptions options;
    options.concurrency = 2;
    options.timeout     = 1000ms;
    TestHarness harness(options, provider);
    CHECK_TRUE(harness.service->beginSession(15));
    CHECK_TRUE(harness.service->submit(15, input("first")).accepted());
    CHECK_TRUE(harness.service->submit(15, input("second")).accepted());
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 2; }));
    auto const results = harness.inbox.take();
    CHECK_EQ(results.size(), std::size_t{2});
    CHECK_EQ(results[0].event->seq, std::uint64_t{2});
    CHECK_EQ(results[0].event->message, std::string("second"));
    CHECK_EQ(results[0].translatedText, std::string("T:second"));
    CHECK_EQ(results[1].event->seq, std::uint64_t{1});
    CHECK_EQ(results[1].event->message, std::string("first"));
    CHECK_EQ(results[1].translatedText, std::string("T:first"));
}

TEST_CASE(service_discards_queued_old_session_results_before_client_pump) {
    auto provider = std::make_shared<FakeProvider>();
    TestHarness harness({}, provider);
    CHECK_TRUE(harness.service->beginSession(1));
    CHECK_TRUE(harness.service->submit(1, input("old-session")).accepted());
    CHECK_TRUE(harness.client.waitForWork());
    // The worker has posted its delivery closure, but the client thread has not run it.
    harness.service->endSession();
    CHECK_TRUE(harness.service->beginSession(2));
    harness.pump();
    CHECK_TRUE(harness.inbox.empty());
    CHECK_EQ(harness.service->stats().staleResults, std::uint64_t{1});

    CHECK_TRUE(harness.service->submit(2, input("new-session")).accepted());
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 1; }));
    auto const results = harness.inbox.take();
    CHECK_EQ(results.size(), std::size_t{1});
    CHECK_EQ(results[0].event->sessionId, std::uint64_t{2});
    CHECK_EQ(results[0].event->message, std::string("new-session"));
    CHECK_EQ(results[0].event->seq, std::uint64_t{1});
}

TEST_CASE(service_cancels_inflight_job_when_session_changes) {
    TranslationServiceOptions options;
    options.concurrency = 2;
    options.timeout     = 5000ms;
    auto gate = std::make_shared<GateProvider>();
    TestHarness harness(options, gate);
    CHECK_TRUE(harness.service->beginSession(10));
    CHECK_TRUE(harness.service->submit(10, input("old-inflight")).accepted());
    gate->waitStarted(1);

    harness.service->endSession();
    CHECK_TRUE(harness.service->beginSession(11));
    CHECK_TRUE(harness.service->submit(11, input("new-inflight")).accepted());
    gate->releaseAll();
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 1; }));
    auto const results = harness.inbox.take();
    CHECK_EQ(results.size(), std::size_t{1});
    CHECK_EQ(results[0].event->sessionId, std::uint64_t{11});
    CHECK_EQ(results[0].event->message, std::string("new-inflight"));
    CHECK_TRUE(waitUntil([&] {
        harness.pump();
        return harness.service->stats().cancelled >= 1;
    }));
    auto const stats = harness.service->stats();
    CHECK_EQ(stats.cancelled, std::uint64_t{1});
    CHECK_EQ(stats.staleResults, std::uint64_t{0});
}

TEST_CASE(service_stop_cancels_inflight_job_without_waiting_for_timeout) {
    auto provider = std::make_shared<FakeProvider>(
        std::vector<FakeAction>{},
        FakeAction{FakeBehavior::CancelWait},
        "C:"
    );
    TranslationServiceOptions options;
    options.timeout = 60000ms;
    TestHarness harness(options, provider);
    CHECK_TRUE(harness.service->beginSession(5));
    CHECK_TRUE(harness.service->submit(5, input("wait")).accepted());
    CHECK_TRUE(waitUntil([&] { return provider->requestCount() == 1; }));
    auto const started = std::chrono::steady_clock::now();
    harness.service->stop();
    auto const elapsed = std::chrono::steady_clock::now() - started;
    CHECK_TRUE(elapsed < 1500ms);
    harness.pump();
    CHECK_TRUE(harness.inbox.empty());
    CHECK_TRUE(harness.service->stats().cancelled >= 1);
    CHECK_EQ(harness.service->submit(5, input("after-stop")).status, SubmitStatus::ServiceStopped);
}

TEST_CASE(service_delivers_one_hundred_messages_without_loss_or_duplication) {
    auto provider = std::make_shared<FakeProvider>(std::vector<FakeAction>{}, FakeAction{}, "T:");
    TranslationServiceOptions options;
    options.concurrency          = 2;
    options.queueCapacity        = 64;
    options.maxPendingPerSession = 128;
    options.timeout              = 5000ms;
    TestHarness harness(options, provider);
    CHECK_TRUE(harness.service->beginSession(100));

    std::atomic_bool stopPump{false};
    std::thread pump([&] {
        while (!stopPump.load(std::memory_order_relaxed)) {
            (void)harness.client.runOne(20ms);
        }
        harness.pump();
    });
    std::set<std::uint64_t> acceptedSequences;
    for (int i = 1; i <= 100; ++i) {
        auto name = "stress-" + std::to_string(i);
        auto result = harness.service->submit(100, input(name));
        CHECK_TRUE(result.accepted());
        acceptedSequences.insert(result.seq);
        std::this_thread::sleep_for(500us);
    }
    CHECK_TRUE(waitUntil([&] {
        return harness.inbox.size() == 100 && harness.service->stats().delivered == 100;
    }, 6000ms));
    stopPump.store(true);
    (void)harness.client.waitForWork(100ms);
    harness.client.post([] {});
    pump.join();

    auto const results = harness.inbox.take();
    CHECK_EQ(results.size(), std::size_t{100});
    std::set<std::uint64_t> resultSequences;
    std::set<std::string>   originalBodies;
    for (auto const& result : results) {
        CHECK_EQ(result.event->sessionId, std::uint64_t{100});
        CHECK_EQ(result.translatedText, "T:" + result.event->message);
        CHECK_EQ(result.event->author, std::string("Alice"));
        resultSequences.insert(result.event->seq);
        originalBodies.insert(result.event->message);
    }
    CHECK_EQ(resultSequences.size(), std::size_t{100});
    CHECK_EQ(originalBodies.size(), std::size_t{100});
    CHECK_TRUE(resultSequences == acceptedSequences);
    CHECK_EQ(*resultSequences.begin(), std::uint64_t{1});
    CHECK_EQ(*resultSequences.rbegin(), std::uint64_t{100});
    auto const stats = harness.service->stats();
    CHECK_EQ(stats.scheduled, std::uint64_t{100});
    CHECK_EQ(stats.translated, std::uint64_t{100});
    CHECK_EQ(stats.delivered, std::uint64_t{100});
    CHECK_EQ(stats.queueFullDropped, std::uint64_t{0});
    CHECK_EQ(stats.timedOut, std::uint64_t{0});
    CHECK_EQ(stats.failed, std::uint64_t{0});
    CHECK_EQ(stats.cancelled, std::uint64_t{0});
}

// ---------------------------------------------------------------------------
// OpenAI-compatible adapter against a local WinSock HTTP server
// ---------------------------------------------------------------------------

struct MockResponse final {
    int         status{200};
    std::string body;
    int         delayMs{0};
};

std::string asciiLower(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

class MockHttpServer final {
public:
    using Handler = std::function<MockResponse(std::string const&)>;

    explicit MockHttpServer(Handler handler) : mHandler(std::move(handler)) {
        mListener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (mListener == INVALID_SOCKET) {
            throw TestFailure("mock server socket() failed");
        }
        BOOL reuse = TRUE;
        ::setsockopt(mListener, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<char const*>(&reuse), sizeof(reuse));
        sockaddr_in address{};
        address.sin_family      = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port        = 0;
        if (::bind(mListener, reinterpret_cast<sockaddr const*>(&address), sizeof(address)) != 0) {
            ::closesocket(mListener);
            throw TestFailure("mock server bind() failed");
        }
        int length = sizeof(address);
        if (::getsockname(mListener, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
            ::closesocket(mListener);
            throw TestFailure("mock server getsockname() failed");
        }
        mPort = ntohs(address.sin_port);
        if (::listen(mListener, 8) != 0) {
            ::closesocket(mListener);
            throw TestFailure("mock server listen() failed");
        }
        mThread = std::thread([this] { run(); });
    }

    ~MockHttpServer() { stop(); }

    MockHttpServer(MockHttpServer const&)            = delete;
    MockHttpServer& operator=(MockHttpServer const&) = delete;

    [[nodiscard]] int port() const { return mPort; }

    [[nodiscard]] std::vector<std::string> requests() const {
        std::lock_guard const lock(mRequestMutex);
        return mRequests;
    }

    [[nodiscard]] std::string url(std::string const& path = "/v1/chat/completions") const {
        return "http://127.0.0.1:" + std::to_string(mPort) + path;
    }

private:
    static bool sendAll(SOCKET socket, std::string const& data) {
        std::size_t sent = 0;
        while (sent < data.size()) {
            auto const chunk = ::send(socket, data.data() + sent, static_cast<int>(data.size() - sent), 0);
            if (chunk <= 0) {
                return false;
            }
            sent += static_cast<std::size_t>(chunk);
        }
        return true;
    }

    static char const* reason(int status) {
        switch (status) {
        case 200:
            return "OK";
        case 400:
            return "Bad Request";
        case 401:
            return "Unauthorized";
        case 403:
            return "Forbidden";
        case 404:
            return "Not Found";
        case 429:
            return "Too Many Requests";
        case 500:
            return "Internal Server Error";
        case 504:
            return "Gateway Timeout";
        default:
            return "Mock";
        }
    }

    void stop() {
        if (mStopped.exchange(true)) {
            return;
        }
        if (mListener != INVALID_SOCKET) {
            ::closesocket(mListener);
            mListener = INVALID_SOCKET;
        }
        if (mThread.joinable()) {
            mThread.join();
        }
    }

    void run() {
        while (!mStopped.load()) {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(mListener, &readSet);
            timeval timeout{};
            timeout.tv_usec = 100 * 1000;
            auto const selected = ::select(0, &readSet, nullptr, nullptr, &timeout);
            if (selected <= 0) {
                continue;
            }
            SOCKET client = ::accept(mListener, nullptr, nullptr);
            if (client == INVALID_SOCKET) {
                continue;
            }
            serve(client);
            ::closesocket(client);
        }
    }

    void serve(SOCKET client) {
        std::string request;
        std::size_t headerEnd = std::string::npos;
        std::size_t contentLength = 0;
        while (!mStopped.load()) {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(client, &readSet);
            timeval timeout{};
            timeout.tv_usec = 100 * 1000;
            if (::select(0, &readSet, nullptr, nullptr, &timeout) <= 0) {
                continue;
            }
            std::array<char, 4096> buffer{};
            auto const received = ::recv(client, buffer.data(), static_cast<int>(buffer.size()), 0);
            if (received <= 0) {
                return;
            }
            request.append(buffer.data(), static_cast<std::size_t>(received));
            if (headerEnd == std::string::npos) {
                headerEnd = request.find("\r\n\r\n");
                if (headerEnd != std::string::npos) {
                    auto const header = asciiLower(request.substr(0, headerEnd));
                    auto const position = header.find("content-length:");
                    if (position != std::string::npos) {
                        auto const start = position + std::string("content-length:").size();
                        auto const end   = header.find("\r\n", start);
                        contentLength = static_cast<std::size_t>(std::stoul(header.substr(start, end - start)));
                    }
                }
            }
            if (headerEnd != std::string::npos && request.size() >= headerEnd + 4 + contentLength) {
                break;
            }
        }
        if (headerEnd == std::string::npos || mStopped.load()) {
            return;
        }
        {
            std::lock_guard const lock(mRequestMutex);
            mRequests.push_back(request);
        }
        MockResponse response;
        try {
            response = mHandler(request);
        } catch (...) {
            response.status = 500;
            response.body   = "mock handler error";
        }
        auto const stopDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(response.delayMs);
        while (!mStopped.load() && std::chrono::steady_clock::now() < stopDeadline) {
            std::this_thread::sleep_for(10ms);
        }
        if (mStopped.load()) {
            return;
        }
        auto const header = "HTTP/1.1 " + std::to_string(response.status) + " " + reason(response.status) +
                            "\r\nContent-Type: application/json\r\nContent-Length: " +
                            std::to_string(response.body.size()) + "\r\nConnection: close\r\n\r\n";
        if (sendAll(client, header) && sendAll(client, response.body)) {
            ::shutdown(client, SD_SEND);
        }
    }

    Handler                    mHandler;
    SOCKET                     mListener{INVALID_SOCKET};
    int                        mPort{0};
    std::thread                mThread;
    std::atomic_bool           mStopped{false};
    mutable std::mutex         mRequestMutex;
    std::vector<std::string>   mRequests;
};

class WinsockRuntime final {
public:
    WinsockRuntime() {
        WSADATA data{};
        if (::WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            throw TestFailure("WSAStartup failed");
        }
    }
    ~WinsockRuntime() { ::WSACleanup(); }
};

std::string requestMessage(std::string const& request) {
    auto const position = request.find("\r\n\r\n");
    if (position == std::string::npos) {
        return {};
    }
    try {
        auto const parsed = nlohmann::json::parse(request.substr(position + 4));
        auto const& messages = parsed.at("messages");
        return messages.at(messages.size() - 1).at("content").get<std::string>();
    } catch (...) {
        return {};
    }
}

std::string chatCompletionBody(std::string const& content) {
    nlohmann::json response;
    response["choices"] = nlohmann::json::array(
        {{{"message", {{"role", "assistant"}, {"content", content}}}}}
    );
    return response.dump();
}

TEST_CASE(google_free_provider_uses_web_get_and_parses_sentence_segments) {
    MockHttpServer server([](std::string const& request) {
        if (request.find("q=rate-limit") != std::string::npos) {
            return MockResponse{429, R"({"error":"mock rate limit"})", 0};
        }
        return MockResponse{200, R"([ [["你好","hello",null,null,10],["世界","world",null,null,10]], null, "en" ])", 0};
    });
    GoogleFreeTranslateProvider provider(server.url("/translate_a/single"));
    auto const result = provider.translate(translationRequest("hello world", 2000ms), {});
    CHECK_TRUE(result.ok());
    CHECK_EQ(result.text, std::string("你好世界"));
    auto const requests = server.requests();
    CHECK_EQ(requests.size(), std::size_t{1});
    CHECK_TRUE(requests[0].starts_with(
        "GET /translate_a/single?client=gtx&sl=auto&tl=zh-CN&dt=t&ie=UTF-8&oe=UTF-8&q=hello%20world HTTP/1.1"
    ));
    auto const limited = provider.translate(translationRequest("rate-limit", 2000ms), {});
    CHECK_EQ(limited.error, TranslationError::RateLimited);
    CHECK_TRUE(limited.text.empty());
    CHECK_EQ(server.requests().size(), std::size_t{2});
}

TEST_CASE(mymemory_provider_supports_autodetect_and_reports_quota_inside_http_200) {
    MockHttpServer server([](std::string const& request) {
        if (request.find("q=quota") != std::string::npos) {
            return MockResponse{
                200,
                R"({"responseData":{"translatedText":"quota exceeded"},"quotaFinished":true,"responseStatus":429})",
                0,
            };
        }
        return MockResponse{
            200,
            R"({"responseData":{"translatedText":"你好"},"quotaFinished":false,"responseStatus":200})",
            0,
        };
    });
    MyMemoryProvider provider(server.url("/get"));
    auto autoRequest = translationRequest("hello", 2000ms);
    auto const autoResult = provider.translate(autoRequest, {});
    CHECK_TRUE(autoResult.ok());
    CHECK_EQ(autoResult.text, std::string("你好"));
    auto const requests = server.requests();
    CHECK_EQ(requests.size(), std::size_t{1});
    CHECK_TRUE(requests[0].starts_with("GET /get?q=hello&langpair=Autodetect%7Czh-CN HTTP/1.1"));

    autoRequest.sourceLanguage = "en";
    autoRequest.targetLanguage = "zh-CN";
    auto const explicitResult = provider.translate(autoRequest, {});
    CHECK_TRUE(explicitResult.ok());
    auto const second = server.requests();
    CHECK_EQ(second.size(), std::size_t{2});
    CHECK_TRUE(second[1].starts_with("GET /get?q=hello&langpair=en%7Czh-CN HTTP/1.1"));

    auto const quota = provider.translate(translationRequest("quota", 2000ms), {});
    CHECK_EQ(quota.error, TranslationError::RateLimited);
    CHECK_TRUE(quota.text.empty());
}

TEST_CASE(edge_free_provider_posts_literal_text_with_edge_user_agent_and_autodetect) {
    MockHttpServer server([](std::string const&) {
        return MockResponse{
            200,
            R"([{"translations":[{"text":"你好","to":"zh-Hans"}]}])",
            0,
        };
    });
    MicrosoftEdgeFreeProvider provider(server.url("/translate/translatetext"));
    auto request = translationRequest("hello", 2000ms);
    auto const result = provider.translate(request, {});
    CHECK_TRUE(result.ok());
    CHECK_EQ(result.text, std::string("你好"));
    auto const requests = server.requests();
    CHECK_EQ(requests.size(), std::size_t{1});
    CHECK_TRUE(requests[0].starts_with(
        "POST /translate/translatetext?to=zh-Hans&isEnterpriseClient=false HTTP/1.1"
    ));
    CHECK_TRUE(requests[0].find("Edg/") != std::string::npos);
    auto const bodyPosition = requests[0].find("\r\n\r\n");
    CHECK_TRUE(bodyPosition != std::string::npos);
    CHECK_EQ(requests[0].substr(bodyPosition + 4), std::string(R"(["hello"])"));

    request.sourceLanguage = "en";
    request.targetLanguage = "zh-TW";
    auto const explicitResult = provider.translate(request, {});
    CHECK_TRUE(explicitResult.ok());
    auto const second = server.requests();
    CHECK_EQ(second.size(), std::size_t{2});
    CHECK_TRUE(second[1].starts_with(
        "POST /translate/translatetext?to=zh-Hant&isEnterpriseClient=false&from=en HTTP/1.1"
    ));
}

TEST_CASE(free_provider_http_transport_enforces_timeout_and_cancellation) {
    MockHttpServer slowServer([](std::string const&) {
        return MockResponse{200, R"([ [["late","late",null,null,10]], null, "en" ])", 1200};
    });
    GoogleFreeTranslateProvider slowProvider(slowServer.url("/translate_a/single"));
    auto const started = std::chrono::steady_clock::now();
    auto const timedOut = slowProvider.translate(translationRequest("slow", 150ms), {});
    auto const elapsed = std::chrono::steady_clock::now() - started;
    CHECK_EQ(timedOut.error, TranslationError::Timeout);
    CHECK_TRUE(elapsed < 1100ms);

    MockHttpServer blockingServer([](std::string const&) {
        return MockResponse{200, R"([ [["late","late",null,null,10]], null, "en" ])", 5000};
    });
    GoogleFreeTranslateProvider blockingProvider(blockingServer.url("/translate_a/single"));
    std::stop_source stop;
    TranslationResult cancelledResult;
    std::thread requestThread([&] {
        cancelledResult = blockingProvider.translate(translationRequest("blocking", 10000ms), stop.get_token());
    });
    CHECK_TRUE(waitUntil([&] { return blockingServer.requests().size() == 1; }));
    auto const cancellationStarted = std::chrono::steady_clock::now();
    stop.request_stop();
    requestThread.join();
    auto const cancellationElapsed = std::chrono::steady_clock::now() - cancellationStarted;
    CHECK_EQ(cancelledResult.error, TranslationError::Cancelled);
    CHECK_TRUE(cancelledResult.text.empty());
    CHECK_TRUE(cancellationElapsed < 1500ms);
}

TEST_CASE(openai_provider_success_sends_one_authenticated_request) {
    MockHttpServer server([](std::string const& request) {
        return MockResponse{
            200,
            chatCompletionBody("mock-translated:" + requestMessage(request)),
            0,
        };
    });
    OpenAiProvider provider({"http://127.0.0.1:" + std::to_string(server.port()) +
                                 "/v1/chat/completions?trace=should-not-be-logged",
                             "local-test-model",
                             "test-secret-key"});
    TranslationRequest request;
    request.event          = standaloneEvent("hello from test");
    request.sourceLanguage = "en";
    request.targetLanguage = "zh-CN";
    request.timeout        = 3000ms;
    auto const result = provider.translate(request, {});
    if (!result.ok()) {
        std::printf("       openai success detail: error=%s detail=%s\n", translationErrorName(result.error), result.detail.c_str());
    }
    CHECK_TRUE(result.ok());
    CHECK_EQ(result.text, std::string("mock-translated:hello from test"));
    auto const requests = server.requests();
    CHECK_EQ(requests.size(), std::size_t{1});
    CHECK_TRUE(requests[0].starts_with("POST /v1/chat/completions?trace=should-not-be-logged HTTP/1.1"));
    CHECK_TRUE(requests[0].find("Authorization: Bearer test-secret-key\r\n") != std::string::npos);
    CHECK_TRUE(requests[0].find("\"model\":\"local-test-model\"") != std::string::npos);
    CHECK_TRUE(requests[0].find("The source language is en.") != std::string::npos);
    CHECK_TRUE(requests[0].find("into zh-CN.") != std::string::npos);
    CHECK_TRUE(requests[0].find("hello from test") != std::string::npos);
    auto const description = provider.describe();
    CHECK_TRUE(description.find("test-secret-key") == std::string::npos);
    CHECK_TRUE(description.find("should-not-be-logged") == std::string::npos);
    CHECK_TRUE(description.find("local-test-model") != std::string::npos);
}

TEST_CASE(openai_provider_maps_http_and_body_failures_without_retry) {
    MockHttpServer server([](std::string const& request) {
        auto const message = requestMessage(request);
        if (message == "rate-limit") {
            return MockResponse{429, R"({"error":"rate"})", 0};
        }
        if (message == "unauthorized") {
            return MockResponse{401, R"({"error":"bad key"})", 0};
        }
        if (message == "server-error") {
            return MockResponse{500, R"({"error":"server"})", 0};
        }
        if (message == "gateway-timeout") {
            return MockResponse{504, R"({"error":"gateway"})", 0};
        }
        if (message == "bad-json") {
            return MockResponse{200, "<<< not json", 0};
        }
        if (message == "bad-shape") {
            return MockResponse{200, R"({"choices":[]})", 0};
        }
        if (message == "too-large") {
            return MockResponse{200, std::string(300 * 1024, 'x'), 0};
        }
        return MockResponse{200, chatCompletionBody("unexpected"), 0};
    });
    OpenAiProvider provider({
        "http://127.0.0.1:" + std::to_string(server.port()) + "/v1/chat/completions",
        "model",
        "test-key",
    });

    struct Case final {
        char const*       message;
        TranslationError expected;
    };
    std::vector<Case> const cases{
        {"rate-limit", TranslationError::RateLimited},
        {"unauthorized", TranslationError::Unauthorized},
        {"server-error", TranslationError::ServerError},
        {"gateway-timeout", TranslationError::Timeout},
        {"bad-json", TranslationError::BadResponse},
        {"bad-shape", TranslationError::BadResponse},
        {"too-large", TranslationError::BadResponse},
    };
    for (auto const& test : cases) {
        auto const before = server.requests().size();
        auto const result = provider.translate(translationRequest(test.message, 3000ms), {});
        if (result.error != test.expected) {
            std::printf("       openai mapping %s: expected=%s actual=%s detail=%s\n",
                        test.message,
                        translationErrorName(test.expected),
                        translationErrorName(result.error),
                        result.detail.c_str());
        }
        CHECK_EQ(result.error, test.expected);
        CHECK_TRUE(result.text.empty());
        CHECK_EQ(server.requests().size(), before + 1);
    }
    CHECK_EQ(server.requests().size(), cases.size());
    CHECK_TRUE(!provider.describe().empty());
}

TEST_CASE(openai_provider_enforces_timeout_and_supports_cancellation) {
    MockHttpServer slowServer([](std::string const&) {
        return MockResponse{200, chatCompletionBody("too late"), 1500};
    });
    OpenAiProvider slowProvider({
        "http://127.0.0.1:" + std::to_string(slowServer.port()) + "/v1/chat/completions",
        "model",
        "test-key",
    });
    auto const started = std::chrono::steady_clock::now();
    auto const timedOut = slowProvider.translate(translationRequest("slow", 150ms), {});
    auto const elapsed = std::chrono::steady_clock::now() - started;
    if (timedOut.error != TranslationError::Timeout) {
        std::printf("       openai timeout detail: error=%s detail=%s\n", translationErrorName(timedOut.error), timedOut.detail.c_str());
    }
    CHECK_EQ(timedOut.error, TranslationError::Timeout);
    CHECK_TRUE(timedOut.text.empty());
    CHECK_TRUE(elapsed < 1200ms);
    CHECK_EQ(slowServer.requests().size(), std::size_t{1});

    MockHttpServer blockingServer([](std::string const&) {
        return MockResponse{200, chatCompletionBody("should be cancelled"), 5000};
    });
    OpenAiProvider blockingProvider({
        "http://127.0.0.1:" + std::to_string(blockingServer.port()) + "/v1/chat/completions",
        "model",
        "test-key",
    });
    std::stop_source stop;
    TranslationResult cancelledResult;
    std::thread requestThread([&] {
        cancelledResult = blockingProvider.translate(translationRequest("blocking", 10000ms), stop.get_token());
    });
    CHECK_TRUE(waitUntil([&] { return blockingServer.requests().size() == 1; }));
    auto const cancellationStarted = std::chrono::steady_clock::now();
    stop.request_stop();
    requestThread.join();
    auto const cancellationElapsed = std::chrono::steady_clock::now() - cancellationStarted;
    CHECK_EQ(cancelledResult.error, TranslationError::Cancelled);
    CHECK_TRUE(cancelledResult.text.empty());
    CHECK_TRUE(cancellationElapsed < 1500ms);
    CHECK_EQ(blockingServer.requests().size(), std::size_t{1});
}

TEST_CASE(openai_provider_unreachable_endpoint_returns_network_error) {
    SOCKET probe = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK_TRUE(probe != INVALID_SOCKET);
    sockaddr_in address{};
    address.sin_family      = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port        = 0;
    CHECK_EQ(::bind(probe, reinterpret_cast<sockaddr const*>(&address), sizeof(address)), 0);
    int length = sizeof(address);
    CHECK_EQ(::getsockname(probe, reinterpret_cast<sockaddr*>(&address), &length), 0);
    auto const port = ntohs(address.sin_port);
    ::closesocket(probe);

    OpenAiProvider provider({
        "http://127.0.0.1:" + std::to_string(port) + "/v1/chat/completions",
        "model",
        "test-key",
    });
    auto const started  = std::chrono::steady_clock::now();
    auto const result   = provider.translate(translationRequest("unreachable", 3000ms), {});
    auto const elapsed  = std::chrono::steady_clock::now() - started;
    CHECK_TRUE(result.error == TranslationError::Network || result.error == TranslationError::Timeout);
    CHECK_TRUE(result.text.empty());
    CHECK_TRUE(elapsed < 3000ms);
}

TEST_CASE(service_integrates_openai_provider_and_recovers_after_rate_limit) {
    std::atomic<int> calls{0};
    MockHttpServer server([&](std::string const& request) {
        auto const count = calls.fetch_add(1) + 1;
        if (count == 1) {
            return MockResponse{429, R"({"error":"mock rate limit"})", 0};
        }
        return MockResponse{200, chatCompletionBody("remote:" + requestMessage(request)), 0};
    });
    auto provider = std::make_shared<OpenAiProvider>(
        OpenAiProviderOptions{"http://127.0.0.1:" + std::to_string(server.port()) + "/v1/chat/completions", "model", "test-key"}
    );
    TranslationServiceOptions options;
    options.concurrency  = 1;
    options.timeout      = 3000ms;
    TestHarness harness(options, provider);
    CHECK_TRUE(harness.service->beginSession(88));
    CHECK_TRUE(harness.service->submit(88, input("first")).accepted());
    CHECK_TRUE(harness.waitFor([&] { return harness.service->stats().failed == 1; }));
    CHECK_EQ(harness.service->stats().rateLimited, std::uint64_t{1});
    CHECK_TRUE(harness.inbox.empty());
    CHECK_EQ(calls.load(), 1);

    auto const second = harness.service->submit(88, input("second"));
    CHECK_TRUE(second.accepted());
    CHECK_EQ(second.seq, std::uint64_t{2});
    CHECK_TRUE(harness.waitFor([&] { return harness.inbox.size() == 1; }));
    auto const results = harness.inbox.take();
    CHECK_EQ(results[0].event->seq, std::uint64_t{2});
    CHECK_EQ(results[0].event->message, std::string("second"));
    CHECK_EQ(results[0].translatedText, std::string("remote:second"));
    CHECK_EQ(calls.load(), 2);
    CHECK_EQ(server.requests().size(), std::size_t{2});
}

} // namespace

int main() {
    WinsockRuntime winsock;
    int failed = 0;
    int passed = 0;
    for (auto const& test : registry()) {
        try {
            test.function();
            std::printf("[PASS] %s\n", test.name.c_str());
            ++passed;
        } catch (std::exception const& error) {
            std::printf("[FAIL] %s\n       %s\n", test.name.c_str(), error.what());
            ++failed;
        } catch (...) {
            std::printf("[FAIL] %s\n       unknown exception\n", test.name.c_str());
            ++failed;
        }
    }
    std::printf("SUMMARY: %d passed, %d failed, %zu total\n", passed, failed, registry().size());
    return failed == 0 ? 0 : 1;
}
