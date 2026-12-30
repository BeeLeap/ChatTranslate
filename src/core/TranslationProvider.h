#pragma once

#include <stop_token>
#include <string>

#include "core/Types.h"

namespace chattranslate::core {

/// Replaceable translation service abstraction.  Implementations must:
///  * honor the request deadline and the stop token without blocking indefinitely;
///  * never log or persist the source text, credentials, or provider secrets;
///  * avoid retrying automatically beyond the single request they were given.
class ITranslationProvider {
public:
    virtual ~ITranslationProvider() = default;

    [[nodiscard]] virtual TranslationResult translate(
        TranslationRequest const& request,
        std::stop_token            stopToken
    ) = 0;

    /// Sanitized, secret-free description safe to write to logs.
    [[nodiscard]] virtual std::string describe() const = 0;
};

} // namespace chattranslate::core
