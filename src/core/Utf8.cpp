#include "core/Utf8.h"

#include <cstddef>
#include <cstdint>

namespace chattranslate::core {

bool isValidUtf8(std::string_view text) noexcept {
    std::size_t i = 0;
    while (i < text.size()) {
        auto const first = static_cast<unsigned char>(text[i]);
        if (first <= 0x7F) {
            ++i;
            continue;
        }

        std::size_t  continuationCount = 0;
        std::uint32_t codePoint         = 0;
        std::uint32_t minimum           = 0;
        if (first >= 0xC2 && first <= 0xDF) {
            continuationCount = 1;
            codePoint         = first & 0x1F;
            minimum           = 0x80;
        } else if (first >= 0xE0 && first <= 0xEF) {
            continuationCount = 2;
            codePoint         = first & 0x0F;
            minimum           = 0x800;
        } else if (first >= 0xF0 && first <= 0xF4) {
            continuationCount = 3;
            codePoint         = first & 0x07;
            minimum           = 0x10000;
        } else {
            return false;
        }

        if (i + continuationCount >= text.size()) {
            return false;
        }
        for (std::size_t j = 1; j <= continuationCount; ++j) {
            auto const next = static_cast<unsigned char>(text[i + j]);
            if ((next & 0xC0) != 0x80) {
                return false;
            }
            codePoint = (codePoint << 6) | (next & 0x3F);
        }
        if (codePoint < minimum || codePoint > 0x10FFFF || (codePoint >= 0xD800 && codePoint <= 0xDFFF)) {
            return false;
        }
        i += continuationCount + 1;
    }
    return true;
}

bool isBlank(std::string_view text) noexcept {
    for (char const c : text) {
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\f' && c != '\v') {
            return false;
        }
    }
    return true;
}

std::string_view trimAsciiWhitespace(std::string_view text) noexcept {
    while (!text.empty()) {
        char const c = text.front();
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\f' && c != '\v') {
            break;
        }
        text.remove_prefix(1);
    }
    while (!text.empty()) {
        char const c = text.back();
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\f' && c != '\v') {
            break;
        }
        text.remove_suffix(1);
    }
    return text;
}

} // namespace chattranslate::core
