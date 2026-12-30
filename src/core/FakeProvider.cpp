#include "core/FakeProvider.h"

#include <stdexcept>
#include <utility>

namespace chattranslate::core {

FakeProvider::FakeProvider(std::vector<FakeAction> script, FakeAction fallback, std::string label)
: mScript(script.begin(), script.end()),
  mFallback(std::move(fallback)),
  mLabel(std::move(label)) {}

FakeAction FakeProvider::nextAction() {
    std::lock_guard const lock(mMutex);
    if (!mScript.empty()) {
        auto action = std::move(mScript.front());
        mScript.pop_front();
        return action;
    }
    return mFallback;
}

bool FakeProvider::waitInterruptibly(std::chrono::milliseconds duration, std::stop_token stopToken) const {
    std::mutex              mutex;
    std::condition_variable_any cv;
    std::unique_lock        lock(mutex);
    cv.wait_for(lock, stopToken, duration, [] { return false; });
    return !stopToken.stop_requested();
}

TranslationResult FakeProvider::translate(TranslationRequest const& request, std::stop_token stopToken) {
    mRequestCount.fetch_add(1, std::memory_order_relaxed);
    auto const action = nextAction();

    switch (action.behavior) {
    case FakeBehavior::Success:
        break;
    case FakeBehavior::Delay: {
        auto const delay = action.delay > std::chrono::milliseconds::zero() ? action.delay
                                                                             : std::chrono::milliseconds{0};
        auto const limit = request.timeout > std::chrono::milliseconds::zero()
                               ? request.timeout
                               : std::chrono::milliseconds{1};
        auto const wait  = delay < limit ? delay : limit;
        auto const completed = waitInterruptibly(wait, stopToken);
        if (stopToken.stop_requested()) {
            return {TranslationError::Cancelled, {}, "fake cancelled"};
        }
        if (!completed || delay >= limit) {
            return {TranslationError::Timeout, {}, "fake delay exceeded timeout"};
        }
        break;
    }
    case FakeBehavior::Timeout: {
        auto const limit = request.timeout > std::chrono::milliseconds::zero()
                               ? request.timeout
                               : std::chrono::milliseconds{1};
        auto const completed = waitInterruptibly(limit, stopToken);
        if (stopToken.stop_requested()) {
            return {TranslationError::Cancelled, {}, "fake cancelled"};
        }
        (void)completed;
        return {TranslationError::Timeout, {}, "fake timeout"};
    }
    case FakeBehavior::CancelWait: {
        if (!waitInterruptibly(std::chrono::hours{1}, stopToken)) {
            return {TranslationError::Cancelled, {}, "fake cancelled"};
        }
        return {TranslationError::Cancelled, {}, "fake cancelled"};
    }
    case FakeBehavior::RateLimited:
        return {TranslationError::RateLimited, {}, "fake rate limit"};
    case FakeBehavior::NetworkError:
        return {TranslationError::Network, {}, "fake network error"};
    case FakeBehavior::Exception:
        throw std::runtime_error("fake provider exception");
    }

    if (stopToken.stop_requested()) {
        return {TranslationError::Cancelled, {}, "fake cancelled"};
    }
    std::string output;
    if (action.output.has_value()) {
        output = *action.output;
    } else {
        output = mLabel + request.event->message;
    }
    return {TranslationError::None, std::move(output), {}};
}

std::string FakeProvider::describe() const {
    return "fake(labelBytes=" + std::to_string(mLabel.size()) + ")";
}

} // namespace chattranslate::core
