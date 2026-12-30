#include "core/TranslationService.h"

#include <algorithm>
#include <exception>
#include <utility>

#include "core/Utf8.h"

namespace chattranslate::core {

const char* translationErrorName(TranslationError error) noexcept {
    switch (error) {
    case TranslationError::None:
        return "None";
    case TranslationError::Timeout:
        return "Timeout";
    case TranslationError::Cancelled:
        return "Cancelled";
    case TranslationError::RateLimited:
        return "RateLimited";
    case TranslationError::Unauthorized:
        return "Unauthorized";
    case TranslationError::Network:
        return "Network";
    case TranslationError::BadResponse:
        return "BadResponse";
    case TranslationError::ServerError:
        return "ServerError";
    case TranslationError::NotConfigured:
        return "NotConfigured";
    case TranslationError::Exception:
        return "Exception";
    }
    return "Unknown";
}

const char* submitStatusName(SubmitStatus status) noexcept {
    switch (status) {
    case SubmitStatus::Accepted:
        return "accepted";
    case SubmitStatus::ServiceStopped:
        return "serviceStopped";
    case SubmitStatus::ProviderUnavailable:
        return "providerUnavailable";
    case SubmitStatus::StaleSession:
        return "staleSession";
    case SubmitStatus::EmptyMessage:
        return "emptyMessage";
    case SubmitStatus::TooLong:
        return "tooLong";
    case SubmitStatus::InvalidText:
        return "invalidText";
    case SubmitStatus::QueueFull:
        return "queueFull";
    case SubmitStatus::SessionLimit:
        return "sessionLimit";
    case SubmitStatus::Busy:
        return "busy";
    }
    return "unknown";
}

TranslationService::TranslationService(
    TranslationServiceOptions    options,
    std::shared_ptr<ITranslationProvider> provider,
    TranslationServiceCallbacks  callbacks
)
: mOptions(std::move(options)),
  mProvider(std::move(provider)),
  mCallbacks(std::move(callbacks)) {
    if (mOptions.concurrency == 0) {
        mOptions.concurrency = 1;
    }
    if (mOptions.queueCapacity == 0) {
        mOptions.queueCapacity = 1;
    }
    if (mOptions.maxPendingPerSession == 0) {
        mOptions.maxPendingPerSession = 1;
    }
    if (mOptions.timeout <= std::chrono::milliseconds::zero()) {
        mOptions.timeout = std::chrono::milliseconds{1};
    }
}

TranslationService::~TranslationService() {
    stop();
}

bool TranslationService::start() {
    std::lock_guard const stopLock(mStopMutex);
    std::vector<std::thread> workersToJoin;
    {
        std::unique_lock lock(mMutex);
        if (mRunning) {
            return true;
        }
        mStopping   = false;
        mRunning    = true;
        mDrainScheduled = false;
        for (std::uint32_t i = 0; i < mOptions.concurrency; ++i) {
            try {
                mWorkers.emplace_back([this] { workerLoop(); });
            } catch (std::exception const&) {
                mStopping = true;
                mRunning  = false;
                mWorkAvailable.notify_all();
                workersToJoin.swap(mWorkers);
                lock.unlock();
                for (auto& worker : workersToJoin) {
                    if (worker.joinable()) {
                        worker.join();
                    }
                }
                return false;
            }
        }
    }
    return true;
}

void TranslationService::stop() {
    std::lock_guard const stopLock(mStopMutex);
    std::vector<std::thread> workers;
    {
        std::lock_guard const lock(mMutex);
        if (!mRunning && !mStopping) {
            return;
        }
        mStopping = true;
        for (auto& job : mQueue) {
            if (job.stopSource) {
                job.stopSource->request_stop();
            }
            ++mStats.cancelled;
        }
        mQueue.clear();
        for (auto& [id, job] : mInFlight) {
            (void)id;
            if (job.stopSource) {
                job.stopSource->request_stop();
            }
        }
        for (auto const& result : mResults) {
            (void)result;
            ++mStats.staleResults;
        }
        mResults.clear();
        mPendingBySession.clear();
        mDrainScheduled = false;
        workers.swap(mWorkers);
        mWorkAvailable.notify_all();
    }
    for (auto& worker : workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    {
        std::lock_guard const lock(mMutex);
        mRunning = false;
        mSessionActive = false;
        mActiveSession = 0;
    }
}

bool TranslationService::beginSession(std::uint64_t sessionId) {
    if (sessionId == 0) {
        return false;
    }
    std::lock_guard const lock(mMutex);
    if (mStopping) {
        return false;
    }
    if (mSessionActive) {
        cancelSessionLocked(mActiveSession);
    }
    mActiveSession  = sessionId;
    mSessionActive  = true;
    mNextSeq        = 0;
    return true;
}

void TranslationService::endSession() {
    std::lock_guard const lock(mMutex);
    if (!mSessionActive) {
        return;
    }
    cancelSessionLocked(mActiveSession);
    mSessionActive = false;
    mActiveSession = 0;
}

void TranslationService::retirePendingLocked(std::uint64_t sessionId) {
    auto const it = mPendingBySession.find(sessionId);
    if (it == mPendingBySession.end()) {
        return;
    }
    if (it->second > 1) {
        --it->second;
    } else {
        mPendingBySession.erase(it);
    }
}

void TranslationService::cancelSessionLocked(std::uint64_t sessionId) {
    for (auto it = mQueue.begin(); it != mQueue.end();) {
        if (it->event && it->event->sessionId == sessionId) {
            if (it->stopSource) {
                it->stopSource->request_stop();
            }
            ++mStats.cancelled;
            it = mQueue.erase(it);
        } else {
            ++it;
        }
    }
    for (auto& [id, job] : mInFlight) {
        (void)id;
        if (job.event && job.event->sessionId == sessionId && job.stopSource) {
            job.stopSource->request_stop();
        }
    }
    for (auto it = mResults.begin(); it != mResults.end();) {
        if (it->event && it->event->sessionId == sessionId) {
            ++mStats.staleResults;
            it = mResults.erase(it);
        } else {
            ++it;
        }
    }
    // In-flight jobs still count as occupied worker slots until their provider call
    // returns, but they no longer consume the new session's logical quota.
    mPendingBySession.erase(sessionId);
}

void TranslationService::noteErrorLocked(TranslationError error) {
    switch (error) {
    case TranslationError::RateLimited:
        ++mStats.rateLimited;
        break;
    case TranslationError::Unauthorized:
        ++mStats.unauthorized;
        break;
    case TranslationError::Network:
        ++mStats.networkErrors;
        break;
    case TranslationError::BadResponse:
        ++mStats.badResponses;
        break;
    case TranslationError::ServerError:
        ++mStats.serverErrors;
        break;
    case TranslationError::Exception:
        ++mStats.exceptions;
        break;
    default:
        ++mStats.otherErrors;
        break;
    }
}

SubmitResult TranslationService::submit(std::uint64_t sessionId, ChatInput input) {
    std::lock_guard const lock(mMutex);
    return submitLocked(sessionId, std::move(input));
}

SubmitResult TranslationService::submitFromCallback(std::uint64_t sessionId, ChatInput input) {
    std::unique_lock lock(mMutex, std::try_to_lock);
    if (!lock.owns_lock()) {
        mBusyDropped.fetch_add(1, std::memory_order_relaxed);
        return {SubmitStatus::Busy, 0};
    }
    return submitLocked(sessionId, std::move(input));
}

SubmitResult TranslationService::submitLocked(std::uint64_t sessionId, ChatInput input) {
    SubmitResult outcome;
    if (!mRunning || mStopping) {
        ++mStats.disabledRejected;
        outcome.status = SubmitStatus::ServiceStopped;
        return outcome;
    }
    if (!mProvider) {
        ++mStats.providerUnavailable;
        outcome.status = SubmitStatus::ProviderUnavailable;
        return outcome;
    }
    if (!mSessionActive || sessionId != mActiveSession) {
        ++mStats.staleRejected;
        outcome.status = SubmitStatus::StaleSession;
        return outcome;
    }
    if (input.message.empty() || isBlank(input.message)) {
        ++mStats.emptySkipped;
        outcome.status = SubmitStatus::EmptyMessage;
        return outcome;
    }
    if (input.message.size() > mOptions.maxMessageBytes) {
        ++mStats.tooLongSkipped;
        outcome.status = SubmitStatus::TooLong;
        return outcome;
    }
    if (!isValidUtf8(input.message)) {
        ++mStats.invalidSkipped;
        outcome.status = SubmitStatus::InvalidText;
        return outcome;
    }
    auto const maxOutstanding = static_cast<std::size_t>(mOptions.queueCapacity) + mOptions.concurrency;
    auto const outstanding    = mQueue.size() + mInFlight.size() + mResults.size();
    if (mQueue.size() >= mOptions.queueCapacity || outstanding >= maxOutstanding) {
        ++mStats.queueFullDropped;
        outcome.status = SubmitStatus::QueueFull;
        return outcome;
    }
    auto const pending = mPendingBySession.find(sessionId);
    if (pending != mPendingBySession.end() && pending->second >= mOptions.maxPendingPerSession) {
        ++mStats.sessionLimitDropped;
        outcome.status = SubmitStatus::SessionLimit;
        return outcome;
    }

    outcome.status = SubmitStatus::Accepted;
    outcome.seq    = ++mNextSeq;

    auto event = std::make_shared<ChatEvent>();
    event->seq        = outcome.seq;
    event->author     = std::move(input.author);
    event->message    = std::move(input.message);
    event->xuid       = std::move(input.xuid);
    event->source     = input.source;
    event->receivedAt = input.receivedAt;
    event->sessionId  = sessionId;

    Job job;
    job.id         = ++mNextJobId;
    job.event      = std::move(event);
    job.stopSource = std::make_shared<std::stop_source>();
    job.deadline   = std::chrono::steady_clock::now() + mOptions.timeout;

    mQueue.push_back(std::move(job));
    ++mPendingBySession[sessionId];
    ++mStats.scheduled;
    mWorkAvailable.notify_one();
    return outcome;
}

void TranslationService::workerLoop() {
    for (;;) {
        Job job;
        bool stoppingSnapshot = false;
        {
            std::unique_lock lock(mMutex);
            mWorkAvailable.wait(lock, [this] { return mStopping || !mQueue.empty(); });
            if (mStopping && mQueue.empty()) {
                return;
            }
            job = std::move(mQueue.front());
            mQueue.pop_front();
            mInFlight.emplace(job.id, job);
            stoppingSnapshot = mStopping;
        }

        auto const token = job.stopSource->get_token();
        if (stoppingSnapshot || token.stop_requested()) {
            handleOutcome(job, {TranslationError::Cancelled, {}, "cancelled before dispatch"}, false);
            continue;
        }
        if (std::chrono::steady_clock::now() >= job.deadline) {
            handleOutcome(job, {TranslationError::Timeout, {}, "expired in queue"}, false);
            continue;
        }

        TranslationRequest request;
        request.event          = job.event;
        request.sourceLanguage = mOptions.sourceLanguage;
        request.targetLanguage = mOptions.targetLanguage;
        auto const remaining   = job.deadline - std::chrono::steady_clock::now();
        request.timeout = std::chrono::duration_cast<std::chrono::milliseconds>(remaining);
        if (request.timeout <= std::chrono::milliseconds::zero()) {
            request.timeout = std::chrono::milliseconds{1};
        }

        TranslationResult result;
        bool providerThrew = false;
        try {
            // The service is constructed only with non-null providers, but protect
            // the worker in case a future caller changes that invariant.
            if (mProvider) {
                result = mProvider->translate(request, token);
            } else {
                result = {TranslationError::NotConfigured, {}, "provider unavailable"};
            }
        } catch (std::exception const&) {
            providerThrew = true;
            result        = {TranslationError::Exception, {}, "provider threw an exception"};
        } catch (...) {
            providerThrew = true;
            result        = {TranslationError::Exception, {}, "provider threw an unknown exception"};
        }
        handleOutcome(job, std::move(result), providerThrew);
    }
}

void TranslationService::handleOutcome(Job const& job, TranslationResult result, bool providerThrew) {
    ChatJobFailure failure;
    bool           schedule = false;
    bool           notifyFailure = false;
    {
        std::lock_guard const lock(mMutex);
        mInFlight.erase(job.id);
        auto const sessionId = job.event->sessionId;
        bool const stopped   = job.stopSource && job.stopSource->stop_requested();
        bool const expired   = std::chrono::steady_clock::now() >= job.deadline;
        bool const current   = mSessionActive && sessionId == mActiveSession && !mStopping;

        if (stopped || !current) {
            if (!stopped) {
                ++mStats.staleResults;
            } else {
                ++mStats.cancelled;
            }
            retirePendingLocked(sessionId);
            return;
        }
        if (expired && result.ok()) {
            ++mStats.timedOut;
            retirePendingLocked(sessionId);
            failure = {job.event, TranslationError::Timeout, "provider returned after the deadline"};
            notifyFailure = true;
        } else if (result.ok()) {
            mResults.push_back({job.event, std::move(result.text)});
            ++mStats.translated;
            if (!mDrainScheduled) {
                mDrainScheduled = true;
                schedule        = true;
            }
        } else if (result.error == TranslationError::Cancelled) {
            ++mStats.cancelled;
            retirePendingLocked(sessionId);
        } else if (result.error == TranslationError::Timeout) {
            ++mStats.timedOut;
            retirePendingLocked(sessionId);
            failure = {job.event, result.error, result.detail};
            notifyFailure = true;
        } else {
            ++mStats.failed;
            noteErrorLocked(providerThrew ? TranslationError::Exception : result.error);
            retirePendingLocked(sessionId);
            failure = {job.event, providerThrew ? TranslationError::Exception : result.error, result.detail};
            notifyFailure = true;
        }
    }

    if (notifyFailure) {
        logFailureLightweight(mCallbacks, std::move(failure));
    }
    if (schedule) {
        scheduleDrain();
    }
}

void TranslationService::logFailureLightweight(TranslationServiceCallbacks const& callbacks, ChatJobFailure failure) {
    if (!callbacks.onFailure) {
        return;
    }
    try {
        callbacks.onFailure(failure);
    } catch (...) {
        // A logging hook must never take down the worker thread.
    }
}

void TranslationService::scheduleDrain() {
    if (!mCallbacks.postToClient) {
        return;
    }
    auto weak = weak_from_this();
    try {
        mCallbacks.postToClient([weak] {
            if (auto self = weak.lock()) {
                self->drainResults();
            }
        });
    } catch (...) {
        std::lock_guard const lock(mMutex);
        mDrainScheduled = false;
        ++mStats.deliveryExceptions;
        // The client-thread posting facility itself threw.  Do not strand
        // results forever: retire them so new messages are not permanently
        // rejected by the outstanding-task cap.  They are never displayed.
        for (auto const& result : mResults) {
            ++mStats.staleResults;
            retirePendingLocked(result.event->sessionId);
        }
        mResults.clear();
    }
}

void TranslationService::drainResults() {
    std::vector<ChatJobResult> batch;
    {
        std::lock_guard const lock(mMutex);
        mDrainScheduled = false;
        if (mStopping || !mSessionActive) {
            for (auto const& result : mResults) {
                (void)result;
                ++mStats.staleResults;
            }
            mResults.clear();
            return;
        }
        batch.swap(mResults);
        for (auto const& result : batch) {
            retirePendingLocked(result.event->sessionId);
        }
    }

    for (auto& result : batch) {
        {
            std::lock_guard const lock(mMutex);
            if (mStopping || !mSessionActive || result.event->sessionId != mActiveSession) {
                ++mStats.staleResults;
                continue;
            }
        }
        try {
            if (mCallbacks.deliverOnClient) {
                mCallbacks.deliverOnClient(std::move(result));
            }
            std::lock_guard const lock(mMutex);
            ++mStats.delivered;
        } catch (...) {
            std::lock_guard const lock(mMutex);
            ++mStats.deliveryExceptions;
        }
    }
}

TranslationServiceStats TranslationService::stats() const {
    std::lock_guard const lock(mMutex);
    auto result           = mStats;
    result.busyDropped    = mBusyDropped.load(std::memory_order_relaxed);
    return result;
}

bool TranslationService::hasActiveSession() const {
    std::lock_guard const lock(mMutex);
    return mSessionActive;
}

bool TranslationService::isRunning() const {
    std::lock_guard const lock(mMutex);
    return mRunning && !mStopping;
}

std::uint64_t TranslationService::activeSessionId() const {
    std::lock_guard const lock(mMutex);
    return mSessionActive ? mActiveSession : 0;
}

bool TranslationService::hasProvider() const {
    return static_cast<bool>(mProvider);
}

} // namespace chattranslate::core
