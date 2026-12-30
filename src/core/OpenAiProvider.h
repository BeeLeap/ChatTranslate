#pragma once

#include <string>

#include "core/TranslationProvider.h"

namespace chattranslate::core {

struct OpenAiProviderOptions final {
    std::string endpoint;
    std::string model;
    std::string apiKey;
};

/// OpenAI-compatible Chat Completions adapter implemented with WinHTTP.
///
/// The adapter sends exactly one POST per translation (no automatic retry),
/// validates TLS normally, follows no redirects, enforces a bounded response
/// size and the overall request deadline, and supports stop-token cancellation.
class OpenAiProvider final : public ITranslationProvider {
public:
    explicit OpenAiProvider(OpenAiProviderOptions options);

    [[nodiscard]] TranslationResult translate(
        TranslationRequest const& request,
        std::stop_token            stopToken
    ) override;

    [[nodiscard]] std::string describe() const override;

private:
    OpenAiProviderOptions mOptions;
};

} // namespace chattranslate::core
