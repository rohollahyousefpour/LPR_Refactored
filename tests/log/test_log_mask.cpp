// No camera user name or password may reach the log file, whatever the level.
#include "lpr/Log.h"
#include "../lpr_check.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>

using lpr::maskCredentials;

int main() {
    LPR_CHECK(maskCredentials("open rtsp://user:pw@10.0.0.1:554/main failed") == "open rtsp://***@10.0.0.1:554/main failed");
    LPR_CHECK(maskCredentials(R"({"a":"rtsp://u:p@h/1","b":"rtsp://u:p@h/2"})") == R"({"a":"rtsp://***@h/1","b":"rtsp://***@h/2"})");
    // '@', ':' and '/' inside the password.
    LPR_CHECK(maskCredentials("rtsp://u:p@s:/s@h/main") == "rtsp://***@h/main");
    LPR_CHECK(maskCredentials("cut {\"x\":\"rtsp://user:p ...(truncated)") == "cut {\"x\":\"rtsp://*** ...(truncated)");
    // Nothing to hide.
    LPR_CHECK(maskCredentials("nats://127.0.0.1:4222 mail a@b") == "nats://127.0.0.1:4222 mail a@b");
    LPR_CHECK(maskCredentials("") == "");

    using lpr::maskSecrets;
    LPR_CHECK(maskSecrets("subscribed to response.token.abcdef123") == "subscribed to response.token.abcd***");
    LPR_CHECK(maskSecrets("received subject='response.token.abcdef123' bytes=37") == "received subject='response.token.abcd***' bytes=37");
    LPR_CHECK(maskSecrets("response.token.ab") == "response.token.***");
    LPR_CHECK(maskSecrets(R"({"token":"abcdef123","camera_password" : "p\"wxyz","n":1})") == R"({"token":"abcd***","camera_password" : "***","n":1})");
    LPR_CHECK(maskSecrets(R"(cut {"auth_token":"abcdef)") == R"(cut {"auth_token":"abcd***)");
    LPR_CHECK(maskSecrets("no token (AUTH_TOKEN); response.1 token: 5") == "no token (AUTH_TOKEN); response.1 token: 5");

    const auto dir = std::filesystem::temp_directory_path() / "lpr_test_log_mask";
    std::filesystem::remove_all(dir);
    std::string forwarded;
    lpr::Logger::instance().setSink([&](lpr::Level, const std::string&, const std::string& m) { forwarded += m; });
    lpr::Logger::instance().init("mask", dir.string());
    LOGD() << "dump rtsp://user:secret@10.0.0.1/main";
    LOGE() << "error rtsp://user:secret@10.0.0.1/main";
    LOGI() << "NatsTransport: subscribed to response.token.abcdSECRETTOKEN";
    lpr::Logger::instance().setSink(nullptr);
    std::stringstream file;
    for (const auto& e : std::filesystem::directory_iterator(dir)) file << std::ifstream(e.path()).rdbuf();
    LPR_CHECK(file.str().find("10.0.0.1") != std::string::npos);
    LPR_CHECK(file.str().find("secret") == std::string::npos);
    LPR_CHECK(forwarded.find("secret") == std::string::npos);
    LPR_CHECK(file.str().find("response.token.abcd***") != std::string::npos);
    LPR_CHECK(file.str().find("SECRETTOKEN") == std::string::npos);
    LPR_CHECK(forwarded.find("SECRETTOKEN") == std::string::npos);

    if (LPR_TEST_RESULT() == 0) std::cout << "log_mask: OK\n";
    return LPR_TEST_RESULT();
}
