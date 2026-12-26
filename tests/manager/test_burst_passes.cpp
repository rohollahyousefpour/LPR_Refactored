// test_burst_passes
// -----------------
// Replays an evening of real reads from a gate camera whose stream arrives in bursts: two
// frames ~300 ms apart, then ~1.7 s of nothing. Plates are re-lettered/re-numbered (misread
// patterns kept) and the sub-second offsets are reconstructed. With reader 1.0.3 most cars
// stayed "unknown", one car's direction came from the car before it, a weaker misread
// replaced a clear read, and a misread added a second row.
#include "lpr/manager/DetectionWorker.h"
#include "lpr/process/PlateProcessor.h"
#include "../lpr_check.hpp"

#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using namespace lpr;

namespace {
struct Read { long ms; float w, h; const char* text; float conf; };
const std::vector<Read> kEvening = {
    {1000, 156, 38, "16n24986", 0.97866f},
    {1300, 189, 47, "16n24986", 0.99573f},
    {2300, 195, 46, "16n24986", 0.972976f},
    {29000, 163, 40, "16n24986", 0.998603f},
    {29300, 134, 38, "16n24986", 0.999933f},
    {35000, 146, 37, "16n24986", 0.964859f},
    {35300, 164, 42, "16n24986", 0.950196f},
    {45000, 186, 43, "16n24986", 0.999912f},
    {45300, 257, 60, "16n24986", 0.999924f},
    {46300, 251, 57, "16n24986", 0.997429f},
    {47300, 256, 61, "16n24986", 0.959806f},
    {51000, 297, 73, "16n24986", 0.999569f},
    {127000, 244, 61, "42n98026", 0.999914f},
    {249000, 229, 62, "98c55346", 0.999826f},
    {250400, 247, 64, "98c55346", 0.995596f},
    {250700, 317, 94, "98c55346", 0.999746f},
    {253000, 308, 90, "98c55346", 0.9999f},
    {258400, 303, 84, "98c55346", 0.998639f},
    {258700, 247, 55, "98c55346", 0.987253f},
    {261000, 238, 45, "98c55346", 0.999855f},
    {262700, 266, 101, "95a346", 0.993657f},
    {270700, 256, 72, "34x92586", 0.999967f},
    {273000, 238, 67, "34x92586", 0.9985f},
    {273300, 289, 83, "34x92586", 0.999501f},
    {274400, 307, 90, "34x92586", 0.999944f},
    {299000, 89, 18, "99h", 0.51916f},
    {301000, 182, 38, "93m82326", 0.999812f},
    {301300, 269, 63, "93m82326", 0.999933f},
    {302300, 268, 64, "93m82326", 0.998664f},
    {308400, 302, 77, "93m82326", 0.994187f},
    {321000, 222, 49, "66m64486", 0.994643f},
    {323000, 228, 50, "66m64486", 0.999949f},
    {323300, 260, 52, "66m64486", 0.998037f},
    {326400, 284, 66, "66m64486", 0.990498f},
    {376700, 240, 77, "85m22922", 0.999942f},
    {379000, 231, 65, "85m22922", 0.988443f},
    {379300, 234, 64, "85m22922", 0.922074f},
    {380400, 237, 61, "85m22922", 0.999827f},
    {380700, 197, 55, "85m22922", 0.996927f},
    {382400, 210, 57, "85m22922", 0.999878f},
    {382700, 220, 51, "85m22922", 0.996287f},
    {386400, 203, 82, "32v922", 0.891345f},
    {418400, 99, 19, "38i66", 0.646854f},
    {418700, 287, 80, "86d54696", 0.999904f},
    {420400, 280, 78, "86d54696", 0.995655f},
    {614700, 179, 47, "86m49386", 0.999643f},
    {616400, 194, 49, "86m49386", 0.999911f},
    {616700, 200, 53, "86m49386", 0.942298f},
    {618400, 206, 54, "86m49386", 0.981279f},
    {618700, 243, 62, "86m49386", 0.999856f},
    {620400, 240, 60, "86m49386", 0.99991f},
    {620700, 391, 88, "86m49386", 0.976553f},
    {622400, 391, 91, "86m49386", 0.972303f},
    {5126000, 265, 82, "33n02386", 0.768994f},
    {5126300, 231, 76, "34h000344", 0.845518f},
    {5127400, 219, 70, "33q334", 0.749779f},
    {5127700, 238, 77, "30h634", 0.768247f},
    {5129000, 251, 81, "89n14886", 0.908067f},
    {5129300, 244, 73, "59n14886", 0.93743f},
    {5355000, 204, 58, "38k15396", 0.941157f},
    {5356400, 211, 66, "38k15396", 0.938008f},
    {5356700, 108, 17, "31b63", 0.831045f},
    {5376400, 195, 48, "56m44486", 0.925762f},
    {5376700, 214, 55, "56m44486", 0.999062f},
    {5378400, 220, 53, "56m44486", 0.96881f},
    {5378700, 259, 65, "56m44486", 0.961495f},
    {5382400, 306, 72, "56m44486", 0.999835f},
    {5382700, 308, 81, "56m44486", 0.999875f},
    {5387000, 333, 87, "56m44486", 0.999949f},
    {5388400, 300, 85, "56m44486", 0.97388f},
    {5398700, 144, 28, "51v8832", 0.987169f},
    {5400400, 143, 48, "56v88", 0.9998f},
    {5448700, 158, 40, "15i36646", 0.999899f},
    {5450400, 165, 42, "15i36646", 0.999899f},
    {5450700, 195, 51, "15i36646", 0.999758f},
    {5452400, 217, 53, "15i36646", 0.999824f},
    {5552400, 194, 49, "68p69166", 0.994893f},
    {5552700, 225, 61, "68p69166", 0.999958f},
    {5554400, 229, 57, "68p69166", 0.999948f},
    {5595000, 200, 50, "01n55126", 0.998916f},
    {5596400, 223, 56, "01n55126", 0.99996f},
    {5596700, 261, 86, "11a55126", 0.87929f},
    {5598400, 224, 93, "55t126", 0.919048f},
    {5600700, 188, 45, "99p16386", 0.999972f},
    {5602400, 185, 48, "93p16386", 0.895943f},
    {5622400, 193, 57, "69k84326", 0.977549f},
    {5622700, 234, 58, "69k84326", 0.983268f},
    {5624400, 252, 65, "69k84326", 0.994309f},
    {5624700, 274, 74, "69k84326", 0.957778f},
    {5626400, 274, 78, "69k84326", 0.999959f},
    {5626700, 243, 67, "69k84326", 0.999805f},
    {5628400, 258, 69, "69k84326", 0.969175f},
    {5628700, 328, 91, "69k84326", 0.999655f},
    {5630400, 320, 87, "69k843", 0.994916f},
    {5692400, 154, 39, "88n81926", 0.999978f},
    {5692700, 231, 54, "88n81926", 0.999833f},
    {5694400, 224, 54, "88n81926", 0.980782f},
    {5694700, 264, 65, "88n81926", 0.999982f},
    {5696400, 287, 72, "88n81926", 0.999975f},
};

// Cars following each other closely in vehicle mode, where the tracker keeps ONE id for all of
// them. 1.0.4 as first built put them all into one pass and overwrote the previous car's row.
const std::vector<Read> kFollowing = {
    {1000, 92, 29, "11k57483", 0.996f}, {1300, 105, 32, "15k57483", 0.9996f}, {1600, 123, 37, "15k57483", 0.9998f},
    {3500, 128, 34, "77m94093", 0.989f}, {3800, 147, 43, "77m94093", 0.9998f}, {4100, 190, 56, "77m94093", 0.9999f},
    {6000, 145, 38, "52d43793", 0.957f}, {6300, 240, 58, "52d43793", 0.917f}, {6600, 252, 65, "52d43793", 0.9997f},
    {7800, 184, 47, "34k74003", 0.9987f}, {8100, 247, 65, "34k74003", 0.9999f},
    // The next car is further away: smaller plate, but not a sign that 34k74003 is leaving.
    {9900, 155, 47, "87h07283", 0.963f}, {10200, 200, 58, "87h07283", 0.9999f},
    {11200, 154, 45, "52k77503", 0.9999f}, {11500, 207, 59, "52k77503", 0.9999f},
};

struct Row { std::string passId, text; int direction, votes; };   // what the backend ends up storing

class ReplayRecognizer : public IPlateRecognizer {
public:
    ReplayRecognizer(const std::vector<Read>& reads, int trackId) : reads_(reads), trackId_(trackId) {}
    std::atomic<long long> now{0};
    std::size_t next = 0;
    std::vector<PlateResult> recognize(const cv::Mat&, const std::string& gate, long) override {
        const Read& r = reads_[next++];
        now = r.ms;
        PlateResult p;
        p.text = r.text; p.confidence = r.conf; p.gate = gate; p.trackId = trackId_;
        p.box = cv::RotatedRect(cv::Point2f(600, 400), cv::Size2f(r.w, r.h), 0);
        return { p };
    }
private:
    const std::vector<Read>& reads_;
    int trackId_;
};

std::vector<Row> replay(const std::vector<Read>& reads, int trackId) {
    ReplayRecognizer rec(reads, trackId);
    PlateProcessorConfig pc;
    pc.minConfidence = 0.65f; pc.passGapMs = 12000; pc.trackTtlMs = 12000;
    PlateProcessor processor(pc);

    DetectionWorker::Config cfg;
    cfg.annotateEvidence = false;
    cfg.trustedRead = [&](const PlateResult& p) { return processor.accepts(p); };
    cfg.clockMs     = [&] { return rec.now.load(); };

    auto frames = std::make_shared<FrameQueue>(reads.size());
    DetectionWorker worker(frames, rec, cfg);
    worker.setPlateProcessor(processor.asProcessor());
    std::vector<Row> rows;
    worker.setPlateSink([&](PlateItem&& it) {
        for (Row& r : rows)
            if (r.passId == it.plate.passId) {
                if (it.plate.votes >= r.votes) { r.text = it.plate.text; r.votes = it.plate.votes; }
                r.direction = it.plate.direction;
                return;
            }
        LPR_CHECK(!it.forceSend);                     // a correction must have a row to correct
        rows.push_back({it.plate.passId, it.plate.text, it.plate.direction, it.plate.votes});
    });
    for (std::size_t i = 0; i < reads.size(); ++i) {
        FrameItem f; f.image = cv::Mat::zeros(8, 8, CV_8UC3); f.gate = "1";
        frames->push(std::move(f));
    }
    worker.start();
    for (int i = 0; i < 2000 && worker.framesProcessed() < reads.size(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    worker.stop();

    for (const Row& r : rows) std::cout << "row " << r.text << " " << r.direction << "\n";
    return rows;
}

void expectRow(const std::vector<Row>& rows, const std::string& text, int direction) {
    int n = 0;
    for (const Row& r : rows) if (r.text == text) { ++n; LPR_CHECK(r.direction == direction); }
    if (n != 1) std::cerr << "expected one row for " << text << ", got " << n << "\n";
    LPR_CHECK(n == 1);
}

void checkEvening(int trackId) {
    const std::vector<Row> rows = replay(kEvening, trackId);
    auto expect = [&](const std::string& text, int direction) { expectRow(rows, text, direction); };
    LPR_CHECK(rows.size() == 19);          // one row per car
    // Growing plates seen only in bursts: used to stay unknown.
    expect("69k84326", 1);
    expect("88n81926", 1);
    expect("68p69166", 1);
    expect("56m44486", 1);
    // Misread as 11a55126 two seconds later: one row, the clear text, with the direction.
    expect("01n55126", 1);
    // Right behind it, two reads of nearly the same size: unknown, not "receding" measured
    // against the previous car; and not replaced by the weaker 93p16386.
    expect("99p16386", 0);
    // Only partial/other-plate reads before it: no direction taken over from them.
    expect("89n14886", 0);
    expect("38k15396", 0);
    // Already right in 1.0.3 / genuinely shrinking.
    expect("15i36646", 1);
    expect("85m22922", 2);
}
} // namespace

int main() {
    checkEvening(-1);     // plate-only mode
    checkEvening(7);      // vehicle mode with a tracker that never lets go of an id

    const std::vector<Row> rows = replay(kFollowing, 7);
    LPR_CHECK(rows.size() == 6);
    expectRow(rows, "15k57483", 1);
    expectRow(rows, "77m94093", 1);
    expectRow(rows, "52d43793", 1);
    expectRow(rows, "34k74003", 0);
    expectRow(rows, "87h07283", 0);
    expectRow(rows, "52k77503", 0);

    if (LPR_TEST_RESULT() == 0) std::cout << "burst_passes: OK\n";
    return LPR_TEST_RESULT();
}
