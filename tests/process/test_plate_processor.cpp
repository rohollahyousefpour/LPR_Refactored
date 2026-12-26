#include "lpr/process/PlateProcessor.h"
#include "../lpr_check.hpp"

#include <iostream>

using namespace lpr;

static PlateResult mk(const std::string& text, float conf, int trackId, const std::string& gate = "g1") {
    PlateResult p;
    p.text = text; p.confidence = conf; p.trackId = trackId; p.gate = gate; p.timestamp = 1000;
    return p;
}

int main() {
    // checkPlate8 (port of Alpr::check_plate): DD X DDDDD.
    LPR_CHECK(checkPlate8("12A34567"));
    LPR_CHECK(!checkPlate8("123A4567"));   // [2] is a digit -> invalid
    LPR_CHECK(!checkPlate8("ABC123"));     // wrong length / not all digits
    LPR_CHECK(!checkPlate8("1234567"));    // 7 chars

    // Same plate despite OCR noise.
    LPR_CHECK(samePlateDespiteOcrNoise("22b21957", "32b31957", 2));    // two digit misreads
    LPR_CHECK(!samePlateDespiteOcrNoise("11a22233", "11a22000", 2));   // three -> another plate
    LPR_CHECK(samePlateDespiteOcrNoise("65m77594", "55h77594", 2));    // letter + one digit, same tail
    LPR_CHECK(!samePlateDespiteOcrNoise("65m77594", "55h77595", 2));   // letter, tail differs too
    LPR_CHECK(!samePlateDespiteOcrNoise("65m77594", "77594", 2));      // partial read

    LPR_CHECK(!sameVehicleText("77k84093", "77k80873", 0.90, 2));      // common prefix, another car
    LPR_CHECK(sameVehicleText("ABC1234", "ABC1235", 0.90, 2));         // not a full plate -> Jaro

    PlateProcessorConfig cfg;
    PlateProcessor proc(cfg);

    // --- Untracked (plate-only) path: the first read emits, repeats are dropped. ---
    // NOTE: all process() calls are real statements (never inside a check), so they run
    // even under NDEBUG where the checks themselves would be macro-expanded conditionals.
    auto r1 = proc.process(mk("12A34567", 0.80f, -1));
    LPR_CHECK(r1.has_value() && r1->text == "12A34567");

    auto r2 = proc.process(mk("12A34567", 0.85f, -1));    // same text -> not re-sent
    LPR_CHECK(!r2.has_value());

    auto r4 = proc.process(mk("99Z99999", 0.99f, -1));    // another plate -> emits
    LPR_CHECK(r4.has_value());

    auto r5 = proc.process(mk("ABC123", 0.99f, -1));      // invalid format -> dropped
    LPR_CHECK(!r5.has_value());
    LPR_CHECK(!proc.accepts(mk("ABC123", 0.99f, -1)));
    LPR_CHECK(proc.accepts(mk("12A34567", 0.80f, -1)));

    // Accuracy-weighted consensus: two reads of "11B22233" outweigh one near-dup misread.
    PlateProcessor proc2(cfg);
    auto a1 = proc2.process(mk("11B22233", 0.60f, -1));
    LPR_CHECK(a1.has_value() && a1->text == "11B22233");
    auto a2 = proc2.process(mk("11B22233", 0.60f, -1));   // w=1.2
    LPR_CHECK(!a2.has_value());
    auto a3 = proc2.process(mk("11B22238", 0.95f, -1));   // clustered (Jaro>=0.9), w=0.95 < 1.2
    LPR_CHECK(!a3.has_value());                           // consensus unchanged -> no re-emit

    // --- Tracked path: first read emits immediately (a short pass is never dropped),
    // and the pass RE-EMITS whenever the accuracy-weighted consensus later CHANGES — so a
    // wrong early read is corrected to the majority plate. The backend correlates by
    // track_id and updates the SAME row in place, so a changed re-send is a correction,
    // not a duplicate. ---
    PlateProcessor proct(cfg);
    auto t1 = proct.process(mk("34Q27000", 0.60f, 7));    // early (wrong) read -> emit immediately
    LPR_CHECK(t1.has_value() && t1->trackId == 7 && t1->text == "34Q27000");
    auto t2 = proct.process(mk("47Q27000", 0.95f, 7));    // stronger correct read flips the vote -> RE-EMIT (correction)
    LPR_CHECK(t2.has_value() && t2->text == "47Q27000");
    auto t3 = proct.process(mk("47Q27000", 0.90f, 7));    // consensus unchanged -> suppressed
    LPR_CHECK(!t3.has_value());
    auto t4 = proct.process(mk("88Q91346", 0.95f, 9));    // a DIFFERENT vehicle -> emits once
    LPR_CHECK(t4.has_value() && t4->trackId == 9);
    // The tracker may hand a car's id on to the car behind it: a different plate is still a
    // different vehicle, with its own vote and passId.
    auto t5 = proct.process(mk("15B63852", 0.95f, 9));
    LPR_CHECK(t5.has_value() && t5->text == "15B63852" && t5->votes == 1);
    LPR_CHECK(t4 && t5 && t5->passId != t4->passId);

    // Permissive validator accepts anything non-empty.
    PlateProcessorConfig open; open.validator = nullptr;
    PlateProcessor proc3(open);
    auto b1 = proc3.process(mk("ABC123", 0.5f, 42));
    LPR_CHECK(b1.has_value() && b1->text == "ABC123");

    // asProcessor() binds to the DetectionWorker seam.
    PlateProcessor proc4(open);
    auto fn = proc4.asProcessor();
    auto c1 = fn(mk("XYZ789", 0.7f, 1));
    LPR_CHECK(c1.has_value() && c1->text == "XYZ789");

    // --- NEW capture-all behaviour (send-once-per-pass, best read). ---
    {
        PlateProcessorConfig dc;            // passGapMs=1500, checkPlate8
        PlateProcessor pp(dc);
        auto mkT = [](const std::string& t, float c, long ms) {
            PlateResult p; p.text=t; p.confidence=c; p.trackId=-1; p.gate="g1"; p.timestamp=ms; return p;
        };
        // A single-frame car is NEVER dropped: one read emits immediately.
        auto s1 = pp.process(mkT("12A34567", 0.80f, 1000));
        LPR_CHECK(s1.has_value() && s1->text == "12A34567");
        // Same car, OCR wobble: a much more confident read corrects the SAME pass...
        auto s2 = pp.process(mkT("12A34568", 0.99f, 1200));
        LPR_CHECK(s2.has_value() && s1 && s2->passId == s1->passId && s2->text == "12A34568");
        auto s3 = pp.process(mkT("12A34567", 0.99f, 1400));
        // ...until the majority of the votes says otherwise.
        LPR_CHECK(s3.has_value() && s1 && s3->passId == s1->passId && s3->text == "12A34567");
        // The SAME plate seen again after a gap is a NEW pass -> emits again (re-capture).
        auto s4 = pp.process(mkT("12A34567", 0.90f, 1400 + 2000));  // gap > passGapMs(1500)
        LPR_CHECK(s4.has_value() && s4->text == "12A34567");
    }
    {
        // Emitted text is always an ACTUAL read, never a synthesized blend (the 15v91611 bug):
        // a low-conf first read followed by a clustered variant still only ever emits a read string.
        PlateProcessorConfig dc; PlateProcessor pp(dc);
        PlateResult p; p.trackId=-1; p.gate="g2"; p.timestamp=5000;
        p.text="55C26487"; p.confidence=0.70f;
        auto e = pp.process(p);
        LPR_CHECK(e.has_value() && e->text == "55C26487");      // exactly what was read
    }

    auto sized = [](const std::string& t, float c, float w, float h, long long ms) {
        PlateResult p; p.text = t; p.confidence = c; p.trackId = -1; p.gate = "gs"; p.timestamp = ms;
        p.box = cv::RotatedRect(cv::Point2f(0.f, 0.f), cv::Size2f(w, h), 0.f);
        return p;
    };

    // A slightly LARGER but clearly less confident second read must not replace the first.
    {
        PlateProcessor pv{PlateProcessorConfig{}};
        LPR_CHECK(pv.process(sized("88n54914", 0.99997f, 188, 45, 1000)).has_value());
        LPR_CHECK(!pv.process(sized("83n54914", 0.896f, 185, 48, 1300)).has_value());
    }

    // Largest-plate weighting: a much bigger (closer) read outweighs two small/far ones of
    // similar confidence, and re-emits as a correction.
    {
        PlateProcessor pv{PlateProcessorConfig{}};
        LPR_CHECK(pv.process(sized("11A22233", 0.90f, 10, 10, 1000)).has_value());
        LPR_CHECK(!pv.process(sized("11A22233", 0.90f, 10, 10, 1100)).has_value());
        auto e = pv.process(sized("11A22238", 0.90f, 40, 40, 1200));
        LPR_CHECK(e.has_value() && e->text == "11A22238" && e->votes == 3);
    }

    // Plate-structure merge: OCR variants of ONE plate stay one pass (one passId); a number
    // that differs in 3 digits is a DIFFERENT plate.
    {
        PlateProcessor pv{PlateProcessorConfig{}};
        auto a = pv.process(sized("32b31957", 0.90f, 39, 18, 1000));
        auto b = pv.process(sized("22b21957", 0.99f, 64, 20, 1100));   // clearer -> correction
        LPR_CHECK(a.has_value() && b.has_value());
        if (a && b) { LPR_CHECK(b->text == "22b21957"); LPR_CHECK(a->passId == b->passId); }
        auto c = pv.process(sized("22b21000", 0.95f, 50, 20, 1200));
        LPR_CHECK(c.has_value() && a && c->passId != a->passId);
    }

    if (LPR_TEST_RESULT() == 0) std::cout << "plate_processor: OK\n";
    return LPR_TEST_RESULT();
}
