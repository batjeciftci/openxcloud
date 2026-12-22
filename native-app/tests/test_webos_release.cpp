// Host tests for /etc/starfish-release fallback parsing and release-gated pairing capability.
#include <cstdio>
#include <string>
#include <vector>

#include "adapters/platform/webos/webos_release.hpp"

using namespace xs;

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

int main() {
    CHECK_EQ(parse_starfish_release("Rockhopper release 3.9.3-6280413 (dreadlocks2-dudhwa)\n"),
             std::string("3.9.3"));
    CHECK_EQ(parse_starfish_release("webOS release 4.10.2\n"), std::string("4.10.2"));
    CHECK_EQ(parse_starfish_release("release 5.1.0.1 build\n"), std::string("5.1.0.1"));
    CHECK_EQ(parse_starfish_release("Rockhopper release-\n"), std::string());
    CHECK_EQ(parse_starfish_release("Rockhopper 3.9.3\n"), std::string());
    CHECK_EQ(parse_starfish_release(""), std::string());
    CHECK(webos_bluetooth2_pairing_supported({4, 0, 0}));
    CHECK(webos_bluetooth2_pairing_supported({4, 10, 2}));
    CHECK(!webos_bluetooth2_pairing_supported({3, 5, 0}));
    CHECK(!webos_bluetooth2_pairing_supported({3, 9, 3}));
    CHECK(!webos_bluetooth2_pairing_supported({5, 0, 0}));
    CHECK(!webos_bluetooth2_pairing_supported({11, 2, 0}));
    CHECK(!webos_bluetooth2_pairing_supported({}));
    // The TV remote Guide key is claimed only where the key filter honors the access policy:
    // webOS 4.5 (starfish 4.10) and later; webOS 4.0 (starfish 4.4) and 3.x keep TV Guide.
    CHECK(webos_remote_guide_key_supported({4, 10, 2}));
    CHECK(webos_remote_guide_key_supported({5, 6, 1}));
    CHECK(webos_remote_guide_key_supported({6, 6, 0}));
    CHECK(webos_remote_guide_key_supported({9, 2, 1}));
    CHECK(webos_remote_guide_key_supported({10, 3, 1}));
    CHECK(webos_remote_guide_key_supported({11, 2, 0}));
    CHECK(!webos_remote_guide_key_supported({4, 4, 0}));
    CHECK(!webos_remote_guide_key_supported({3, 9, 3}));
    CHECK(!webos_remote_guide_key_supported({4}));
    CHECK(!webos_remote_guide_key_supported({}));
    printf("webos-release: %d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
