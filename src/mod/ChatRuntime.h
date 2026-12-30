#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>

#include "core/Config.h"
#include "core/Display.h"
#include "core/TranslationService.h"

namespace ll::io {
class Logger;
}

namespace ll::event {
class ListenerBase;
}

class TextPacket;

namespace chattranslate::mod {

/// SDK-facing adapter: config, session events, hook lifecycle, client-thread
/// display and sanitized logging.  All translation/queue policy lives in core.
class ChatRuntime final {
public:
    [[nodiscard]] static ChatRuntime& getInstance();

    /// Called by load(): no hook, listener, worker, or config I/O here.
    void onLoad() const;

    /// Starts the service and installs the single hook.  Idempotent while active.
    [[nodiscard]] bool start(ll::io::Logger& logger, std::filesystem::path const& configPath);

    /// Atomically stops new work/display, cancels jobs, optionally removes the
    /// hook, and synchronously appends the final counters to shutdownLogPath.
    [[nodiscard]] bool stop(std::filesystem::path const& shutdownLogPath);

    [[nodiscard]] bool active() const noexcept { return mActive.load(std::memory_order_acquire); }

    /// Called from the TextPacket::$read detour on the captured client thread.
    /// This method does not log, translate, touch disk, or wait on a lock.
    void onClientTextPacket(TextPacket const& packet);

private:
    ChatRuntime() = default;
    ChatRuntime(ChatRuntime const&)            = delete;
    ChatRuntime& operator=(ChatRuntime const&) = delete;

    void handleExitLevel();
    void handleJoinLevel();
    [[nodiscard]] bool beginNewSession(char const* reason);
    void deliverResult(core::ChatJobResult&& result);
    void logProviderFailure(core::ChatJobFailure const& failure);
    [[nodiscard]] bool registerListeners();
    void unregisterListeners();
    void cleanupFailedStart(bool uninstallHook);
    void resetCounters();
    [[nodiscard]] std::string buildStopSummary(
        core::TranslationServiceStats const& engineStats,
        bool                                  keepInertHook,
        bool                                  removed
    ) const;
    [[nodiscard]] static std::uint64_t allocateSessionId() noexcept;

    mutable std::mutex                           mStateMutex;
    /// Serializes callback-visible run state (engine, logger, display options) with
    /// start/stop.  Hook-side access is a non-waiting try_lock; display and
    /// lifecycle operations use a full lock so stop cannot return mid-display.
    mutable std::recursive_mutex                 mRunMutex;
    ll::io::Logger*                              mLogger{nullptr};
    core::Config                                 mConfig{};
    core::DisplayOptions                         mDisplay{};
    std::shared_ptr<core::TranslationService>    mEngine;
    std::shared_ptr<ll::event::ListenerBase>     mExitListener;
    std::shared_ptr<ll::event::ListenerBase>     mJoinListener;

    std::atomic_bool    mActive{false};
    std::atomic_bool    mAccepting{false};
    std::atomic_bool    mDebugLogging{false};
    std::atomic_bool    mAcceptRawForwarded{false};
    std::atomic_bool    mAcceptSystemMessageForwarded{false};
    std::atomic<std::uint64_t> mCurrentSession{0};
    std::atomic<std::uint64_t> mInbound{0};
    std::atomic<std::uint64_t> mForwardedRawInbound{0};
    std::atomic<std::uint64_t> mForwardedSystemInbound{0};
    std::atomic<std::uint64_t> mDisplayed{0};
    std::atomic<std::uint64_t> mNoSessionDropped{0};
    std::atomic<std::uint64_t> mHookStateBusyDropped{0};
    std::atomic<std::uint64_t> mDisplaySkippedEmpty{0};
    std::atomic<std::uint64_t> mDisplaySkippedSame{0};
    std::atomic<std::uint64_t> mDisplaySkippedTooLong{0};
    std::atomic<std::uint64_t> mDisplaySkippedInvalid{0};
    std::atomic<std::uint64_t> mDisplayNoClient{0};
    std::atomic<std::uint64_t> mDisplayExceptions{0};
    std::array<std::atomic_bool, 10> mFailureLogged{};
    std::atomic_bool    mNoClientWarningLogged{false};
};

} // namespace chattranslate::mod
