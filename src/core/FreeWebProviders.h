#pragma once

#include <string>

#include "core/TranslationProvider.h"

namespace chattranslate::core {

/// Unofficial no-key Google Translate web endpoint (translate_a/single).
/// It is not the paid Google Cloud Translation API and may be rate-limited or
/// unreachable depending on network/region.
class GoogleFreeTranslateProvider final : public ITranslationProvider {
public:
    explicit GoogleFreeTranslateProvider(std::string endpoint);

    [[nodiscard]] TranslationResult translate(
        TranslationRequest const& request,
        std::stop_token            stopToken
    ) override;

    [[nodiscard]] std::string describe() const override;

private:
    std::string mEndpoint;
};

/// MyMemory public translation-memory API (no key required; anonymous daily
/// quota applies and may be signalled inside an HTTP 200 JSON response).
class MyMemoryProvider final : public ITranslationProvider {
public:
    explicit MyMemoryProvider(std::string endpoint);

    [[nodiscard]] TranslationResult translate(
        TranslationRequest const& request,
        std::stop_token            stopToken
    ) override;

    [[nodiscard]] std::string describe() const override;

private:
    std::string mEndpoint;
};

/// Microsoft Edge browser's keyless translation text endpoint.  This is an
/// unofficial browser endpoint (no JWT/auth request in the current protocol);
/// it requires an Edge-like User-Agent and may change or be rate-limited.
class MicrosoftEdgeFreeProvider final : public ITranslationProvider {
public:
    explicit MicrosoftEdgeFreeProvider(std::string endpoint);

    [[nodiscard]] TranslationResult translate(
        TranslationRequest const& request,
        std::stop_token            stopToken
    ) override;

    [[nodiscard]] std::string describe() const override;

private:
    std::string mEndpoint;
};

} // namespace chattranslate::core
