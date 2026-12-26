#include "lpr/manager/DetectionWorker.h"
#include "lpr/Log.h"
#include "lpr/manager/LiveOverlay.h"
#include "lpr/util/Time.h"
#include "lpr/util/Uuid.h"
#include "lpr/util/JaroWinkler.h"
#include "lpr/process/PlateProcessor.h"

#include <nlohmann/json.hpp>
#include <opencv2/highgui.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>

namespace lpr {

DetectionWorker::DetectionWorker(std::shared_ptr<FrameQueue> input, IPlateRecognizer& recognizer, Config cfg)
    : input_(std::move(input)), recognizer_(recognizer), cfg_(cfg) { dir_.setConfig(cfg_.direction); }

DetectionWorker::~DetectionWorker() { stop(); }

void DetectionWorker::setPlateQueue(std::shared_ptr<PlateQueue> q) {
    plateQueue_ = std::move(q);
    auto qref = plateQueue_;
    sink_ = [qref](PlateItem&& it) { if (qref) qref->push(std::move(it)); };
}

void DetectionWorker::setPlateFilter(PlateFilter f) {
    processor_ = [f = std::move(f)](PlateResult&& p) -> std::optional<PlateResult> {
        if (f && !f(p)) return std::nullopt;
        return std::optional<PlateResult>(std::move(p));
    };
}

void DetectionWorker::start() {
    if (running_.exchange(true)) return;
    if (thread_.joinable()) thread_.join();   // join a previously stopped run
    thread_ = std::thread(&DetectionWorker::run, this);
}

void DetectionWorker::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void DetectionWorker::run() {
    if (!input_) { LOGE() << "DetectionWorker: no input queue"; running_ = false; return; }
    LOGI() << "DetectionWorker: started";
    while (running_) {
        auto item = input_->popFor(std::chrono::milliseconds(cfg_.popTimeoutMs));
        if (!item) {
            if (input_->isClosed() && input_->empty()) break;   // drained + closed -> exit
            continue;                                           // timeout -> re-check running_
        }
        process(*item);
    }
    LOGI() << "DetectionWorker: stopped (frames=" << framesProcessed_
           << ", plates=" << platesEmitted_ << ")";
}

long long DetectionWorker::nowSteadyMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool DetectionWorker::trusted(const PlateResult& p) const {
    return !p.text.empty() && (!cfg_.trustedRead || cfg_.trustedRead(p));
}

// PHYSICAL size-trend only (no per-camera polarity): 0 unknown, 1 approaching
// (plate growing), 2 receding (shrinking). The backend maps this to entry/exit.
int DetectionWorker::physicalDirection(const Pass& pass) const {
    const int trend = dir_.current(pass.passId);
    if (trend == DirectionEstimator::Approaching) return 1;
    if (trend == DirectionEstimator::Receding)   return 2;
    return 0;
}

static double plateSize(const PlateResult& p) {
    return std::sqrt(std::max(0.0f, p.box.size.width * p.box.size.height));
}

static int sameCharacters(const std::string& a, const std::string& b) {
    int same = 0;
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) same += a[i] == b[i];
    return same;
}

// The car whose plate box was at this place and of this size at most half a second ago. No other
// car can be there that soon, whatever is read now.
DetectionWorker::Pass* DetectionWorker::stillThere(std::list<Pass>& passes, const PlateResult& p,
                                                   long long nowMs) {
    constexpr long long kMaxGapMs = 500;
    const double width = std::max(p.box.size.width, p.box.size.height);
    Pass* latest = nullptr;
    for (Pass& q : passes) {
        if (nowMs - q.boxMs > kMaxGapMs || q.boxSize <= 0.0) continue;
        const double ratio = plateSize(p) / q.boxSize;
        const cv::Point2f move = p.box.center - q.boxCenter;
        if (ratio < 0.85 || ratio > 1.20 || std::hypot(move.x, move.y) > 0.75 * width) continue;
        if (!latest || q.boxMs > latest->boxMs) latest = &q;
    }
    return latest;
}

// A read whose text matches no pass may still be the car seen a moment ago: the first reads of a
// far plate and the last one at the frame edge are often wrong in more places than
// sameVehicleText() allows, and each such misread became a row of its own without a direction.
// It is the same car when it is the next read at the gate, within a second, at the same place and
// with a size that carries on from the last one, and most characters agree. A following car fails
// this: its plate is further away, so clearly smaller, and its number is unrelated.
DetectionWorker::Pass* DetectionWorker::continuedPass(std::list<Pass>& passes, const PlateResult& p,
                                                      long long nowMs) {
    constexpr long long kMaxGapMs = 1000;
    constexpr int       kThinPass = 2;       // reads up to which a pass may itself be the misread
    constexpr long long kNextReadMs = 700;   // no other car can be at the same place that soon
    if (cfg_.passPlateDigitDiffs <= 0 || !checkPlate8(p.text)) return nullptr;   // 0 = joining is off
    Pass* last = nullptr;
    for (Pass& q : passes)
        if (!last || q.lastSeenMs > last->lastSeenMs ||
            (q.lastSeenMs == last->lastSeenMs && q.lastFrame > last->lastFrame)) last = &q;
    if (!last || last->lastFrame == framesProcessed_ || nowMs - last->lastSeenMs > kMaxGapMs) return nullptr;
    if (!checkPlate8(last->text)) return nullptr;

    const bool thin = last->sightings <= kThinPass;
    // On an established pass only a single stray read is joined, never a text that comes back.
    if (!thin && last->strayJoined) return nullptr;
    const int same = sameCharacters(p.text, last->text);
    if (same < (!thin ? 4 : nowMs - last->lastSeenMs <= kNextReadMs ? 3 : 5)) return nullptr;

    const double size = plateSize(p);
    if (size <= 0.0 || last->lastSize <= 0.0) return nullptr;
    const double ratio = size / last->lastSize;
    // Behind a car that is leaving, the next plate is the bigger one.
    if (ratio < 0.85 || ratio > (physicalDirection(*last) == 2 ? 1.10 : 1.35)) return nullptr;
    const cv::Point2f move = p.box.center - last->lastCenter;
    const double width = std::max(p.box.size.width, p.box.size.height);
    if (std::hypot(move.x, move.y) > 1.5 * width) return nullptr;   // e.g. a car in the next lane
    return last;
}

// Something in front of a plate (the barrier arm) can turn it into a complete but unrelated
// number, read with low confidence. Where a car read several times was seen a moment ago, such a
// read starts a new row only when it is read a second time. A weak read that resembles the car's
// own number is left out even after a longer pause, and each time: a car waiting half covered is
// misread in a new way every time, while another car with such a number is soon read clearly.
// With one character different this holds for as long as the car's own number would be joined.
bool DetectionWorker::holdWeakRead(std::list<Pass>& passes, const PlateResult& p, long long nowMs) const {
    constexpr long long kMaxGapMs = 1500;
    constexpr float     kWeak     = 0.92f;
    constexpr float     kNotSure  = 0.97f;       // one character off the number of a car seen here
    if (p.confidence >= kNotSure) return false;
    for (Pass& q : passes) {
        const long long gap = nowMs - q.lastSeenMs;
        const bool oneOff = sameCharacters(p.text, q.text) >= 7;
        if (q.sightings < 3 || (!oneOff && p.confidence >= kWeak)) continue;
        if (gap > std::max<long long>(kMaxGapMs, oneOff ? cfg_.samePlateWindowMs : cfg_.variantWindowMs)) continue;
        const double ratio = plateSize(p) / std::max(1.0, q.lastSize);   // a car behind is smaller
        if (ratio < 0.75 || ratio > 1.35) continue;
        const cv::Point2f move = p.box.center - q.lastCenter;
        if (std::hypot(move.x, move.y) > 1.5 * std::max(p.box.size.width, p.box.size.height)) continue;
        if (sameCharacters(p.text, q.text) >= 5) return true;
        if (gap > kMaxGapMs) continue;
        if (!q.weakText.empty() &&
            sameVehicleText(q.weakText, p.text, cfg_.passPlateSimilarity, cfg_.passPlateDigitDiffs)) return false;
        q.weakText = p.text;
        return true;
    }
    return false;
}

// Cars with numbers one or two digits apart do follow each other. A text that differs from the
// pass's own is a misread of that car only while the plate carries on from where it was: from one
// read to the next its size never halves, after a pause a car that waited still has about the
// same size while the next one starts far away, and after a longer pause two wrong digits are
// too many. An extra row is the smaller harm: joining two cars overwrites the first one's row.
bool DetectionWorker::variantFits(const Pass& pass, const PlateResult& p, long long nowMs) const {
    constexpr long long kSteadyMs = 1500, kLongMs = 3000;
    const cv::Point2f move = p.box.center - pass.lastCenter;
    if (pass.lastFrame == framesProcessed_ &&                      // two plates in one picture
        std::hypot(move.x, move.y) > 0.5 * std::max(p.box.size.width, p.box.size.height)) return false;
    const long long gap = nowMs - pass.lastSeenMs;
    const double size = plateSize(p);
    if (size > 0.0 && pass.lastSize > 0.0) {
        const double ratio = size / pass.lastSize;
        if (gap <= kSteadyMs ? ratio < 0.55 : ratio < 0.70 || ratio > 1.60) return false;
    }
    if (gap <= kLongMs) return true;
    const int digits = std::min(cfg_.passPlateDigitDiffs, 1);
    return sameVehicleText(pass.text, p.text, cfg_.passPlateSimilarity, digits) ||
           sameVehicleText(pass.lastSentText, p.text, cfg_.passPlateSimilarity, digits);
}

// The pass a trusted read belongs to, created when it is a new vehicle. An OCR variant joins
// the most similar pass seen recently; after that only the exact same plate does, and only
// within the window in which the sender would drop it as a repeat. Joining matters both ways: a
// second passId for one car makes the backend store a second row, and one passId for two cars
// makes it overwrite the first car's row. So only the text decides, never the vehicle track id,
// which the tracker hands on to a car following closely.
// nullptr: a weak read that is ignored for now, see holdWeakRead().
DetectionWorker::Pass* DetectionWorker::passFor(const std::string& gate, const PlateResult& p, long long nowMs,
                                                 bool alone) {
    constexpr long long kNotInViewMs = 3000;
    const long long variantGap = cfg_.variantWindowMs;
    const long long exactGap   = std::max<long long>(variantGap, cfg_.samePlateWindowMs);
    std::list<Pass>& passes = passes_[gate];
    for (auto it = passes.begin(); it != passes.end();) {
        if (nowMs - it->lastSeenMs > exactGap) {
            if (it->pendingEarly) releasePending(*it, physicalDirection(*it));
            dir_.forget(it->passId);
            it = passes.erase(it);
        } else ++it;
    }

    Pass* match = nullptr;
    for (Pass& q : passes)
        if ((p.text == q.text || p.text == q.lastSentText) && (!match || q.lastSeenMs > match->lastSeenMs)) match = &q;

    // Some plates (tilted, dirty, a taxi's letter) are misread in many places again and again, so
    // the place comes before the likeness to a car seen earlier. Even before the same text, when
    // that was read some time ago: a car that comes back must not be split over two passes, or a
    // misread that opened its new row would stay there uncorrected.
    bool stray = false;
    if (alone && cfg_.passPlateDigitDiffs > 0)
        if (Pass* q = stillThere(passes, p, nowMs);
            q && q != match && (!match || nowMs - match->lastSeenMs > kNotInViewMs)) {
            const int same = sameCharacters(p.text, q->text);
            // A clear, clearly different text that comes back is another car after all.
            const bool other = same < 6 && p.confidence >= 0.97f && q->texts.count(p.text) > 0;
            if (same >= 4 && !other) {
                match = q;
                stray = q->sightings > 2 &&
                        !sameVehicleText(q->text, p.text, cfg_.passPlateSimilarity, cfg_.passPlateDigitDiffs);
                if (stray)
                    LOGI() << "DetectionWorker[" << gate << "]: '" << p.text << "' joined to the pass of '"
                           << q->text << "' (still there)";
            }
        }

    if (!match) {
        double bestSim = -1.0;
        for (Pass& q : passes) {
            if (nowMs - q.lastSeenMs > variantGap || !variantFits(q, p, nowMs)) continue;
            // Against what was sent as well: one far-off misread must not lose the pass.
            for (const std::string* known : { &q.text, &q.lastSentText })
                if (sameVehicleText(*known, p.text, cfg_.passPlateSimilarity, cfg_.passPlateDigitDiffs))
                    if (const double sim = jaroWinklerDistance(*known, p.text); sim > bestSim) {
                        bestSim = sim; match = &q;
                    }
        }
    }
    bool sure = true;                       // the box may vouch for the next read, see stillThere()
    if (!match && alone && (match = continuedPass(passes, p, nowMs))) {
        // Keep an established pass's own text, so a second read of the new text is not taken for
        // the same car as well.
        stray = match->sightings > 2;
        match->strayJoined = match->strayJoined || stray;
        sure = !stray;
        LOGI() << "DetectionWorker[" << gate << "]: '" << p.text << "' joined to the pass of '"
               << match->text << "' (same place, size " << std::lround(match->lastSize) << " -> "
               << std::lround(plateSize(p)) << ")";
    }
    if (!match && alone && holdWeakRead(passes, p, nowMs)) {
        LOGI() << "DetectionWorker[" << gate << "]: weak read '" << p.text << "' (" << p.confidence
               << ") in place of a known car ignored unless it is read again";
        return nullptr;
    }
    if (!match) {
        passes.emplace_back();
        match = &passes.back();
        match->passId = generateUuidV4();
    }
    if (!stray) match->text = p.text;
    match->lastSeenMs = nowMs;
    match->lastSize   = plateSize(p);
    match->lastCenter = p.box.center;
    if (sure) match->setBox(p, match->lastSize, nowMs);
    match->count(p.text);
    if (match->lastFrame != framesProcessed_) { match->lastFrame = framesProcessed_; ++match->sightings; }
    return match;
}

void DetectionWorker::releasePending(Pass& pass, int direction) {
    pass.pendingItem.plate.direction = direction;
    pass.pendingEarly = false;
    pass.emittedEarly = true;
    pass.lastSentDir  = direction;
    pass.lastSentText = pass.pendingItem.plate.text;
    emitPlate(pass, std::move(pass.pendingItem), pass.uncertain());
    pass.pendingItem = PlateItem{};
}

// Feed one sighting to the pass's own size history and log the enter/exit when it is decided.
void DetectionWorker::updateDirection(const std::string& gate, Pass& pass, const PlateResult& p, long long nowMs) {
    const double size = plateSize(p);
    if (size <= 0.0) return;
    const int event = dir_.update(pass.passId, size, p.box.center.y, nowMs);
    if (event == DirectionEstimator::Unknown) return;   // non-Unknown on announce/correction

    // Per-camera polarity: does a plate approaching the camera mean ENTER? (Entry_Exit=0)
    const bool approachEnter = cfg_.approachingIsEnter ? cfg_.approachingIsEnter(gate) : true;
    const bool approaching   = event == DirectionEstimator::Approaching;
    const int  direction     = approaching == approachEnter ? 1 : 2;   // 1 enter, 2 exit
    // Label a first announce vs a later CORRECTION/flip, and include the evidence that drove
    // it (plate size, sightings, whether the trend is locked) so a wrong one is debuggable.
    const bool  isFlip = pass.loggedDir != 0 && pass.loggedDir != direction;
    const char* kind   = pass.loggedDir == 0 ? "announce" : (isFlip ? "CORRECTION(flip)" : "reaffirm");
    pass.loggedDir = direction;
    const int  sightings = dir_.sightingCount(pass.passId);
    const bool locked    = dir_.isLocked(pass.passId);
    LOGI() << "DetectionWorker[" << gate << "]: " << p.text << " " << kind << " "
           << (approaching ? "approaching" : "receding")
           << " -> " << (direction == 1 ? "ENTER" : "EXIT")
           << " size=" << (long)std::lround(size)
           << " sightings=" << sightings
           << " locked=" << (locked ? 1 : 0)
           << " (Entry_Exit polarity approach=" << (approachEnter ? "enter" : "exit") << ")";
    // Publish a diagnostic ONLY on a real direction flip (a corrected enter/exit) — the
    // notable case worth surfacing in the panel. Best-effort (messages.module_diag).
    if (diag_ && isFlip) {
        nlohmann::json j = {
            {"kind", "direction"}, {"event", "flip"},
            {"gate", gate}, {"plate", p.text},
            {"direction", direction == 1 ? "ENTER" : "EXIT"},
            {"trend", approaching ? "approaching" : "receding"},
            {"size", (long)std::lround(size)},
            {"sightings", sightings}, {"locked", locked},
            {"message", p.text + std::string(" جهت اصلاح شد -> ") + (direction == 1 ? "ENTER" : "EXIT")},
        };
        if (p.trackId >= 0) j["track_id"] = std::to_string(p.trackId);
        diag_(j.dump());
    }
}

// Update a row that keeps its text: its direction or the "uncertain" mark changed.
void DetectionWorker::correctRow(Pass& pass, PlateItem&& corr, bool uncertain) {
    corr.plate           = pass.lastSent;
    corr.plate.votes     = pass.reads;
    corr.plate.direction = std::max(0, pass.lastSentDir);
    corr.forceSend       = true;
    emitPlate(pass, std::move(corr), uncertain);
}

void DetectionWorker::settleGone(const std::string& gate, long long nowMs) {
    constexpr long long kGoneMs = 3000;
    for (Pass& q : passes_[gate]) {
        if (q.fewReads.image.empty() || nowMs - q.lastSeenMs < kGoneMs) continue;
        if (q.emittedEarly && q.uncertain(true)) correctRow(q, std::move(q.fewReads), true);
        q.fewReads = PlateItem{};
    }
}

void DetectionWorker::emitPlate(Pass& pass, PlateItem&& out, bool uncertain) {
    out.plate.uncertain = uncertain;
    pass.lastSent = out.plate;
    ++platesEmitted_;
    if (sink_) sink_(std::move(out));
}

void DetectionWorker::process(FrameItem& item) {
    ++framesProcessed_;
    if (item.image.empty()) return;

    // Periodic throughput so it's clear frames are reaching the queue (every 100 frames).
    if (framesProcessed_ % 100 == 0)
        LOGI() << "DetectionWorker: processed " << framesProcessed_ << " frames, "
               << platesEmitted_ << " plates so far";

    // Per-frame collaborators (recording, live view) see the frame first. Guard each so a
    // misbehaving observer can't take down the worker, and log it.
    for (auto& obs : observers_) {
        try { obs(item); }
        catch (const std::exception& e) { LOGE() << "DetectionWorker: frame observer threw: " << e.what(); }
        catch (...)                     { LOGE() << "DetectionWorker: frame observer threw (unknown)"; }
    }

    // Detect + OCR once; we reuse the results for both the debug preview and the sink.
    std::vector<PlateResult> results;
    try {
        results = recognizer_.recognize(item.image, item.gate, item.timestamp);
    } catch (const std::exception& e) {
        LOGE() << "DetectionWorker[" << item.gate << "]: recognition error: " << e.what();
    } catch (...) {
        LOGE() << "DetectionWorker[" << item.gate << "]: recognition error (unknown)";
    }

    // Hand the newest annotations to the live stream (drawn onto the continuously-fed live frames
    // by LiveOverlay::draw). Done for EVERY frame, independent of show_live, so the dashboard live
    // view shows vehicle boxes / plate boxes / count - not just the local preview window.
    const std::vector<VehicleAnnotation> vehicles = recognizer_.lastVehicles();
    const int vehicleCount = recognizer_.totalVehicleCount();
    if (overlay_) {
        std::vector<LiveOverlay::Plate> plates;
        plates.reserve(results.size());
        for (const PlateResult& r : results) plates.push_back({ r.box, r.text, r.plateImage });
        overlay_->publish(item.gate, vehicles, std::move(plates), vehicleCount);
    }
    LOGD() << "DetectionWorker[" << item.gate << "]: vehicles=" << vehicles.size()
           << " plates=" << results.size() << " count=" << vehicleCount;

    // Debug preview (original 'show_live'): draw the recognition polygon, each plate box and its
    // text on a copy of the frame, then display it in a per-gate window.
    if (cfg_.showLive) {
        try {
            cv::Mat canvas = item.image.clone();
            if (roiPolygon_) {
                std::vector<cv::Point> poly = roiPolygon_(item.gate, item.image.cols, item.image.rows);
                if (poly.size() >= 3)
                    cv::polylines(canvas, poly, true, cv::Scalar(255, 0, 0), 2);
            }

            // Vehicle-detection overlay: box every detected vehicle (cyan), label its track id,
            // show a thumbnail of the largest vehicle crop (top-right), and a running count.
            const cv::Rect frameRect(0, 0, canvas.cols, canvas.rows);
            const cv::Rect* biggest = nullptr;
            for (const VehicleAnnotation& v : vehicles) {
                cv::Rect b = v.box & frameRect;
                if (b.width < 2 || b.height < 2) continue;
                cv::rectangle(canvas, b, cv::Scalar(255, 200, 0), 2);   // cyan-ish vehicle box
                if (v.trackId >= 0) {
                    const std::string id = "#" + std::to_string(v.trackId);
                    cv::putText(canvas, id, {b.x, std::max(0, b.y) + 18},
                                cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(0, 0, 0), 4);
                    cv::putText(canvas, id, {b.x, std::max(0, b.y) + 18},
                                cv::FONT_HERSHEY_SIMPLEX, 0.6, cv::Scalar(255, 200, 0), 2);
                }
                if (!biggest || b.area() > biggest->area()) biggest = &v.box;
            }

            for (const PlateResult& r : results) {
                cv::Point2f pts[4]; r.box.points(pts);
                for (int i = 0; i < 4; ++i) cv::line(canvas, pts[i], pts[(i + 1) % 4], cv::Scalar(0, 255, 0), 2);
                cv::Point org(static_cast<int>(r.box.center.x - r.box.size.width / 2),
                              static_cast<int>(r.box.center.y - r.box.size.height / 2) - 6);
                cv::putText(canvas, r.text, org, cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 0, 0), 4);
                cv::putText(canvas, r.text, org, cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 255, 255), 2);
            }

            // Cropped-vehicle thumbnail (largest vehicle) pinned to the top-right corner.
            if (biggest) {
                cv::Rect b = *biggest & frameRect;
                if (b.width >= 2 && b.height >= 2) {
                    const int tw = 220;
                    const int th = std::max(1, b.height * tw / std::max(1, b.width));
                    cv::Mat thumb; cv::resize(canvas(b), thumb, cv::Size(tw, th));
                    cv::Rect dst(canvas.cols - tw - 10, 10, tw, th);
                    dst &= frameRect;
                    if (dst.width == tw && dst.height == th) {
                        thumb.copyTo(canvas(dst));
                        cv::rectangle(canvas, dst, cv::Scalar(255, 200, 0), 2);
                    }
                }
            }

            // Live vehicle count (top-left). totalVehicleCount() is -1 outside vehicle mode.

            if (vehicleCount >= 0) {
                const std::string label = "Vehicles: " + std::to_string(vehicleCount);
                cv::putText(canvas, label, {12, 30}, cv::FONT_HERSHEY_SIMPLEX, 0.9, cv::Scalar(0, 0, 0), 5);
                cv::putText(canvas, label, {12, 30}, cv::FONT_HERSHEY_SIMPLEX, 0.9, cv::Scalar(0, 255, 0), 2);
            }

            cv::Mat view = canvas;
            if (cfg_.liveScale > 1) cv::resize(canvas, view, canvas.size() / cfg_.liveScale);
            const std::string win = item.gate.empty() ? "live" : item.gate;
            cv::namedWindow(win, cv::WINDOW_NORMAL);   // resizable window, as in the original
            cv::imshow(win, view);
            cv::waitKey(1);
        } catch (const cv::Exception& e) { LOGW() << "DetectionWorker: show_live draw failed: " << e.what(); }
    }

    // Build the evidence/full image once for this frame: stamp the PC date/time (top-left) and
    // draw the detected plate boxes + text, so the operator's evidence frame shows what was read
    // and when. Shared by all plates kept from this frame. Toggle with 'evidence_overlay'.
    cv::Mat evidence = item.evidenceImage.empty() ? item.image : item.evidenceImage;
    if (cfg_.annotateEvidence && !results.empty() && !evidence.empty()) {
        cv::Mat canvas = evidence.clone();
        for (const PlateResult& r : results) {
            cv::Point2f pts[4]; r.box.points(pts);
            for (int i = 0; i < 4; ++i)
                cv::line(canvas, pts[i], pts[(i + 1) % 4], cv::Scalar(0, 255, 0), 2);
            cv::Point org(static_cast<int>(r.box.center.x - r.box.size.width / 2),
                          static_cast<int>(r.box.center.y - r.box.size.height / 2) - 6);
            cv::putText(canvas, r.text, org, cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 0, 0), 4);
            cv::putText(canvas, r.text, org, cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 255, 255), 2);
        }
        // PC date/time, top-left (white with a black outline), sized to the frame width.
        const std::string ts = formatLocalTime("%Y-%m-%d %H:%M:%S");
        const double tscale = std::max(1.0, canvas.cols / 1200.0);
        const int    tth    = std::max(2, (int)std::lround(tscale * 2));
        const int    tY     = (int)std::lround(tscale * 28);
        cv::putText(canvas, ts, {12, tY}, cv::FONT_HERSHEY_SIMPLEX, tscale, cv::Scalar(0, 0, 0), tth * 2);
        cv::putText(canvas, ts, {12, tY}, cv::FONT_HERSHEY_SIMPLEX, tscale, cv::Scalar(255, 255, 255), tth);

        // Inset each plate's cropped picture as a zoomed thumbnail down the top-right, so the
        // evidence frame shows a readable close-up of the plate, not just the box.
        int insetY = 12;
        const int insetH = 70, margin = 12;
        for (const PlateResult& r : results) {
            if (r.plateImage.empty() || insetY + insetH + 4 >= canvas.rows) continue;
            cv::Mat thumb = r.plateImage;
            if (thumb.channels() == 1) cv::cvtColor(thumb, thumb, cv::COLOR_GRAY2BGR);
            const int w = std::max(1, (int)std::lround(thumb.cols * (double)insetH / thumb.rows));
            cv::Mat resized; cv::resize(thumb, resized, cv::Size(w, insetH));
            const int x = std::max(0, canvas.cols - w - margin);
            cv::Rect dst(x, insetY, std::min(w, canvas.cols - x), insetH);
            resized(cv::Rect(0, 0, dst.width, dst.height)).copyTo(canvas(dst));
            cv::rectangle(canvas, dst, cv::Scalar(0, 255, 255), 2);
            insetY += insetH + 8;
        }
        evidence = canvas;
        LOGI() << "DetectionWorker[" << item.gate << "]: evidence annotated time='" << ts
               << "' plate_boxes=" << results.size();
    }

    // Assign every trusted read to its vehicle pass, then infer enter/exit from how that pass's
    // plate size changes across sightings (low, plate-facing camera). One sighting per pass and
    // frame: the largest box, when the same plate was found twice.
    const long long nowMs = cfg_.clockMs ? cfg_.clockMs() : nowSteadyMs();
    settleGone(item.gate, nowMs);
    std::vector<Pass*> passOf(results.size(), nullptr);
    std::map<Pass*, const PlateResult*> largest;
    const bool alone = std::count_if(results.begin(), results.end(),
                                     [this](const PlateResult& r) { return trusted(r); }) == 1;
    for (std::size_t i = 0; i < results.size(); ++i) {
        PlateResult& r = results[i];
        r.timestamp = nowMs;                          // the processor's gaps are in milliseconds
        if (!trusted(r)) {
            if (Pass* q = stillThere(passes_[item.gate], r, nowMs)) q->setBox(r, plateSize(r), nowMs);
            continue;
        }
        passOf[i] = passFor(item.gate, r, nowMs, alone);
        LOGI() << "DetectionWorker[" << item.gate << "]: read '" << r.text << "' (" << r.confidence << ") t="
               << nowMs << " at " << std::lround(r.box.center.x) << "," << std::lround(r.box.center.y)
               << " size " << std::lround(plateSize(r)) << " pass "
               << (passOf[i] ? passOf[i]->passId.substr(0, 6) : std::string("-"));
        if (!passOf[i]) continue;
        r.passId = passOf[i]->passId;                 // the vote follows the pass
        const PlateResult*& best = largest[passOf[i]];
        if (!best || r.box.size.area() > best->box.size.area()) best = &r;
    }
    if (cfg_.directionEnable)
        for (auto& [pass, read] : largest) updateDirection(item.gate, *pass, *read, nowMs);

    // Another vehicle is in view and a held one is not: record the held one now, because it may
    // never be seen again.
    if (!largest.empty())
        for (Pass& q : passes_[item.gate])
            if (q.pendingEarly && q.lastFrame != framesProcessed_)
                releasePending(q, physicalDirection(q));

    // Early-announce + correction, correlated by the pass id:
    //   * FIRST kept read of a pass -> emit immediately so the owner is announced ASAP;
    //     direction is the best physical trend so far (often 0/unknown yet).
    //   * direction settled/changed, or the vote corrected the text -> emit a CORRECTION (same
    //     passId, forceSend to bypass the cooldown); the backend updates the SAME row.
    //   * otherwise -> nothing to send.
    // A pass seen too few times never commits a direction, so it stays 0/unknown and the backend
    // records it as «نامشخص» (not a wrong exit). The module sends the PHYSICAL trend only; the
    // backend applies per-camera Entry/Exit polarity.
    for (std::size_t i = 0; i < results.size(); ++i) {
        if (!passOf[i]) continue;                     // partial/garbage read
        Pass& pass = *passOf[i];
        PlateResult& p = results[i];
        std::optional<PlateResult> kept =
            processor_ ? processor_(std::move(p))
                       : std::optional<PlateResult>(std::move(p));
        const int phys = cfg_.directionEnable ? physicalDirection(pass) : 0;
        pass.fewReads = PlateItem{};
        if (pass.reads <= 2 && pass.agreeing < 2) {
            pass.fewReads.image     = evidence;
            pass.fewReads.gate      = item.gate;
            pass.fewReads.timestamp = item.timestamp;
        }

        // A held first announce goes out once the direction settles or the hold window elapses.
        if (pass.pendingEarly) {
            if (phys != 0 || pass.sightings - pass.pendingSince >= cfg_.direction.announceHoldSightings)
                releasePending(pass, phys);
            else if (!kept) continue;
        }

        if (!kept) {
            // The processor dropped this read as a repeat. That is exactly the frame on which an
            // already announced pass tends to get its settled direction, so correct the row here.
            // The text is the one already sent, not this frame's raw (possibly wrong) read.
            const bool turned = phys != 0 && phys != pass.lastSentDir;
            if (pass.emittedEarly && (turned || pass.uncertain() != pass.lastSent.uncertain)) {
                PlateItem corr;
                corr.image           = evidence;
                corr.gate            = item.gate;
                corr.timestamp       = item.timestamp;
                if (turned) pass.lastSentDir = phys;
                correctRow(pass, std::move(corr), pass.uncertain());
            }
            continue;
        }

        PlateItem out;
        // Detection ran on item.image (mono in a pair); the evidence/full_image is the RGB
        // companion frame when present, else the same detection frame (single camera).
        out.image     = evidence;
        out.plate     = std::move(*kept);
        out.gate      = item.gate;
        out.timestamp = item.timestamp;
        out.plate.passId = pass.passId;

        if (!pass.emittedEarly) {
            const int hold = cfg_.directionEnable ? cfg_.direction.announceHoldSightings : 0;
            if (hold > 0 && phys == 0) {
                // Hold the first announce for the direction to settle; a later text correction
                // while held just replaces the stash.
                if (!pass.pendingEarly) pass.pendingSince = pass.sightings;
                pass.pendingEarly = true;
                pass.pendingItem  = std::move(out);
                continue;
            }
            out.plate.direction = phys;
            pass.emittedEarly = true;
            pass.lastSentDir  = phys;
            pass.lastSentText = out.plate.text;
            emitPlate(pass, std::move(out), pass.uncertain());
        } else if ((phys != 0 && phys != pass.lastSentDir) || out.plate.text != pass.lastSentText) {
            if (phys != 0) pass.lastSentDir = phys;
            out.plate.direction = std::max(0, pass.lastSentDir);
            out.forceSend     = true;                 // bypass the per-plate cooldown
            pass.lastSentText = out.plate.text;       // votes let the backend keep the best text
            emitPlate(pass, std::move(out), pass.uncertain());
        }
    }
}

} // namespace lpr
