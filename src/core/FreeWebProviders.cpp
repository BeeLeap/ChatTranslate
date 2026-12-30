#include "core/FreeWebProviders.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

#include "core/ProviderFactory.h"

namespace chattranslate::core {

namespace {

using json = nlohmann::json;

constexpr std::size_t kMaxResponseBytes = 256 * 1024;
constexpr DWORD       kCallbackFlags =
    WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR | WINHTTP_CALLBACK_FLAG_HANDLES;

struct Handle final {
    HINTERNET value{nullptr};
    Handle() = default;
    ~Handle() {
        if (value != nullptr) {
            WinHttpCloseHandle(value);
        }
    }
    Handle(Handle const&)            = delete;
    Handle& operator=(Handle const&) = delete;
};

struct GetState final {
    std::mutex                  mutex;
    std::condition_variable_any cv;
    bool                        finished{false};
    bool                        transportFailed{false};
    bool                        tooLarge{false};
    DWORD                       error{0};
    DWORD                       statusCode{0};
    std::string                 requestBody;
    std::string                 body;
};

struct CallbackContext final {
    std::shared_ptr<GetState> state;
    std::vector<char>         readBuffer;
};

struct HttpGetResult final {
    TranslationError error{TranslationError::None};
    DWORD            statusCode{0};
    std::string      body;
    std::string      detail;
};

void finishGetError(GetState& state, DWORD error, bool tooLarge = false) {
    std::lock_guard const lock(state.mutex);
    if (state.finished) {
        return;
    }
    state.transportFailed = true;
    state.error           = error;
    state.tooLarge        = tooLarge;
    state.finished        = true;
    state.cv.notify_all();
}

void finishGetStatus(GetState& state, DWORD statusCode) {
    std::lock_guard const lock(state.mutex);
    if (state.finished) {
        return;
    }
    state.statusCode = statusCode;
    state.finished   = true;
    state.cv.notify_all();
}

void finishGetBody(GetState& state, DWORD statusCode, std::string body) {
    std::lock_guard const lock(state.mutex);
    if (state.finished) {
        return;
    }
    state.statusCode = statusCode;
    state.body       = std::move(body);
    state.finished   = true;
    state.cv.notify_all();
}

void CALLBACK winHttpGetCallback(
    HINTERNET hInternet,
    DWORD_PTR contextValue,
    DWORD     status,
    LPVOID    statusInformation,
    DWORD     statusInformationLength
) {
    auto* context = reinterpret_cast<CallbackContext*>(contextValue);
    if (context == nullptr) {
        return;
    }
    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
        delete context;
        return;
    }

    auto& state = *context->state;
    try {
        switch (status) {
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE: {
            if (!WinHttpReceiveResponse(hInternet, nullptr)) {
                auto const error = GetLastError();
                if (error != ERROR_IO_PENDING) {
                    finishGetError(state, error);
                }
            }
            break;
        }
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: {
            DWORD statusCode = 0;
            DWORD statusSize = sizeof(statusCode);
            if (!WinHttpQueryHeaders(
                    hInternet,
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX,
                    &statusCode,
                    &statusSize,
                    WINHTTP_NO_HEADER_INDEX
                )) {
                finishGetError(state, GetLastError());
                break;
            }
            {
                std::lock_guard const lock(state.mutex);
                state.statusCode = statusCode;
            }
            if (statusCode < 200 || statusCode >= 300) {
                finishGetStatus(state, statusCode);
                break;
            }
            if (!WinHttpQueryDataAvailable(hInternet, nullptr)) {
                auto const error = GetLastError();
                if (error != ERROR_IO_PENDING) {
                    finishGetError(state, error);
                }
            }
            break;
        }
        case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE: {
            if (statusInformation == nullptr || statusInformationLength < sizeof(DWORD)) {
                finishGetError(state, ERROR_INVALID_DATA);
                break;
            }
            auto const available = *reinterpret_cast<DWORD const*>(statusInformation);
            if (available == 0) {
                std::string body;
                DWORD       statusCode = 0;
                {
                    std::lock_guard const lock(state.mutex);
                    statusCode = state.statusCode;
                    body.swap(state.body);
                }
                finishGetBody(state, statusCode, std::move(body));
                break;
            }
            DWORD statusCode = 0;
            std::size_t existing = 0;
            {
                std::lock_guard const lock(state.mutex);
                if (state.finished) {
                    break;
                }
                existing   = state.body.size();
                statusCode = state.statusCode;
            }
            (void)statusCode;
            if (available > kMaxResponseBytes || existing + available > kMaxResponseBytes) {
                finishGetError(state, ERROR_FILE_TOO_LARGE, true);
                break;
            }
            context->readBuffer.resize(available);
            if (!WinHttpReadData(hInternet, context->readBuffer.data(), available, nullptr)) {
                auto const error = GetLastError();
                if (error != ERROR_IO_PENDING) {
                    finishGetError(state, error);
                }
            }
            break;
        }
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: {
            auto const bytes = static_cast<std::size_t>(statusInformationLength);
            if (bytes == 0) {
                std::string body;
                DWORD       statusCode = 0;
                {
                    std::lock_guard const lock(state.mutex);
                    statusCode = state.statusCode;
                    body.swap(state.body);
                }
                finishGetBody(state, statusCode, std::move(body));
                break;
            }
            bool tooLarge = false;
            {
                std::lock_guard const lock(state.mutex);
                if (state.finished) {
                    break;
                }
                auto const count = std::min(bytes, context->readBuffer.size());
                state.body.append(context->readBuffer.data(), count);
                tooLarge = state.body.size() > kMaxResponseBytes;
                if (tooLarge) {
                    state.body.clear();
                }
            }
            if (tooLarge) {
                finishGetError(state, ERROR_FILE_TOO_LARGE, true);
                break;
            }
            if (!WinHttpQueryDataAvailable(hInternet, nullptr)) {
                auto const error = GetLastError();
                if (error != ERROR_IO_PENDING) {
                    finishGetError(state, error);
                }
            }
            break;
        }
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: {
            DWORD error = ERROR_GEN_FAILURE;
            if (statusInformation != nullptr && statusInformationLength >= sizeof(WINHTTP_ASYNC_RESULT)) {
                error = static_cast<WINHTTP_ASYNC_RESULT const*>(statusInformation)->dwError;
            }
            finishGetError(state, error);
            break;
        }
        default:
            break;
        }
    } catch (...) {
        finishGetError(state, ERROR_NOT_ENOUGH_MEMORY);
    }
}

std::wstring utf8ToWide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    auto const length = MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        nullptr,
        0
    );
    if (length <= 0) {
        return {};
    }
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(
        CP_UTF8,
        MB_ERR_INVALID_CHARS,
        text.data(),
        static_cast<int>(text.size()),
        result.data(),
        length
    );
    return result;
}

TranslationError mapHttpStatus(DWORD status) noexcept {
    if (status == 401 || status == 403) {
        return TranslationError::Unauthorized;
    }
    if (status == 429) {
        return TranslationError::RateLimited;
    }
    if (status == 408 || status == 504) {
        return TranslationError::Timeout;
    }
    if (status >= 500) {
        return TranslationError::ServerError;
    }
    return TranslationError::BadResponse;
}

TranslationError mapWinHttpError(DWORD error) noexcept {
    if (error == ERROR_WINHTTP_TIMEOUT) {
        return TranslationError::Timeout;
    }
    if (error == ERROR_WINHTTP_OPERATION_CANCELLED) {
        return TranslationError::Cancelled;
    }
    return TranslationError::Network;
}

HttpGetResult httpRequest(
    std::string_view              method,
    std::string const&            url,
    std::string_view              requestBody,
    std::string_view              userAgent,
    std::string_view              contentType,
    std::chrono::milliseconds     timeout,
    std::stop_token               stopToken
) {
    if (stopToken.stop_requested()) {
        return {TranslationError::Cancelled, 0, {}, "cancelled before request"};
    }
    auto const wideUrl = utf8ToWide(url);
    if (wideUrl.empty()) {
        return {TranslationError::BadResponse, 0, {}, "endpoint URL is not valid UTF-8"};
    }
    URL_COMPONENTS components{};
    components.dwStructSize      = sizeof(components);
    components.dwSchemeLength    = static_cast<DWORD>(-1);
    components.dwHostNameLength  = static_cast<DWORD>(-1);
    components.dwUrlPathLength   = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &components)) {
        return {TranslationError::BadResponse, 0, {}, "endpoint URL could not be parsed"};
    }
    bool const secure = components.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && components.nScheme != INTERNET_SCHEME_HTTP) {
        return {TranslationError::BadResponse, 0, {}, "endpoint must use http or https"};
    }
    if (components.lpszHostName == nullptr || components.dwHostNameLength == 0) {
        return {TranslationError::BadResponse, 0, {}, "endpoint has no host"};
    }
    std::wstring host(components.lpszHostName, components.dwHostNameLength);
    std::wstring path;
    if (components.lpszUrlPath != nullptr) {
        path.append(components.lpszUrlPath, components.dwUrlPathLength);
    }
    if (components.lpszExtraInfo != nullptr) {
        path.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    }
    if (path.empty()) {
        path = L"/";
    }
    auto const timeoutMs = static_cast<int>(std::clamp<std::int64_t>(timeout.count(), 1, 60000));
    auto const deadline  = std::chrono::steady_clock::now() + timeout;
    auto const wideMethod = method == "POST" ? std::wstring{L"POST"} : std::wstring{L"GET"};
    auto const wideUserAgent = utf8ToWide(userAgent.empty() ? "ChatTranslate/0.2.0" : userAgent);
    if (wideUserAgent.empty()) {
        return {TranslationError::BadResponse, 0, {}, "user agent is not valid UTF-8"};
    }

    Handle session;
    session.value = WinHttpOpen(
        wideUserAgent.c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        WINHTTP_FLAG_ASYNC
    );
    if (session.value == nullptr) {
        return {mapWinHttpError(GetLastError()), 0, {}, "WinHttpOpen failed"};
    }
    WinHttpSetTimeouts(session.value, timeoutMs, timeoutMs, timeoutMs, timeoutMs);
    DWORD redirectPolicy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(session.value, WINHTTP_OPTION_REDIRECT_POLICY, &redirectPolicy, sizeof(redirectPolicy));

    Handle connection;
    connection.value = WinHttpConnect(session.value, host.c_str(), components.nPort, 0);
    if (connection.value == nullptr) {
        return {mapWinHttpError(GetLastError()), 0, {}, "WinHttpConnect failed"};
    }

    auto  state   = std::make_shared<GetState>();
    state->requestBody.assign(requestBody);
    auto* context = new CallbackContext{state, {}};
    Handle request;
    request.value = WinHttpOpenRequest(
        connection.value,
        wideMethod.c_str(),
        path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        secure ? WINHTTP_FLAG_SECURE : 0
    );
    if (request.value == nullptr) {
        delete context;
        return {mapWinHttpError(GetLastError()), 0, {}, "WinHttpOpenRequest failed"};
    }
    auto const previousCallback =
        WinHttpSetStatusCallback(request.value, winHttpGetCallback, kCallbackFlags, 0);
    if (previousCallback == WINHTTP_INVALID_STATUS_CALLBACK) {
        delete context;
        return {mapWinHttpError(GetLastError()), 0, {}, "WinHttpSetStatusCallback failed"};
    }
    DWORD_PTR contextValue = reinterpret_cast<DWORD_PTR>(context);
    if (!WinHttpSetOption(
            request.value,
            WINHTTP_OPTION_CONTEXT_VALUE,
            &contextValue,
            static_cast<DWORD>(sizeof(contextValue))
        )) {
        delete context;
        WinHttpCloseHandle(request.value);
        request.value = nullptr;
        return {mapWinHttpError(GetLastError()), 0, {}, "could not bind WinHTTP callback context"};
    }
    std::wstring headers = L"Accept: application/json\r\nAccept-Language: *\r\n";
    if (!contentType.empty()) {
        headers += L"Content-Type: " + utf8ToWide(contentType) + L"\r\n";
    }
    if (!WinHttpAddRequestHeaders(
            request.value,
            headers.c_str(),
            static_cast<DWORD>(headers.size()),
            WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE
        )) {
        return {mapWinHttpError(GetLastError()), 0, {}, "WinHttpAddRequestHeaders failed"};
    }
    if (!WinHttpSendRequest(
            request.value,
            WINHTTP_NO_ADDITIONAL_HEADERS,
            0,
            state->requestBody.empty() ? WINHTTP_NO_REQUEST_DATA : state->requestBody.data(),
            static_cast<DWORD>(state->requestBody.size()),
            static_cast<DWORD>(state->requestBody.size()),
            reinterpret_cast<DWORD_PTR>(context)
        )) {
        auto const error = GetLastError();
        if (error != ERROR_IO_PENDING) {
            finishGetError(*state, error);
        }
    }

    bool        finished = false;
    bool        cancelled = false;
    bool        transportFailed = false;
    bool        tooLarge = false;
    DWORD       errorCode = 0;
    DWORD       statusCode = 0;
    std::string body;
    {
        std::unique_lock lock(state->mutex);
        (void)state->cv.wait_until(lock, stopToken, deadline, [&] { return state->finished; });
        cancelled = stopToken.stop_requested();
        if (state->finished) {
            finished       = true;
            transportFailed = state->transportFailed;
            tooLarge       = state->tooLarge;
            errorCode      = state->error;
            statusCode     = state->statusCode;
            body           = std::move(state->body);
        }
    }
    if (request.value != nullptr) {
        WinHttpCloseHandle(request.value);
        request.value = nullptr;
    }
    if (!finished) {
        return cancelled ? HttpGetResult{TranslationError::Cancelled, 0, {}, "request cancelled"}
                         : HttpGetResult{TranslationError::Timeout, 0, {}, "request deadline exceeded"};
    }
    if (transportFailed) {
        if (tooLarge) {
            return {TranslationError::BadResponse, 0, {}, "response exceeded size limit"};
        }
        return {mapWinHttpError(errorCode), 0, {}, "WinHTTP error " + std::to_string(errorCode)};
    }
    if (statusCode < 200 || statusCode >= 300) {
        return {mapHttpStatus(statusCode), statusCode, {}, "HTTP status " + std::to_string(statusCode)};
    }
    return {TranslationError::None, statusCode, std::move(body), {}};
}

std::string urlEncode(std::string_view value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(value.size() + value.size() / 4);
    for (unsigned char const c : value) {
        bool const unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~';
        if (unreserved) {
            result.push_back(static_cast<char>(c));
        } else {
            result.push_back('%');
            result.push_back(hex[c >> 4]);
            result.push_back(hex[c & 0x0F]);
        }
    }
    return result;
}

std::string appendQuery(std::string const& endpoint, std::string const& query) {
    return endpoint + (endpoint.find('?') == std::string::npos ? "?" : "&") + query;
}

TranslationResult googleResult(std::string const& body) {
    try {
        auto const parsed = json::parse(body);
        if (!parsed.is_array() || parsed.empty() || !parsed[0].is_array()) {
            return {TranslationError::BadResponse, {}, "Google response has an unexpected shape"};
        }
        std::string output;
        for (auto const& segment : parsed[0]) {
            if (segment.is_array() && !segment.empty() && segment[0].is_string()) {
                output += segment[0].get<std::string>();
            }
        }
        if (output.empty()) {
            return {TranslationError::BadResponse, {}, "Google response has no translated text"};
        }
        return {TranslationError::None, std::move(output), {}};
    } catch (json::exception const&) {
        return {TranslationError::BadResponse, {}, "Google response JSON could not be parsed"};
    }
}

TranslationResult myMemoryResult(std::string const& body) {
    try {
        auto const parsed = json::parse(body);
        if (!parsed.is_object()) {
            return {TranslationError::BadResponse, {}, "MyMemory response is not an object"};
        }
        if (parsed.value("quotaFinished", false)) {
            return {TranslationError::RateLimited, {}, "MyMemory daily quota exhausted"};
        }
        int responseStatus = 200;
        if (auto const it = parsed.find("responseStatus"); it != parsed.end()) {
            if (it->is_number_integer()) {
                responseStatus = it->get<int>();
            } else if (it->is_string()) {
                try {
                    responseStatus = std::stoi(it->get<std::string>());
                } catch (...) {
                    return {TranslationError::BadResponse, {}, "MyMemory responseStatus is invalid"};
                }
            }
        }
        if (responseStatus != 200) {
            if (responseStatus == 429) {
                return {TranslationError::RateLimited, {}, "MyMemory rate limit/quota"};
            }
            if (responseStatus == 401 || responseStatus == 403) {
                return {TranslationError::Unauthorized, {}, "MyMemory rejected the request"};
            }
            if (responseStatus >= 500) {
                return {TranslationError::ServerError, {}, "MyMemory server error"};
            }
            return {TranslationError::BadResponse, {}, "MyMemory responseStatus " + std::to_string(responseStatus)};
        }
        auto const data = parsed.find("responseData");
        if (data == parsed.end() || !data->is_object()) {
            return {TranslationError::BadResponse, {}, "MyMemory response has no responseData"};
        }
        auto const text = data->find("translatedText");
        if (text == data->end() || !text->is_string()) {
            return {TranslationError::BadResponse, {}, "MyMemory response has no translatedText"};
        }
        return {TranslationError::None, text->get<std::string>(), {}};
    } catch (json::exception const&) {
        return {TranslationError::BadResponse, {}, "MyMemory response JSON could not be parsed"};
    }
}

TranslationResult edgeResult(std::string const& body) {
    try {
        auto const parsed = json::parse(body);
        if (!parsed.is_array() || parsed.empty() || !parsed[0].is_object()) {
            return {TranslationError::BadResponse, {}, "Edge response has an unexpected shape"};
        }
        auto const translations = parsed[0].find("translations");
        if (translations == parsed[0].end() || !translations->is_array() || translations->empty()) {
            return {TranslationError::BadResponse, {}, "Edge response has no translations"};
        }
        auto const text = translations->front().find("text");
        if (text == translations->front().end() || !text->is_string()) {
            return {TranslationError::BadResponse, {}, "Edge response has no translated text"};
        }
        return {TranslationError::None, text->get<std::string>(), {}};
    } catch (json::exception const&) {
        return {TranslationError::BadResponse, {}, "Edge response JSON could not be parsed"};
    }
}

} // namespace

GoogleFreeTranslateProvider::GoogleFreeTranslateProvider(std::string endpoint) : mEndpoint(std::move(endpoint)) {}

std::string GoogleFreeTranslateProvider::describe() const {
    return "google-free endpoint=" + sanitizeEndpoint(mEndpoint) +
           " (unofficial web endpoint; no key; rate limits may apply)";
}

TranslationResult GoogleFreeTranslateProvider::translate(
    TranslationRequest const& request,
    std::stop_token            stopToken
) {
    if (!request.event) {
        return {TranslationError::BadResponse, {}, "missing chat event"};
    }
    if (mEndpoint.empty()) {
        return {TranslationError::NotConfigured, {}, "Google endpoint is empty"};
    }
    auto const source = request.sourceLanguage.empty() ? std::string{"auto"} : request.sourceLanguage;
    auto const target = request.targetLanguage.empty() ? std::string{"zh-CN"} : request.targetLanguage;
    auto const query  = "client=gtx&sl=" + urlEncode(source) + "&tl=" + urlEncode(target) +
                       "&dt=t&ie=UTF-8&oe=UTF-8&q=" + urlEncode(request.event->message);
    auto const response = httpRequest(
        "GET",
        appendQuery(mEndpoint, query),
        {},
        {},
        {},
        request.timeout,
        stopToken
    );
    if (response.error != TranslationError::None) {
        return {response.error, {}, response.detail};
    }
    return googleResult(response.body);
}

MyMemoryProvider::MyMemoryProvider(std::string endpoint) : mEndpoint(std::move(endpoint)) {}

std::string MyMemoryProvider::describe() const {
    return "mymemory endpoint=" + sanitizeEndpoint(mEndpoint) +
           " (free public API; no key; anonymous daily quota may apply)";
}

TranslationResult MyMemoryProvider::translate(TranslationRequest const& request, std::stop_token stopToken) {
    if (!request.event) {
        return {TranslationError::BadResponse, {}, "missing chat event"};
    }
    if (mEndpoint.empty()) {
        return {TranslationError::NotConfigured, {}, "MyMemory endpoint is empty"};
    }
    auto const source = request.sourceLanguage.empty() || request.sourceLanguage == "auto"
                            ? std::string{"Autodetect"}
                            : request.sourceLanguage;
    auto const target = request.targetLanguage.empty() ? std::string{"zh-CN"} : request.targetLanguage;
    auto const pair   = source + "|" + target;
    auto const query  = "q=" + urlEncode(request.event->message) + "&langpair=" + urlEncode(pair);
    auto const response = httpRequest(
        "GET",
        appendQuery(mEndpoint, query),
        {},
        {},
        {},
        request.timeout,
        stopToken
    );
    if (response.error != TranslationError::None) {
        return {response.error, {}, response.detail};
    }
    return myMemoryResult(response.body);
}

MicrosoftEdgeFreeProvider::MicrosoftEdgeFreeProvider(std::string endpoint) : mEndpoint(std::move(endpoint)) {}

std::string MicrosoftEdgeFreeProvider::describe() const {
    return "edge-free endpoint=" + sanitizeEndpoint(mEndpoint) +
           " (unofficial Edge browser endpoint; no key; may change or be rate-limited)";
}

TranslationResult MicrosoftEdgeFreeProvider::translate(
    TranslationRequest const& request,
    std::stop_token            stopToken
) {
    if (!request.event) {
        return {TranslationError::BadResponse, {}, "missing chat event"};
    }
    if (mEndpoint.empty()) {
        return {TranslationError::NotConfigured, {}, "Edge endpoint is empty"};
    }
    auto const source = request.sourceLanguage.empty() ? std::string{"auto"} : request.sourceLanguage;
    auto target       = request.targetLanguage.empty() ? std::string{"zh-CN"} : request.targetLanguage;
    if (target == "zh-CN" || target == "zh") {
        target = "zh-Hans";
    } else if (target == "zh-TW") {
        target = "zh-Hant";
    }
    std::string query = "to=" + urlEncode(target) + "&isEnterpriseClient=false";
    if (source != "auto") {
        query += "&from=" + urlEncode(source);
    }
    auto const body = json::array({request.event->message}).dump();
    auto const response = httpRequest(
        "POST",
        appendQuery(mEndpoint, query),
        body,
        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/141.0.0.0 "
        "Safari/537.36 Edg/141.0.0.0",
        "application/json",
        request.timeout,
        stopToken
    );
    if (response.error != TranslationError::None) {
        return {response.error, {}, response.detail};
    }
    return edgeResult(response.body);
}

} // namespace chattranslate::core
