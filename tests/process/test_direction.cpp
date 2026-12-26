#include "lpr/process/DirectionEstimator.h"
#include "../lpr_check.hpp"

using lpr::DirectionEstimator;

int main() {
    DirectionEstimator::Config cfg; cfg.earlyGrowthRatio = 0;
    cfg.minSightings = 3; cfg.minGrowthRatio = 1.15; cfg.window = 1;
    cfg.trackGapMs = 3000; cfg.cooldownMs = 8000;
    cfg.confirmSightings = 3;   // most cases: finalize as soon as the trend is clear

    // Approaching plate (sizes grow) -> ENTER, committed once size trend is clear.
    {
        DirectionEstimator d(cfg);
        LPR_CHECK(d.update("g:ABC", 30, 100, 1000) == DirectionEstimator::Unknown);  // 1 sighting
        LPR_CHECK(d.update("g:ABC", 34, 110, 1100) == DirectionEstimator::Unknown);  // 2 sightings
        const int dir = d.update("g:ABC", 46, 130, 1200);                            // 3rd: 46/30=1.53
        LPR_CHECK(dir == DirectionEstimator::Approaching);
        // Fires exactly ONCE: later sightings in the same pass return Unknown (no repeat event),
        // while current() still reports the standing decision.
        LPR_CHECK(d.update("g:ABC", 60, 150, 1300) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:ABC", 75, 160, 1400) == DirectionEstimator::Unknown);
        LPR_CHECK(d.current("g:ABC") == DirectionEstimator::Approaching);
    }

    // Still in view after the cooldown: a small reverse or a second approach is the same pass.
    // Only a plate that shrinks far below its largest size has really driven back out.
    {
        DirectionEstimator::Config cc = cfg; cc.cooldownMs = 1000; cc.trackGapMs = 100000;
        DirectionEstimator d(cc);
        d.update("g:RE", 100, 100, 1000);
        d.update("g:RE", 110, 110, 1100);
        LPR_CHECK(d.update("g:RE", 150, 130, 1200) == DirectionEstimator::Approaching); // first fire
        long long t = 3000;                                                            // cooldown over
        for (double size : {150., 145., 135., 125., 118., 116., 117., 130., 150., 170., 180.})
            LPR_CHECK(d.update("g:RE", size, 100, t += 200) == DirectionEstimator::Unknown);
        LPR_CHECK(d.current("g:RE") == DirectionEstimator::Approaching);
        for (double size : {160., 140., 120., 107.})
            LPR_CHECK(d.update("g:RE", size, 100, t += 200) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:RE", 100, 100, t += 200) == DirectionEstimator::Receding); // 100/180
    }

    // Unread for a while with an unchanged size (the car stands, nothing moves): the same pass.
    {
        DirectionEstimator d(cfg);
        d.update("g:WAIT", 100, 100, 1000);
        d.update("g:WAIT", 110, 100, 1300);
        LPR_CHECK(d.update("g:WAIT", 150, 100, 1600) == DirectionEstimator::Approaching);
        long long t = 21000;
        for (double size : {150., 140., 128., 125., 130., 150.})
            LPR_CHECK(d.update("g:WAIT", size, 100, t += 300) == DirectionEstimator::Unknown);
        LPR_CHECK(d.current("g:WAIT") == DirectionEstimator::Approaching);
    }

    // An exit that was a wrong first guess, or a car that rolled back and drives in after all, is
    // corrected once the plate has clearly grown again on two reads in a row.
    {
        DirectionEstimator d(cfg);
        d.update("g:WR", 100, 100, 1000);
        d.update("g:WR", 90, 100, 1100);
        LPR_CHECK(d.update("g:WR", 80, 100, 1200) == DirectionEstimator::Receding);
        LPR_CHECK(d.update("g:WR", 110, 100, 1300) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:WR", 85, 100, 1350) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:WR", 110, 100, 1400) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:WR", 112, 100, 1500) == DirectionEstimator::Approaching);
    }

    // Two reads leave the direction open. The same plate coming back later, first a little smaller,
    // is measured afresh and not taken for a car driving away.
    {
        DirectionEstimator d(cfg);
        d.update("g:BACK", 82, 100, 1000);
        d.update("g:BACK", 91, 100, 1300);
        LPR_CHECK(d.current("g:BACK") == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:BACK", 70, 100, 43000) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:BACK", 82, 100, 43300) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:BACK", 97, 100, 43600) == DirectionEstimator::Approaching);
    }

    // One read short of minSightings: only a clear change decides, and a later read may still
    // correct it. (The other cases here switch this off to test the normal rules alone.)
    {
        DirectionEstimator::Config ec;                       // the defaults: 3 reads, 1.30
        DirectionEstimator d(ec);
        d.update("in", 97, 100, 1000);
        LPR_CHECK(d.update("in", 140, 100, 1300) == DirectionEstimator::Approaching);
        d.update("out", 140, 100, 1000);
        LPR_CHECK(d.update("out", 97, 100, 1300) == DirectionEstimator::Receding);
        d.update("jitter", 101, 100, 1000);
        LPR_CHECK(d.update("jitter", 118, 100, 1300) == DirectionEstimator::Unknown);
        ec.minSightings = 5;                                 // stricter setting: not at 2 of 5
        DirectionEstimator strict(ec);
        strict.update("in", 97, 100, 1000);
        LPR_CHECK(strict.update("in", 140, 100, 1300) == DirectionEstimator::Unknown);
    }

    // Receding plate (sizes shrink) -> EXIT.
    {
        DirectionEstimator d(cfg);
        d.update("g:XYZ", 60, 150, 1000);
        d.update("g:XYZ", 50, 140, 1100);
        LPR_CHECK(d.update("g:XYZ", 40, 120, 1200) == DirectionEstimator::Receding);   // 40/60=0.67
    }

    // Sudden reversal: grows a bit then returns to start -> net flat -> stays Unknown (no false fire).
    {
        DirectionEstimator d(cfg);
        d.update("g:REV", 30, 100, 1000);
        d.update("g:REV", 33, 105, 1100);
        LPR_CHECK(d.update("g:REV", 30, 100, 1200) == DirectionEstimator::Unknown);   // 30/30=1.0
    }

    // Gap longer than trackGapMs starts a fresh pass (old history discarded).
    {
        DirectionEstimator d(cfg);
        d.update("g:GAP", 30, 100, 1000);
        d.update("g:GAP", 60, 100, 1100);
        // big gap -> reset; a single new sighting can't decide yet
        LPR_CHECK(d.update("g:GAP", 40, 100, 9000) == DirectionEstimator::Unknown);
    }

    // requireYAgree: growth says ENTER but plate moved UP -> vetoed to Unknown.
    {
        DirectionEstimator::Config yc = cfg; yc.requireYAgree = true; yc.minYShiftPx = 8;
        DirectionEstimator d(yc);
        d.update("g:Y", 30, 200, 1000);
        d.update("g:Y", 34, 190, 1100);
        LPR_CHECK(d.update("g:Y", 46, 180, 1200) == DirectionEstimator::Unknown);     // grew but moved up
    }

    // With the DEFAULT smoothing window (3), the decision must still land at min_sightings (3),
    // not later — the first/last windows are capped to half the history so they don't overlap.
    {
        DirectionEstimator::Config dc; dc.earlyGrowthRatio = 0;   // defaults: minSightings=3, window=3, growth=1.15
        DirectionEstimator d(dc);
        LPR_CHECK(d.update("g:DEF", 30, 100, 1000) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:DEF", 38, 110, 1100) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:DEF", 50, 120, 1200) == DirectionEstimator::Approaching); // 50/30=1.67
    }

    // ── Slow / stopping vehicle: size barely changes so the ratio never reaches
    // minGrowthRatio, but many consistent sightings + a small net delta still decide. ──
    {
        DirectionEstimator::Config sc = cfg;   // window=1, growth=1.15
        sc.trendMinSightings = 6; sc.minTrendDeltaPx = 5.0;
        // Slow approach: 50 -> 55 over 6 reads (ratio 1.10 < 1.15, net +5px).
        DirectionEstimator d(sc);
        LPR_CHECK(d.update("g:SLOW", 50, 100, 1000) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:SLOW", 51, 101, 1100) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:SLOW", 52, 102, 1200) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:SLOW", 53, 103, 1300) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:SLOW", 54, 104, 1400) == DirectionEstimator::Unknown);   // n=5, delta 4 < 5
        LPR_CHECK(d.update("g:SLOW", 55, 105, 1500) == DirectionEstimator::Approaching); // n=6, delta 5
    }
    {
        DirectionEstimator::Config sc = cfg;
        sc.trendMinSightings = 6; sc.minTrendDeltaPx = 5.0;
        // Slow recede: 56 -> 51 over 6 reads.
        DirectionEstimator d(sc);
        for (int i = 0; i < 5; ++i) d.update("g:SLOWR", 56 - i, 100, 1000 + i * 100);
        // 51/56 = 0.91 is still within exitPeakGuardRatio of the peak -> the exit waits...
        LPR_CHECK(d.update("g:SLOWR", 51, 100, 1500) == DirectionEstimator::Unknown);
        // ...until the plate has really shrunk below it (50/56 = 0.89).
        LPR_CHECK(d.update("g:SLOWR", 50, 100, 1600) == DirectionEstimator::Receding);
    }
    {
        DirectionEstimator::Config sc = cfg;
        sc.trendMinSightings = 6; sc.minTrendDeltaPx = 5.0;
        // Fully stopped: no size change at all -> stays Unknown (can't be inferred).
        DirectionEstimator d(sc);
        for (int i = 0; i < 8; ++i)
            LPR_CHECK(d.update("g:STOP", 50, 100, 1000 + i * 100) == DirectionEstimator::Unknown);
    }
    {
        DirectionEstimator::Config sc = cfg;
        sc.trendMinSightings = 6; sc.minTrendDeltaPx = 5.0;
        // Pause-in-view (symmetric hump): approaches then leaves the SAME way -> ~0 net
        // delta -> not mislabeled (stays Unknown).
        DirectionEstimator d(sc);
        int last = DirectionEstimator::Unknown;
        double seq[] = {50, 52, 54, 54, 52, 50};   // small swing, net 0, ratio stays < 1.15
        for (int i = 0; i < 6; ++i) last = d.update("g:HUMP", seq[i], 100, 1000 + i * 100);
        LPR_CHECK(last == DirectionEstimator::Unknown);
    }

    // ── Refine with MORE movement: an early guess is corrected as more sightings
    // accumulate, then finalized once confirmSightings reads confirm the trend. ──
    {
        DirectionEstimator::Config rc = cfg;
        rc.confirmSightings = 8; rc.trackGapMs = 100000; rc.cooldownMs = 100000;
        DirectionEstimator d(rc);
        // First few reads shrink -> an early Receding guess.
        d.update("g:REF", 60, 100, 1000);
        d.update("g:REF", 55, 100, 1100);
        LPR_CHECK(d.update("g:REF", 50, 100, 1200) == DirectionEstimator::Receding);
        LPR_CHECK(d.current("g:REF") == DirectionEstimator::Receding);
        // More movement reveals a net approach -> CORRECTION to Approaching (same pass,
        // not finalized yet because fewer than confirmSightings reads).
        d.update("g:REF", 60, 100, 1300);
        LPR_CHECK(d.update("g:REF", 70, 100, 1400) == DirectionEstimator::Approaching); // 70/60=1.17
        LPR_CHECK(d.current("g:REF") == DirectionEstimator::Approaching);
    }
    // Certainty by agreement: examines several images until the SAME direction comes out
    // on confirmAgreeing consecutive reads, then finalizes (not on a single decision).
    {
        DirectionEstimator::Config ac = cfg;
        ac.confirmSightings = 20; ac.confirmAgreeing = 3;   // certainty by agreement, not a fixed count
        ac.trackGapMs = 100000; ac.cooldownMs = 100000;
        DirectionEstimator d(ac);
        d.update("g:AG", 30, 100, 1000);
        d.update("g:AG", 40, 100, 1100);
        LPR_CHECK(d.update("g:AG", 55, 100, 1200) == DirectionEstimator::Approaching); // decide, streak=1
        LPR_CHECK(d.update("g:AG", 70, 100, 1300) == DirectionEstimator::Unknown);      // streak=2 (same dir)
        LPR_CHECK(d.update("g:AG", 85, 100, 1400) == DirectionEstimator::Unknown);      // streak=3 -> finalized
        LPR_CHECK(d.update("g:AG", 10, 100, 1500) == DirectionEstimator::Unknown);      // locked: reversal ignored
        LPR_CHECK(d.current("g:AG") == DirectionEstimator::Approaching);
    }
    // A flip before agreement resets the streak, so more images are examined.
    {
        DirectionEstimator::Config ac = cfg;
        ac.confirmSightings = 20; ac.confirmAgreeing = 3;
        ac.trackGapMs = 100000; ac.cooldownMs = 100000;
        DirectionEstimator d(ac);
        d.update("g:FLIP", 60, 100, 1000);
        d.update("g:FLIP", 55, 100, 1100);
        LPR_CHECK(d.update("g:FLIP", 50, 100, 1200) == DirectionEstimator::Receding);   // streak R=1
        LPR_CHECK(d.update("g:FLIP", 70, 100, 1300) == DirectionEstimator::Approaching);// flip -> streak A=1 (correction)
        // Not finalized yet (needs 3 agreeing); keeps examining and can still change.
        LPR_CHECK(d.current("g:FLIP") == DirectionEstimator::Approaching);
    }
    // Once finalized (>= confirmSightings), a late reversing frame can no longer flip it.
    {
        DirectionEstimator::Config rc = cfg;
        rc.confirmSightings = 4; rc.trackGapMs = 100000; rc.cooldownMs = 100000;
        DirectionEstimator d(rc);
        d.update("g:LOCK", 30, 100, 1000);
        d.update("g:LOCK", 40, 100, 1100);
        d.update("g:LOCK", 55, 100, 1200);                                   // Approaching (3 reads)
        LPR_CHECK(d.update("g:LOCK", 70, 100, 1300) == DirectionEstimator::Unknown); // 4th: same dir, now LOCKED
        // A later shrink is ignored — the pass is finalized.
        LPR_CHECK(d.update("g:LOCK", 20, 100, 1400) == DirectionEstimator::Unknown);
        LPR_CHECK(d.current("g:LOCK") == DirectionEstimator::Approaching);
    }

    // ── MANY frames (slow / stopping vehicle): the averaging window grows with the
    // frame count, so a long noisy pass is judged from a wide baseline and still gets
    // the right direction. 40-frame slow approach with per-frame box jitter. ──
    {
        DirectionEstimator::Config mc = cfg;
        mc.window = 3; mc.confirmSightings = 60; mc.confirmAgreeing = 3;
        mc.trackGapMs = 100000; mc.cooldownMs = 100000;
        DirectionEstimator d(mc);
        for (int i = 0; i < 40; ++i) {
            const double jitter = (i % 2 == 0) ? 2.0 : -2.0;              // box jitter each frame
            d.update("g:MANY", 100.0 + (double)i * 0.8 + jitter, 100, 1000 + i * 40);
        }
        LPR_CHECK(d.current("g:MANY") == DirectionEstimator::Approaching);
    }
    {
        DirectionEstimator::Config mc = cfg;
        mc.window = 3; mc.confirmSightings = 60; mc.confirmAgreeing = 3;
        mc.trackGapMs = 100000; mc.cooldownMs = 100000;
        DirectionEstimator d(mc);
        for (int i = 0; i < 40; ++i) {
            const double jitter = (i % 2 == 0) ? 2.0 : -2.0;
            d.update("g:MANYR", 140.0 - (double)i * 0.8 + jitter, 100, 1000 + i * 40);
        }
        LPR_CHECK(d.current("g:MANYR") == DirectionEstimator::Receding);
    }

    // ── Slow detection CADENCE (inter-sighting interval > trackGapMs): the pass must
    // NOT reset on every frame; it accumulates and still decides. ──
    {
        DirectionEstimator::Config cc = cfg;   // trackGapMs = 3000
        DirectionEstimator d(cc);
        LPR_CHECK(d.update("g:CAD", 30, 100, 1000) == DirectionEstimator::Unknown);      // t=1s
        LPR_CHECK(d.update("g:CAD", 40, 100, 5000) == DirectionEstimator::Unknown);      // t=5s (gap 4s > 3s)
        LPR_CHECK(d.update("g:CAD", 55, 100, 9000) == DirectionEstimator::Approaching);  // t=9s -> decides
    }
    // Burst cadence (two frames ~300 ms apart, then ~1.7 s of nothing): the pause between
    // bursts is shorter than trackGapMs, so it must not be taken for a new pass.
    {
        DirectionEstimator d{DirectionEstimator::Config{}};
        LPR_CHECK(d.update("g:BURST", 77, 100, 1300) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:BURST", 90, 100, 1600) == DirectionEstimator::Unknown);
        LPR_CHECK(d.update("g:BURST", 110, 100, 3300) == DirectionEstimator::Approaching);
        d.update("g:BURST", 131, 100, 3600);
        d.update("g:BURST", 144, 100, 5300);
        LPR_CHECK(d.sightingCount("g:BURST") == 5);
        d.forget("g:BURST");
        LPR_CHECK(d.current("g:BURST") == DirectionEstimator::Unknown);
    }
    // A genuinely large gap (beyond any cadence, > 4*trackGapMs) DOES start a fresh pass.
    {
        DirectionEstimator::Config cc = cfg;
        DirectionEstimator d(cc);
        d.update("g:CADR", 30, 100, 1000);
        d.update("g:CADR", 40, 100, 5000);
        d.update("g:CADR", 55, 100, 9000);        // decided + learned 4s cadence
        LPR_CHECK(d.update("g:CADR", 60, 100, 29000) == DirectionEstimator::Unknown);   // 20s gap -> new pass
    }

    // Peak-position fallback: with the first-vs-last ratio and the net-delta backstop
    // BOTH disabled, direction must still be decided from WHERE the largest (closest)
    // plate falls in the pass. A late peak -> approaching; an early peak -> receding.
    {
        DirectionEstimator::Config pc = cfg;
        pc.minGrowthRatio = 1000.0;     // ratio path can never trigger
        pc.trendMinSightings = 100000;  // net-delta path can never trigger
        pc.minSightings = 2;
        pc.confirmAgreeing = 1;         // commit as soon as the peak decides
        pc.peakMinSpread = 1.08; pc.peakBias = 0.15;

        // INTERIOR peak in the LATER part (grew to closest, then the reading tailed
        // off) -> approaching -> ENTER. Only fires once a smaller reading FOLLOWS the
        // peak (so the peak is interior); an end peak is left to the ratio path.
        DirectionEstimator da(pc);
        LPR_CHECK(da.update("g:PKA", 10, 100, 1000) == DirectionEstimator::Unknown);
        LPR_CHECK(da.update("g:PKA", 12, 100, 1100) == DirectionEstimator::Unknown);
        LPR_CHECK(da.update("g:PKA", 14, 100, 1200) == DirectionEstimator::Unknown);
        LPR_CHECK(da.update("g:PKA", 20, 100, 1300) == DirectionEstimator::Unknown);      // peak, still at END
        LPR_CHECK(da.update("g:PKA", 15, 100, 1400) == DirectionEstimator::Approaching);  // peak now INTERIOR, late

        // INTERIOR peak in the EARLIER part (was biggest early, then shrank) -> receding.
        DirectionEstimator dr(pc);
        LPR_CHECK(dr.update("g:PKR", 12, 100, 1000) == DirectionEstimator::Unknown);
        LPR_CHECK(dr.update("g:PKR", 20, 100, 1100) == DirectionEstimator::Unknown);      // peak at END still
        LPR_CHECK(dr.update("g:PKR", 14, 100, 1200) == DirectionEstimator::Unknown);      // peak interior, centre
        LPR_CHECK(dr.update("g:PKR", 12, 100, 1300) == DirectionEstimator::Receding);     // peak interior, early

        // Monotonic growth (peak always at the END) -> peak fallback must NOT pre-empt;
        // with the ratio/net-delta disabled here it simply stays Unknown.
        DirectionEstimator df(pc);
        df.update("g:PKF", 30, 100, 1000);
        df.update("g:PKF", 31, 100, 1100);
        LPR_CHECK(df.update("g:PKF", 40, 100, 1200) == DirectionEstimator::Unknown);
    }

    // ── Receding STRICTNESS (recedingBias): an exit needs proportionally stronger
    // evidence than an entry, so size-noise on a one-directional (approaching) gate
    // does not fake an «خروج». ──
    {
        // A mild shrink (ratio 0.80) that WOULD be Receding at bias=1.0 is rejected
        // when recedingBias raises the shrink bar to 1/(1.15*1.6) ≈ 0.54.
        DirectionEstimator::Config sc = cfg;   // window=1, minGrowthRatio=1.15
        sc.recedingBias = 1.6;
        DirectionEstimator d(sc);
        d.update("g:RB", 50, 100, 1000);
        d.update("g:RB", 45, 100, 1100);
        LPR_CHECK(d.update("g:RB", 40, 100, 1200) == DirectionEstimator::Unknown);  // 40/50=0.80 > 0.54
        // A strong shrink still reads as Receding even with the higher bar.
        DirectionEstimator d2(sc);
        d2.update("g:RB2", 100, 100, 1000);
        d2.update("g:RB2", 70, 100, 1100);
        LPR_CHECK(d2.update("g:RB2", 45, 100, 1200) == DirectionEstimator::Receding); // 45/100=0.45 <= 0.54
        // Approaching is UNAFFECTED by recedingBias (same growth threshold as before).
        DirectionEstimator d3(sc);
        d3.update("g:RB3", 30, 100, 1000);
        d3.update("g:RB3", 34, 100, 1100);
        LPR_CHECK(d3.update("g:RB3", 46, 100, 1200) == DirectionEstimator::Approaching); // 46/30=1.53
    }
    // recedingMinSightings: an exit is withheld until enough reads accumulate, even when
    // the shrink is strong — a very short pass can't emit a (usually wrong) exit.
    {
        DirectionEstimator::Config sc = cfg;   // minSightings=3
        sc.recedingBias = 1.0; sc.recedingMinSightings = 5; sc.confirmAgreeing = 1;
        DirectionEstimator d(sc);
        d.update("g:RM", 60, 100, 1000);
        d.update("g:RM", 45, 100, 1100);
        LPR_CHECK(d.update("g:RM", 30, 100, 1200) == DirectionEstimator::Unknown);  // strong shrink but only 3 reads
        LPR_CHECK(d.update("g:RM", 25, 100, 1300) == DirectionEstimator::Unknown);  // 4 reads, still < 5
        LPR_CHECK(d.update("g:RM", 20, 100, 1400) == DirectionEstimator::Receding); // 5 reads -> exit allowed
        // Approaching is not gated by recedingMinSightings.
        DirectionEstimator da(sc);
        da.update("g:RMA", 30, 100, 1000);
        da.update("g:RMA", 40, 100, 1100);
        LPR_CHECK(da.update("g:RMA", 55, 100, 1200) == DirectionEstimator::Approaching); // 3 reads, entry OK
    }

    return LPR_TEST_RESULT();
}
