#include "mod/ChatPacketHook.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <string_view>
#include <type_traits>
#include <variant>

#include <Windows.h>

#include "ll/api/io/Logger.h"
#include "ll/api/memory/Hook.h"

#include "mc/network/packet/TextPacket.h"
#include "mc/network/packet/TextPacketPayload.h"
#include "mc/network/packet/TextPacketType.h"
#include "mc/platform/Result.h"

#include "core/Types.h"
#include "mod/ChatRuntime.h"

namespace chattranslate::mod {

static_assert(static_cast<unsigned>(TextPacketType::Chat) == static_cast<unsigned>(core::TextPacketKind::Chat));
static_assert(static_cast<unsigned>(TextPacketType::Raw) == static_cast<unsigned>(core::TextPacketKind::Raw));
static_assert(
    static_cast<unsigned>(TextPacketType::SystemMessage) ==
    static_cast<unsigned>(core::TextPacketKind::SystemMessage)
);

namespace {

std::atomic_bool     gInstalled{false};
std::atomic_bool     gEnabled{false};
std::atomic_bool     gAcceptRawForwarded{false};
std::atomic_bool     gAcceptSystemMessageForwarded{false};
std::atomic<std::uint32_t> gClientThreadId{0};
std::atomic<std::uint64_t> gRun{0};
std::atomic<std::uint64_t> gIgnoredOtherThread{0};
std::atomic<std::uint64_t> gCallbackExceptions{0};
constexpr std::size_t kTypeCount  = 12;
constexpr std::size_t kBodyCount  = 3;
std::array<std::atomic<std::uint64_t>, kTypeCount * kBodyCount> gUnsupportedShapes{};

constexpr std::array<std::string_view, kTypeCount> kTypeNames{
    "Raw",
    "Chat",
    "Translate",
    "Popup",
    "JukeboxPopup",
    "Tip",
    "SystemMessage",
    "Whisper",
    "Announcement",
    "TextObjectWhisper",
    "TextObject",
    "TextObjectAnnouncement",
};
constexpr std::array<std::string_view, kBodyCount> kBodyNames{
    "MessageOnly",
    "AuthorAndMessage",
    "MessageAndParams",
};

// Counts type/body enum values only.  No author, message, XUID or other
// content is copied or logged here.  This is diagnostics, not accepted work.
template <class Variant>
void recordUnsupportedShape(Variant const& payload) noexcept {
    auto const bodyIndex = payload.index();
    if (bodyIndex >= kBodyCount) {
        return;
    }
    TextPacketType type{};
    if (bodyIndex == 0) {
        type = std::get<TextPacketPayload::MessageOnly>(payload).mType;
    } else if (bodyIndex == 1) {
        type = std::get<TextPacketPayload::AuthorAndMessage>(payload).mType;
    } else {
        type = std::get<TextPacketPayload::MessageAndParams>(payload).mType;
    }
    auto const typeValue = static_cast<unsigned>(type);
    if (typeValue >= kTypeCount) {
        return;
    }
    gUnsupportedShapes[bodyIndex * kTypeCount + typeValue].fetch_add(1, std::memory_order_relaxed);
}

} // namespace

// Verified entry point on Minecraft 1.26.60.5 / LeviLamina 26.60.14:
// TextPacket::$read is a non-virtual MCAPI thunk present in the 26.60.5-client.22
// runtime data.  The detour calls origin first, then applies the support gate
// before touching any author/message field.  It only returns the original result.
LL_TYPE_INSTANCE_HOOK(
    TextPacketReadHook,
    ll::memory::HookPriority::Highest,
    TextPacket,
    &TextPacket::$read,
    Bedrock::Result<void>,
    ReadOnlyBinaryStream&        stream,
    cereal::ReflectionCtx const& reflectionCtx
) {
    auto result = origin(stream, reflectionCtx);
    if (!result.has_value()) {
        return result;
    }

    // Scope gate is deliberately first.  The default form is Chat+AuthorAndMessage;
    // Raw+MessageOnly is accepted only when the user explicitly enables forwarded
    // server text.  Unsupported shapes are never copied, queued or displayed.
    auto const& payload     = mBody.get();
    bool        supported   = false;
    if (auto const* chat = std::get_if<TextPacketPayload::AuthorAndMessage>(&payload);
        chat != nullptr && chat->mType == TextPacketType::Chat &&
        core::isSupportedInbound(core::TextPacketKind::Chat, core::TextBodyKind::AuthorAndMessage)) {
        supported = true;
    }
    if (!supported && gAcceptRawForwarded.load(std::memory_order_acquire)) {
        if (auto const* raw = std::get_if<TextPacketPayload::MessageOnly>(&payload);
            raw != nullptr && raw->mType == TextPacketType::Raw &&
            core::isSupportedInbound(core::TextPacketKind::Raw, core::TextBodyKind::MessageOnly, true)) {
            supported = true;
        }
    }
    if (!supported && gAcceptSystemMessageForwarded.load(std::memory_order_acquire)) {
        if (auto const* system = std::get_if<TextPacketPayload::MessageOnly>(&payload);
            system != nullptr && system->mType == TextPacketType::SystemMessage &&
            core::isSupportedInbound(
                core::TextPacketKind::SystemMessage,
                core::TextBodyKind::MessageOnly,
                false,
                true
            )) {
            supported = true;
        }
    }
    if (!supported) {
        if (gEnabled.load(std::memory_order_acquire)) {
            recordUnsupportedShape(payload);
        }
        return result;
    }
    if (!gEnabled.load(std::memory_order_acquire)) {
        return result;
    }

    // Integrated worlds can decode the same logical chat once on a receive worker
    // and again on the client thread.  The client-thread call is authoritative;
    // no content/time deduplication is performed.
    if (GetCurrentThreadId() != gClientThreadId.load(std::memory_order_acquire)) {
        gIgnoredOtherThread.fetch_add(1, std::memory_order_relaxed);
        return result;
    }

    try {
        ChatRuntime::getInstance().onClientTextPacket(*this);
    } catch (...) {
        // A bad allocation or unexpected adapter failure must never alter or block
        // the original chat read/result.
        gCallbackExceptions.fetch_add(1, std::memory_order_relaxed);
    }
    return result;
}

HookInstallOutcome ChatPacketHook::install(bool acceptRawForwarded, bool acceptSystemMessageForwarded) {
    bool expected = false;
    if (!gInstalled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
        return {false, true, 0, gRun.load(std::memory_order_acquire), gClientThreadId.load(std::memory_order_acquire)};
    }

    gEnabled.store(false, std::memory_order_release);
    gAcceptRawForwarded.store(acceptRawForwarded, std::memory_order_release);
    gAcceptSystemMessageForwarded.store(acceptSystemMessageForwarded, std::memory_order_release);
    gIgnoredOtherThread.store(0, std::memory_order_relaxed);
    gCallbackExceptions.store(0, std::memory_order_relaxed);
    for (auto& counter : gUnsupportedShapes) {
        counter.store(0, std::memory_order_relaxed);
    }
    gClientThreadId.store(GetCurrentThreadId(), std::memory_order_release);

    auto const code = TextPacketReadHook::hook();
    if (code != 0) {
        gClientThreadId.store(0, std::memory_order_release);
        gInstalled.store(false, std::memory_order_release);
        return {false, false, code, gRun.load(std::memory_order_acquire), 0};
    }

    auto const run = gRun.fetch_add(1, std::memory_order_acq_rel) + 1;
    gEnabled.store(true, std::memory_order_release);
    return {true, false, 0, run, GetCurrentThreadId()};
}

void ChatPacketHook::deactivate() noexcept {
    gEnabled.store(false, std::memory_order_release);
}

bool ChatPacketHook::uninstall() noexcept {
    gEnabled.store(false, std::memory_order_release);
    if (!gInstalled.load(std::memory_order_acquire)) {
        return true;
    }
    bool const removed = TextPacketReadHook::unhook();
    if (removed) {
        gClientThreadId.store(0, std::memory_order_release);
        gInstalled.store(false, std::memory_order_release);
    }
    return removed;
}

bool ChatPacketHook::installed() noexcept {
    return gInstalled.load(std::memory_order_acquire);
}

bool ChatPacketHook::enabled() noexcept {
    return gEnabled.load(std::memory_order_acquire);
}

std::uint64_t ChatPacketHook::ignoredOtherThread() noexcept {
    return gIgnoredOtherThread.load(std::memory_order_relaxed);
}

std::uint64_t ChatPacketHook::callbackExceptions() noexcept {
    return gCallbackExceptions.load(std::memory_order_relaxed);
}

std::uint64_t ChatPacketHook::currentRun() noexcept {
    return gRun.load(std::memory_order_acquire);
}

void ChatPacketHook::logUnsupportedShapes(ll::io::Logger& logger) noexcept {
    try {
        std::uint64_t total = 0;
        for (std::size_t body = 0; body < kBodyCount; ++body) {
            for (std::size_t type = 0; type < kTypeCount; ++type) {
                auto const count =
                    gUnsupportedShapes[body * kTypeCount + type].load(std::memory_order_relaxed);
                if (count == 0) {
                    continue;
                }
                total += count;
                logger.info(
                    "[CT][unsupported] type={}({}) body={} count={} (shape only; content not logged)",
                    kTypeNames[type],
                    type,
                    kBodyNames[body],
                    count
                );
            }
        }
        logger.info(
            "[CT][unsupported] total={} (shape only; a total of 0 with inbound=0 means no TextPacket::$read was "
            "observed while active)",
            total
        );
    } catch (...) {
        // Diagnostics must never affect shutdown.
    }
}

} // namespace chattranslate::mod
