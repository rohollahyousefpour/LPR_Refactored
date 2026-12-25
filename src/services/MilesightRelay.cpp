#include "lpr/services/MilesightRelay.h"
#include "lpr/JsonFind.h"
#include "lpr/Log.h"

#include <algorithm>
#include <cctype>

namespace lpr {

using json = nlohmann::json;

namespace {

constexpr std::size_t kMaxQueue = 32;

struct Action {
    const char* name;
    const char* cgi;
    bool        post;
    const char* action = nullptr;   // the camera's own name, when it differs from `name`
};

// Everything the backend may ask for. Anything else is refused.
constexpr Action kActions[] = {
    {"get.global.supportInfo",  "/cgi-bin/operator/operator.cgi",     false},
    {"get.system.information",  "/cgi-bin/admin/admin.cgi",           false},
    {"get.cap.general.video",   "/cgi-bin/capability/capability.cgi", false},
    {"get.cap.image",           "/cgi-bin/capability/capability.cgi", false},
    {"get.video.general",       "/cgi-bin/operator/operator.cgi",     false},
    {"set.video.general",       "/cgi-bin/operator/operator.cgi",     true},
    {"get.camera.setting",      "/cgi-bin/operator/operator.cgi",     false},
    {"set.camera.setting",      "/cgi-bin/operator/operator.cgi",     true},
    {"get.camera.daynight",     "/cgi-bin/operator/operator.cgi",     false},
    {"set.camera.daynight",     "/cgi-bin/operator/operator.cgi",     true},
    {"get.ts.image",            "/cgi-bin/operator/operator.cgi",     false},
    {"set.ts.image",            "/cgi-bin/operator/operator.cgi",     true},
    // The TrafficX family has the same video API under admin.cgi.
    {"trafficx.get.video.general", "/cgi-bin/admin/admin.cgi",        false, "get.video.general"},
    {"trafficx.set.video.general", "/cgi-bin/admin/admin.cgi",        true,  "set.video.general"},
    {"get.camera.sensorimage",  "/cgi-bin/operator/operator.cgi",     false},
    {"set.camera.sensorimage",  "/cgi-bin/operator/operator.cgi",     true},
};

const Action* findAction(const std::string& name) {
    for (const auto& a : kActions)
        if (name == a.name) return &a;
    return nullptr;
}

std::string str(const json& data, const char* key) {
    auto it = data.find(key);
    return it != data.end() && it->is_string() ? it->get<std::string>() : std::string{};
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

} // namespace

MilesightRelay::MilesightRelay(AddressFn address, ReplyFn reply, CameraHttpFn http)
    : address_(std::move(address)), reply_(std::move(reply)), http_(std::move(http)) {
    worker_ = std::thread([this] { run(); });
}

MilesightRelay::~MilesightRelay() { stop(); }

std::string MilesightRelay::hostOf(const std::string& address) {
    const auto scheme = address.find("://");
    if (scheme == std::string::npos) return {};
    std::string rest = address.substr(scheme + 3);
    // The password may hold an unescaped '@' or '/', so the LAST '@' ends the credentials.
    const auto at = rest.rfind('@');
    if (at != std::string::npos) rest = rest.substr(at + 1);
    rest = rest.substr(0, rest.find_first_of("/?#"));
    if (!rest.empty() && rest.front() == '[') {                      // [ipv6]:port
        const auto end = rest.find(']');
        return end == std::string::npos ? std::string{} : lower(rest.substr(0, end + 1));
    }
    return lower(rest.substr(0, rest.find(':')));
}

void MilesightRelay::handle(const json& cmd) {
    const json* data = findAnyKeyDeep(cmd, {"data"});
    if (!data || !data->is_object()) { LOGW() << "MilesightRelay: command without data"; return; }

    Job job;
    job.requestId = str(*data, "requestId");
    if (job.requestId.empty()) { LOGW() << "MilesightRelay: command without requestId"; return; }
    auto refuse = [&](const char* error) {
        LOGW() << "MilesightRelay: refused (" << error << ")";
        CameraHttpResponse r;
        r.error = error;
        reply(job.requestId, r);
    };

    const Action* action = findAction(str(*data, "action"));
    const json& idNode = data->value("cameraId", json());
    const json& portNode = data->value("port", json());
    if (!action || !idNode.is_number_integer() || !portNode.is_number_integer())
        return refuse("bad_request");
    const int cameraId = idNode.get<int>();
    const int port = portNode.get<int>();
    if (port < 1 || port > 65535) return refuse("bad_request");

    const auto address = address_(cameraId);
    if (!address) return refuse("unknown_camera");
    const std::string host = hostOf(*address);
    // A mismatch means the address was changed after this reader loaded its settings.
    if (host.empty() || host != lower(str(*data, "host"))) return refuse("address_mismatch");

    job.req.host = host;
    job.req.port = port;
    job.req.https = data->value("https", false);
    job.req.path = std::string(action->cgi) + "?action=" + (action->action ? action->action : action->name) + "&format=json";
    job.req.user = str(*data, "user");
    job.req.password = str(*data, "password");
    job.req.post = action->post;
    job.req.body = str(*data, "body");
    const int timeoutMs = std::clamp(data->value("timeoutMs", 8000), 1000, 20000);
    job.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);

    LOGI() << "MilesightRelay: camera " << cameraId << " <- " << action->name;
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stopping_) return;
        if (queue_.size() < kMaxQueue) {
            queue_.push_back(std::move(job));
            cv_.notify_one();
            return;
        }
    }
    refuse("busy");
}

void MilesightRelay::run() {
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lk(mtx_);
            cv_.wait(lk, [this] { return stopping_ || !queue_.empty(); });
            if (stopping_) return;
            job = std::move(queue_.front());
            queue_.pop_front();
        }
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                              job.deadline - std::chrono::steady_clock::now()).count();
        CameraHttpResponse r;
        if (left <= 0) {
            r.error = "timeout";   // the backend has already given up: never apply it late
        } else {
            job.req.timeoutMs = (int)left;
            try {
                r = http_(job.req);
            } catch (const std::exception& e) {
                LOGE() << "MilesightRelay: request failed: " << e.what();
                r = {};
                r.error = "transport";
            }
        }
        reply(job.requestId, r);
    }
}

void MilesightRelay::reply(const std::string& requestId, const CameraHttpResponse& r) {
    json out = {{"command_type", "camera_http"},
                {"request_id", requestId},
                {"status", r.error.empty() ? "success" : "error"},
                {"http_status", r.status},
                {"error", r.error},
                {"body", r.body}};
    // `replace`: a camera answering in a legacy charset must not make dump() throw.
    const std::string payload = out.dump(-1, ' ', false, json::error_handler_t::replace);
    {
        std::lock_guard<std::mutex> lk(mtx_);
        if (stopping_) return;
    }
    reply_(payload);
}

void MilesightRelay::stop() {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        stopping_ = true;
        queue_.clear();
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
}

} // namespace lpr
