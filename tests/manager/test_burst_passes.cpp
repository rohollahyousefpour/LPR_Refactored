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

#include <algorithm>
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

// Misreads that differ from the car's plate in more places than sameVehicleText() allows (real
// patterns, plates changed). Each used to add a row without a direction.
const std::vector<Read> kMisreads = {
    // First read of a far plate: letter and last digit.
    {1000, 163, 36, "42s42246", 0.77f}, {1250, 191, 38, "42k42242", 0.97f}, {1500, 206, 45, "46k42242", 0.94f},
    {1700, 175, 40, "47k42242", 0.91f}, {1900, 173, 48, "47k42242", 0.89f}, {2100, 195, 46, "47k42242", 0.999f},
    {2300, 205, 55, "47k42242", 0.999f}, {2500, 221, 56, "47k42242", 0.999f},
    // First two reads: three digits.
    {60000, 115, 37, "23m11333", 0.87f}, {60400, 148, 47, "23m13333", 0.87f}, {60600, 143, 46, "23m18838", 0.99f},
    {60800, 145, 47, "23m18838", 0.999f}, {61000, 151, 50, "23m18838", 0.999f}, {61200, 189, 62, "23m18838", 0.92f},
    // Last read, at the frame edge: four characters.
    {120000, 250, 77, "66m55458", 0.999f}, {120200, 259, 80, "66m55458", 0.999f}, {120400, 280, 89, "66m55458", 0.999f},
    {120600, 298, 97, "66m55458", 0.99f}, {120800, 298, 100, "66m55458", 0.91f}, {121000, 363, 105, "66p88488", 0.89f},
};

// The barrier arm over the lower part of a plate: one weak read of an unrelated number.
const std::vector<Read> kBarrier = {
    {1000, 170, 48, "52d35076", 0.999f}, {1300, 178, 50, "52d35076", 0.999f}, {1600, 183, 52, "52d35076", 0.999f},
    {1900, 183, 40, "51d13866", 0.897f}, {2200, 185, 52, "52d35076", 0.999f}, {2500, 190, 54, "52d35076", 0.999f},
    // A weakly read car right behind another one is further away: recorded at its first read.
    {60000, 170, 48, "77m94093", 0.999f}, {60300, 178, 50, "77m94093", 0.999f}, {60600, 183, 52, "77m94093", 0.999f},
    {60900, 120, 34, "15k57483", 0.90f},
    // At the same place and size a weak read counts from the second time on.
    {120000, 170, 48, "66m55458", 0.999f}, {120300, 178, 50, "66m55458", 0.999f}, {120600, 183, 52, "66m55458", 0.999f},
    {120900, 180, 50, "42n98026", 0.90f}, {121200, 182, 51, "42n98026", 0.90f},
};

// A car comes to the barrier, rolls back a little and comes on again (real reads, plate changed).
// The roll back used to turn its entry into an exit.
const std::vector<Read> kRollBack = {
    {1000, 192, 53, "36k25782", 0.97f}, {1500, 204, 56, "36k25783", 0.914f}, {2000, 203, 57, "36k25782", 0.933f},
    {2500, 212, 56, "36k2578", 0.995f}, {3000, 213, 59, "36k25787", 0.989f}, {3500, 220, 61, "36k2578", 0.997f},
    {4000, 221, 58, "36k25787", 0.921f}, {4500, 231, 61, "36k2578", 0.999f}, {5000, 216, 60, "36k25787", 0.988f},
    {5333, 239, 62, "36k25787", 0.931f}, {5666, 234, 59, "36k25787", 0.984f}, {6000, 239, 62, "36k25787", 0.973f},
    {7000, 233, 63, "36k25787", 0.993f}, {7500, 233, 64, "36k25787", 0.892f}, {8000, 245, 67, "36k25783", 0.986f},
    {8500, 253, 67, "36k2578", 0.999f}, {9000, 276, 70, "36k2578", 0.998f}, {9500, 274, 69, "36k25782", 0.9997f},
    {10000, 277, 72, "36k25782", 0.955f}, {13000, 331, 48, "34v257", 0.773f}, {13333, 287, 72, "36k2578", 0.987f},
    {13666, 286, 73, "36k25782", 0.997f}, {14000, 270, 70, "36k25782", 0.997f}, {14333, 258, 66, "36k25782", 0.988f},
    {14666, 261, 65, "36k25782", 0.9999f}, {15000, 247, 64, "36k25782", 0.989f}, {15333, 246, 62, "36k25782", 0.982f},
    {15666, 241, 63, "36k25782", 0.9999f}, {16000, 230, 62, "36k25782", 0.9999f}, {16500, 239, 61, "36k25782", 0.999f},
    {17000, 244, 61, "36k25782", 0.9999f}, {17333, 238, 64, "36k25782", 0.9999f}, {17666, 253, 65, "36k25782", 0.999f},
    {18000, 264, 64, "36k25782", 0.925f}, {18333, 264, 72, "36k25782", 0.933f}, {18666, 289, 73, "36k2578", 0.993f},
    {19000, 313, 80, "36k257", 0.923f},
};

// Cars that must keep their own row although the next plate is read within a second.
const std::vector<Read> kNotMisreads = {
    // Five characters agree, but the plate behind is further away.
    {1000, 250, 77, "66m55458", 0.999f}, {1200, 300, 90, "66m55458", 0.999f},
    {1700, 140, 44, "66m78868", 0.999f}, {1900, 200, 60, "66m78868", 0.999f},
    // Same size, unrelated number.
    {60000, 215, 54, "35k57482", 0.999f}, {60500, 210, 54, "46j97592", 0.999f},
    // Similar number and size, but the text comes back: another car, only its first read is lost.
    {120000, 200, 50, "23m18838", 0.999f}, {120200, 202, 50, "23m18838", 0.999f}, {120400, 204, 50, "23m18838", 0.999f},
    {120600, 206, 50, "23p13338", 0.999f}, {120800, 208, 50, "23p13338", 0.999f}, {121000, 210, 50, "23p13338", 0.999f},
};

// Similar numbers in a row (real pattern, plates changed). The second car came ten seconds after
// the first, small and far away again, and was written onto the first one's row.
const std::vector<Read> kSimilarCars = {
    {1000, 114, 36, "36k25672", 0.938f}, {1200, 122, 40, "36k25182", 0.989f}, {1400, 131, 43, "36k25682", 0.967f},
    {1600, 144, 44, "36k25682", 0.975f}, {2200, 171, 49, "36k25682", 0.999f}, {3000, 208, 59, "36k25112", 0.902f},
    {3200, 227, 68, "36k25682", 0.999f}, {4200, 278, 76, "36k25682", 0.999f}, {4800, 297, 85, "36k25682", 0.999f},
    {14800, 128, 47, "36k35082", 0.994f}, {15000, 136, 44, "36k35082", 0.998f}, {15300, 151, 43, "36k35082", 0.999f},
    {15600, 171, 55, "36k35082", 0.999f}, {16000, 187, 54, "36k35082", 0.999f}, {17000, 260, 79, "36k35082", 0.92f},
    // Right behind each other, one digit apart.
    {60000, 250, 70, "77m94093", 0.999f}, {60200, 290, 82, "77m94093", 0.999f}, {60400, 310, 88, "77m94093", 0.999f},
    {61600, 130, 40, "77m94098", 0.999f}, {61800, 150, 44, "77m94098", 0.999f}, {62000, 180, 52, "77m94098", 0.999f},
    // The next car is first read where the last one stood, and weakly at first.
    {120000, 200, 56, "52k77503", 0.999f}, {120200, 230, 64, "52k77503", 0.999f}, {120400, 250, 70, "52k77503", 0.999f},
    {125800, 245, 69, "52k71508", 0.90f},
    {126000, 246, 69, "52k71508", 0.999f}, {126200, 260, 73, "52k71508", 0.999f}, {126400, 290, 82, "52k71508", 0.999f},
};

// The first reads of one far plate, wrong in four or five places (real patterns, plates changed).
const std::vector<Read> kFirstReads = {
    {1000, 131, 41, "76m56687", 0.851f}, {1140, 147, 43, "46m92688", 0.951f}, {1280, 168, 46, "46m95683", 0.951f},
    {1420, 174, 48, "46m90683", 0.918f}, {1560, 169, 48, "46m90683", 0.998f}, {1700, 192, 53, "46m90683", 0.999f},
    {60000, 148, 39, "16k37967", 0.793f}, {60600, 165, 45, "99k37267", 0.867f}, {60750, 166, 45, "62k38261", 0.80f},
    {60900, 175, 48, "62k08267", 0.819f}, {61050, 165, 47, "62k08261", 0.854f}, {61200, 175, 48, "62k08261", 0.979f},
    {61350, 175, 50, "69k58261", 0.905f}, {61500, 194, 50, "69k08261", 0.911f}, {61650, 194, 50, "69k08261", 0.857f},
    {61800, 187, 50, "69k08261", 0.928f}, {61950, 194, 50, "69k08261", 0.96f}, {62100, 210, 55, "69k08261", 0.98f},
    {62250, 233, 59, "69k08261", 0.99f}, {62400, 241, 60, "69k08261", 0.99f}, {62550, 249, 61, "69k08261", 0.99f},
    {120000, 112, 37, "53n47588", 0.932f}, {120300, 139, 42, "57n47293", 0.883f}, {120450, 131, 43, "53n47093", 0.992f},
    {120600, 146, 44, "53n47093", 0.999f}, {120750, 158, 48, "53n47093", 0.999f}, {120900, 172, 51, "53n47093", 0.999f},
};

// A car waits half covered for some seconds and is misread in a new way each time.
const std::vector<Read> kCovered = {
    {1000, 200, 52, "69k08261", 0.999f}, {1300, 225, 57, "69k08261", 0.999f}, {1600, 244, 61, "69k08261", 0.98f},
    {1750, 249, 61, "69k38261", 0.916f}, {1900, 242, 63, "69k08261", 0.972f}, {2050, 222, 61, "62k08561", 0.931f},
    {5600, 244, 60, "69k38561", 0.791f}, {5750, 226, 61, "62k38261", 0.87f}, {6000, 241, 60, "69k38567", 0.872f},
    {6400, 223, 59, "69k08261", 0.986f}, {6600, 230, 60, "69k08261", 0.99f},
};

// A taxi waits at the barrier and its letter is misread now and then, with other places wrong as
// well; later it rolls back and even its unusable reads show that it is still there (real
// patterns, plates changed). It used to get a second row each time.
const std::vector<Read> kTaxi = {
    {1000, 223, 58, "17t44372", 0.986f}, {1250, 224, 57, "17t44372", 0.999f}, {1500, 262, 58, "17t34372", 0.922f},
    {1750, 251, 66, "17t44372", 0.998f}, {2000, 240, 67, "17b34372", 0.946f}, {2250, 252, 73, "17t44372", 0.917f},
    {2500, 278, 72, "17t44372", 0.986f}, {2750, 279, 70, "17b34372", 0.972f}, {3000, 278, 74, "17b44372", 0.986f},
    {3250, 292, 73, "17b44373", 0.919f}, {3500, 298, 78, "17t44373", 0.98f}, {3750, 294, 71, "17b44372", 0.984f},
    {4000, 321, 75, "17t44372", 0.999f}, {4250, 314, 69, "17t44372", 0.992f}, {4500, 301, 70, "17t44372", 0.999f},
    {80000, 324, 70, "17b44373", 0.986f}, {80250, 307, 70, "17b44373", 0.888f}, {80500, 291, 76, "17b44373", 0.858f},
    {80750, 287, 74, "12b44378", 0.994f}, {81000, 287, 66, "12s44372", 0.904f}, {81250, 321, 69, "22b4447", 0.97f},
    {81500, 309, 70, "12b4437", 0.859f}, {81750, 322, 69, "22b44478", 0.964f}, {82000, 300, 69, "12b44478", 0.908f},
    {82250, 269, 63, "22s34378", 0.814f}, {82500, 238, 65, "47b34372", 0.775f}, {82750, 262, 61, "17b44373", 0.927f},
};

// A car stands unread for 19 seconds; the first read after that is one digit off (real pattern,
// plates changed). It used to open a row that nothing corrected, because the next reads went to
// the car's first row. With a clear misread a second row is unavoidable, but it gets the right text.
const std::vector<Read> kStanding = {
    {1000, 166, 44, "49k66473", 0.997f}, {1250, 183, 50, "49k66473", 0.997f}, {1500, 209, 59, "49k66473", 0.999f},
    {1750, 285, 65, "49k66473", 0.847f},
    {21000, 224, 64, "49k66478", 0.933f}, {21500, 223, 63, "49k66473", 0.949f}, {21750, 230, 62, "49k66473", 0.994f},
    {120000, 166, 44, "27m83392", 0.997f}, {120250, 183, 50, "27m83392", 0.997f}, {120500, 209, 59, "27m83392", 0.999f},
    {139000, 206, 58, "27m83397", 0.98f}, {139250, 207, 58, "27m83392", 0.999f}, {139500, 210, 58, "27m83392", 0.999f},
    // Another car with nearly the same number after the same time, read clearly from its second read on.
    {240000, 166, 44, "35k57482", 0.997f}, {240250, 183, 50, "35k57482", 0.997f}, {240500, 209, 59, "35k57482", 0.999f},
    {259000, 206, 58, "35k57483", 0.93f}, {259250, 207, 58, "35k57483", 0.999f}, {259500, 210, 58, "35k57483", 0.999f},
    // Unread for longer than the variant window, then a misread again: the vote goes on, so the
    // later correction does not carry fewer votes than the row already has.
    {360000, 166, 44, "88n81926", 0.9f}, {360250, 183, 50, "88n81926", 0.9f}, {360500, 209, 59, "88n81926", 0.9f},
    {376000, 206, 58, "88n81926", 0.9f}, {376250, 207, 58, "88n81976", 0.999f}, {376500, 210, 58, "88n81976", 0.999f},
    {376750, 210, 58, "88n81976", 0.999f}, {377000, 210, 58, "88n81976", 0.999f}, {377250, 210, 58, "88n81976", 0.999f},
};

// Reads of one car each. Tilted plate: no two reads agree. Then a pair of different reads and
// nothing more, a first misread that is settled by the third read, and a single read (the last
// entry is the empty road).
const std::vector<Read> kUncertain = {
    {1000, 154, 45, "64w83376", 0.889f}, {1250, 147, 42, "64w83266", 0.847f}, {1500, 170, 43, "69w83316", 0.755f},
    {1750, 167, 48, "61w83476", 0.761f}, {2000, 182, 50, "69w83475", 0.741f},
    {60000, 150, 45, "35k57482", 0.9f}, {60300, 160, 47, "35k57432", 0.9f},
    {120000, 150, 45, "42n98026", 0.9f}, {120300, 160, 47, "42n98020", 0.9f}, {120600, 170, 49, "42n98026", 0.9f},
    {180000, 150, 45, "88n81926", 0.99f}, {183500, 90, 30, "", 0.0f},
};

struct Row { std::string passId, text; int direction, votes; bool uncertain; };   // what the backend ends up storing

class ReplayRecognizer : public IPlateRecognizer {
public:
    ReplayRecognizer(const std::vector<Read>& reads, int trackId, float sideStep)
        : reads_(reads), trackId_(trackId), sideStep_(sideStep) {}
    std::atomic<long long> now{0};
    std::size_t next = 0;
    std::vector<PlateResult> recognize(const cv::Mat&, const std::string& gate, long) override {
        const Read& r = reads_[next++];
        now = r.ms;
        PlateResult p;
        p.text = r.text; p.confidence = r.conf; p.gate = gate; p.trackId = trackId_;
        p.box = cv::RotatedRect(cv::Point2f(600 + sideStep_ * (next % 2), 400), cv::Size2f(r.w, r.h), 0);
        return { p };
    }
private:
    const std::vector<Read>& reads_;
    int trackId_;
    float sideStep_;               // every other read is this far to the side
};

std::vector<Row> replay(const std::vector<Read>& reads, int trackId, float sideStep = 0.0f) {
    ReplayRecognizer rec(reads, trackId, sideStep);
    PlateProcessorConfig pc;
    pc.minConfidence = 0.65f; pc.passGapMs = 12000; pc.trackTtlMs = 61000;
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
                LPR_CHECK(it.plate.votes >= r.votes);
                r.text = it.plate.text; r.votes = it.plate.votes; r.uncertain = it.plate.uncertain;
                r.direction = it.plate.direction;
                return;
            }
        LPR_CHECK(!it.forceSend);                     // a correction must have a row to correct
        rows.push_back({it.plate.passId, it.plate.text, it.plate.direction, it.plate.votes, it.plate.uncertain});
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

void checkMisreads() {
    std::vector<Row> rows = replay(kMisreads, -1);
    LPR_CHECK(rows.size() == 3);
    expectRow(rows, "47k42242", 1);
    expectRow(rows, "23m18838", 1);
    expectRow(rows, "66m55458", 1);

    rows = replay(kBarrier, -1);
    LPR_CHECK(rows.size() == 5);
    for (const Row& r : rows) LPR_CHECK(r.text != "51d13866");

    rows = replay(kRollBack, -1);
    LPR_CHECK(rows.size() == 1);
    LPR_CHECK(rows[0].direction == 1);

    rows = replay(kNotMisreads, -1);
    LPR_CHECK(rows.size() == 6);
    for (const char* t : {"66m55458", "66m78868", "35k57482", "46j97592", "23m18838", "23p13338"}) {
        int n = 0;
        for (const Row& r : rows) n += r.text == t;
        LPR_CHECK(n == 1);
    }

    rows = replay(kSimilarCars, -1);
    LPR_CHECK(rows.size() == 6);
    for (const char* t : {"36k25682", "36k35082", "77m94093", "77m94098", "52k77503", "52k71508"})
        expectRow(rows, t, 1);

    rows = replay(kCovered, -1);
    LPR_CHECK(rows.size() == 1);
    expectRow(rows, "69k08261", 1);

    rows = replay(kTaxi, -1);
    LPR_CHECK(rows.size() == 2);                  // in, and more than a minute later back out
    expectRow(rows, "17t44372", 1);
    expectRow(rows, "17b44373", 2);

    rows = replay(kUncertain, -1);
    LPR_CHECK(rows.size() == 4);
    for (const Row& r : rows)
        LPR_CHECK(r.uncertain == (r.text != "42n98026"));

    rows = replay(kStanding, -1);
    LPR_CHECK(rows.size() == 6);
    expectRow(rows, "49k66473", 1);
    LPR_CHECK(std::count_if(rows.begin(), rows.end(), [](const Row& r) { return r.text == "27m83392"; }) == 2);
    expectRow(rows, "35k57482", 1);
    expectRow(rows, "35k57483", 0);
    expectRow(rows, "88n81976", 1);

    rows = replay(kFirstReads, -1);
    LPR_CHECK(rows.size() == 3);
    for (const char* t : {"46m90683", "69k08261", "53n47093"}) expectRow(rows, t, 1);

    // The same reads one plate-width and a half apart (a car in the next lane) stay apart.
    rows = replay(kMisreads, -1, 700.0f);
    LPR_CHECK(rows.size() > 3);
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
    // Two reads only: enough when the plate clearly grew (+36%, +33%), not for +27%.
    expectRow(rows, "34k74003", 1);
    expectRow(rows, "87h07283", 0);
    expectRow(rows, "52k77503", 1);

    checkMisreads();

    if (LPR_TEST_RESULT() == 0) std::cout << "burst_passes: OK\n";
    return LPR_TEST_RESULT();
}
