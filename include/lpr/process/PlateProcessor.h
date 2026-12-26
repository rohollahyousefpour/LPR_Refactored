#pragma once
// PlateProcessor - the clean synthesis of the original plate-processing logic that was
// scattered across Managment_Cameras::process_recognized_plate, AlprPlate (per-track
// Jaro-Winkler dedup + majority vote + send-once) and the newer PlateProcessor.h
// (format validation + accuracy-weighted consensus). It is the real implementation of
// the DetectionWorker's *processor seam*: detected plates are fed in, and it returns the
// plate that should actually be SENT (the consensus reading), or nothing while it is
// still gathering evidence / has already sent / the read is invalid.
//
//   DetectionWorker --(PlateResult)--> PlateProcessor.process() --(consensus)--> sink
//
// Wire it with:  worker.setPlateProcessor(plateProcessor.asProcessor());
// (PlateProcessor must outlive the worker.)
#include "lpr/detect/PlateResult.h"

#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lpr {

// Structural validity test for a plate string. Returns true if the string is a plausible
// plate. The default is checkPlate8 (a faithful port of the original Alpr::check_plate:
// 8 chars, positions 0-1 digits, position 2 NOT a digit, positions 3-7 digits).
using PlateValidator = std::function<bool(const std::string&)>;
bool checkPlate8(const std::string& s);

// Same plate despite OCR noise? Same length, and either at most `maxDigitDiffs` digit
// misreads with the letter intact (22b21957 / 32b31957), or the same last five digits with
// the letter and at most one leading digit misread (43m55372 / 33h55372).
bool samePlateDespiteOcrNoise(const std::string& a, const std::string& b, int maxDigitDiffs);

// The one test for "two reads of the same vehicle", shared by the vote and the pass logic. Two
// complete plates are compared by the structure rule above: Jaro-Winkler rewards the common
// prefix and scores different cars like 66q83982 / 66q89762 at 0.90. Jaro-Winkler decides only
// for other texts, or when maxDigitDiffs is 0.
bool sameVehicleText(const std::string& a, const std::string& b, double similarity, int maxDigitDiffs);

struct PlateProcessorConfig {
    PlateValidator validator = &checkPlate8;  // set to nullptr to accept any non-empty text
    double similarityThreshold = 0.90;        // Jaro-Winkler clustering (AlprPlate used 0.9)
    float  minConfidence       = 0.0f;        // ignore OCR reads weaker than this
    bool   emitOnce            = true;        // emit each car-pass exactly once
    long   trackTtlMs          = 5000;        // evict clusters idle longer than this (0 = never)
    long   passGapMs           = 1500;        // a gap longer than this ends a car's "pass"; a
                                              // later similar read starts a NEW pass (re-sends),
                                              // and a new car can't be absorbed into an old pass
    // Plate-structure merge: two reads of the SAME length whose (single) LETTER
    // slot matches and which differ in at most this many DIGIT positions are the
    // same plate despite OCR noise (e.g. 22b21957 vs 32b31957). Catches digit
    // misreads a Jaro threshold rejects, WITHOUT merging a clearly different number.
    // 0 disables the rule (Jaro-only clustering). See sameVehicleText().
    int    maxPlateCharDiffs   = 2;

    // Below this many reads, a pass EMITS its best single read (confidence first, then
    // size) rather than the summed-weight consensus — so a transient 2-frame misread
    // can't briefly override a clear high-confidence read and be sent first.
    // Once the vote reaches this many frames, the weighted consensus is trusted.
    int    minConsensusVotes   = 3;
    // Optional: publish a diagnostic JSON (to messages.module_diag) when the
    // accuracy-weighted consensus OVERRODE the single highest-confidence read —
    // the notable "the vote saved us from a misread" case. Best-effort.
    std::function<void(std::string)> diag;
};

class PlateProcessor {
public:
    explicit PlateProcessor(PlateProcessorConfig cfg);
    PlateProcessor() : PlateProcessor(PlateProcessorConfig{}) {}   // default config

    // Feed one recognized plate. Returns the consensus plate to send, or nullopt if the
    // track is still gathering votes, the read is invalid/too weak/an outlier, or the
    // track was already sent with the same consensus. The returned plate keeps the best
    // (highest-confidence) sample's image/box, but its `text` is the weighted consensus.
    std::optional<PlateResult> process(PlateResult plate);

    // Adapter for DetectionWorker::setPlateProcessor.
    std::function<std::optional<PlateResult>(PlateResult&&)> asProcessor();

    // Would process() count this read at all (non-empty, confident enough, valid format)?
    // DetectionWorker uses it to keep partial/garbage reads out of the direction decision.
    bool accepts(const PlateResult& plate) const;

    std::size_t trackedCount() const { return tracks_.size(); }
    void clear() { tracks_.clear(); untrackedCounter_ = 0; }

    // Live-update the tuning knobs (from a settings save) without a rebuild. Copies
    // only the POD fields — validator and diag (std::function) are left as constructed
    // so a concurrent process() on the worker thread can't read a half-assigned
    // function pointer; the scalar fields tear-read atomically, so a momentary mix is
    // harmless (self-corrects on the next read).
    void setConfig(const PlateProcessorConfig& c) {
        cfg_.similarityThreshold = c.similarityThreshold;
        cfg_.minConfidence       = c.minConfidence;
        cfg_.trackTtlMs          = c.trackTtlMs;
        cfg_.passGapMs           = c.passGapMs;
        cfg_.maxPlateCharDiffs   = c.maxPlateCharDiffs;
        cfg_.minConsensusVotes   = c.minConsensusVotes;
    }

private:
    struct Track {
        // (text, weight) where weight = confidence × plate-size — larger/closer plates
        // (higher-resolution, more reliable OCR) count more toward the consensus vote.
        std::vector<std::pair<std::string, double>> reads;
        std::string consensus;
        std::string lastSent;
        bool        sent = false;
        long long   lastUpdateMs = 0;
        PlateResult best;            // LARGEST (closest) plate sample — text fallback
        double      bestSize = 0.0;  // area of `best`'s plate box, for the largest-plate pick
        std::string clearestText;    // text of the clearest single read (see clarity())
        double      clearest = -1.0;
        // Largest-crop sample PER distinct read text, so the emitted row's image is the
        // best frame of the text the VOTE actually chose (not merely the biggest crop,
        // whose OCR may disagree with the consensus) — keeps plate_number and image aligned.
        std::unordered_map<std::string, PlateResult> bestByText;
        std::unordered_map<std::string, double>      sizeByText;
        std::string passId;          // stable per-pass UUID: lets the backend correlate the first
                                     // emit and every later consensus re-send to the SAME row,
                                     // even for UNTRACKED plates (no ByteTrack id) — so refining
                                     // the vote updates the passage instead of duplicating it.
    };

    std::string resolveKey(const PlateResult& p, long long nowMs);
    void        evictStale(long long nowMs);
    static std::string weightedConsensus(const std::vector<std::pair<std::string, double>>& reads);

    PlateProcessorConfig cfg_;
    std::unordered_map<std::string, Track> tracks_;
    unsigned long untrackedCounter_ = 0;
};

} // namespace lpr
