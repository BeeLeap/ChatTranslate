#include "core/ProviderFactory.h"

#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "core/FakeProvider.h"
#include "core/FreeWebProviders.h"
#include "core/OpenAiProvider.h"
#include "core/Utf8.h"

namespace chattranslate::core {

namespace {

FakeAction actionForMode(FakeMode mode, std::uint32_t delayMs) {
    FakeAction action;
    switch (mode) {
    case FakeMode::Prefix:
        action.behavior = FakeBehavior::Success;
        break;
    case FakeMode::Delay:
        action.behavior = FakeBehavior::Delay;
        action.delay    = std::chrono::milliseconds{delayMs};
        break;
    case FakeMode::Timeout:
        action.behavior = FakeBehavior::Timeout;
        break;
    case FakeMode::RateLimited:
        action.behavior = FakeBehavior::RateLimited;
        break;
    case FakeMode::NetworkError:
        action.behavior = FakeBehavior::NetworkError;
        break;
    case FakeMode::Exception:
        action.behavior = FakeBehavior::Exception;
        break;
    }
    return action;
}

} // namespace

EnvironmentLookup systemEnvironment() {
    return [](std::string_view name) -> std::optional<std::string> {
        std::string const key(name);
#if defined(_WIN32)
        char*  buffer = nullptr;
        size_t length = 0;
        if (_dupenv_s(&buffer, &length, key.c_str()) != 0 || buffer == nullptr) {
            return std::nullopt;
        }
        std::string value(buffer);
        std::free(buffer);
        if (value.empty()) {
            return std::nullopt;
        }
        return value;
#else
        char const* const value = std::getenv(key.c_str());
        if (value == nullptr || *value == '\0') {
            return std::nullopt;
        }
        return std::string{value};
#endif
    };
}

std::string sanitizeEndpoint(std::string_view endpoint) {
    auto const schemeEnd = endpoint.find("://");
    auto const authorityStart = schemeEnd == std::string_view::npos ? 0 : schemeEnd + 3;
    auto const authorityEnd   = endpoint.find_first_of("/?#", authorityStart);
    auto       authority      = endpoint.substr(
        authorityStart,
        authorityEnd == std::string_view::npos ? std::string_view::npos : authorityEnd - authorityStart
    );
    if (auto const at = authority.rfind('@'); at != std::string_view::npos) {
        authority.remove_prefix(at + 1);
    }
    if (schemeEnd == std::string_view::npos) {
        return std::string{authority};
    }
    return std::string{endpoint.substr(0, authorityStart)} + std::string{authority};
}

ProviderCreation createProvider(Config const& config, EnvironmentLookup const& environment) {
    ProviderCreation result;
    switch (config.provider) {
    case ProviderKind::None:
        result.description = "none";
        result.warning =
            "No translation provider is configured (provider=none); original chat continues normally. "
            "Set provider to openai-compatible or fake in config.json and restart.";
        return result;
    case ProviderKind::Fake: {
        std::vector<FakeAction> script;
        FakeAction              fallback;
        if (config.fake.failuresBeforeSuccess > 0) {
            for (std::uint32_t i = 0; i < config.fake.failuresBeforeSuccess; ++i) {
                script.push_back(actionForMode(config.fake.mode, config.fake.delayMs));
            }
            fallback.behavior = FakeBehavior::Success;
        } else {
            fallback = actionForMode(config.fake.mode, config.fake.delayMs);
        }
        auto provider = std::make_shared<FakeProvider>(std::move(script), fallback, config.fake.label);
        result.description =
            std::string{"fake mode="} + fakeModeName(config.fake.mode) + " delayMs=" +
            std::to_string(config.fake.mode == FakeMode::Delay ? config.fake.delayMs : 0) +
            " failuresBeforeSuccess=" + std::to_string(config.fake.failuresBeforeSuccess);
        result.provider = std::move(provider);
        result.ready    = true;
        return result;
    }
    case ProviderKind::OpenAiCompatible: {
        bool const https = config.endpoint.starts_with("https://");
        bool const http  = config.endpoint.starts_with("http://");
        if (!https && !http) {
            result.description = "openai-compatible (not ready)";
            result.warning =
                "Provider 'openai-compatible' is selected but endpoint is not a valid http/https URL; "
                "translation is disabled and original chat is unaffected.";
            return result;
        }
        std::optional<std::string> key;
        auto const inlineKey = trimAsciiWhitespace(config.apiKey);
        if (!inlineKey.empty()) {
            key             = std::string{inlineKey};
            result.keySource = "config";
        } else if (environment) {
            auto fromEnvironment = environment(config.apiKeyEnv);
            if (fromEnvironment.has_value() && !fromEnvironment->empty()) {
                key              = std::move(fromEnvironment);
                result.keySource = "environment";
            }
        }
        if (!key.has_value() || key->empty()) {
            result.description = "openai-compatible (not ready)";
            result.warning =
                "Provider 'openai-compatible' is selected but no API key is configured. Put the key in the local "
                "'apiKey' config field (or set it in ModMenuBE), or set environment variable " + config.apiKeyEnv +
                "; translation is disabled and original chat is unaffected. Do not put the raw key in apiKeyEnv.";
            return result;
        }
        if (key->find_first_of("\r\n") != std::string::npos) {
            result.description = "openai-compatible (not ready)";
            result.warning =
                "The configured API key from " +
                (result.keySource == "config" ? std::string{"local config"}
                                              : "environment variable " + config.apiKeyEnv) +
                " contains invalid line breaks; translation is disabled and original chat is unaffected.";
            return result;
        }
        try {
            auto provider = std::make_shared<OpenAiProvider>(
                OpenAiProviderOptions{config.endpoint, config.model, *key}
            );
            result.description = provider->describe();
            result.provider    = std::move(provider);
            result.ready       = true;
        } catch (std::exception const&) {
            result.description = "openai-compatible (not ready)";
            result.warning =
                "The configured openai-compatible provider could not be created; original chat is unaffected.";
        }
        return result;
    }
    case ProviderKind::GoogleFree: {
        bool const https = config.googleEndpoint.starts_with("https://");
        bool const http  = config.googleEndpoint.starts_with("http://");
        if (!https && !http) {
            result.description = "google-free (not ready)";
            result.warning =
                "Provider 'google-free' is selected but googleEndpoint is not a valid http/https URL; "
                "translation is disabled and original chat is unaffected.";
            return result;
        }
        auto provider       = std::make_shared<GoogleFreeTranslateProvider>(config.googleEndpoint);
        result.description  = provider->describe();
        result.provider     = std::move(provider);
        result.ready        = true;
        result.keySource    = "not-required";
        return result;
    }
    case ProviderKind::MyMemory: {
        bool const https = config.myMemoryEndpoint.starts_with("https://");
        bool const http  = config.myMemoryEndpoint.starts_with("http://");
        if (!https && !http) {
            result.description = "mymemory (not ready)";
            result.warning =
                "Provider 'mymemory' is selected but myMemoryEndpoint is not a valid http/https URL; "
                "translation is disabled and original chat is unaffected.";
            return result;
        }
        auto provider       = std::make_shared<MyMemoryProvider>(config.myMemoryEndpoint);
        result.description  = provider->describe();
        result.provider     = std::move(provider);
        result.ready        = true;
        result.keySource    = "not-required";
        return result;
    }
    case ProviderKind::MicrosoftEdgeFree: {
        bool const https = config.edgeEndpoint.starts_with("https://");
        bool const http  = config.edgeEndpoint.starts_with("http://");
        if (!https && !http) {
            result.description = "edge-free (not ready)";
            result.warning =
                "Provider 'edge-free' is selected but edgeEndpoint is not a valid http/https URL; "
                "translation is disabled and original chat is unaffected.";
            return result;
        }
        auto provider       = std::make_shared<MicrosoftEdgeFreeProvider>(config.edgeEndpoint);
        result.description  = provider->describe();
        result.provider     = std::move(provider);
        result.ready        = true;
        result.keySource    = "not-required";
        return result;
    }
    }
    result.description = "none";
    result.warning =
        "No translation provider is configured; original chat continues normally. Check config.json.";
    return result;
}

} // namespace chattranslate::core
