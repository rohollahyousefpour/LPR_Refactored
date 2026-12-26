#include "lpr/Log.h"
#include "lpr/util/Time.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>

namespace fs = std::filesystem;

namespace lpr {

const char* toString(Level lvl) {
    switch (lvl) {
        case Level::Trace:   return "TRACE";
        case Level::Debug:   return "DEBUG";
        case Level::Info:    return "INFO";
        case Level::Warning: return "WARN";
        case Level::Error:   return "ERROR";
        case Level::Fatal:   return "FATAL";
    }
    return "UNKNOWN";
}

std::string maskCredentials(const std::string& text) {
    std::string out;
    std::size_t pos = 0;
    for (std::size_t scheme; (scheme = text.find("://", pos)) != std::string::npos;) {
        const std::size_t begin = scheme + 3;
        // An address ends at a blank, a quote or a bracket; its user part ends at the LAST '@',
        // because a camera password may itself contain '@', ':' or '/'.
        const std::size_t end = std::min(text.find_first_of(" \t\r\n\"'<>,;)}]", begin), text.size());
        const std::size_t at  = text.substr(begin, end - begin).rfind('@');
        out.append(text, pos, begin - pos);
        pos = begin;
        if (at != std::string::npos) {
            out += "***";
            pos = begin + at;
        } else if (text.compare(end, 4, " ...") == 0) {     // a dump cut off inside the address
            out += "***";
            pos = end;
        }
    }
    return out.append(text, pos, std::string::npos);
}

std::string maskSecrets(const std::string& text) {
    std::string out = text;
    // Hides out[begin, end) but its first `keep` characters (all of it when it is not longer),
    // returns the position after it.
    auto hide = [&out](std::size_t begin, std::size_t end, std::size_t keep) {
        if (end - begin <= keep) keep = 0;
        out.replace(begin + keep, end - begin - keep, "***");
        return begin + keep + 3;
    };
    static const std::string kSubject = "response.token.";
    for (std::size_t p = 0; (p = out.find(kSubject, p)) != std::string::npos;) {
        p += kSubject.size();
        const std::size_t end = std::min(out.find_first_of(" \t\r\n\"'<>,;)}]", p), out.size());
        if (end > p) p = hide(p, end, 4);
    }
    for (const std::string word : { "token", "password", "secret" }) {
        for (std::size_t p = 0; (p = out.find(word, p)) != std::string::npos;) {
            p += word.size();
            // Only  word..." : "value"  - the name's closing quote, a colon, then a text value.
            std::size_t q = out.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-", p);
            if (q == std::string::npos || out[q] != '"') continue;
            q = out.find_first_not_of(" \t\r\n", q + 1);
            if (q == std::string::npos || out[q] != ':') continue;
            q = out.find_first_not_of(" \t\r\n", q + 1);
            if (q == std::string::npos || out[q] != '"') continue;
            const std::size_t begin = ++q;
            while (q < out.size() && out[q] != '"') q += out[q] == '\\' ? 2 : 1;
            q = std::min(q, out.size());
            if (q > begin) p = hide(begin, q, word == "token" ? 4 : 0);
        }
    }
    return out;
}

Logger& Logger::instance() {
    static Logger inst;
    return inst;
}

static std::string defaultLogDir() {
#if defined(_WIN32)
    const char* programData = std::getenv("PROGRAMDATA");
    fs::path base = programData ? fs::path(programData) : fs::path("C:\\ProgramData");
    return (base / "Hoshyar" / "ALPR" / "logs").string();
#else
    return "/var/log/Hoshyar/ALPR/logs";
#endif
}

void Logger::openFile(const std::string& day, int index) {
    if (file_.is_open()) file_.close();
    currentDate_ = day;
    index_       = index;
    std::string name = appName_ + "_" + day + (index > 0 ? "_" + std::to_string(index) : "") + ".log";
    fs::path path = fs::path(dir_) / name;
    file_.open(path, std::ios::app);
    fileOk_ = file_.is_open();
    bytes_  = 0;
    if (fileOk_) {
        std::error_code ec;
        auto sz = fs::file_size(path, ec);
        if (!ec) bytes_ = static_cast<std::size_t>(sz);
    }
}

void Logger::purgeOldLogs() {
    if (retentionDays_ <= 0 || dir_.empty()) return;
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now();
    const auto maxAge = std::chrono::hours(24 * retentionDays_);
    const std::string prefix = appName_ + "_";
    for (fs::directory_iterator it(dir_, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::string name = it->path().filename().string();
        if (name.rfind(prefix, 0) != 0) continue;                 // not our app's log
        if (it->path().extension() != ".log") continue;
        const auto mtime = fs::last_write_time(it->path(), ec);
        if (ec) { ec.clear(); continue; }
        if (now - mtime > maxAge) {
            std::error_code rmEc;
            fs::remove(it->path(), rmEc);                          // delete the old log
        }
    }
}

void Logger::init(const std::string& appName, const std::string& dir) {
    std::lock_guard<std::mutex> lock(mutex_);
    appName_ = appName;
    dir_     = dir.empty() ? defaultLogDir() : dir;

    std::error_code ec;
    fs::create_directories(dir_, ec);
    if (ec) {
        std::cerr << "Logging: cannot create log dir '" << dir_ << "': " << ec.message()
                  << " -- falling back to console.\n";
        fileOk_  = false;
        console_ = true;
        return;
    }
    openFile(formatLocalTime("%Y-%m-%d"), 0);
    if (!fileOk_) {
        std::cerr << "Logging: cannot open log file in '" << dir_ << "' -- console only.\n";
        console_ = true;
    }
    purgeOldLogs();                       // clear stale logs at startup
}

void Logger::setRetentionDays(int days) {
    std::lock_guard<std::mutex> lock(mutex_);
    retentionDays_ = days;
}

void Logger::setLevel(Level minLevel) {
    std::lock_guard<std::mutex> lock(mutex_);
    minLevel_ = minLevel;
}

void Logger::setConsole(bool on) {
    std::lock_guard<std::mutex> lock(mutex_);
    console_ = on;
}

bool Logger::isEnabled(Level lvl) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return static_cast<int>(lvl) >= static_cast<int>(minLevel_);
}

void Logger::write(Level lvl, const std::string& rawMessage) {
    const std::string message = maskSecrets(maskCredentials(rawMessage));
    const std::string ts  = formatLocalTime("%Y-%m-%d %H:%M:%S");
    const std::string iso = formatLocalTime("%Y-%m-%dT%H:%M:%S");   // ISO-ish, for the live stream
    const std::string day = formatLocalTime("%Y-%m-%d");
    std::string line = "[" + ts + "] [" + toString(lvl) + "] " + message + "\n";

    Sink sinkCopy;   // copied under the lock, invoked AFTER it is released
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (console_)
            std::clog << line;

        if (fileOk_) {
            if (day != currentDate_) {                     // new day -> new file + purge old
                openFile(day, 0);
                purgeOldLogs();
            }
            else if (bytes_ + line.size() > maxBytes_)     // size cap -> next index
                openFile(currentDate_, index_ + 1);
            file_ << line;
            file_.flush();
            bytes_ += line.size();
        } else if (!console_) {
            std::clog << line;                             // never silently drop
        }
        sinkCopy = sink_;
    }

    // Tee to the live-log forwarder OUTSIDE the lock, so a slow/failing publish
    // never blocks logging and can't deadlock by re-entering write().
    if (sinkCopy)
        sinkCopy(lvl, iso, message);
}

void Logger::setSink(Sink sink) {
    std::lock_guard<std::mutex> lock(mutex_);
    sink_ = std::move(sink);
}

LogStream::~LogStream() {
    Logger::instance().write(level_, os_.str());
}

void logException(const std::exception& ex, const std::string& where) {
    if (!where.empty()) LOGE() << "Exception at [" << where << "]: " << ex.what();
    else                LOGE() << "Exception: " << ex.what();
}

} // namespace lpr
