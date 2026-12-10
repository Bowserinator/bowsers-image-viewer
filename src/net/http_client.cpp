#include "net/http_client.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>

#if defined(_WIN32)
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
    #include <winhttp.h>
#elif defined(BIV_ENABLE_CURL)
    #include <curl/curl.h>
#endif

namespace biv::net {
namespace {

std::optional<std::int64_t> parse_cache_control_max_age(std::string_view header_line) {
    std::string lower(header_line.size(), '\0');
    std::ranges::transform(header_line, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    const auto pos = lower.find("max-age=");
    if (pos == std::string::npos)
        return std::nullopt;
    const std::string_view rest = std::string_view(lower).substr(pos + 8);
    std::int64_t seconds        = 0;
    const auto [ptr, ec]        = std::from_chars(rest.data(), rest.data() + rest.size(), seconds);
    if (ec != std::errc{} || ptr == rest.data() || seconds < 0)
        return std::nullopt;
    return seconds;
}

#if defined(_WIN32)
std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0)
        return {};
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}
#elif defined(BIV_ENABLE_CURL)
std::size_t curl_write_body(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    auto* buf               = static_cast<std::vector<std::byte>*>(userdata);
    constexpr std::size_t kMAX_TILE_BYTES = 16ULL * 1024ULL * 1024ULL;
    if (buf->size() + total > kMAX_TILE_BYTES)
        return 0;
    const auto old_sz = buf->size();
    buf->resize(old_sz + total);
    std::memcpy(buf->data() + old_sz, ptr, total);
    return total;
}

std::size_t curl_write_header(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    const std::size_t total = size * nmemb;
    auto* max_age           = static_cast<std::optional<std::int64_t>*>(userdata);
    const std::string_view line(ptr, total);
    if (line.size() >= 14) {
        std::string prefix(line.substr(0, 14));
        std::ranges::transform(prefix, prefix.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (prefix == "cache-control:") {
            if (auto v = parse_cache_control_max_age(line.substr(14)))
                *max_age = *v;
        }
    }
    return total;
}
#endif

}  // namespace

HttpResponse http_get(std::string_view url, std::string_view user_agent, int timeout_seconds) {
    HttpResponse resp;
#if defined(_WIN32)
    const std::wstring wurl = utf8_to_wide(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize      = sizeof(uc);
    uc.dwHostNameLength  = static_cast<DWORD>(-1);
    uc.dwUrlPathLength   = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        resp.error = "Invalid tile URL";
        return resp;
    }

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring path(uc.lpszUrlPath, uc.dwUrlPathLength);
    if (uc.dwExtraInfoLength > 0)
        path.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    const std::wstring wua = utf8_to_wide(user_agent);

    HINTERNET session = WinHttpOpen(wua.c_str(), WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        resp.error = "Failed to initialize HTTP session";
        return resp;
    }
    const int timeout_ms = timeout_seconds * 1000;
    WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

    HINTERNET connect = WinHttpConnect(session, host.c_str(), uc.nPort, 0);
    HINTERNET request = connect
        ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
              uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
        : nullptr;

    if (!request) {
        if (connect)
            WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        resp.error = "Failed to open HTTP request";
        return resp;
    }

    const BOOL sent = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
        && WinHttpReceiveResponse(request, nullptr);
    if (!sent) {
        resp.error = "Network request failed";
    } else {
        DWORD status = 0;
        DWORD len    = sizeof(status);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX)) {
            resp.status_code = static_cast<int>(status);
        }

        DWORD cc_len = 0;
        WinHttpQueryHeaders(request, WINHTTP_QUERY_CACHE_CONTROL, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &cc_len,
            WINHTTP_NO_HEADER_INDEX);
        if (cc_len > 0) {
            std::wstring cc(cc_len / sizeof(wchar_t), L'\0');
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CACHE_CONTROL, WINHTTP_HEADER_NAME_BY_INDEX, cc.data(),
                    &cc_len, WINHTTP_NO_HEADER_INDEX)) {
                std::string narrow(cc.begin(), cc.end());
                resp.max_age_seconds = parse_cache_control_max_age(narrow);
            }
        }

        DWORD avail = 0;
        while (WinHttpQueryDataAvailable(request, &avail) && avail > 0) {
            const auto old_sz = resp.body.size();
            resp.body.resize(old_sz + avail);
            DWORD got = 0;
            if (!WinHttpReadData(request, resp.body.data() + old_sz, avail, &got)) {
                resp.error = "Failed while reading response";
                break;
            }
            resp.body.resize(old_sz + got);
        }
        if (resp.error.empty() && !resp.ok())
            resp.error = "HTTP " + std::to_string(resp.status_code);
    }

    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return resp;
#elif defined(BIV_ENABLE_CURL)
    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.error = "Failed to initialize HTTP client";
        return resp;
    }
    const std::string url_str(url);
    const std::string ua_str(user_agent);
    curl_easy_setopt(curl, CURLOPT_URL, url_str.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, ua_str.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(timeout_seconds));
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, static_cast<long>(timeout_seconds));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, &curl_write_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &resp.body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, &curl_write_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp.max_age_seconds);

    const CURLcode rc = curl_easy_perform(curl);
    if (rc != CURLE_OK) {
        resp.error = curl_easy_strerror(rc);
    } else {
        long status = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
        resp.status_code = static_cast<int>(status);
        if (!resp.ok())
            resp.error = "HTTP " + std::to_string(resp.status_code);
    }
    curl_easy_cleanup(curl);
    return resp;
#else
    (void)url;
    (void)user_agent;
    (void)timeout_seconds;
    resp.error = "Map tile fetching unavailable in this build";
    return resp;
#endif
}

}  // namespace biv::net
