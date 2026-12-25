// Start/stop stress for the network capture sources, driven the way CameraWorker drives
// them: run() on its own thread, stop() from another thread, join, destroy. Covers stop
// while frames flow, stop right after start (before the pipeline/loop exists) and stop
// before run() is even called. Needs a stream: set LPR_TEST_RTSP (e.g. rtsp://host/x);
// without it the test is skipped (exit 0). LPR_TEST_RTSP_GST / _VLC override it per type
// ("-" skips that type). LPR_TEST_ROUNDS sets the rounds (default 10).
#include "lpr/capture/CaptureSource.h"
#ifdef LPR_WITH_GSTREAMER
#include "lpr/capture/GStreamerCaptureSource.h"
#endif
#ifdef LPR_WITH_VLC
#include "lpr/capture/VlcCaptureSource.h"
#endif

#include <opencv2/core.hpp>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>

using namespace std::chrono_literals;
static int fails = 0;

static void round(const char* kind, const std::function<std::unique_ptr<lpr::CaptureSource>()>& make,
                  const std::string& url, std::chrono::milliseconds runFor, bool stopBeforeRun,
                  bool expectFrames) {
    auto src = make();
    src->setAddress(url, 0);
    std::atomic<int> frames{0};
    int w = 0, h = 0;
    src->onFrame([&](const cv::Mat& f, const cv::Mat&, long) { if (frames++ == 0) { w = f.cols; h = f.rows; } });
    src->onError([] {});
    if (stopBeforeRun) src->stop();
    std::thread t([&] { src->run(); });
    const auto deadline = std::chrono::steady_clock::now() + runFor;
    while (std::chrono::steady_clock::now() < deadline && !(expectFrames && frames >= 25))
        std::this_thread::sleep_for(10ms);
    const auto t0 = std::chrono::steady_clock::now();
    src->stop();
    src->stop();                       // twice, as CameraWorker::stop + supervise() do
    t.join();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    src.reset();                       // destructor calls stop() once more
    std::cout << "  " << kind << (stopBeforeRun ? " stop-before-run" : "") << " ran " << runFor.count()
              << "ms: frames=" << frames << " size=" << w << "x" << h << " stop+join=" << ms << "ms\n";
    if (expectFrames && frames == 0) { std::cerr << "  FAIL: no frames\n"; ++fails; }
    if (ms > 10000) { std::cerr << "  FAIL: stop took " << ms << "ms\n"; ++fails; }
}

static void suite(const char* kind, const std::function<std::unique_ptr<lpr::CaptureSource>()>& make,
                  const std::string& url, int rounds) {
    std::cout << kind << ":\n";
    for (int i = 0; i < rounds; ++i) {
        round(kind, make, url, std::chrono::milliseconds(4000), false, true);   // stop while frames flow
        round(kind, make, url, std::chrono::milliseconds(i * 7 % 60), false, false); // stop during start-up
    }
    round(kind, make, url, 0ms, true, false);                                    // stop before run()
}

int main() {
    const char* url = std::getenv("LPR_TEST_RTSP");
    if (!url || !*url) { std::cout << "LPR_TEST_RTSP not set: skipped\n"; return 0; }
    const char* r = std::getenv("LPR_TEST_ROUNDS");
    const int rounds = r ? std::atoi(r) : 10;
#ifdef LPR_WITH_GSTREAMER
    const char* g = std::getenv("LPR_TEST_RTSP_GST");   // e.g. rtspu:// for a server without TCP
    if (!g || std::string(g) != "-") suite("gstreamer", [] { return std::make_unique<lpr::GStreamerCaptureSource>(); }, g ? g : url, rounds);
#endif
#ifdef LPR_WITH_VLC
    const char* v = std::getenv("LPR_TEST_RTSP_VLC");
    if (!v || std::string(v) != "-") suite("vlc", [] { return std::make_unique<lpr::VlcCaptureSource>(); }, v ? v : url, rounds);
#endif
    std::cout << (fails ? "FAILED" : "OK") << " (" << fails << " failures)\n";
    return fails ? 1 : 0;
}
