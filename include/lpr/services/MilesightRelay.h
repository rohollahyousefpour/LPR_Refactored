#pragma once
// MilesightRelay - runs the backend's `camera_http` commands: one Milesight API call to a camera
// this reader serves, answered on response.<clientId> with the command's request id.
//
// Deliberately NOT a general HTTP proxy. The command names an API *action* from a fixed list
// (the URL is built here), and the host must be the one in that camera's own CameraAddress.
//
// Calls run one at a time on a worker thread, so a slow camera never blocks the message
// callback, and a small embedded web server never gets parallel requests from us.
#include "lpr/net/CameraHttpClient.h"
#include <nlohmann/json.hpp>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace lpr {

class MilesightRelay {
public:
    // CameraAddress of a camera id; nullopt when this reader does not serve it.
    using AddressFn = std::function<std::optional<std::string>(int cameraId)>;
    using ReplyFn   = std::function<void(const std::string& payload)>;

    MilesightRelay(AddressFn address, ReplyFn reply, CameraHttpFn http = &cameraHttp);
    ~MilesightRelay();

    // Validates and queues; the answer (or refusal) goes out through ReplyFn.
    void handle(const nlohmann::json& cmd);
    // Drops what is queued and joins the worker. Idempotent; no reply is sent afterwards.
    void stop();

    // Host part of rtsp://user:pass@host:port/path (lower-case), or "" when there is none.
    static std::string hostOf(const std::string& address);

private:
    struct Job {
        std::string requestId;
        CameraHttpRequest req;
        std::chrono::steady_clock::time_point deadline;
    };
    void run();
    void reply(const std::string& requestId, const CameraHttpResponse& r);

    AddressFn    address_;
    ReplyFn      reply_;
    CameraHttpFn http_;

    std::mutex              mtx_;
    std::condition_variable cv_;
    std::deque<Job>         queue_;
    bool                    stopping_ = false;
    std::thread             worker_;
};

} // namespace lpr
