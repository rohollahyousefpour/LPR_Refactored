#pragma once
// CameraHttpClient - one HTTP request to an IP camera on the reader's local network, with
// Digest authentication (WinHTTP on Windows, libcurl elsewhere).
//
// Never follows redirects and never uses a proxy: the credentials only go to the given host.
#include <functional>
#include <string>

namespace lpr {

struct CameraHttpRequest {
    std::string host;
    int         port  = 80;
    bool        https = false;       // cameras ship self-signed certificates: not verified
    std::string path;                // path + query, starts with '/'
    std::string user;
    std::string password;
    bool        post = false;
    std::string body;                // JSON, sent when post
    int         timeoutMs = 8000;    // whole exchange
};

struct CameraHttpResponse {
    int         status = 0;          // HTTP status; 0 when the exchange itself failed
    std::string body;
    // Empty on success, else: "connect" | "timeout" | "too_large" | "unsupported" | "transport"
    std::string error;
};

using CameraHttpFn = std::function<CameraHttpResponse(const CameraHttpRequest&)>;

CameraHttpResponse cameraHttp(const CameraHttpRequest& req);

} // namespace lpr
