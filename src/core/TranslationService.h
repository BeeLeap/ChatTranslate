#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/TranslationProvider.h"
#include "core/Types.h"

namespace chattranslate::core {

struct ChatInput final {
    std::string                           author;
    std::string                           message;
    std::string                           xuid;
    std::chrono::system_clock::time_point receivedAt{std::chrono::system_clock::now()};
    ChatSource                            source{ChatSource::PlayerChat};
};

enum class SubmitStatus : std::uint8_t {
    Accepted = 0,
    ServiceStopped,
    ProviderUnavailable,
    StaleSession,
    EmptyMessage,
    TooLong,
    InvalidText,
    QueueFull,
    SessionLimit,
    Busy,
};

[[nodiscard]] const char* submitStatusName(SubmitStatus status) noexcept;

struct SubmitResult final {
    SubmitStatus  status{SubmitStatus::ServiceStopped};
    std::uint64_t seq{0};

    [[nodiscard]] bool accepted() const noexcept { return status == SubmitStatus::Accepted; }
};

struct TranslationServiceOptions final {
    std::uint32_t             concurrency{2};
    std::uint32_t             queueCapacity{64};
    std::uint32_t             maxPendingPerSession{96};
    std::uint32_t             maxMessageBytes{512};
    std::chrono::milliseconds timeout{8000};
    std::string               sourceLanguage{"auto"};
    std::string               targetLanguage{"zh-CN"};
};

struct TranslationServiceCallbacks final {
    /// Required: schedules a closure onto the client game thread.  Must be
    /// non-blocking and thread-safe.  The service uses it for result delivery only.
    std::function<void(std::function<void()>)> postToClient;
    /// Required: called on the client thread from the scheduled drain closure.
    /// Only results belonging to the currently active session are delivered.
    std::function<void(ChatJobResult&&)> deliverOnClient;
    /// Optional: called on a worker thread for non-cancellation failures.  Keep it
    /// lightweight; the runtime uses an atomic once-per-category logger.
    std::function<void(ChatJobFailure const&)> onFailure;
};

struct TranslationServiceStats final {
    std::uint64_t scheduled{0};
    std::uint64_t translated{0};
    std::uint64_t delivered{0};
    std::uint64_t failed{0};
    std::uint64_t timedOut{0};
    std::uint64_t cancelled{0};
    std::uint64_t staleResults{0};
    std::uint64_t rateLimited{0};
    std::uint64_t unauthorized{0};
    std::uint64_t networkErrors{0};
    std::uint64_t badResponses{0};
    std::uint64_t serverErrors{0};
    std::uint64_t otherErrors{0};
    std::uint64_t exceptions{0};
    std::uint64_t queueFullDropped{0};
    std::uint64_t sessionLimitDropped{0};
    std::uint64_t staleRejected{0};
    std::uint64_t emptySkipped{0};
    std::uint64_t tooLongSkipped{0};
    std::uint64_t invalidSkipped{0};
    std::uint64_t providerUnavailable{0};
    std::uint64_t disabledRejected{0};
    std::uint64_t deliveryExceptions{0};
    std::uint64_t busyDropped{0};
};

/// Bounded, cancellation-aware translation scheduler.  It is independent of the
/// game and of any concrete provider.  Results are returned only through the
/// supplied client-thread posting function.
class TranslationService final : public std::enable_shared_from_this<TranslationService> {
public:
    TranslationService(
        TranslationServiceOptions  options,
        std::shared_ptr<ITranslationProvider> provider,
        TranslationServiceCallbacks callbacks
    );
    ~TranslationService();

    TranslationService(TranslationService const&)            = delete;
    TranslationService& operator=(TranslationService const&) = delete;

    [[nodiscard]] bool start();
    void               stop();

    /// Invalidates the previous session, drops its queued/result state, and starts
    /// a fresh monotonically increasing per-session sequence.  Returns false only if stopped.
    [[nodiscard]] bool beginSession(std::uint64_t sessionId);

    /// Invalidates the active session.  Queued jobs are discarded immediately and
    /// in-flight provider calls are asked to cancel; late completions are dropped.
    void endSession();

    [[nodiscard]] SubmitResult submit(std::uint64_t sessionId, ChatInput input);
    /// Non-blocking variant for the SDK hook path.  If another thread holds the
    /// short scheduler lock, it drops the new task as Busy instead of waiting.
    [[nodiscard]] SubmitResult submitFromCallback(std::uint64_t sessionId, ChatInput input);
    [[nodiscard]] TranslationServiceStats stats() const;

    [[nodiscard]] bool          hasActiveSession() const;
    [[nodiscard]] bool          isRunning() const;
    [[nodiscard]] std::uint64_t activeSessionId() const;
    [[nodiscard]] bool          hasProvider() const;

private:
    struct Job final {
        std::uint64_t                         id{0};
        std::shared_ptr<const ChatEvent>      event;
        std::shared_ptr<std::stop_source>     stopSource;
        std::chrono::steady_clock::time_point deadline{};
    };

    void workerLoop();
    SubmitResult submitLocked(std::uint64_t sessionId, ChatInput input);
    void handleOutcome(Job const& job, TranslationResult result, bool providerThrew);
    void drainResults();
    void scheduleDrain();
    void cancelSessionLocked(std::uint64_t sessionId);
    void retirePendingLocked(std::uint64_t sessionId);
    void noteErrorLocked(TranslationError error);
    static void logFailureLightweight(TranslationServiceCallbacks const& callbacks, ChatJobFailure failure);

    TranslationServiceOptions     mOptions;
    std::shared_ptr<ITranslationProvider> mProvider;
    TranslationServiceCallbacks   mCallbacks;

    mutable std::mutex            mMutex;
    std::condition_variable       mWorkAvailable;
    std::mutex                    mStopMutex;
    std::deque<Job>               mQueue;
    std::vector<std::thread>      mWorkers;
    std::unordered_map<std::uint64_t, Job> mInFlight;
    std::unordered_map<std::uint64_t, std::uint32_t> mPendingBySession;
    std::vector<ChatJobResult>    mResults;
    std::uint64_t                 mNextJobId{0};
    std::uint64_t                 mNextSeq{0};
    std::uint64_t                 mActiveSession{0};
    bool                          mSessionActive{false};
    bool                          mRunning{false};
    bool                          mStopping{false};
    bool                          mDrainScheduled{false};
    std::atomic<std::uint64_t>    mBusyDropped{0};
    TranslationServiceStats       mStats{};
};

} // namespace chattranslate::core
