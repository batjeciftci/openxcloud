// Host tests for webOS Luna bluetooth2 status parsing, access-denial detection, and stderr redaction.
#include <cstdio>
#include <string>

#include "adapters/webos_luna.hpp"

using namespace xs::webos;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                                          \
    do {                                                                                     \
        g_checks++;                                                                          \
        if (!(cond)) {                                                                       \
            g_fail++;                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
        }                                                                                    \
    } while (0)

#define CHECK_EQ(a, b)                                                                        \
    do {                                                                                      \
        g_checks++;                                                                           \
        auto _a = (a);                                                                        \
        auto _b = (b);                                                                        \
        if (!(_a == _b)) {                                                                    \
            g_fail++;                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b);            \
        }                                                                                     \
    } while (0)

static void test_bt_adapter_status() {
    // Available: flat powered flag and adapters[] array variants.
    auto flat_on = parse_bt_adapter_status(R"({"returnValue":true,"powered":true})");
    CHECK(flat_on.state == BtAdapterState::Available);
    CHECK(flat_on.error.empty());

    auto array_on = parse_bt_adapter_status(R"({"returnValue":true,"adapters":[{"powered":true,"available":true}]})");
    CHECK(array_on.state == BtAdapterState::Available);

    auto minimal_ok = parse_bt_adapter_status(R"({"returnValue":true})");
    CHECK(minimal_ok.state == BtAdapterState::Available);

    // Powered off: reachable bluetooth2 adapter with powered == false.
    auto flat_off = parse_bt_adapter_status(R"({"returnValue":true,"powered":false})");
    CHECK(flat_off.state == BtAdapterState::PoweredOff);
    CHECK_EQ(flat_off.error, std::string("Turn on Bluetooth in TV Settings, then scan again."));

    auto array_off = parse_bt_adapter_status(R"({"returnValue":true,"adapters":[{"powered":false}]})");
    CHECK(array_off.state == BtAdapterState::PoweredOff);
    CHECK_EQ(array_off.error, std::string("Turn on Bluetooth in TV Settings, then scan again."));

    // Unavailable: empty response, malformed JSON, denied returnValue, empty adapters list, missing returnValue.
    auto empty = parse_bt_adapter_status("");
    CHECK(empty.state == BtAdapterState::Unavailable);
    CHECK_EQ(empty.error, std::string("The TV's Bluetooth service did not answer."));

    auto malformed = parse_bt_adapter_status("{not json");
    CHECK(malformed.state == BtAdapterState::Unavailable);
    CHECK_EQ(malformed.error, std::string("The TV's Bluetooth service did not answer."));

    auto denied = parse_bt_adapter_status(R"({"returnValue":false,"errorText":"Denied method call"})");
    CHECK(denied.state == BtAdapterState::Unavailable);
    CHECK_EQ(denied.error, std::string("Denied method call"));

    auto no_adapter = parse_bt_adapter_status(R"({"returnValue":true,"adapters":[]})");
    CHECK(no_adapter.state == BtAdapterState::Unavailable);

    auto missing_rv = parse_bt_adapter_status(R"({"powered":true})");
    CHECK(missing_rv.state == BtAdapterState::Unavailable);
}

static void test_access_denied_detection() {
    CHECK(is_luna_access_denied(R"({"returnValue":false,"errorText":"Denied method call"})"));
    CHECK(is_luna_access_denied("ERROR: Permission denied"));
    CHECK(is_luna_access_denied(R"({"returnValue":false,"errorText":"Service does not exist"})"));
    CHECK(is_luna_access_denied("Unknown service com.webos.service.bluetooth2"));
    CHECK(!is_luna_access_denied(R"({"returnValue":false,"errorText":"Bluetooth is turned off"})"));
    CHECK(!is_luna_access_denied(R"({"returnValue":true,"powered":true})"));
    CHECK(!is_luna_access_denied(""));
}

static void test_stderr_sanitization() {
    const std::string raw = "  ERROR:\tfailed for device AA:BB:CC:DD:EE:FF\nand 11-22-33-44-55-66\r\n";
    const std::string clean = sanitize_luna_stderr(raw);
    CHECK_EQ(clean, std::string("ERROR: failed for device <mac> and <mac>"));
    CHECK(clean.find("AA:BB") == std::string::npos);
    CHECK(clean.find("11-22") == std::string::npos);

    const std::string capped = sanitize_luna_stderr(std::string(400, 'x'), 64);
    CHECK_EQ(capped.size(), 64u);
}

int main() {
    test_bt_adapter_status();
    test_access_denied_detection();
    test_stderr_sanitization();
    printf("webos-luna: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
