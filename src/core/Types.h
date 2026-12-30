#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

namespace chattranslate::core {

/// Protocol values mirrored from the verified 1.26.60.5 SDK.  The SDK adapter has a
/// static_assert for every value, so the pure core can be tested without game headers.
enum class TextPacketKind : std::uint8_t {
    Raw                       = 0,
    Chat                      = 1,
    Translate                 = 2,
    Popup                     = 3,
    JukeboxPopup              = 4,
    Tip                       = 5,
    SystemMessage             = 6,
    Whisper                   = 7,
    Announcement              = 8,
    TextObjectWhisper         = 9,
    TextObject                = 10,
    TextObjectAnnouncement    = 11,
};

enum class TextBodyKind : std::uint8_t {
    MessageOnly,
    AuthorAndMessage,
    MessageAndParams,
};

enum class ChatSource : std::uint8_t {
    PlayerChat    = 1,
    ForwardedRaw  = 2,
    ForwardedSystem = 3,
};

/// The only supported inbound form: TextPacketType::Chat(1) with the
/// AuthorAndMessage payload branch.  When explicitly enabled for servers that
/// rewrite player chat into literal Raw lines, Raw(0)+MessageOnly is also a
/// candidate and is recorded as ChatSource::ForwardedRaw.
[[nodiscard]] constexpr bool isSupportedInbound(
    TextPacketKind kind,
    TextBodyKind   body,
    bool           acceptRawForwarded           = false,
    bool           acceptSystemMessageForwarded = false
) noexcept {
    return (kind == TextPacketKind::Chat && body == TextBodyKind::AuthorAndMessage) ||
           (acceptRawForwarded && kind == TextPacketKind::Raw && body == TextBodyKind::MessageOnly) ||
           (acceptSystemMessageForwarded && kind == TextPacketKind::SystemMessage &&
            body == TextBodyKind::MessageOnly);
}

/// Immutable logical message.  Instances are shared as shared_ptr<const ChatEvent>;
/// no packet, stream, or other SDK object is referenced.
struct ChatEvent final {
    std::uint64_t                     seq{};
    std::string                       author;
    std::string                       message;
    std::string                       xuid;
    ChatSource                        source{ChatSource::PlayerChat};
    std::chrono::system_clock::time_point receivedAt{};
    std::uint64_t                     sessionId{};
};

struct TranslationRequest final {
    std::shared_ptr<const ChatEvent> event;
    std::string                      sourceLanguage;
    std::string                      targetLanguage;
    std::chrono::milliseconds        timeout{8000};
};

enum class TranslationError : std::uint8_t {
    None = 0,
    Timeout,
    Cancelled,
    RateLimited,
    Unauthorized,
    Network,
    BadResponse,
    ServerError,
    NotConfigured,
    Exception,
};

struct TranslationResult final {
    TranslationError error{TranslationError::None};
    std::string      text;
    std::string      detail;

    [[nodiscard]] bool ok() const noexcept { return error == TranslationError::None; }
};

struct ChatJobResult final {
    std::shared_ptr<const ChatEvent> event;
    std::string                      translatedText;
};

struct ChatJobFailure final {
    std::shared_ptr<const ChatEvent> event;
    TranslationError                 error{TranslationError::None};
    std::string                      detail;
};

[[nodiscard]] const char* translationErrorName(TranslationError error) noexcept;

} // namespace chattranslate::core
