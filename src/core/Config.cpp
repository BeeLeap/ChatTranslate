#include "core/Config.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/Utf8.h"

namespace chattranslate::core {

namespace {

using json = nlohmann::json;
using ordered_json = nlohmann::ordered_json;

bool hasControlCharacters(std::string_view value) noexcept {
    for (unsigned char const c : value) {
        if (c < 0x20 || c == 0x7F) {
            return true;
        }
    }
    return false;
}

bool validLanguage(std::string_view value) noexcept {
    if (value.empty() || value.size() > 32 || hasControlCharacters(value)) {
        return false;
    }
    for (unsigned char const c : value) {
        bool const ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                        c == '_';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool validEndpoint(std::string_view value) noexcept {
    if (value.empty() || value.size() > 2048 || hasControlCharacters(value) || !isValidUtf8(value)) {
        return false;
    }
    if (value.find_first_of(" \\") != std::string_view::npos) {
        return false;
    }
    bool const https = value.starts_with("https://");
    bool const http  = value.starts_with("http://");
    if (!https && !http) {
        return false;
    }
    std::string_view const rest = value.substr(https ? 8 : 7);
    auto const authorityEnd = rest.find_first_of("/?#");
    auto const authority    = rest.substr(0, authorityEnd);
    if (authority.empty() || authority.find('@') != std::string_view::npos) {
        return false;
    }
    return true;
}

bool validEnvName(std::string_view value) noexcept {
    if (value.empty() || value.size() > 128) {
        return false;
    }
    auto const alpha = [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
    };
    if (!alpha(static_cast<unsigned char>(value.front()))) {
        return false;
    }
    for (unsigned char const c : value) {
        if (!alpha(c) && !(c >= '0' && c <= '9')) {
            return false;
        }
    }
    return true;
}

void warn(std::vector<std::string>& warnings, std::string key) {
    warnings.push_back("config: invalid '" + std::move(key) + "'; using the safe default");
}

void readBool(json const& obj, char const* key, bool& out, std::vector<std::string>& warnings) {
    auto const it = obj.find(key);
    if (it == obj.end()) {
        return;
    }
    if (it->is_boolean()) {
        out = it->get<bool>();
    } else {
        warn(warnings, key);
    }
}

void readString(
    json const&                   obj,
    char const*                   key,
    std::string&                  out,
    std::vector<std::string>&     warnings,
    bool (*validator)(std::string_view) = nullptr,
    bool                          allowEmpty             = false
) {
    auto const it = obj.find(key);
    if (it == obj.end()) {
        return;
    }
    if (!it->is_string()) {
        warn(warnings, key);
        return;
    }
    auto const value = it->get<std::string>();
    if ((!allowEmpty && value.empty()) || (validator != nullptr && !validator(value))) {
        warn(warnings, key);
        return;
    }
    out = value;
}

void readUint(
    json const&               obj,
    char const*               key,
    std::uint32_t&            out,
    std::uint32_t             minimum,
    std::uint32_t             maximum,
    std::vector<std::string>& warnings
) {
    auto const it = obj.find(key);
    if (it == obj.end()) {
        return;
    }
    if (!it->is_number_integer()) {
        warn(warnings, key);
        return;
    }
    auto const raw = it->get<std::int64_t>();
    if (raw < static_cast<std::int64_t>(minimum) || raw > static_cast<std::int64_t>(maximum)) {
        warn(warnings, key);
        return;
    }
    out = static_cast<std::uint32_t>(raw);
}

std::string renderDefaultConfig() {
    auto const defaults = defaultConfig();
    ordered_json output;
    output["_comment"] =
        "ChatTranslate config. provider: none, fake, or openai-compatible. For openai-compatible, either put the "
        "API key in apiKey (plain text in this local file; do not share or commit it) or leave apiKey empty and set "
        "the environment variable named by apiKeyEnv. Edit and restart the game.";
    output["enabled"]                   = defaults.enabled;
    output["targetLanguage"]            = defaults.targetLanguage;
    output["sourceLanguage"]            = defaults.sourceLanguage;
    output["provider"]                  = providerKindName(defaults.provider);
    output["endpoint"]                  = defaults.endpoint;
    output["googleEndpoint"]            = defaults.googleEndpoint;
    output["myMemoryEndpoint"]          = defaults.myMemoryEndpoint;
    output["edgeEndpoint"]              = defaults.edgeEndpoint;
    output["model"]                     = defaults.model;
    output["apiKeyEnv"]                 = defaults.apiKeyEnv;
    output["apiKey"]                    = defaults.apiKey;
    output["timeoutMs"]                 = defaults.timeoutMs;
    output["concurrency"]               = defaults.concurrency;
    output["queueCapacity"]             = defaults.queueCapacity;
    output["maxPendingPerSession"]      = defaults.maxPendingPerSession;
    output["maxMessageBytes"]           = defaults.maxMessageBytes;
    output["maxTranslationBytes"]       = defaults.maxTranslationBytes;
    output["maxDisplayBytes"]           = defaults.maxDisplayBytes;
    output["showAuthor"]                = defaults.showAuthor;
    output["prefix"]                    = defaults.prefix;
    output["debugLogging"]              = defaults.debugLogging;
    output["acceptRawForwardedChat"]    = defaults.acceptRawForwardedChat;
    output["acceptSystemMessageForwardedChat"] = defaults.acceptSystemMessageForwardedChat;
    output["fake"] = {
        {"mode", fakeModeName(defaults.fake.mode)},
        {"delayMs", defaults.fake.delayMs},
        {"failuresBeforeSuccess", defaults.fake.failuresBeforeSuccess},
        {"label", defaults.fake.label},
    };
    return output.dump(2) + "\n";
}

bool isKeyLike(std::string_view value) noexcept {
    auto const trimmed = trimAsciiWhitespace(value);
    return trimmed.starts_with("sk-") || trimmed.starts_with("sk_") || trimmed.starts_with("Bearer ");
}

bool writeTextFile(std::filesystem::path const& path, std::string_view text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    output.flush();
    return static_cast<bool>(output);
}

} // namespace

const char* providerKindName(ProviderKind kind) noexcept {
    switch (kind) {
    case ProviderKind::None:
        return "none";
    case ProviderKind::Fake:
        return "fake";
    case ProviderKind::OpenAiCompatible:
        return "openai-compatible";
    case ProviderKind::GoogleFree:
        return "google-free";
    case ProviderKind::MyMemory:
        return "mymemory";
    case ProviderKind::MicrosoftEdgeFree:
        return "edge-free";
    }
    return "none";
}

const char* fakeModeName(FakeMode mode) noexcept {
    switch (mode) {
    case FakeMode::Prefix:
        return "prefix";
    case FakeMode::Delay:
        return "delay";
    case FakeMode::Timeout:
        return "timeout";
    case FakeMode::RateLimited:
        return "rateLimited";
    case FakeMode::NetworkError:
        return "networkError";
    case FakeMode::Exception:
        return "exception";
    }
    return "prefix";
}

Config defaultConfig() {
    return Config{};
}

ConfigLoadResult parseConfigJson(std::string_view input) {
    ConfigLoadResult result;
    result.fileFound = true;
    try {
        auto const parsed = json::parse(input.begin(), input.end());
        if (!parsed.is_object()) {
            result.syntaxValid = false;
            result.warnings.emplace_back("config: root must be a JSON object; using safe defaults");
            return result;
        }

        auto& cfg      = result.config;
        auto& warnings = result.warnings;

        readBool(parsed, "enabled", cfg.enabled, warnings);
        readString(parsed, "targetLanguage", cfg.targetLanguage, warnings, validLanguage);
        readString(parsed, "sourceLanguage", cfg.sourceLanguage, warnings, validLanguage);

        if (auto const it = parsed.find("provider"); it != parsed.end()) {
            if (it->is_string()) {
                auto const value = it->get<std::string>();
                if (value == "none") {
                    cfg.provider = ProviderKind::None;
                } else if (value == "fake") {
                    cfg.provider = ProviderKind::Fake;
                } else if (value == "openai-compatible") {
                    cfg.provider = ProviderKind::OpenAiCompatible;
                } else if (value == "google-free") {
                    cfg.provider = ProviderKind::GoogleFree;
                } else if (value == "mymemory") {
                    cfg.provider = ProviderKind::MyMemory;
                } else if (value == "edge-free") {
                    cfg.provider = ProviderKind::MicrosoftEdgeFree;
                } else {
                    warn(warnings, "provider");
                }
            } else {
                warn(warnings, "provider");
            }
        }

        readString(parsed, "endpoint", cfg.endpoint, warnings, validEndpoint);
        readString(parsed, "googleEndpoint", cfg.googleEndpoint, warnings, validEndpoint);
        readString(parsed, "myMemoryEndpoint", cfg.myMemoryEndpoint, warnings, validEndpoint);
        readString(parsed, "edgeEndpoint", cfg.edgeEndpoint, warnings, validEndpoint);
        readString(parsed, "model", cfg.model, warnings, [](std::string_view value) {
            return value.size() <= 128 && !hasControlCharacters(value) && isValidUtf8(value);
        });
        readString(parsed, "apiKeyEnv", cfg.apiKeyEnv, warnings, validEnvName);
        readString(
            parsed,
            "apiKey",
            cfg.apiKey,
            warnings,
            [](std::string_view value) {
                return value.size() <= 4096 && isValidUtf8(value) && !hasControlCharacters(value);
            },
            true
        );
        readUint(parsed, "timeoutMs", cfg.timeoutMs, 250, 60000, warnings);
        readUint(parsed, "concurrency", cfg.concurrency, 1, 4, warnings);
        readUint(parsed, "queueCapacity", cfg.queueCapacity, 1, 128, warnings);
        readUint(parsed, "maxPendingPerSession", cfg.maxPendingPerSession, 1, 256, warnings);
        readUint(parsed, "maxMessageBytes", cfg.maxMessageBytes, 16, 1024, warnings);
        readUint(parsed, "maxTranslationBytes", cfg.maxTranslationBytes, 16, 1024, warnings);
        readUint(parsed, "maxDisplayBytes", cfg.maxDisplayBytes, 32, 2048, warnings);
        readBool(parsed, "showAuthor", cfg.showAuthor, warnings);
        readString(
            parsed,
            "prefix",
            cfg.prefix,
            warnings,
            [](std::string_view value) {
                return value.size() <= 32 && isValidUtf8(value) && !hasControlCharacters(value);
            },
            true
        );
        readBool(parsed, "debugLogging", cfg.debugLogging, warnings);
        readBool(parsed, "acceptRawForwardedChat", cfg.acceptRawForwardedChat, warnings);
        readBool(
            parsed,
            "acceptSystemMessageForwardedChat",
            cfg.acceptSystemMessageForwardedChat,
            warnings
        );

        if (auto const it = parsed.find("fake"); it != parsed.end()) {
            if (!it->is_object()) {
                warn(warnings, "fake");
            } else {
                auto const& fake = *it;
                if (auto const mode = fake.find("mode"); mode != fake.end()) {
                    if (mode->is_string()) {
                        auto const value = mode->get<std::string>();
                        if (value == "prefix") {
                            cfg.fake.mode = FakeMode::Prefix;
                        } else if (value == "delay") {
                            cfg.fake.mode = FakeMode::Delay;
                        } else if (value == "timeout") {
                            cfg.fake.mode = FakeMode::Timeout;
                        } else if (value == "rateLimited") {
                            cfg.fake.mode = FakeMode::RateLimited;
                        } else if (value == "networkError") {
                            cfg.fake.mode = FakeMode::NetworkError;
                        } else if (value == "exception") {
                            cfg.fake.mode = FakeMode::Exception;
                        } else {
                            warn(warnings, "fake.mode");
                        }
                    } else {
                        warn(warnings, "fake.mode");
                    }
                }
                readUint(fake, "delayMs", cfg.fake.delayMs, 0, 60000, warnings);
                readUint(fake, "failuresBeforeSuccess", cfg.fake.failuresBeforeSuccess, 0, 100, warnings);
                readString(fake, "label", cfg.fake.label, warnings, [](std::string_view value) {
                    return value.size() <= 32 && isValidUtf8(value) && !hasControlCharacters(value);
                });
            }
        }
    } catch (json::exception const&) {
        result.config      = defaultConfig();
        result.syntaxValid = false;
        result.warnings.emplace_back("config: invalid JSON; using safe defaults");
    }
    return result;
}

ConfigLoadResult loadConfigFile(std::filesystem::path const& path) {
    std::error_code ec;
    bool const exists = std::filesystem::exists(path, ec);
    if (ec) {
        ConfigLoadResult result;
        result.warnings.emplace_back("config path could not be checked; using safe defaults (provider=none)");
        return result;
    }
    if (!exists) {
        ConfigLoadResult result;
        if (path.has_parent_path()) {
            std::filesystem::create_directories(path.parent_path(), ec);
        }
        if (!ec) {
            std::ofstream output(path, std::ios::binary | std::ios::trunc);
            if (output) {
                output << renderDefaultConfig();
                output.flush();
                if (!output) {
                    ec = std::make_error_code(std::errc::io_error);
                }
            } else {
                ec = std::make_error_code(std::errc::io_error);
            }
        }
        if (ec) {
            result.warnings.emplace_back(
                "config file not found and could not be created; using safe defaults (provider=none)"
            );
            return result;
        }
        result.fileFound      = true;
        result.createdDefault = true;
        return result;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        ConfigLoadResult result;
        result.warnings.emplace_back("config file could not be opened; using safe defaults (provider=none)");
        return result;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    auto const text = buffer.str();

    std::string              finalText = text;
    std::vector<std::string> migrationWarnings;
    bool                     migrated = false;
    try {
        auto document = ordered_json::parse(text);
        if (document.is_object()) {
            bool changed = false;
            if (!document.contains("apiKey")) {
                // Make the new optional field visible to ModMenuBE for configs
                // created by 0.2.0 before direct local keys were supported.
                document["apiKey"] = "";
                changed            = true;
                migrated           = true;
            }
            if (!document.contains("acceptRawForwardedChat")) {
                document["acceptRawForwardedChat"] = false;
                changed                             = true;
                migrated                            = true;
            }
            if (!document.contains("acceptSystemMessageForwardedChat")) {
                document["acceptSystemMessageForwardedChat"] = false;
                changed                                       = true;
                migrated                                      = true;
            }
            if (!document.contains("googleEndpoint")) {
                document["googleEndpoint"] = defaultConfig().googleEndpoint;
                changed                    = true;
                migrated                   = true;
            }
            if (!document.contains("myMemoryEndpoint")) {
                document["myMemoryEndpoint"] = defaultConfig().myMemoryEndpoint;
                changed                      = true;
                migrated                     = true;
            }
            if (!document.contains("edgeEndpoint")) {
                document["edgeEndpoint"] = defaultConfig().edgeEndpoint;
                changed                  = true;
                migrated                 = true;
            }
            if (auto const env = document.find("apiKeyEnv");
                env != document.end() && env->is_string()) {
                auto const raw     = env->get<std::string>();
                auto const trimmed = trimAsciiWhitespace(raw);
                if (!validEnvName(raw) && isKeyLike(raw) && trimmed.size() <= 4096 &&
                    isValidUtf8(trimmed) && !hasControlCharacters(trimmed)) {
                    auto& inlineNode = document["apiKey"];
                    bool inlineEmpty = !inlineNode.is_string() ||
                                       trimAsciiWhitespace(inlineNode.get<std::string>()).empty();
                    if (inlineEmpty) {
                        document["apiKey"]    = std::string{trimmed};
                        document["apiKeyEnv"] = defaultConfig().apiKeyEnv;
                        migrationWarnings.emplace_back(
                            "config: apiKeyEnv contained a key-like value; it was moved to the local apiKey field "
                            "and apiKeyEnv was reset. Do not share or commit config.json."
                        );
                        changed  = true;
                        migrated = true;
                    }
                }
            }
            if (changed) {
                auto const updated = document.dump(2) + "\n";
                if (writeTextFile(path, updated)) {
                    finalText = updated;
                } else {
                    migrationWarnings.emplace_back(
                        "config migration could not be written; using migrated values for this run only"
                    );
                    // Use the migrated in-memory document for this run even when
                    // the local file is read-only.
                    finalText = updated;
                }
            }
        }
    } catch (json::exception const&) {
        // parseConfigJson below reports the syntax error and uses safe defaults.
    }

    auto result       = parseConfigJson(finalText);
    result.fileFound  = true;
    result.migrated   = migrated;
    result.warnings.insert(result.warnings.end(), migrationWarnings.begin(), migrationWarnings.end());
    return result;
}

} // namespace chattranslate::core
