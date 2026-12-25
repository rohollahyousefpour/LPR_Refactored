#include "lpr/net/CameraHttpClient.h"

#include <algorithm>
#include <chrono>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#include <memory>
#elif defined(LPR_WITH_CURL)
#include <curl/curl.h>
#include <mutex>
#endif

namespace lpr {

namespace {
// Camera answers are a few KB; the reply must also fit in one NATS message (1 MB).
constexpr std::size_t kMaxBody = 512 * 1024;
constexpr int kConnectTimeoutMs = 4000;

CameraHttpResponse failed(const char* error) {
    CameraHttpResponse r;
    r.error = error;
    return r;
}
} // namespace

#if defined(_WIN32)

namespace {

struct Handle {
    HINTERNET h = nullptr;
    explicit Handle(HINTERNET v) : h(v) {}
    ~Handle() { if (h) WinHttpCloseHandle(h); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((std::size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}

CameraHttpResponse failedWith(DWORD code) {
    switch (code) {
        case ERROR_WINHTTP_TIMEOUT:           return failed("timeout");
        case ERROR_WINHTTP_CANNOT_CONNECT:
        case ERROR_WINHTTP_NAME_NOT_RESOLVED: return failed("connect");
        default:                              return failed("transport");
    }
}

CameraHttpResponse lastError() { return failedWith(GetLastError()); }

// WinHTTP checks its own timeouts only every 4 s or so, so the exchange runs asynchronously and
// the caller waits for each step no longer than the deadline. WinHTTP may still use the buffers
// for a moment after the request handle is closed: they live here, and its last callback
// (HANDLE_CLOSING) drops the reference it holds.
struct Exchange {
    HANDLE      done = CreateEventW(nullptr, FALSE, FALSE, nullptr);   // one step finished
    DWORD       error = 0;
    DWORD       bytes = 0;
    std::string body;
    char        buf[8192];
    Exchange() = default;
    ~Exchange() { if (done) CloseHandle(done); }
    Exchange(const Exchange&) = delete;
    Exchange& operator=(const Exchange&) = delete;
};

void CALLBACK onStatus(HINTERNET, DWORD_PTR context, DWORD what, LPVOID info, DWORD infoLen) {
    auto* ref = reinterpret_cast<std::shared_ptr<Exchange>*>(context);
    if (!ref) return;
    Exchange& x = **ref;
    switch (what) {
        case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
            delete ref;
            return;
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            x.error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError;
            break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
            x.bytes = infoLen;
            break;
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
            break;
        default:
            return;
    }
    SetEvent(x.done);
}

} // namespace

CameraHttpResponse cameraHttp(const CameraHttpRequest& req) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(req.timeoutMs);
    auto remainingMs = [&] {
        return (int)std::chrono::duration_cast<std::chrono::milliseconds>(
                   deadline - std::chrono::steady_clock::now()).count();
    };

    Handle session(WinHttpOpen(L"lpr-reader", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                               WINHTTP_FLAG_ASYNC));
    if (!session.h) return lastError();
    Handle connection(WinHttpConnect(session.h, widen(req.host).c_str(), (INTERNET_PORT)req.port, 0));
    if (!connection.h) return lastError();
    Handle request(WinHttpOpenRequest(connection.h, req.post ? L"POST" : L"GET",
                                      widen(req.path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES,
                                      req.https ? WINHTTP_FLAG_SECURE : 0));
    if (!request.h) return lastError();

    DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(request.h, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off);
    if (req.https) {
        DWORD ignore = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID |
                       SECURITY_FLAG_IGNORE_CERT_DATE_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(request.h, WINHTTP_OPTION_SECURITY_FLAGS, &ignore, sizeof ignore);
    }

    auto x = std::make_shared<Exchange>();
    if (!x->done) return lastError();
    x->body = req.body;
    if (WinHttpSetStatusCallback(request.h, onStatus,
                                 WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                 0) == WINHTTP_INVALID_STATUS_CALLBACK)
        return lastError();
    auto* ref = new std::shared_ptr<Exchange>(x);   // freed by onStatus
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(ref);
    if (!WinHttpSetOption(request.h, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof context)) {
        delete ref;
        return lastError();
    }
    // Waits for the step just started; false with `why` filled when it failed or time ran out.
    CameraHttpResponse why;
    auto finished = [&](BOOL started) {
        if (!started) { why = lastError(); return false; }
        const int left = remainingMs();
        if (left <= 0 || WaitForSingleObject(x->done, (DWORD)left) != WAIT_OBJECT_0) {
            why = failed("timeout");
            return false;
        }
        if (x->error) { why = failedWith(x->error); return false; }
        return true;
    };

    const wchar_t* headers = req.post ? L"Content-Type: application/json\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS;
    const DWORD headersLen = req.post ? (DWORD)-1L : 0;
    const DWORD bodyLen = req.post ? (DWORD)x->body.size() : 0;
    void* body = bodyLen ? (void*)x->body.data() : WINHTTP_NO_REQUEST_DATA;

    DWORD status = 0;
    // First pass gets the 401 challenge, second pass carries the Digest answer.
    for (int attempt = 0; attempt < 2; ++attempt) {
        const int left = remainingMs();
        if (left <= 0) return failed("timeout");
        WinHttpSetTimeouts(request.h, left, std::min(left, kConnectTimeoutMs), left, left);
        if (!finished(WinHttpSendRequest(request.h, headers, headersLen, body, bodyLen, bodyLen, context)) ||
            !finished(WinHttpReceiveResponse(request.h, nullptr)))
            return why;

        DWORD size = sizeof status;
        if (!WinHttpQueryHeaders(request.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX))
            return lastError();
        if (status != 401 || attempt == 1 || req.user.empty()) break;

        DWORD supported = 0, preferred = 0, target = 0;
        if (!WinHttpQueryAuthSchemes(request.h, &supported, &preferred, &target) ||
            !(supported & WINHTTP_AUTH_SCHEME_DIGEST))
            break;   // never answer with Basic: it would send the password in clear
        if (!WinHttpSetCredentials(request.h, WINHTTP_AUTH_TARGET_SERVER, WINHTTP_AUTH_SCHEME_DIGEST,
                                   widen(req.user).c_str(), widen(req.password).c_str(), nullptr))
            return lastError();
    }

    CameraHttpResponse out;
    for (;;) {
        if (!finished(WinHttpReadData(request.h, x->buf, sizeof x->buf, nullptr))) return why;
        const DWORD got = x->bytes;
        if (got == 0) break;
        if (out.body.size() + got > kMaxBody) return failed("too_large");
        out.body.append(x->buf, got);
    }
    out.status = (int)status;
    return out;
}

#elif defined(LPR_WITH_CURL)

namespace {
struct Sink {
    std::string body;
    bool        overflow = false;
};

std::size_t onData(char* data, std::size_t size, std::size_t n, void* user) {
    auto* sink = static_cast<Sink*>(user);
    if (sink->body.size() + size * n > kMaxBody) { sink->overflow = true; return 0; }
    sink->body.append(data, size * n);
    return size * n;
}
} // namespace

CameraHttpResponse cameraHttp(const CameraHttpRequest& req) {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });

    CURL* c = curl_easy_init();
    if (!c) return failed("transport");
    Sink sink;
    const std::string url = std::string(req.https ? "https://" : "http://") + req.host + ":" +
                            std::to_string(req.port) + req.path;
    curl_slist* headers = nullptr;

    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_PROXY, "");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT_MS, (long)std::min(req.timeoutMs, kConnectTimeoutMs));
    curl_easy_setopt(c, CURLOPT_TIMEOUT_MS, (long)req.timeoutMs);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, &onData);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &sink);
    if (req.https) {
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
        curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
    }
    if (!req.user.empty()) {
        // Digest only, never Basic: Basic would send the password in clear.
        curl_easy_setopt(c, CURLOPT_HTTPAUTH, (long)CURLAUTH_DIGEST);
        curl_easy_setopt(c, CURLOPT_USERNAME, req.user.c_str());
        curl_easy_setopt(c, CURLOPT_PASSWORD, req.password.c_str());
    }
    if (req.post) {
        headers = curl_slist_append(headers, "Content-Type: application/json");
        headers = curl_slist_append(headers, "Expect:");   // small embedded servers stall on it
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)req.body.size());
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, req.body.c_str());
    }

    const CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    double connected = 0;
    curl_easy_getinfo(c, CURLINFO_CONNECT_TIME, &connected);
    curl_slist_free_all(headers);
    curl_easy_cleanup(c);

    if (rc != CURLE_OK) {
        if (sink.overflow) return failed("too_large");
        if (rc == CURLE_COULDNT_CONNECT || rc == CURLE_COULDNT_RESOLVE_HOST) return failed("connect");
        if (rc == CURLE_OPERATION_TIMEDOUT) return failed(connected > 0 ? "timeout" : "connect");
        return failed("transport");
    }
    CameraHttpResponse out;
    out.status = (int)status;
    out.body = std::move(sink.body);
    return out;
}

#else

CameraHttpResponse cameraHttp(const CameraHttpRequest&) { return failed("unsupported"); }

#endif

} // namespace lpr
