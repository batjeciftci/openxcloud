#include "adapters/platform/webos/webos_screenshot.hpp"

#include <unistd.h>

#include <cstdio>
#include <string>
#include <vector>

#include "adapters/platform/webos/webos_luna.hpp"

namespace xs::webos {
namespace {

constexpr size_t kMaxCaptureBytes = 32u * 1024u * 1024u;

bool read_file(const std::string &path, std::vector<uint8_t> &out) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    uint8_t buf[16384];
    size_t n = 0;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        if (out.size() + n > kMaxCaptureBytes) {
            ok = false;
            break;
        }
        out.insert(out.end(), buf, buf + n);
    }
    if (ferror(f)) ok = false;
    fclose(f);
    return ok && !out.empty();
}

}  // namespace

bool capture_screen_composite(std::vector<uint8_t> &png, std::string &error) {
    png.clear();
    error.clear();
    const char *const services[] = {
        "luna://com.webos.service.tv.capture/executeOneShot",
        "luna://com.webos.service.capture/executeOneShot",
    };
    const std::string path = "/tmp/xcloud-diag-" + std::to_string(static_cast<long long>(getpid())) + ".png";
    for (const char *uri : services) {
        unlink(path.c_str());
        std::string body = "{\"path\":\"" + path +
                           "\",\"method\":\"SCREEN_WITH_SOURCE_VIDEO\",\"format\":\"PNG\"}";
        luna_send(uri, body, 6000);
        std::vector<uint8_t> bytes;
        bool ok = read_file(path, bytes);
        unlink(path.c_str());
        if (ok) {
            png = std::move(bytes);
            return true;
        }
    }
    error = "webOS screenshot service unavailable (com.webos.service.tv.capture / com.webos.service.capture; "
            "DEVICE composite capture needs a TV/firmware exposing executeOneShot)";
    return false;
}

}  // namespace xs::webos
