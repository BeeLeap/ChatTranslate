#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace chattranslate::core {

enum class ProviderKind : std::uint8_t {
    None,
    Fake,
    OpenAiCompatible,
    GoogleFree,
    MyMemory,
    MicrosoftEdgeFree,
};

enum class FakeMode : std::uint8_t {
    Prefix,
    Delay,
    Timeout,
    RateLimited,
    NetworkError,
    Exception,
};

struct FakeSettings final {
    FakeMode                      mode{FakeMode::Prefix};
    std::uint32_t                 delayMs{0};
    std::uint32_t                 failuresBeforeSuccess{0};
    std::string                   label{"Fake译: "};
};

struct Config final {
    bool          enabled{true};
    std::string   targetLanguage{"zh-CN"};
    std::string   sourceLanguage{"auto"};
    ProviderKind  provider{ProviderKind::None};
    std::string   endpoint{"https://api.openai.com/v1/chat/completions"};
    std::string   googleEndpoint{"https://translate.googleapis.com/translate_a/single"};
    std::string   myMemoryEndpoint{"https://api.mymemory.translated.net/get"};
    std::string   edgeEndpoint{"https://edge.microsoft.com/translate/translatetext"};
    std::string   model{"gpt-4o-mini"};
    std::string   apiKeyEnv{"CHATTRANSLATE_API_KEY"};
    /// Optional inline credential stored only in the local config.  Empty means
    /// fall back to the environment variable named by apiKeyEnv.
    std::string   apiKey;
    std::uint32_t timeoutMs{8000};
    std::uint32_t concurrency{2};
    std::uint32_t queueCapacity{64};
    std::uint32_t maxPendingPerSession{96};
    std::uint32_t maxMessageBytes{512};
    std::uint32_t maxTranslationBytes{512};
    std::uint32_t maxDisplayBytes{768};
    bool          showAuthor{false};
    std::string   prefix{"[译] "};
    bool          debugLogging{false};
    /// Opt-in for servers that rewrite player chat (often with rank/title
    /// prefixes) into TextPacketType::Raw + MessageOnly.  Off by default.
    bool          acceptRawForwardedChat{false};
    /// Opt-in for servers that place formatted player chat in the chat bar using
    /// TextPacketType::SystemMessage+MessageOnly.  May also include announcements
    /// or join/leave notices; default off.
    bool          acceptSystemMessageForwardedChat{false};
    FakeSettings  fake{};
};

struct ConfigLoadResult final {
    Config                   config{};
    std::vector<std::string> warnings;
    bool                     fileFound{false};
    bool                     syntaxValid{true};
    bool                     createdDefault{false};
    bool                     migrated{false};
};

[[nodiscard]] Config defaultConfig();

/// Reads a JSON config.  Every missing field keeps its safe default; every invalid
/// field independently falls back to its default and adds a diagnostic warning.
/// When the file does not exist, a complete safe default config (provider=none)
/// is created first; a creation failure is reported and defaults are still used.
[[nodiscard]] ConfigLoadResult loadConfigFile(std::filesystem::path const& path);
[[nodiscard]] ConfigLoadResult parseConfigJson(std::string_view json);

[[nodiscard]] const char* providerKindName(ProviderKind kind) noexcept;
[[nodiscard]] const char* fakeModeName(FakeMode mode) noexcept;

} // namespace chattranslate::core
