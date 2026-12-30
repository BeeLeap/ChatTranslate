#pragma once

#include <cstdint>

namespace ll::io {
class Logger;
}

namespace chattranslate::mod {

struct HookInstallOutcome final {
    bool          installed{false};
    bool          alreadyInstalled{false};
    int           errorCode{0};
    std::uint64_t run{0};
    std::uint32_t clientThreadId{0};
};

/// Owns the single TextPacket::$read detour.  Installing while already installed
/// fails without calling hook() a second time.
class ChatPacketHook final {
public:
    [[nodiscard]] static HookInstallOutcome install(bool acceptRawForwarded, bool acceptSystemMessageForwarded);

    /// Atomically makes the detour inert.  The original $read always continues.
    static void deactivate() noexcept;

    /// Removes the detour.  Callers must skip this during LeviLamina's Stopping
    /// phase; the inert detour is intentionally kept until process exit there.
    [[nodiscard]] static bool uninstall() noexcept;

    [[nodiscard]] static bool installed() noexcept;
    [[nodiscard]] static bool enabled() noexcept;
    [[nodiscard]] static std::uint64_t ignoredOtherThread() noexcept;
    [[nodiscard]] static std::uint64_t callbackExceptions() noexcept;
    [[nodiscard]] static std::uint64_t currentRun() noexcept;

    /// Debug-only diagnostics: logs counts of unsupported packet type/body
    /// shapes observed on the client thread.  It never logs packet content.
    static void logUnsupportedShapes(ll::io::Logger& logger) noexcept;
};

} // namespace chattranslate::mod
