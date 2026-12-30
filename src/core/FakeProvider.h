#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "core/TranslationProvider.h"

namespace chattranslate::core {

enum class FakeBehavior : std::uint8_t {
    Success,
    Delay,
    Timeout,
    RateLimited,
    NetworkError,
    Exception,
    CancelWait,
};

struct FakeAction final {
    FakeBehavior                 behavior{FakeBehavior::Success};
    std::chrono::milliseconds    delay{0};
    std::optional<std::string>   output;
};

/// Deterministic configurable test provider.  It supports scripted results, delays,
/// timeouts, exceptions, simulated rate limiting/network errors, reordering through
/// delays, and cancellation.  It is never selected implicitly when configuration fails.
class FakeProvider final : public ITranslationProvider {
public:
    explicit FakeProvider(
        std::vector<FakeAction> script      = {},
        FakeAction              fallback    = {},
        std::string             label       = "Fake译: "
    );

    [[nodiscard]] TranslationResult translate(
        TranslationRequest const& request,
        std::stop_token            stopToken
    ) override;

    [[nodiscard]] std::string describe() const override;
    [[nodiscard]] std::uint64_t requestCount() const noexcept {
        return mRequestCount.load(std::memory_order_relaxed);
    }

private:
    [[nodiscard]] FakeAction nextAction();
    [[nodiscard]] bool waitInterruptibly(std::chrono::milliseconds duration, std::stop_token stopToken) const;

    mutable std::mutex      mMutex;
    std::deque<FakeAction>  mScript;
    FakeAction              mFallback;
    std::string             mLabel;
    std::atomic<std::uint64_t> mRequestCount{0};
};

} // namespace chattranslate::core
