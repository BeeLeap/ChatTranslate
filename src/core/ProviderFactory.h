#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "core/Config.h"
#include "core/TranslationProvider.h"

namespace chattranslate::core {

using EnvironmentLookup = std::function<std::optional<std::string>(std::string_view)>;

struct ProviderCreation final {
    std::shared_ptr<ITranslationProvider> provider;
    bool                                  ready{false};
    std::string                           description{"none"};
    std::string                           warning;
    /// "config", "environment", or "none"; never contains the credential.
    std::string                           keySource{"none"};
};

/// Returns a lookup for process environment variables.  Values are never logged.
[[nodiscard]] EnvironmentLookup systemEnvironment();

/// Removes query/fragment and user-info so an endpoint is safe to write to logs.
[[nodiscard]] std::string sanitizeEndpoint(std::string_view endpoint);

/// Builds the configured provider.  An absent key/provider is a normal, disabled
/// state with an actionable warning; it never silently falls back to FakeProvider.
[[nodiscard]] ProviderCreation createProvider(
    Config const&            config,
    EnvironmentLookup const& environment = systemEnvironment()
);

} // namespace chattranslate::core
