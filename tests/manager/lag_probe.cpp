// lag_probe: how far behind real time a camera's PROCESSED frames are, end to end through
// CameraWorker (the path detection uses). The test stream shows each frame's index as 16
// black/white stripes (see the 25 fps test clip); lag(t) = (t - t0) - (idx - idx0) / fps.
//   lag_probe <type_of_link> <address> [delayMs=200] [seconds=60] [fps=25] [sync=0]
// sync=1 reproduces the old behaviour for a before/after: every frame processed on the source
// thread, then delayMs slept there (what CameraWorker::onFrame did up to 1.4.2).
#include "lpr/manager/CameraWorker.h"
#include "lpr/capture/CameraSourceFactory.h"

#include <opencv2/imgproc.hpp>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

using namespace std::chrono;

static int decodeIndex(const cv::Mat& img) {
    cv::Mat g; if (img.channels() == 3) cv::cvtColor(img, g, cv::COLOR_BGR2GRAY); else g = img;
    const int w = g.cols, h = g.rows; int v = 0;
    for (int b = 0; b < 16; ++b) {
        const int x = (int)((b * 40 + 20) * (w / 640.0)), y = h / 2;
        const int px = g.at<unsigned char>(y, x);
        if (px > 70 && px < 180) return -1;       // not a clean stripe: a broken/partial frame
        if (px >= 180) v |= 1 << b;
    }
    return v;
}

int main(int argc, char** argv) {
    if (argc < 3) { std::printf("usage: lag_probe <type> <address> [delayMs] [seconds] [fps] [sync]\n"); return 2; }
    lpr::CameraSourceParams p; p.typeOfLink = argv[1]; p.address = argv[2]; p.gate = "1";
    const int delay = argc > 3 ? std::atoi(argv[3]) : 200;
    const int secs  = argc > 4 ? std::atoi(argv[4]) : 60;
    const double fps = argc > 5 ? std::atof(argv[5]) : 25.0;
    const bool sync  = argc > 6 && std::atoi(argv[6]) != 0;
    p.delayMs = delay;

    lpr::MotionConfig cfg; cfg.delayMs = delay; cfg.enableMotionGate = false;
    cfg.latestFrameOnly = !sync;
    lpr::CameraWorker w("1", [p] { return lpr::CameraSourceFactory::create(p); }, cfg);

    // The first frames after connecting may come from a partly decoded GOP: skip 2 s of warm-up,
    // then the first frame sets the reference. Lag = how much later than the reference frame a
    // frame is processed, beyond the stream time between them.
    std::mutex mx; bool have0 = false; steady_clock::time_point t0, tStart = steady_clock::now();
    int idx0 = 0, prevIdx = -1; double lastLag = 0, minLag = 1e9; int processed = 0;
    w.setFrameSink([&](lpr::FrameItem&& it) {
        // Old behaviour: the sleep ran on the source thread after each frame (motion gate off,
        // so every frame reaches this sink; the sink runs on the source thread in sync mode).
        struct OldSleep { bool on; int ms; ~OldSleep() { if (on && ms > 0) std::this_thread::sleep_for(milliseconds(ms)); } }
            oldSleep{sync, delay};
        const auto now = steady_clock::now();
        if (now - tStart < 2s) return;
        const int idx = decodeIndex(it.image);
        if (idx < 0) return;
        std::lock_guard<std::mutex> lk(mx);
        if (!have0) { have0 = true; t0 = now; idx0 = idx; }
        const int d = ((idx - idx0) % 2250 + 2250) % 2250;   // the clip loops every 2250 frames
        const double lag = duration<double>(now - t0).count() - d / fps;
        // A frame only counts when it follows the previous one plausibly (1..100 frames on):
        // the first frames after a connect can decode to garbage stripes.
        const int step = prevIdx < 0 ? 1 : ((idx - prevIdx) % 2250 + 2250) % 2250;
        prevIdx = idx;
        if (step < 1 || step > 100) return;
        // Lag is relative to the frame processed closest to real time (the reference itself
        // may have been delivered late, e.g. by the decoder's start-up).
        if (lag < minLag) minLag = lag;
        lastLag = lag - minLag;
        ++processed;
        if (std::getenv("LAG_DEBUG") && (processed <= 10 || processed % 25 == 0 || std::getenv("LAG_DEBUG")[0] == '2'))
            std::printf("    #%d idx=%d t=%.2f lag=%.2f\n", processed, idx, duration<double>(now - t0).count(), lag);
    });
    w.start();
    std::printf("%s %s delay=%d %s\n", argv[1], argv[2], delay, sync ? "(old: sync)" : "(new: latest frame)");
    for (int i = 0; i < 300; ++i) { { std::lock_guard<std::mutex> lk(mx); if (have0) break; } std::this_thread::sleep_for(100ms); }
    for (int mark : {10, 30, 60}) {
        if (mark > secs) break;
        steady_clock::time_point start; { std::lock_guard<std::mutex> lk(mx); if (!have0) break; start = t0; }
        std::this_thread::sleep_until(start + seconds(mark));
        std::lock_guard<std::mutex> lk(mx);
        std::printf("  t=%2ds  behind=%.2fs  processed=%d\n", mark, lastLag, processed);
        std::fflush(stdout);
    }
    w.stop();
    return 0;
}
