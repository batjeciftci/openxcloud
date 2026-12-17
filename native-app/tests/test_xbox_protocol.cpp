// Host unit tests for the pure Xbox protocol adapter + core domain/application + input state helpers.
// Build/run: tests/run-host-tests.sh (no TV, network, SDL, curl or libdatachannel needed).
#include <cstdio>
#include <string>
#include <vector>

#include "adapters/protocol/xbox/artwork_client.hpp"
#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "adapters/input/evdev/gamepad_discovery.hpp"
#include "core/application/catalog_use_case.hpp"
#include "core/application/navigation.hpp"
#include "core/domain/input.hpp"

using namespace xs;
using namespace xs::application;
using nlohmann::json;

static int g_fail = 0, g_checks = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_checks++;                                                              \
        if (!(cond)) {                                                           \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
        }                                                                        \
    } while (0)

#define CHECK_EQ(a, b)                                                           \
    do {                                                                         \
        g_checks++;                                                              \
        auto _a = (a);                                                           \
        auto _b = (b);                                                           \
        if (!(_a == _b)) {                                                       \
            g_fail++;                                                            \
            fprintf(stderr, "FAIL %s:%d: %s == %s\n", __FILE__, __LINE__, #a, #b); \
        }                                                                        \
    } while (0)

static void test_parse_titles() {
    json body = {
        {"results",
         {{{"titleId", "HALOINFINITE"},
           {"details", {{"productId", "9PP5G1F0WWL6"}, {"name", "Halo Infinite"}, {"hasEntitlement", true}}}},
          {{"titleId", "FORZAHORIZON5"},
           {"details", {{"productId", "9NKX70BBCDRN"}, {"productTitle", "Forza Horizon 5"}}}},
          {{"titleId", "NOSUCHNAME"}, {"details", {{"productId", "ABC"}}}},
          {{"titleId", "HALOINFINITE"}, {"details", {{"name", "Duplicate"}}}},
          {{"details", {{"name", "No id"}}}}}}};
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 3u);
    CHECK_EQ(titles[0].id, std::string("HALOINFINITE"));
    CHECK_EQ(titles[0].product_id, std::string("9PP5G1F0WWL6"));
    CHECK_EQ(titles[0].name, std::string("Halo Infinite"));
    CHECK_EQ(titles[1].product_id, std::string("9NKX70BBCDRN"));
    CHECK_EQ(titles[1].name, std::string("Forza Horizon 5"));
    CHECK_EQ(titles[2].name, std::string("NOSUCHNAME"));
    CHECK(titles[0].cloud_playable);
    CHECK(!titles[1].cloud_playable);
    CHECK(!titles[2].cloud_playable);
    // Explicit cloud availability wins; missing confirmation stays unplayable.
    json flagged = json::object();
    flagged["results"] = json::array({
        json{{"titleId", "CLOUDOFF"}, {"details", {{"name", "Cloud Off"}, {"hasEntitlement", true}, {"cloudPlayable", false}}}},
        json{{"titleId", "CLOUDON"}, {"details", {{"name", "Cloud On"}, {"hasEntitlement", false}, {"isCloudAvailable", true}}}},
        json{{"titleId", "STRINGOFF"}, {"details", {{"name", "String Off"}, {"cloudAvailable", "false"}}}},
        json{{"titleId", "FREE"}, {"details", {{"name", "Free"}, {"hasEntitlement", false}, {"isFreeInStore", true}}}},
        json{{"titleId", "UNKNOWN"}, {"details", {{"name", "Unknown"}}}},
    });
    auto availability = parse_titles(flagged);
    CHECK_EQ(availability.size(), 5u);
    CHECK(!availability[0].cloud_playable);
    CHECK(availability[1].cloud_playable);
    CHECK(!availability[2].cloud_playable);
    CHECK(availability[3].cloud_playable);
    CHECK(!availability[4].cloud_playable);
    // MRU uses the same shape; top-level array and "titles" key are tolerated.
    auto arr = parse_titles(json::array({{{"titleId", "T1"}, {"name", "Top Level"}}}));
    CHECK_EQ(arr.size(), 1u);
    CHECK_EQ(arr[0].name, std::string("Top Level"));
    CHECK(parse_titles(json::object()).empty());
    CHECK(parse_titles(nullptr).empty());
}

static void test_badges_filter_search() {
    json pass_details = {{"productId", "P1"},
                         {"hasEntitlement", false},
                         {"isFreeInStore", false},
                         {"programs", {"GPULTIMATE", "CALLISTO"}},
                         {"userSubscriptions", {"XGPULTIMATE"}},
                         {"earlyAccessProductIds", {"E1"}}};
    json free_details = {{"productId", "P2"},
                         {"hasEntitlement", false},
                         {"isFreeInStore", true},
                         {"programs", json::array()}};
    json owned_details = {{"productId", "P3"},
                          {"hasEntitlement", true},
                          {"isFreeInStore", false},
                          {"programs", {"GPESSENTIAL"}}};
    json body = json::object();
    body["results"] = json::array({
        json{{"titleId", "GAMEPASSGAME"}, {"details", pass_details}},
        json{{"titleId", "FREEGAME"}, {"details", free_details}},
        json{{"titleId", "OWNEDGAME"}, {"details", owned_details}},
    });
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 3u);
    CHECK(titles[0].entitlement.game_pass);
    CHECK(titles[0].entitlement.early_access);
    CHECK(!titles[0].entitlement.owned);
    CHECK(titles[0].cloud_playable);  // Game Pass program row is streamable even without hasEntitlement
    CHECK(titles[1].entitlement.free_to_play);
    CHECK(!titles[1].entitlement.game_pass);
    CHECK(titles[1].cloud_playable);
    CHECK(titles[2].entitlement.game_pass);
    CHECK(titles[2].entitlement.owned);
    CHECK(titles[2].cloud_playable);
    CHECK(matches_filters(titles[0], catalog_filter::kGamePass));
    CHECK(matches_filters(titles[0], catalog_filter::kGamePass | catalog_filter::kCloudPlayable));
    CHECK(!matches_filters(titles[0], catalog_filter::kFreeToPlay));
    CHECK(matches_filters(titles[1], catalog_filter::kFreeToPlay));
    CHECK(matches_filters(titles[1], catalog_filter::kCloudPlayable));
    CHECK(!matches_filters(titles[1], catalog_filter::kOwned));
    CHECK(matches_filters(titles[2], catalog_filter::kOwned));
    CHECK(matches_filters(titles[2], catalog_filter::kGamePass | catalog_filter::kCloudPlayable));
    CHECK(matches_filters(titles[0], catalog_filter::kAll));
    CHECK_EQ(normalize_search("  It Takes Two!  "), std::string("ittakestwo"));
    CHECK(matches_query(titles[0], "Halo Infinite", "halo inf"));
    CHECK(matches_query(titles[0], "", "gamepassg"));
    CHECK(!matches_query(titles[0], "Halo Infinite", "forza"));
    mark_recent(titles, {"OWNEDGAME", "GAMEPASSGAME"});
    CHECK(titles[2].recent);
    CHECK_EQ(titles[2].recent_rank, 0);
    CHECK(titles[0].recent);
    CHECK_EQ(titles[0].recent_rank, 1);
    CHECK(!titles[1].recent);
    CHECK(matches_filters(titles[0], catalog_filter::kRecent));
    CHECK(!matches_filters(titles[1], catalog_filter::kRecent));
    CHECK(matches_filters(titles[1], catalog_filter::kAll));
    auto counts = filter_facet_counts(titles);
    CHECK_EQ(counts.all, 3);
    CHECK_EQ(counts.recent, 2);
    CHECK_EQ(counts.game_pass, 2);
    CHECK_EQ(counts.cloud_playable, 3);
    CHECK_EQ(counts.free_to_play, 1);
    CHECK_EQ(counts.owned, 1);
}

static void test_cloud_semantics_and_duplicate_rows() {
    json body = json::object();
    body["results"] = json::array({
        json{{"titleId", "GAMEPASSNOENT"},
             {"details", {{"name", "Game Pass Program"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"programs", {"GPULTIMATE"}}}}},
        json{{"titleId", "EXPLICITOFF"},
             {"details", {{"name", "Explicit Off"}, {"hasEntitlement", true}, {"programs", {"GPULTIMATE"}},
                          {"cloudPlayable", false}}}},
        json{{"titleId", "EXPLICITON"},
             {"details", {{"name", "Explicit On"}, {"hasEntitlement", false}, {"isStreamable", true}}}},
        json{{"titleId", "ABSENT"},
             {"details", {{"name", "Absent Facts"}, {"isFreeInStore", false}}}},
        json{{"titleId", "DUP"},
             {"details", {{"productId", "DUP-P"}, {"name", "DUP"}, {"hasEntitlement", false},
                          {"programs", {"GPESSENTIAL"}}}}},
        json{{"titleId", "DUP"},
             {"details", {{"name", "Merged Cloud Title"}, {"productId", "DUP-P"}, {"hasEntitlement", true},
                          {"isFreeInStore", true}, {"cloudPlayable", true},
                          {"earlyAccessProductIds", {"E"}}}}},
    });
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 5u);
    CHECK_EQ(titles[0].id, std::string("GAMEPASSNOENT"));
    CHECK(titles[0].entitlement.game_pass);
    CHECK(titles[0].cloud_playable);
    CHECK(!titles[1].cloud_playable);  // explicit negative wins over entitlement/program
    CHECK(titles[2].cloud_playable);
    CHECK(!titles[3].cloud_playable);  // absent/false-only facts stay unconfirmed
    const auto &dup = titles[4];
    CHECK_EQ(dup.id, std::string("DUP"));
    CHECK_EQ(dup.name, std::string("Merged Cloud Title"));
    CHECK_EQ(dup.product_id, std::string("DUP-P"));
    CHECK(dup.entitlement.owned);
    CHECK(dup.entitlement.game_pass);
    CHECK(dup.entitlement.free_to_play);
    CHECK(dup.entitlement.early_access);
    CHECK(dup.cloud_playable);
    CHECK_EQ(dup.programs.size(), 1u);
}

static void test_wait_time_and_queue() {
    CHECK_EQ(format_wait_time(json{{"estimatedTotalWaitTimeInSeconds", 90}}), std::string("Estimated wait: ~2 min"));
    CHECK_EQ(format_wait_time(json{{"estimatedAllocationTimeInSeconds", 20},
                                   {"estimatedProvisioningTimeInSeconds", 10}}),
             std::string("Estimated wait: ~30 s"));
    CHECK_EQ(format_wait_time(json{{"queuePosition", 7}}), std::string("Queue position 7"));
    CHECK_EQ(format_wait_time(json{{"estimatedTotalWaitTimeInSeconds", 0}}), std::string(""));
    CHECK_EQ(format_wait_time(nullptr), std::string(""));

    auto d = queue_detail(json{{"state", "WaitingForResources"},
                               {"estimatedAllocationTimeInSeconds", 60},
                               {"queuePosition", 3},
                               {"remainingPlaytimeInSeconds", 3600}});
    CHECK(d.find("about 1 min") != std::string::npos);
    CHECK(d.find("queue position 3") != std::string::npos);
    CHECK(d.find("playtime remaining 60 min") != std::string::npos);
    CHECK_EQ(queue_detail(json{{"state", "WaitingForResources"}}), std::string(""));
}

static void test_failure() {
    auto f = describe_session_failure(
        json{{"state", "Failed"}, {"errorDetails", {{"code", "SessionNotFound"}, {"message", "gone"}}}}, "");
    CHECK(f.find("expired") != std::string::npos);
    auto g = describe_session_failure(
        json{{"state", "Failed"}, {"errorDetails", {{"code", "NoEntitlement"}, {"message", "not available"}}}}, "");
    CHECK(g.find("can't play this title") != std::string::npos);
    auto h = describe_session_failure(json{{"state", "Failed"}}, "raw failure text");
    CHECK(h.find("raw failure text") != std::string::npos);
}

static void test_device_info_and_play_body() {
    auto d = make_device_info("android", 1280, 720);
    CHECK_EQ(d["appInfo"]["env"]["clientAppId"].get<std::string>(), std::string("www.xbox.com"));
    CHECK_EQ(d["appInfo"]["env"]["clientAppType"].get<std::string>(), std::string("browser"));
    CHECK_EQ(d["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("8.5.3"));
    CHECK_EQ(d["dev"]["hw"]["sdktype"].get<std::string>(), std::string("web"));
    CHECK_EQ(d["dev"]["os"]["name"].get<std::string>(), std::string("android"));
    CHECK_EQ(d["dev"]["browser"]["browserName"].get<std::string>(), std::string("chrome"));
    CHECK_EQ(d["dev"]["displayInfo"]["dimensions"]["widthInPixels"].get<int>(), 1280);
    CHECK_EQ(d["dev"]["displayInfo"]["dimensions"]["heightInPixels"].get<int>(), 720);
    CHECK_EQ(d["dev"]["displayInfo"]["pixelDensity"]["dpiX"].get<int>(), 2);
    auto hd = make_device_info("windows", 1920, 1080);
    CHECK_EQ(hd["dev"]["os"]["name"].get<std::string>(), std::string("windows"));

    auto b = make_play_body("HALOINFINITE", "android", "de-DE", 60);
    CHECK_EQ(b["titleId"].get<std::string>(), std::string("HALOINFINITE"));
    CHECK_EQ(b["systemUpdateGroup"].get<std::string>(), std::string(""));
    CHECK_EQ(b["clientSessionId"].get<std::string>(), std::string(""));
    CHECK_EQ(b["serverId"].get<std::string>(), std::string(""));
    CHECK(b["fallbackRegionNames"].is_array());
    CHECK_EQ(b["settings"]["nanoVersion"].get<std::string>(), std::string("V3;WebrtcTransport.dll"));
    CHECK_EQ(b["settings"]["sdkType"].get<std::string>(), std::string("web"));
    CHECK_EQ(b["settings"]["osName"].get<std::string>(), std::string("android"));
    CHECK_EQ(b["settings"]["locale"].get<std::string>(), std::string("de-DE"));
    CHECK_EQ(b["settings"]["timezoneOffsetMinutes"].get<int>(), 60);
    CHECK_EQ(b["settings"]["useIceConnection"].get<bool>(), false);
}

static void test_session_urls() {
    const std::string base = "https://weu.core.gssv-play-prod.xboxlive.com/";
    const std::string sp = "v5/sessions/cloud/abc-123";
    CHECK_EQ(resolve_session_url(base, sp, "", "/state"),
             std::string("https://weu.core.gssv-play-prod.xboxlive.com/v5/sessions/cloud/abc-123/state"));
    CHECK_EQ(resolve_session_url(base, "/" + sp, "", ""),
             std::string("https://weu.core.gssv-play-prod.xboxlive.com/v5/sessions/cloud/abc-123"));
    CHECK_EQ(resolve_session_url(base, "https://other.example/v5/sessions/cloud/x", "", "/connect"),
             std::string("https://other.example/v5/sessions/cloud/x/connect"));
    CHECK_EQ(resolve_session_url(base, sp, "https://newhost.example/", "/connect"),
             std::string("https://newhost.example/v5/sessions/cloud/abc-123/connect"));
    CHECK_EQ(resolve_session_url(base, sp, "https://newhost.example/v9/sessions/cloud/xyz", "/configuration"),
             std::string("https://newhost.example/v9/sessions/cloud/xyz/configuration"));
    CHECK_EQ(resolve_session_url(base, "https://other.example/v5/sessions/cloud/x",
                                 "https://newhost.example", "/keepalive"),
             std::string("https://newhost.example/v5/sessions/cloud/x/keepalive"));
    CHECK_EQ(trim_trailing_slashes("https://x//"), std::string("https://x"));
}

static void test_uuid() {
    std::string a = uuid4();
    CHECK_EQ(a.size(), 36u);
    CHECK_EQ(a[8], '-');
    CHECK_EQ(a[13], '-');
    CHECK_EQ(a[14], '4');
    CHECK_EQ(a[18], '-');
    CHECK_EQ(a[23], '-');
    CHECK(a[19] == '8' || a[19] == '9' || a[19] == 'a' || a[19] == 'b');  // RFC 4122 variant 10xx
    CHECK(a != uuid4());
}

static void test_input_domain() {
    GamepadState p = gamepad_from_buttons(GamepadButton::kA | GamepadButton::kUp);
    CHECK_EQ(p.buttons, uint16_t(16 | 256));
    CHECK_EQ(p.lx, int16_t(0));
    GamepadState q = p;
    CHECK(gamepad_equal(p, q));
    q.buttons ^= 1;
    CHECK(!gamepad_equal(p, q));
    GamepadState ab = gamepad_from_buttons(GamepadButton::kA | GamepadButton::kX);
    GamepadState swapped = apply_controller_layout(ab, 1);
    CHECK((swapped.buttons & GamepadButton::kB) != 0);
    CHECK((swapped.buttons & GamepadButton::kA) == 0);
    GamepadState both = apply_controller_layout(ab, 3);
    CHECK((both.buttons & GamepadButton::kB) != 0);
    CHECK((both.buttons & GamepadButton::kY) != 0);
    GamepadState stick;
    stick.lx = 500;
    stick.rx = 3000;
    GamepadState dz = apply_deadzone(stick, 8);
    CHECK_EQ(dz.lx, int16_t(0));
    CHECK_EQ(dz.rx, int16_t(3000));
    CHECK(looks_like_gamepad("DualSense Wireless Controller", "", ""));
    CHECK(looks_like_gamepad("Sony Interactive Entertainment DualSense", "054c", "0ce6"));
    CHECK(looks_like_gamepad("Wireless Controller", "054c", "09cc"));
    CHECK(looks_like_gamepad("Xbox Wireless Controller", "045e", "0b13"));
    CHECK(looks_like_gamepad("8BitDo Pro 2", "", ""));
    CHECK(is_playstation_gamepad("DualSense Wireless Controller"));
    CHECK(is_playstation_gamepad("Sony Interactive Entertainment DualSense"));
    CHECK(is_playstation_gamepad("Wireless Controller"));
    CHECK(!is_playstation_gamepad("Xbox Wireless Controller"));
    CHECK(!is_playstation_gamepad("8BitDo Pro 2"));
    CHECK(!looks_like_gamepad("LGE RCU", "043e", "3001"));
    CHECK(!looks_like_gamepad("Magic Remote", "", ""));
    CHECK(!looks_like_gamepad("USB Keyboard", "046d", "c31c"));
}

static void test_restart_console_protocol() {
    auto body = make_restart_console_body("console-123", "6f9619ff-8b86-d011-b42d-00c04fc964ff");
    CHECK_EQ(body["destination"].get<std::string>(), std::string("Xbox"));
    CHECK_EQ(body["type"].get<std::string>(), std::string("Power"));
    CHECK_EQ(body["command"].get<std::string>(), std::string("Reboot"));
    CHECK_EQ(body["sessionId"].get<std::string>(), std::string("6f9619ff-8b86-d011-b42d-00c04fc964ff"));
    CHECK_EQ(body["sourceId"].get<std::string>(), std::string("com.microsoft.smartglass"));
    CHECK(body["parameters"].is_array());
    CHECK_EQ(body["parameters"].size(), 1u);
    CHECK(body["parameters"][0].is_object());
    CHECK(body["parameters"][0].empty());
    CHECK_EQ(body["linkedXboxId"].get<std::string>(), std::string("console-123"));

    auto ok = parse_restart_console_response(200, json{{"status", {{"errorCode", "OK"}}}});
    CHECK(ok.ok);
    CHECK(ok.detail.empty());
    auto ok_snake = parse_restart_console_response(200, json{{"status", {{"error_code", "OK"}}}});
    CHECK(ok_snake.ok);
    auto declined = parse_restart_console_response(
        200, json{{"status", {{"errorCode", "RemoteManagementDisabled"},
                              {"errorMessage", "Enable remote features on your Xbox."}}}});
    CHECK(!declined.ok);
    CHECK_EQ(declined.code, std::string("RemoteManagementDisabled"));
    CHECK(declined.detail.find("RemoteManagementDisabled") != std::string::npos);
    CHECK(declined.detail.find("Enable remote features") != std::string::npos);
    auto declined_snake = parse_restart_console_response(
        200, json{{"status", {{"error_code", "NATBlocked"}, {"error_message", "NAT traversal failed."}}}});
    CHECK(!declined_snake.ok);
    CHECK(declined_snake.detail.find("NATBlocked") != std::string::npos);
    CHECK(declined_snake.detail.find("NAT traversal failed") != std::string::npos);
    auto http_err = parse_restart_console_response(403, json{{"status", {{"errorCode", "Forbidden"}}}});
    CHECK(!http_err.ok);
    CHECK(http_err.detail.find("403") != std::string::npos);
    CHECK(http_err.detail.find("Forbidden") != std::string::npos);
    auto no_response = parse_restart_console_response(0, nullptr);
    CHECK(!no_response.ok);
    CHECK(no_response.detail.find("did not respond") != std::string::npos);
    auto malformed = parse_restart_console_response(200, nullptr);
    CHECK(!malformed.ok);
    CHECK(!malformed.detail.empty());
    CHECK(parse_restart_console_response(204, nullptr).ok);
}

static void test_artwork_url_selection() {
    struct FakeHttp : ports::HttpPort {
        ports::HttpResponse response;
        Result<ports::HttpResponse> send(const ports::HttpRequest &) override { return response; }
    };
    FakeHttp http;
    http.response.status = 200;
    auto image = [](const char *purpose, const char *uri) {
        return json{{"ImagePurpose", purpose}, {"Uri", uri}};
    };
    auto product = [&](const char *id, const char *title, json images) {
        return json{{"ProductId", id},
                    {"LocalizedProperties",
                     json::array({json{{"ProductTitle", title}, {"Images", std::move(images)}}})}};
    };
    http.response.body =
        json{{"Products",
              json::array(
                  {product("P1", "Halo Infinite",
                           json::array({image("Poster", "//img.example/poster.jpg"),
                                        image("BoxArt", "//img.example/box.jpg"),
                                        image("SuperHeroArt", "//img.example/hero.jpg"),
                                        image("BrandedKeyArt", "//img.example/branded.jpg")})),
                   product("P2", "Poster Only", json::array({image("Poster", "//img.example/poster2.jpg")})),
                   product("P3", "Key Art Only",
                           json::array({image("BrandedKeyArt", "//img.example/key3.jpg")}))})}}
            .dump();
    XboxArtworkClient client(http);
    auto result = client.fetch_meta({"P1", "P2", "P3"});
    CHECK(result.ok());
    if (!result.ok()) return;
    CHECK_EQ(result->size(), 3u);
    const auto &p1 = (*result)[0];
    CHECK_EQ(p1.tile_url, std::string("https://img.example/box.jpg?w=360&h=540&format=jpg&q=85"));
    CHECK_EQ(p1.hero_url, std::string("https://img.example/hero.jpg?w=1280&h=720&format=jpg&q=85"));
    const auto &p2 = (*result)[1];
    CHECK_EQ(p2.tile_url, std::string("https://img.example/poster2.jpg?w=360&h=540&format=jpg&q=85"));
    CHECK(p2.hero_url.empty());  // portrait Poster is never requested as a full-bleed backdrop
    const auto &p3 = (*result)[2];
    CHECK(p3.tile_url.empty());
    CHECK_EQ(p3.hero_url, std::string("https://img.example/key3.jpg?w=1280&h=720&format=jpg&q=85"));
}

static void test_sdp_bitrate_patch() {
    const std::string sdp = "v=0\r\nm=audio 9 UDP/TLS/RTP/SAVPF 111\r\nc=IN IP4 0.0.0.0\r\n"
                            "m=video 9 UDP/TLS/RTP/SAVPF 99 101\r\nc=IN IP4 0.0.0.0\r\na=mid:1\r\n";
    auto patched = patch_sdp_video_bitrate(sdp, 12000);
    CHECK(patched.find("m=video 9 UDP/TLS/RTP/SAVPF 99 101\r\nc=IN IP4 0.0.0.0\r\nb=AS:12000\r\n") !=
          std::string::npos);
    CHECK(patched.find("m=audio 9 UDP/TLS/RTP/SAVPF 111\r\nc=IN IP4 0.0.0.0\r\nm=video") != std::string::npos);
    CHECK_EQ(patch_sdp_video_bitrate(sdp, 0), sdp);
    const std::string existing = "v=0\nm=video 9 RTP/AVP 99\nc=IN IP4 0.0.0.0\nb=AS:8000\na=mid:1\nm=audio 9 RTP/AVP 111\n";
    auto replaced = patch_sdp_video_bitrate(existing, 6000);
    CHECK(replaced.find("b=AS:6000") != std::string::npos);
    CHECK(replaced.find("b=AS:8000") == std::string::npos);
    CHECK_EQ(patch_sdp_video_bitrate("v=0\nm=audio 9 RTP/AVP 111\n", 6000), std::string("v=0\nm=audio 9 RTP/AVP 111\n"));
    // CRLF with a trailing newline keeps the exact line ending count.
    const std::string crlf = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 99\r\nc=IN IP4 0.0.0.0\r\na=mid:1\r\n";
    const std::string expected = "v=0\r\nm=video 9 UDP/TLS/RTP/SAVPF 99\r\nc=IN IP4 0.0.0.0\r\nb=AS:9000\r\na=mid:1\r\n";
    CHECK_EQ(patch_sdp_video_bitrate(crlf, 9000), expected);
}

int main() {
    test_parse_titles();
    test_badges_filter_search();
    test_cloud_semantics_and_duplicate_rows();
    test_wait_time_and_queue();
    test_failure();
    test_device_info_and_play_body();
    test_session_urls();
    test_restart_console_protocol();
    test_artwork_url_selection();
    test_sdp_bitrate_patch();
    test_uuid();
    test_input_domain();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
