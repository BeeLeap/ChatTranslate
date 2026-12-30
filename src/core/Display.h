#pragma once

#include <cstdint>
#include <string>
#include <string_view>

#include "core/Types.h"

namespace chattranslate::core {

struct DisplayOptions final {
    std::string   prefix{"[译] "};
    bool          showAuthor{false};
    std::uint32_t maxTranslationBytes{512};
    std::uint32_t maxDisplayBytes{768};
};

enum class DisplayOutcome : std::uint8_t {
    Ready,
    EmptyTranslation,
    SameAsOriginal,
    TranslationTooLong,
    DisplayTooLong,
    InvalidUtf8,
};

struct DisplayDecision final {
    DisplayOutcome outcome{DisplayOutcome::EmptyTranslation};
    std::string    text;

    [[nodiscard]] bool ready() const noexcept { return outcome == DisplayOutcome::Ready; }
};

[[nodiscard]] const char* displayOutcomeName(DisplayOutcome outcome) noexcept;

/// Formats an extra chat line.  The original message is never returned or changed.
/// Oversized or malformed output is skipped as a whole; it is never truncated.
[[nodiscard]] DisplayDecision formatForDisplay(
    DisplayOptions const& options,
    ChatEvent const&      event,
    std::string_view      translatedText
);

} // namespace chattranslate::core
