#pragma once

#include <string_view>

namespace chattranslate::core {

/// Strict UTF-8 validation (no overlong encodings, surrogates, or code points above U+10FFFF).
[[nodiscard]] bool isValidUtf8(std::string_view text) noexcept;

/// True when the text is empty or contains only ASCII whitespace.
[[nodiscard]] bool isBlank(std::string_view text) noexcept;

/// Removes ASCII whitespace from both ends without touching any non-ASCII bytes.
[[nodiscard]] std::string_view trimAsciiWhitespace(std::string_view text) noexcept;

} // namespace chattranslate::core
