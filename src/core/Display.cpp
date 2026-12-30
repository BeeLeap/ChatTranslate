#include "core/Display.h"

#include "core/Utf8.h"

namespace chattranslate::core {

const char* displayOutcomeName(DisplayOutcome outcome) noexcept {
    switch (outcome) {
    case DisplayOutcome::Ready:
        return "ready";
    case DisplayOutcome::EmptyTranslation:
        return "emptyTranslation";
    case DisplayOutcome::SameAsOriginal:
        return "sameAsOriginal";
    case DisplayOutcome::TranslationTooLong:
        return "translationTooLong";
    case DisplayOutcome::DisplayTooLong:
        return "displayTooLong";
    case DisplayOutcome::InvalidUtf8:
        return "invalidUtf8";
    }
    return "unknown";
}

DisplayDecision formatForDisplay(
    DisplayOptions const& options,
    ChatEvent const&      event,
    std::string_view      translatedText
) {
    DisplayDecision decision;
    if (!isValidUtf8(translatedText)) {
        decision.outcome = DisplayOutcome::InvalidUtf8;
        return decision;
    }

    auto const trimmed = trimAsciiWhitespace(translatedText);
    if (trimmed.empty() || isBlank(trimmed)) {
        decision.outcome = DisplayOutcome::EmptyTranslation;
        return decision;
    }
    auto const originalTrimmed = trimAsciiWhitespace(event.message);
    if (trimmed == originalTrimmed) {
        decision.outcome = DisplayOutcome::SameAsOriginal;
        return decision;
    }
    if (trimmed.size() > options.maxTranslationBytes) {
        decision.outcome = DisplayOutcome::TranslationTooLong;
        return decision;
    }

    std::string line;
    line.reserve(options.prefix.size() + event.author.size() + trimmed.size() + 3);
    if (options.showAuthor && !event.author.empty()) {
        if (!isValidUtf8(event.author)) {
            decision.outcome = DisplayOutcome::InvalidUtf8;
            return decision;
        }
        line += event.author;
        line += ": ";
    }
    line += options.prefix;
    line += trimmed;
    if (line.size() > options.maxDisplayBytes) {
        decision.outcome = DisplayOutcome::DisplayTooLong;
        return decision;
    }

    decision.outcome = DisplayOutcome::Ready;
    decision.text    = std::move(line);
    return decision;
}

} // namespace chattranslate::core
