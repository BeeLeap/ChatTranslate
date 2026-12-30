#include "mod/ChatRuntime.h"

#include <exception>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include <Windows.h>
#include <fmt/format.h>

#include "ll/api/event/EventBus.h"
#include "ll/api/event/Listener.h"
#include "ll/api/event/client/ClientExitLevelEvent.h"
#include "ll/api/event/client/ClientJoinLevelEvent.h"
#include "ll/api/io/Logger.h"
#include "ll/api/service/Bedrock.h"
#include "ll/api/service/GamingStatus.h"
#include "ll/api/thread/ClientThreadExecutor.h"

#include "mc/client/game/ClientInstance.h"
#include "mc/client/gui/GuiData.h"
#include "mc/network/packet/TextPacket.h"
#include "mc/network/packet/TextPacketPayload.h"
#include "mc/network/packet/TextPacketType.h"

#include "core/ProviderFactory.h"
#include "core/Version.h"
#include "mod/ChatPacketHook.h"

namespace chattranslate::mod {

namespace {

std::atomic<std::uint64_t> gNextSessionId{0};

} // namespace

ChatRuntime& ChatRuntime::getInstance() {
    static ChatRuntime instance;
    return instance;
}

void ChatRuntime::onLoad() const {
    // No config read, listener, worker or hook is created in load().
}

std::uint64_t ChatRuntime::allocateSessionId() noexcept {
    return gNextSessionId.fetch_add(1, std::memory_order_acq_rel) + 1;
}

void ChatRuntime::resetCounters() {
    mInbound.store(0, std::memory_order_relaxed);
    mForwardedRawInbound.store(0, std::memory_order_relaxed);
    mForwardedSystemInbound.store(0, std::memory_order_relaxed);
    mDisplayed.store(0, std::memory_order_relaxed);
    mNoSessionDropped.store(0, std::memory_order_relaxed);
    mHookStateBusyDropped.store(0, std::memory_order_relaxed);
    mDisplaySkippedEmpty.store(0, std::memory_order_relaxed);
    mDisplaySkippedSame.store(0, std::memory_order_relaxed);
    mDisplaySkippedTooLong.store(0, std::memory_order_relaxed);
    mDisplaySkippedInvalid.store(0, std::memory_order_relaxed);
    mDisplayNoClient.store(0, std::memory_order_relaxed);
    mDisplayExceptions.store(0, std::memory_order_relaxed);
    mNoClientWarningLogged.store(false, std::memory_order_relaxed);
    for (auto& flag : mFailureLogged) {
        flag.store(false, std::memory_order_relaxed);
    }
}

bool ChatRuntime::registerListeners() {
    auto& bus = ll::event::EventBus::getInstance();
    mExitListener = bus.emplaceListener<ll::event::ClientExitLevelEvent>([this](ll::event::ClientExitLevelEvent&) {
        this->handleExitLevel();
    });
    if (!mExitListener) {
        return false;
    }
    mJoinListener = bus.emplaceListener<ll::event::ClientJoinLevelEvent>([this](ll::event::ClientJoinLevelEvent&) {
        this->handleJoinLevel();
    });
    if (!mJoinListener) {
        bus.removeListener(mExitListener);
        mExitListener.reset();
        return false;
    }
    return true;
}

void ChatRuntime::unregisterListeners() {
    auto& bus = ll::event::EventBus::getInstance();
    if (mJoinListener) {
        bus.removeListener(mJoinListener);
        mJoinListener.reset();
    }
    if (mExitListener) {
        bus.removeListener(mExitListener);
        mExitListener.reset();
    }
}

void ChatRuntime::cleanupFailedStart(bool uninstallHook) {
    mAccepting.store(false, std::memory_order_release);
    unregisterListeners();
    mCurrentSession.store(0, std::memory_order_release);
    if (mEngine) {
        mEngine->stop();
        mEngine.reset();
    }
    if (uninstallHook) {
        (void)ChatPacketHook::uninstall();
    }
    mLogger = nullptr;
}

bool ChatRuntime::start(ll::io::Logger& logger, std::filesystem::path const& configPath) {
    std::lock_guard const stateLock(mStateMutex);
    std::lock_guard<std::recursive_mutex> const runLock(mRunMutex);
    if (mActive.load(std::memory_order_acquire)) {
        logger.warn("[CT] enable ignored: already active; no second hook install");
        return true;
    }
    if (!mEngine) {
        mLogger = &logger;
    } else {
        cleanupFailedStart(false);
        mLogger = &logger;
    }

    auto const loaded = core::loadConfigFile(configPath);
    mConfig           = loaded.config;
    for (auto const& warning : loaded.warnings) {
        logger.warn("[CT][config] {}", warning);
    }
    logger.info(
        "[CT][config] path={:?} fileFound={} createdDefault={} migrated={} syntaxValid={} warnings={}",
        configPath.string(),
        loaded.fileFound,
        loaded.createdDefault,
        loaded.migrated,
        loaded.syntaxValid,
        loaded.warnings.size()
    );
    if (loaded.createdDefault) {
        logger.info(
            "[CT][config] created a safe default config.json with provider=none; edit it to select a provider and "
            "restart the game"
        );
    }
    if (!mConfig.enabled) {
        logger.info("[CT] disabled by config.enabled=false; no hook or worker started");
        mLogger = nullptr;
        return true;
    }

    auto const creation = core::createProvider(mConfig);
    if (!creation.warning.empty()) {
        logger.warn("[CT][provider] {}", creation.warning);
    }
    logger.info(
        "[CT][provider] ready={} keySource={} description={}",
        creation.ready,
        creation.keySource,
        creation.description
    );
    logger.info(
        "[CT][engine] concurrency={} queueCapacity={} maxPendingPerSession={} timeoutMs={} maxMessageBytes={} "
        "maxTranslationBytes={} maxDisplayBytes={} showAuthor={} prefixBytes={} target={} source={} debugLogging={} "
        "acceptRawForwardedChat={} acceptSystemMessageForwardedChat={}",
        mConfig.concurrency,
        mConfig.queueCapacity,
        mConfig.maxPendingPerSession,
        mConfig.timeoutMs,
        mConfig.maxMessageBytes,
        mConfig.maxTranslationBytes,
        mConfig.maxDisplayBytes,
        mConfig.showAuthor,
        mConfig.prefix.size(),
        mConfig.targetLanguage,
        mConfig.sourceLanguage,
        mConfig.debugLogging,
        mConfig.acceptRawForwardedChat,
        mConfig.acceptSystemMessageForwardedChat
    );

    resetCounters();
    mDebugLogging.store(mConfig.debugLogging, std::memory_order_release);
    mAcceptRawForwarded.store(mConfig.acceptRawForwardedChat, std::memory_order_release);
    mAcceptSystemMessageForwarded.store(
        mConfig.acceptSystemMessageForwardedChat,
        std::memory_order_release
    );
    mDisplay.prefix              = mConfig.prefix;
    mDisplay.showAuthor          = mConfig.showAuthor;
    mDisplay.maxTranslationBytes = mConfig.maxTranslationBytes;
    mDisplay.maxDisplayBytes     = mConfig.maxDisplayBytes;

    core::TranslationServiceOptions options;
    options.concurrency          = mConfig.concurrency;
    options.queueCapacity        = mConfig.queueCapacity;
    options.maxPendingPerSession = mConfig.maxPendingPerSession;
    options.maxMessageBytes      = mConfig.maxMessageBytes;
    options.timeout              = std::chrono::milliseconds{mConfig.timeoutMs};
    options.sourceLanguage       = mConfig.sourceLanguage;
    options.targetLanguage       = mConfig.targetLanguage;

    core::TranslationServiceCallbacks callbacks;
    callbacks.postToClient = [](std::function<void()> function) {
        ll::thread::ClientThreadExecutor::getDefault().execute(std::move(function));
    };
    callbacks.deliverOnClient = [this](core::ChatJobResult&& result) {
        this->deliverResult(std::move(result));
    };
    callbacks.onFailure = [this](core::ChatJobFailure const& failure) {
        this->logProviderFailure(failure);
    };

    mEngine = std::make_shared<core::TranslationService>(options, creation.provider, std::move(callbacks));
    if (!mEngine->start()) {
        logger.error("[CT][engine] failed to start worker threads");
        cleanupFailedStart(false);
        return false;
    }

    if (!beginNewSession("enable")) {
        logger.error("[CT][engine] failed to begin the initial session");
        cleanupFailedStart(false);
        return false;
    }
    mAccepting.store(true, std::memory_order_release);

    if (!registerListeners()) {
        logger.error("[CT][event] failed to register ClientJoinLevelEvent/ClientExitLevelEvent listeners");
        cleanupFailedStart(false);
        return false;
    }

    auto const hook = ChatPacketHook::install(
        mConfig.acceptRawForwardedChat,
        mConfig.acceptSystemMessageForwardedChat
    );
    if (!hook.installed) {
        logger.error(
            "[CT][hook] install failed: result={} alreadyInstalled={} target=TextPacket::$read",
            hook.errorCode,
            hook.alreadyInstalled
        );
        // If another part of this process already installed our hook, leave that
        // hook untouched in its inert state; never call hook() twice.
        cleanupFailedStart(!hook.alreadyInstalled);
        return false;
    }

    mActive.store(true, std::memory_order_release);
    logger.info(
        "[CT][hook] installed: target=TextPacket::$read run={} clientTid={} session={}",
        hook.run,
        hook.clientThreadId,
        mCurrentSession.load(std::memory_order_acquire)
    );
    return true;
}

bool ChatRuntime::beginNewSession(char const* reason) {
    std::lock_guard<std::recursive_mutex> const runLock(mRunMutex);
    if (!mEngine) {
        return false;
    }
    auto const sessionId = allocateSessionId();
    if (!mEngine->beginSession(sessionId)) {
        return false;
    }
    mCurrentSession.store(sessionId, std::memory_order_release);
    if (mLogger != nullptr) {
        mLogger->info("[CT][session] begin session={} reason={}", sessionId, reason);
    }
    return true;
}

void ChatRuntime::handleExitLevel() {
    std::lock_guard<std::recursive_mutex> const runLock(mRunMutex);
    if (!mActive.load(std::memory_order_acquire)) {
        return;
    }
    auto const previous = mCurrentSession.exchange(0, std::memory_order_acq_rel);
    if (mEngine) {
        mEngine->endSession();
    }
    if (mLogger != nullptr) {
        mLogger->info("[CT][session] end session={} reason=exit-level", previous);
        if (mDebugLogging.load(std::memory_order_acquire)) {
            ChatPacketHook::logUnsupportedShapes(*mLogger);
        }
    }
}

void ChatRuntime::handleJoinLevel() {
    std::lock_guard<std::recursive_mutex> const runLock(mRunMutex);
    if (!mActive.load(std::memory_order_acquire)) {
        return;
    }
    if (!beginNewSession("join-level")) {
        if (mLogger != nullptr) {
            mLogger->error("[CT][session] failed to begin a new session after join-level");
        }
    }
}

void ChatRuntime::onClientTextPacket(TextPacket const& packet) {
    // Non-waiting barrier: if start/stop (or a failure log) holds the run lock,
    // drop this message instead of blocking the $read detour.
    std::unique_lock<std::recursive_mutex> runLock(mRunMutex, std::try_to_lock);
    if (!runLock.owns_lock()) {
        if (mAccepting.load(std::memory_order_relaxed)) {
            mHookStateBusyDropped.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }
    if (!mAccepting.load(std::memory_order_acquire)) {
        return;
    }

    auto const& payload = packet.mBody.get();
    core::ChatSource source = core::ChatSource::PlayerChat;
    std::string      author;
    std::string      message;
    bool             matched = false;
    if (auto const* body = std::get_if<TextPacketPayload::AuthorAndMessage>(&payload);
        body != nullptr && body->mType == TextPacketType::Chat) {
        author  = body->mAuthor.get();
        message = body->mMessage.get();
        matched = true;
    }
    if (!matched && mAcceptRawForwarded.load(std::memory_order_acquire)) {
        auto const* raw = std::get_if<TextPacketPayload::MessageOnly>(&payload);
        if (raw != nullptr && raw->mType == TextPacketType::Raw) {
            source  = core::ChatSource::ForwardedRaw;
            message = raw->mMessage.get();
            mForwardedRawInbound.fetch_add(1, std::memory_order_relaxed);
            matched = true;
        }
    }
    if (!matched && mAcceptSystemMessageForwarded.load(std::memory_order_acquire)) {
        auto const* system = std::get_if<TextPacketPayload::MessageOnly>(&payload);
        if (system != nullptr && system->mType == TextPacketType::SystemMessage) {
            source  = core::ChatSource::ForwardedSystem;
            message = system->mMessage.get();
            mForwardedSystemInbound.fetch_add(1, std::memory_order_relaxed);
            matched = true;
        }
    }
    if (!matched) {
        return;
    }

    mInbound.fetch_add(1, std::memory_order_relaxed);
    auto const session = mCurrentSession.load(std::memory_order_acquire);
    if (session == 0) {
        mNoSessionDropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    auto engine = mEngine;
    if (!engine) {
        return;
    }

    core::ChatInput input;
    input.author     = std::move(author);
    input.message    = std::move(message);
    input.xuid       = packet.mXuid.get();
    input.receivedAt = std::chrono::system_clock::now();
    input.source     = source;
    (void)engine->submitFromCallback(session, std::move(input));
    // No log, format, GUI call, file I/O, lock wait, or network I/O here.
}

void ChatRuntime::deliverResult(core::ChatJobResult&& result) {
    std::lock_guard<std::recursive_mutex> const runLock(mRunMutex);
    if (!mAccepting.load(std::memory_order_acquire) || !result.event) {
        return;
    }
    if (result.event->sessionId != mCurrentSession.load(std::memory_order_acquire)) {
        return;
    }

    auto const decision = core::formatForDisplay(mDisplay, *result.event, result.translatedText);
    if (!decision.ready()) {
        switch (decision.outcome) {
        case core::DisplayOutcome::EmptyTranslation:
            mDisplaySkippedEmpty.fetch_add(1, std::memory_order_relaxed);
            break;
        case core::DisplayOutcome::SameAsOriginal:
            mDisplaySkippedSame.fetch_add(1, std::memory_order_relaxed);
            break;
        case core::DisplayOutcome::TranslationTooLong:
        case core::DisplayOutcome::DisplayTooLong:
            mDisplaySkippedTooLong.fetch_add(1, std::memory_order_relaxed);
            break;
        case core::DisplayOutcome::InvalidUtf8:
            mDisplaySkippedInvalid.fetch_add(1, std::memory_order_relaxed);
            break;
        case core::DisplayOutcome::Ready:
            break;
        }
        if (mDebugLogging.load(std::memory_order_acquire) && mLogger != nullptr) {
            mLogger->info(
                "[CT][display] seq={} session={} tid={} shown=false reason={} source={} originalBytes={} "
                "translatedBytes={}",
                result.event->seq,
                result.event->sessionId,
                GetCurrentThreadId(),
                core::displayOutcomeName(decision.outcome),
                result.event->source == core::ChatSource::ForwardedRaw    ? "ForwardedRaw"
                : result.event->source == core::ChatSource::ForwardedSystem ? "ForwardedSystem"
                                                                             : "PlayerChat",
                result.event->message.size(),
                result.translatedText.size()
            );
        }
        return;
    }

    auto client = ll::service::getClientInstance();
    if (!client.has_value()) {
        mDisplayNoClient.fetch_add(1, std::memory_order_relaxed);
        if (!mNoClientWarningLogged.exchange(true, std::memory_order_acq_rel) && mLogger != nullptr) {
            mLogger->warn("[CT][display] skipped: no ClientInstance; further occurrences are counted only");
        }
        return;
    }
    auto gui = client->getGuiData();
    if (gui.get() == nullptr) {
        mDisplayNoClient.fetch_add(1, std::memory_order_relaxed);
        if (!mNoClientWarningLogged.exchange(true, std::memory_order_acq_rel) && mLogger != nullptr) {
            mLogger->warn("[CT][display] skipped: GuiData is null; further occurrences are counted only");
        }
        return;
    }

    try {
        gui->displayClientMessage(decision.text, std::nullopt, false);
    } catch (...) {
        mDisplayExceptions.fetch_add(1, std::memory_order_relaxed);
        if (mLogger != nullptr) {
            mLogger->error("[CT][display] GUI display threw; skipped seq={} session={}", result.event->seq, result.event->sessionId);
        }
        return;
    }

    auto const displayed = mDisplayed.fetch_add(1, std::memory_order_relaxed) + 1;
    if (mDebugLogging.load(std::memory_order_acquire) && mLogger != nullptr) {
        mLogger->info(
            "[CT][display] seq={} session={} tid={} shown=true displayed={} source={} authorBytes={} "
            "originalBytes={} translatedBytes={} lineBytes={}",
            result.event->seq,
            result.event->sessionId,
            GetCurrentThreadId(),
            displayed,
            result.event->source == core::ChatSource::ForwardedRaw    ? "ForwardedRaw"
            : result.event->source == core::ChatSource::ForwardedSystem ? "ForwardedSystem"
                                                                         : "PlayerChat",
            result.event->author.size(),
            result.event->message.size(),
            result.translatedText.size(),
            decision.text.size()
        );
    }
}

void ChatRuntime::logProviderFailure(core::ChatJobFailure const& failure) {
    std::unique_lock<std::recursive_mutex> runLock(mRunMutex, std::try_to_lock);
    if (!runLock.owns_lock()) {
        return;
    }
    if (mLogger == nullptr || failure.error == core::TranslationError::None ||
        failure.error == core::TranslationError::Cancelled) {
        return;
    }
    auto const index = static_cast<std::size_t>(failure.error);
    if (index >= mFailureLogged.size()) {
        return;
    }
    if (mFailureLogged[index].exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    char const* hint = "";
    switch (failure.error) {
    case core::TranslationError::RateLimited:
        hint = "provider rate-limited the single request; no retry was made";
        break;
    case core::TranslationError::Unauthorized:
        hint = "provider rejected the credential; check the configured API key environment variable";
        break;
    case core::TranslationError::Timeout:
        hint = "request deadline exceeded and was cancelled; no retry was made";
        break;
    case core::TranslationError::Network:
        hint = "endpoint was unreachable or the network request failed; no retry was made";
        break;
    case core::TranslationError::BadResponse:
        hint = "provider response was invalid or too large; no retry was made";
        break;
    case core::TranslationError::ServerError:
        hint = "provider returned a server error; no retry was made";
        break;
    case core::TranslationError::NotConfigured:
        hint = "provider is not configured; check config.json and the API key environment variable";
        break;
    case core::TranslationError::Exception:
        hint = "provider threw an exception; it was caught and no retry was made";
        break;
    default:
        hint = "provider failure; no retry was made";
        break;
    }
    mLogger->warn(
        "[CT][provider] failure={} seq={} session={} ({}; further failures of this type are counted only)",
        core::translationErrorName(failure.error),
        failure.event ? failure.event->seq : 0,
        failure.event ? failure.event->sessionId : 0,
        hint
    );
}

std::string ChatRuntime::buildStopSummary(
    core::TranslationServiceStats const& engineStats,
    bool                                  keepInertHook,
    bool                                  removed
) const {
    char const* const mode = keepInertHook ? "shutdown-keep-inert-hook" : (removed ? "unhook" : "unhook-failed");
    return fmt::format(
        "[CT][hook] stopped: mode={} removed={} inbound={} scheduled={} displayed={} ignoredOtherThread={} "
        "forwardedRaw={} forwardedSystem={} translated={} staleResults={} cancelled={} timedOut={} failed={} "
        "droppedQueueFull={} "
        "droppedSessionLimit={} droppedBusy={} droppedHookStateBusy={} droppedProviderUnavailable={} "
        "skippedEmpty={} skippedTooLong={} skippedInvalid={} skippedNoSession={} "
        "displaySkippedEmpty={} displaySkippedSame={} displaySkippedTooLong={} displaySkippedInvalid={} "
        "displayNoClient={} displayExceptions={} rateLimited={} unauthorized={} networkErrors={} "
        "badResponses={} serverErrors={} providerExceptions={} otherErrors={} deliveryExceptions={} "
        "hookExceptions={}",
        mode,
        removed,
        mInbound.load(std::memory_order_relaxed),
        engineStats.scheduled,
        mDisplayed.load(std::memory_order_relaxed),
        ChatPacketHook::ignoredOtherThread(),
        mForwardedRawInbound.load(std::memory_order_relaxed),
        mForwardedSystemInbound.load(std::memory_order_relaxed),
        engineStats.translated,
        engineStats.staleResults,
        engineStats.cancelled,
        engineStats.timedOut,
        engineStats.failed,
        engineStats.queueFullDropped,
        engineStats.sessionLimitDropped,
        engineStats.busyDropped,
        mHookStateBusyDropped.load(std::memory_order_relaxed),
        engineStats.providerUnavailable,
        engineStats.staleRejected,
        engineStats.emptySkipped,
        engineStats.tooLongSkipped,
        engineStats.invalidSkipped,
        mNoSessionDropped.load(std::memory_order_relaxed),
        mDisplaySkippedEmpty.load(std::memory_order_relaxed),
        mDisplaySkippedSame.load(std::memory_order_relaxed),
        mDisplaySkippedTooLong.load(std::memory_order_relaxed),
        mDisplaySkippedInvalid.load(std::memory_order_relaxed),
        mDisplayNoClient.load(std::memory_order_relaxed),
        mDisplayExceptions.load(std::memory_order_relaxed),
        engineStats.rateLimited,
        engineStats.unauthorized,
        engineStats.networkErrors,
        engineStats.badResponses,
        engineStats.serverErrors,
        engineStats.exceptions,
        engineStats.otherErrors,
        engineStats.deliveryExceptions,
        ChatPacketHook::callbackExceptions()
    );
}

bool ChatRuntime::stop(std::filesystem::path const& shutdownLogPath) {
    std::lock_guard const stateLock(mStateMutex);
    std::lock_guard<std::recursive_mutex> const runLock(mRunMutex);
    if (!mActive.exchange(false, std::memory_order_acq_rel)) {
        return true;
    }

    // Phase 1: no new callback work and no display can start after these stores.
    mAccepting.store(false, std::memory_order_release);
    mAcceptRawForwarded.store(false, std::memory_order_release);
    mAcceptSystemMessageForwarded.store(false, std::memory_order_release);
    ChatPacketHook::deactivate();
    mCurrentSession.store(0, std::memory_order_release);

    // Remove level listeners before cancelling jobs so no session can begin while
    // the service is stopping.
    unregisterListeners();

    auto engine = mEngine;
    core::TranslationServiceStats engineStats{};
    if (engine) {
        engine->stop();
        engineStats = engine->stats();
    }

    // Phase 2: teardown splits on gaming state.  Never suspend all threads while
    // LeviLamina is tearing the process down; the detour is already inert.
    bool const keepInertHook = ll::getGamingStatus() == ll::GamingStatus::Stopping;
    bool       removed       = false;
    if (!keepInertHook) {
        removed = ChatPacketHook::uninstall();
        if (!removed && mLogger != nullptr) {
            mLogger->error("[CT][hook] unhook failed; detour is inert and left installed for process safety");
        }
    }

    auto const summary = buildStopSummary(engineStats, keepInertHook, removed);
    if (mLogger != nullptr) {
        if (mDebugLogging.load(std::memory_order_acquire)) {
            ChatPacketHook::logUnsupportedShapes(*mLogger);
        }
        mLogger->info("{}", summary);
        mLogger->flush();
    }

    // The buffered LeviLamina sink can lose its tail during another mod's exit
    // guard.  Persist the identical line synchronously in ChatTranslate's own data dir.
    if (!shutdownLogPath.empty()) {
        std::error_code ec;
        if (shutdownLogPath.has_parent_path()) {
            std::filesystem::create_directories(shutdownLogPath.parent_path(), ec);
        }
        std::ofstream output(shutdownLogPath, std::ios::binary | std::ios::app);
        if (output) {
            output << summary << '\n';
            output.flush();
        } else if (mLogger != nullptr) {
            mLogger->error("[CT][shutdown] could not append shutdown.log path={:?}", shutdownLogPath.string());
        }
    }

    mEngine.reset();
    mLogger = nullptr;
    return true;
}

} // namespace chattranslate::mod
