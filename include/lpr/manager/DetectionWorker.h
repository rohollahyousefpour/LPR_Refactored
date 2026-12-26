#pragma once
// DetectionWorker - the pipeline spine. It is the single clean replacement for the
// original Managment_Cameras::run_plate_detection + the four near-duplicate
// plate_detection_* variants. It owns no business rules itself; it pulls frames and
// hands them to its collaborators through seams, so each neighbour from the
// decomposition plugs in without DetectionWorker depending on its concrete type:
//
//   upstream  CameraManager ----> std::shared_ptr<FrameQueue>      (ctor)
//   detect    PlateRecognizer ---> IPlateRecognizer&               (ctor)
//   per-plate PlateProcessor /
//             ObjectTracker -----> PlateProcessor  (transform OR drop a plate)
//   per-frame RecordingService /
//             LiveViewService ---> FrameObserver   (runs on every frame)
//   output    PlateSender /
//             PlateQueue --------> PlateSink        (emit kept plates)
//
// The vehicle/tracking stages (VehicleDetector, ObjectTracker) slot in later either
// as a richer recognizer or inside the processor; nothing here needs to change.
#include "lpr/capture/FrameQueue.h"
#include "lpr/detect/IPlateRecognizer.h"
#include "lpr/detect/PlateItem.h"
#include "lpr/process/DirectionEstimator.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lpr {

class LiveOverlay;   // fwd: thread-safe hand-off so the live stream can show detection boxes

class DetectionWorker {
public:
    // Emit a kept plate downstream (PlateQueue today, PlateSender later).
    using PlateSink     = std::function<void(PlateItem&&)>;
    // Validate / dedup / canonicalise / attach track-id. Return nullopt to drop.
    // This is the PlateProcessor (and ObjectTracker) seam - it may MODIFY the plate.
    using PlateProcessor = std::function<std::optional<PlateResult>(PlateResult&&)>;
    // Observe every (non-empty) frame: RecordingService, LiveViewService, etc.
    using FrameObserver = std::function<void(const FrameItem&)>;
    // Convenience predicate seam, adapted onto a (drop-only) PlateProcessor.
    using PlateFilter   = std::function<bool(const PlateResult&)>;
    // Optional: returns the recognition polygon (full-frame px) for a gate, for debug drawing.
    using RoiPolygonProvider = std::function<std::vector<cv::Point>(const std::string& gate, int w, int h)>;
    // Optional: publish a diagnostic JSON (to messages.module_diag) on a notable
    // decision — a direction flip. Best-effort; wired to the NATS transport.
    using DiagSink = std::function<void(std::string)>;

    struct Config {
        int popTimeoutMs = 200;   // how often the loop re-checks running_
        bool showLive = false;    // imshow each processed frame (original 'show_live' debug preview)
        int  liveScale = 1;       // downscale factor for the preview window (original live_scale)
        bool annotateEvidence = true;  // stamp full_image with PC date/time + plate boxes
        bool directionEnable = true;   // infer enter/exit from plate growth (low plate-facing camera)
        DirectionEstimator::Config direction{};   // tuning for the enter/exit decision
        // Per-camera Entry_Exit polarity: true => a plate approaching the camera means ENTER
        // (Entry_Exit=0); false => approaching means EXIT (Entry_Exit=1). Null => treat as true.
        std::function<bool(const std::string& gate)> approachingIsEnter;
        // OCR variants of one plate are joined to the same pass for up to this long (ms) after
        // it was last seen. Keep it equal to the plate processor's passGapMs: a read the
        // processor drops as a repeat must belong to a pass that was already announced.
        long variantWindowMs = 12000;
        // The EXACT same plate seen again within this window (ms) is still the same pass, so
        // its row is updated rather than duplicated. Matches the sender's resend cooldown.
        long samePlateWindowMs = 60000;
        // When are two reads the same vehicle? See sameVehicleText(). Keep both equal to the
        // plate processor's, so the vote and the pass never disagree.
        double passPlateSimilarity = 0.90;
        int    passPlateDigitDiffs = 2;
        // Reads that fail this (partial/garbage OCR) neither start a pass nor count towards a
        // direction. Null => every non-empty read is trusted.
        std::function<bool(const PlateResult&)> trustedRead;
        // Millisecond clock for all pass/direction timing. Null => steady clock (tests inject one).
        std::function<long long()> clockMs;
    };

    DetectionWorker(std::shared_ptr<FrameQueue> input, IPlateRecognizer& recognizer, Config cfg);
    DetectionWorker(std::shared_ptr<FrameQueue> input, IPlateRecognizer& recognizer)
        : DetectionWorker(std::move(input), recognizer, Config{}) {}   // default config
    ~DetectionWorker();
    DetectionWorker(const DetectionWorker&) = delete;
    DetectionWorker& operator=(const DetectionWorker&) = delete;

    // Wire collaborators BEFORE start(). ---------------------------------------
    void setPlateSink(PlateSink sink)          { sink_ = std::move(sink); }
    void setPlateQueue(std::shared_ptr<PlateQueue> q);     // sink that pushes to q
    void setPlateProcessor(PlateProcessor proc) { processor_ = std::move(proc); }
    void setRoiPolygonProvider(RoiPolygonProvider p) { roiPolygon_ = std::move(p); }
    void setDiagSink(DiagSink d) { diag_ = std::move(d); }
    // Live-update the direction tuning (from a settings save). DirectionEstimator's
    // config is all POD, so a concurrent update() on the worker thread only ever sees a
    // benign field-mix, never a torn pointer.
    void setDirectionConfig(const DirectionEstimator::Config& c) { dir_.setConfig(c); cfg_.direction = c; }
    void setPassRules(double similarity, int digitDiffs, long variantMs, long samePlateMs) {
        cfg_.passPlateSimilarity = similarity; cfg_.passPlateDigitDiffs = digitDiffs;
        cfg_.variantWindowMs = variantMs;      cfg_.samePlateWindowMs = samePlateMs;
    }
    // Publish detection annotations here so the (continuously-fed) live stream can draw them.
    void setLiveOverlay(LiveOverlay* o) { overlay_ = o; }
    void setPlateFilter(PlateFilter f);                    // bool predicate -> processor
    void addFrameObserver(FrameObserver obs)   { observers_.push_back(std::move(obs)); }

    void start();
    void stop();
    bool isRunning() const { return running_; }

    std::uint64_t framesProcessed() const { return framesProcessed_; }
    std::uint64_t platesEmitted()   const { return platesEmitted_; }

private:
    void run();
    void process(FrameItem& item);

    // One vehicle pass at a gate. Each pass has its OWN size history in dir_ (keyed by passId),
    // so a car is never measured against the car before it, and two cars in view at once do
    // not disturb each other. passId is sent with the first announce and every correction, so
    // the backend updates one row.
    // pendingEarly/pendingItem implement the announce-hold WITHOUT losing the plate: a held
    // first announce is stashed and released once the direction settles or the hold window
    // (pendingSince, counted in sightings) elapses.
    struct Pass {
        std::string   passId;
        std::string   text;                 // latest trusted read
        long long     lastSeenMs = 0;
        std::uint64_t lastFrame = 0;        // framesProcessed_ when last seen
        int           sightings = 0;        // frames this pass was seen in
        bool          emittedEarly = false; // the first announce went out
        int           lastSentDir = -1;     // last physical direction sent
        std::string   lastSentText;         // last plate text sent
        int           loggedDir = 0;        // last enter/exit logged (0 none): announce vs flip
        bool          pendingEarly = false;
        PlateItem     pendingItem;
        int           pendingSince = 0;
        double        lastSize = 0.0;       // plate size (px) and centre of the latest read
        cv::Point2f   lastCenter;
        long long     boxMs = 0;            // latest plate box that was surely this car's, also
        double        boxSize = 0.0;        // when its text was not usable; see stillThere()
        cv::Point2f   boxCenter;
        std::map<std::string, int> texts;   // counted reads by text
        int           reads = 0;
        int           agreeing = 0;         // reads of the most frequent text
        PlateResult   lastSent;             // what the row holds now, sent again when only its
                                            // direction or the "uncertain" mark changes
        PlateItem     twoReads;             // picture of a car whose only two reads differ, until it
                                            // is clear that no third one follows

        // No two reads agree. Two reads alone are judged only once the car is gone: a first
        // misread is common and the third read mostly settles it.
        bool uncertain(bool gone = false) const { return agreeing < 2 && reads >= (gone ? 2 : 3); }
        void count(const std::string& t) { ++reads; agreeing = std::max(agreeing, ++texts[t]); }
        void setBox(const PlateResult& p, double size, long long nowMs) {
            boxMs = nowMs; boxSize = size; boxCenter = p.box.center;
        }
        std::string   weakText;             // unrelated weak read at this car's place, on hold
        bool          strayJoined = false;  // one far-off misread was joined by position
    };

    // Direction delivery. All touched only on the worker thread.
    static long long nowSteadyMs();
    bool  trusted(const PlateResult& p) const;
    Pass* passFor(const std::string& gate, const PlateResult& p, long long nowMs, bool alone);
    bool  holdWeakRead(std::list<Pass>& passes, const PlateResult& p, long long nowMs) const;
    bool  variantFits(const Pass& pass, const PlateResult& p, long long nowMs) const;
    Pass* stillThere(std::list<Pass>& passes, const PlateResult& p, long long nowMs);
    Pass* continuedPass(std::list<Pass>& passes, const PlateResult& p, long long nowMs);
    void  updateDirection(const std::string& gate, Pass& pass, const PlateResult& p, long long nowMs);
    int   physicalDirection(const Pass& pass) const;   // trend only -> 0/1/2
    void  releasePending(Pass& pass, int direction);
    void  correctRow(Pass& pass, PlateItem&& corr, bool uncertain);   // same text
    void  settleTwoReads(const std::string& gate, long long nowMs);
    void  emitPlate(Pass& pass, PlateItem&& out, bool uncertain);             // sink + platesEmitted_ counter

    std::unordered_map<std::string, std::list<Pass>> passes_;   // by gate; stable addresses

    std::shared_ptr<FrameQueue>  input_;
    IPlateRecognizer&            recognizer_;
    Config                       cfg_;
    PlateSink                    sink_;
    PlateProcessor               processor_;
    RoiPolygonProvider           roiPolygon_;
    DiagSink                     diag_;                // optional module-diag publisher
    LiveOverlay*                 overlay_ = nullptr;   // not owned
    DirectionEstimator           dir_;                 // enter/exit from plate growth, keyed by passId
    std::vector<FrameObserver>   observers_;
    std::shared_ptr<PlateQueue>  plateQueue_;   // kept alive when used as the sink

    std::thread                  thread_;
    std::atomic<bool>            running_{false};
    std::atomic<std::uint64_t>   framesProcessed_{0};
    std::atomic<std::uint64_t>   platesEmitted_{0};
};

} // namespace lpr
