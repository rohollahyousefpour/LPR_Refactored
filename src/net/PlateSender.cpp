#include "lpr/net/PlateSender.h"
#include "lpr/util/Uuid.h"
#include "lpr/util/Time.h"
#include "lpr/Log.h"

#include <nlohmann/json.hpp>
#include <chrono>

namespace lpr {

using json = nlohmann::json;

namespace {
long nowMs() {
    using namespace std::chrono;
    return static_cast<long>(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count());
}

// Lowercase the plate's Latin letters — EXCEPT 'D'/'S', which are the diplomatic /
// service (سیاسی/خدماتی) codes and must stay uppercase so the server treats them as
// the special Iranian plate letters rather than regular د/س.
std::string normalizePlateText(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == 'D' || c == 'S') out.push_back(c);
        else if (c >= 'A' && c <= 'Z') out.push_back(static_cast<char>(c - 'A' + 'a'));
        else out.push_back(c);
    }
    return out;
}

// Standard Iranian civilian plate layout: 2 digits, 1 letter, then 5 digits
// (prefix2 + alpha + mid3 + suffix2), e.g. "12j34567". The letter may be any Latin
// code a–z or the special uppercase D/S (diplomatic/service) — all Iranian.
bool isIranianStructure(const std::string& t) {
    if (t.size() != 8) return false;
    auto isDigit = [](char c) { return c >= '0' && c <= '9'; };
    auto isLetter = [](char c) {
        return (c >= 'a' && c <= 'z') || c == 'D' || c == 'S';
    };
    if (!isDigit(t[0]) || !isDigit(t[1]) || !isLetter(t[2])) return false;
    for (size_t i = 3; i < 8; ++i)
        if (!isDigit(t[i])) return false;
    return true;
}
} // namespace

PlateSender::PlateSender(IMessageTransport& transport, Config cfg)
    : transport_(transport), cfg_(std::move(cfg)),
      queue_(std::make_shared<PlateQueue>(0)), cooldownMs_(cfg_.cooldownMs) {}   // unbounded: never drop a plate (as Send_Que_Data)

PlateSender::~PlateSender() { stop(); }

void PlateSender::start() {
    if (running_.exchange(true)) return;
    if (thread_.joinable()) thread_.join();
    thread_ = std::thread(&PlateSender::run, this);
}

void PlateSender::stop() {
    if (!running_.exchange(false)) { if (thread_.joinable()) thread_.join(); return; }
    queue_->close();                 // wake the worker
    if (thread_.joinable()) thread_.join();
}

void PlateSender::send(PlateItem item) {
    queue_->push(std::move(item));
}

std::function<void(PlateItem&&)> PlateSender::asSink() {
    return [this](PlateItem&& it) { this->send(std::move(it)); };
}

bool PlateSender::cooldownPasses(const std::string& gate, const std::string& plate, long now) {
    const long cooldown = cooldownMs_.load();
    if (cooldown <= 0) return true;
    std::lock_guard<std::mutex> lk(cooldownMtx_);
    // prune entries older than 5 minutes
    for (auto it = lastSent_.begin(); it != lastSent_.end();) {
        if (now - it->second > 5L * 60 * 1000) it = lastSent_.erase(it); else ++it;
    }
    const std::string key = gate + ":" + plate;
    auto it = lastSent_.find(key);
    if (it != lastSent_.end() && now - it->second < cooldown) return false;
    lastSent_[key] = now;
    return true;
}

std::string PlateSender::buildMessage(const PlateItem& item) const {
    const PlateResult& p = item.plate;
    cv::Rect box = p.box.boundingRect();
    if (p.vehicleBox.area() > 0) box = p.vehicleBox;

    // Normalize the OCR text (lowercase, D/S preserved) and, when it matches the
    // Iranian plate structure, label the nationality "IR" so the server canonicalizes
    // the letter to Persian and splits the parts (otherwise it stored the raw Latin
    // form and the plate was unsearchable/unfilterable).
    const std::string plateText = normalizePlateText(p.text);
    const bool iranian = isIranianStructure(plateText);

    json vehicle = {
        {"box", {{"left", box.x}, {"top", box.y},
                 {"right", box.x + box.width}, {"bottom", box.y + box.height}}},
        {"direction", p.direction},
        {"plate", {
            {"plate", plateText},
            {"nation", iranian ? json("IR") : json(nullptr)},
            {"prefix_2", nullptr},
            {"alpha", nullptr},
            {"mid_3", nullptr},
            {"suffix_2", nullptr},
            {"is_valid", cfg_.validator ? cfg_.validator(plateText) : true},
            {"city_code", 0},
            // Prefer the per-pass UUID (stable across the early + correction events);
            // fall back to the numeric tracking id when no passId was set.
            {"track_id", p.passId.empty() ? json(p.trackId) : json(p.passId)}}},
        {"ocr_accuracy", p.confidence},
        // Per-pass consensus vote count. The backend keeps the text of the
        // highest-vote send for a pass, so a later, more-voted correction wins
        // regardless of the order the persist tasks run in.
        {"vote_count", p.votes},
        {"uncertain", p.uncertain},      // no two reads of this pass agree
        {"vehicle_class", {{"class", nullptr}, {"conf", 0}}},
        {"vehicle_type",  {{"class", nullptr}, {"conf", 0}}},
        {"vision_speed", 0.0},
        {"radar_speed", 0.0},
        {"vehicle_color", {{"class", nullptr}, {"conf", 0}}},
        {"meta_data", json::object()}
    };
    if (cfg_.includePlateImage)
        vehicle["plate"]["plate_image"] = encodeJpeg(p.plateImage, cfg_.plateJpegQuality, cfg_.imageEncoding);

    json cars = json::array();
    cars.push_back(std::move(vehicle));

    json body = {
        {"timestamp", formatLocalTime("%Y-%m-%dT%H:%M:%S")},
        {"camera_id", item.gate},
        {"cars", cars}
    };
    if (cfg_.includeFullImage)
        body["full_image"] = encodeJpeg(item.image, cfg_.jpegQuality, cfg_.imageEncoding);

    json document = {
        {"messageId", generateUuidV4()},
        {"messageType", "plates_data"},
        {"messageBody", std::move(body)}
    };
    return document.dump();
}

void PlateSender::run() {
    LOGI() << "PlateSender: started (subject=" << cfg_.subject << ")";
    while (running_) {
        auto item = queue_->pop();                 // blocks; returns nullopt when closed+empty
        if (!item) break;
        const std::string& plate = item->plate.text;
        if (plate.empty()) continue;
        // A correction of an already-announced pass (forceSend) must bypass the
        // per-plate cooldown; otherwise the second (corrected) send is suppressed.
        if (!item->forceSend && !cooldownPasses(item->gate, plate, nowMs())) {
            LOGD() << "PlateSender: cooldown skip " << item->gate << ":" << plate;
            continue;
        }
        const std::string payload = buildMessage(*item);
        LOGI() << "PlateSender: sending plate '" << plate << "' gate=" << item->gate
               << " (" << payload.size() << " bytes, durable=" << (cfg_.durable ? 1 : 0)
               << ", subject=" << cfg_.subject << ")";
        const bool queued = cfg_.durable ? transport_.publishDurable(cfg_.subject, payload)
                                          : transport_.publish(cfg_.subject, payload);
        // `queued` reflects ENQUEUE, not delivery: the durable/JetStream transport
        // guarantees delivery via its outbox + retry and logs the ACTUAL per-message
        // JetStream ack/failure itself (NatsTransport::senderLoop -> js_Publish). A
        // false here therefore means the transport refused the item outright — only
        // possible while the sender is shutting down — i.e. a genuine, loggable loss.
        if (queued) {
            ++sent_;
        } else {
            LOGE() << "PlateSender: transport REJECTED plate " << item->gate << ":" << plate
                   << " (sender not running) -> plate LOST";
        }
    }
    LOGI() << "PlateSender: stopped (sent=" << sent_ << ")";
}

} // namespace lpr
