#include "lpr/services/MilesightRelay.h"
#include "../lpr_check.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

using namespace lpr;
using json = nlohmann::json;

namespace {

struct Harness {
    std::mutex mtx;
    std::vector<json> replies;
    std::vector<CameraHttpRequest> calls;
    std::atomic<int> httpDelayMs{0};
    MilesightRelay relay;

    Harness()
        : relay([](int id) -> std::optional<std::string> {
                    if (id == 7) return "rtsp://admin:p@ss/w@10.0.0.7:554/main";
                    return std::nullopt;
                },
                [this](const std::string& p) {
                    std::lock_guard<std::mutex> lk(mtx);
                    replies.push_back(json::parse(p));
                },
                [this](const CameraHttpRequest& r) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(httpDelayMs.load()));
                    std::lock_guard<std::mutex> lk(mtx);
                    calls.push_back(r);
                    CameraHttpResponse out;
                    out.status = 200;
                    out.body = "{\"ok\":\"\xff\"}";   // not UTF-8: must not break the reply
                    return out;
                }) {}

    std::size_t replyCount() { std::lock_guard<std::mutex> lk(mtx); return replies.size(); }
    std::size_t callCount()  { std::lock_guard<std::mutex> lk(mtx); return calls.size(); }

    json ask(json data) {
        const std::size_t before = replyCount();
        relay.handle({{"messageBody", {{"data", std::move(data)}}}});
        for (int i = 0; i < 300 && replyCount() == before; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::lock_guard<std::mutex> lk(mtx);
        return replies.size() > before ? replies.back() : json();
    }
};

json command(const std::string& action) {
    return {{"commandType", "camera_http"}, {"requestId", "r1"}, {"cameraId", 7}, {"action", action},
            {"host", "10.0.0.7"}, {"port", 80}, {"user", "admin"}, {"password", "p@ss/w"}};
}

} // namespace

int main() {
    LPR_CHECK(MilesightRelay::hostOf("rtsp://admin:p@ss/w@10.0.0.7:554/main") == "10.0.0.7");
    LPR_CHECK(MilesightRelay::hostOf("rtsp://Cam.Local/main") == "cam.local");
    LPR_CHECK(MilesightRelay::hostOf("rtsp://u:p@[fe80::1]:554/x") == "[fe80::1]");
    LPR_CHECK(MilesightRelay::hostOf("D:\\video\\a.avi").empty());

    Harness h;

    // An allowed read: the URL is built here, and the answer carries the request id.
    json r = h.ask(command("get.video.general"));
    LPR_CHECK(r.value("request_id", "") == "r1");
    LPR_CHECK(r.value("command_type", "") == "camera_http");
    LPR_CHECK(r.value("http_status", 0) == 200);
    LPR_CHECK(h.callCount() == 1);
    LPR_CHECK(h.calls[0].host == "10.0.0.7");
    LPR_CHECK(h.calls[0].path == "/cgi-bin/operator/operator.cgi?action=get.video.general&format=json");
    LPR_CHECK(!h.calls[0].post);

    // A write posts the body as given.
    json w = command("set.camera.daynight");
    w["body"] = "{\"dayMinShutter\":7}";
    h.ask(w);
    LPR_CHECK(h.calls.back().post && h.calls.back().body == "{\"dayMinShutter\":7}");

    // TrafficX: the same API name under another CGI.
    h.ask(command("trafficx.get.video.general"));
    LPR_CHECK(h.calls.back().path == "/cgi-bin/admin/admin.cgi?action=get.video.general&format=json");

    // Refused without any HTTP call.
    const std::size_t made = h.callCount();
    LPR_CHECK(h.ask(command("set.system.reboot")).value("error", "") == "bad_request");
    json other = command("get.video.general"); other["host"] = "10.0.0.8";
    LPR_CHECK(h.ask(other).value("error", "") == "address_mismatch");
    json unknown = command("get.video.general"); unknown["cameraId"] = 8;
    LPR_CHECK(h.ask(unknown).value("error", "") == "unknown_camera");
    json badPort = command("get.video.general"); badPort["port"] = 70000;
    LPR_CHECK(h.ask(badPort).value("error", "") == "bad_request");
    LPR_CHECK(h.callCount() == made);

    // A call still queued when its time runs out is never sent to the camera late.
    h.httpDelayMs = 1300;
    json slow = command("get.video.general"), late = command("set.camera.daynight");
    slow["timeoutMs"] = 1000; late["timeoutMs"] = 1000; late["requestId"] = "late";
    h.relay.handle({{"data", slow}});
    json out = h.ask(late);
    for (int i = 0; i < 300 && out.value("request_id", "") != "late"; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        std::lock_guard<std::mutex> lk(h.mtx);
        out = h.replies.back();
    }
    LPR_CHECK(out.value("error", "") == "timeout");
    LPR_CHECK(h.callCount() == made + 1);

    // After stop() nothing is answered.
    h.relay.stop();
    const std::size_t answered = h.replyCount();
    h.relay.handle({{"data", command("get.video.general")}});
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    LPR_CHECK(h.replyCount() == answered);

    if (LPR_TEST_RESULT() == 0) std::cout << "milesight relay: OK\n";
    return LPR_TEST_RESULT();
}
