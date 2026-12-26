// Host unit tests for the pure Xbox protocol adapter + core domain/application + input state helpers.
// Build/run: tests/run-host-tests.sh (no TV, network, SDL, curl or libdatachannel needed).
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "adapters/fake/fake_ports.hpp"
#include "adapters/protocol/xbox/artwork_client.hpp"
#include "adapters/protocol/xbox/social_client.hpp"
#include "adapters/protocol/xbox/xbox_protocol.hpp"
#include "webos/adapters/evdev/gamepad_discovery.hpp"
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
    CHECK(!titles[0].cloud_playable);  // Game Pass program alone is not cloud playable without account access
    CHECK(titles[1].entitlement.free_to_play);
    CHECK(!titles[1].entitlement.game_pass);
    CHECK(titles[1].cloud_playable);
    CHECK(titles[2].entitlement.game_pass);
    CHECK(titles[2].entitlement.owned);
    CHECK(titles[2].cloud_playable);
    CHECK(matches_filters(titles[0], catalog_filter::kGamePass));
    CHECK(!matches_filters(titles[0], catalog_filter::kCloudPlayable));
    CHECK(!matches_filters(titles[0], catalog_filter::kGamePass | catalog_filter::kCloudPlayable));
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
    CHECK_EQ(counts.cloud_playable, 2);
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
                          {"isFreeInStore", true},
                          {"earlyAccessProductIds", {"E"}}}}},
    });
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 5u);
    CHECK_EQ(titles[0].id, std::string("GAMEPASSNOENT"));
    CHECK(titles[0].entitlement.game_pass);
    CHECK(!titles[0].cloud_playable);  // Game Pass program + no account access is unavailable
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
    CHECK(dup.cloud_playable);  // access facts merged from either scope preserve playability
    CHECK_EQ(dup.programs.size(), 1u);

    // Duplicate Game Pass-only console rows stay unavailable across scopes; a genuine
    // entitlement from either scope restores playability and is preserved on the merge.
    json duplicate_gp = json::object();
    duplicate_gp["results"] = json::array({
        json{{"titleId", "DUPCONSOLE"},
             {"details", {{"name", "Console Game Pass"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"programs", {"GPULTIMATE"}}}}},
        json{{"titleId", "DUPCONSOLE"},
             {"details", {{"name", "Console Game Pass"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userSubscriptions", {"GPULTIMATE"}}}}},
        json{{"titleId", "DUPACCESS"},
             {"details", {{"name", "Owned Cloud"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"programs", {"GPULTIMATE"}}}}},
        json{{"titleId", "DUPACCESS"},
             {"details", {{"name", "Owned Cloud"}, {"hasEntitlement", true}, {"isFreeInStore", false}}}},
    });
    auto duplicates = parse_titles(duplicate_gp);
    CHECK_EQ(duplicates.size(), 2u);
    CHECK_EQ(duplicates[0].id, std::string("DUPCONSOLE"));
    CHECK(duplicates[0].entitlement.game_pass);
    CHECK(!duplicates[0].cloud_playable);
    CHECK_EQ(duplicates[1].id, std::string("DUPACCESS"));
    CHECK(duplicates[1].entitlement.game_pass);
    CHECK(duplicates[1].entitlement.owned);
    CHECK(duplicates[1].cloud_playable);
}

static void test_user_program_cloud_access() {
    json mixed_programs = json::array();
    mixed_programs.push_back(42);
    mixed_programs.push_back(nullptr);
    mixed_programs.push_back("UNKNOWN");
    json body = json::object();
    body["results"] = json::array({
        json{{"titleId", "USERPROGCALLISTO"},
             {"details", {{"name", "Callisto"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"programs", {"GPULTIMATE"}}, {"userPrograms", {"CALLISTO"}}}}},
        json{{"titleId", "USERPROGF2P"},
             {"details", {{"name", "F2P"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {"f2p"}}}}},
        json{{"titleId", "USERPROGBYOG"},
             {"details", {{"name", "BYOG"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {" BYOG "}}}}},
        json{{"titleId", "USERPROGFERDINAND"},
             {"details", {{"name", "Ferdinand"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {"FERDINAND"}}}}},
        json{{"titleId", "USERPROGUNKNOWN"},
             {"details", {{"name", "Unknown"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"programs", {"GPULTIMATE"}}, {"userPrograms", {"UNKNOWN"}}}}},
        json{{"titleId", "USERPROGMALFORMED"},
             {"details", {{"name", "Malformed"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", "CALLISTO"}}}},
        json{{"titleId", "USERPROGMIXED"},
             {"details", {{"name", "Mixed"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", mixed_programs}}}},
    });
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 7u);
    CHECK(titles[0].cloud_playable);
    CHECK(titles[1].cloud_playable);
    CHECK(titles[2].cloud_playable);
    CHECK(titles[3].cloud_playable);
    CHECK(!titles[4].cloud_playable);  // unknown account program does not grant cloud access
    CHECK(!titles[5].cloud_playable);  // malformed non-array userPrograms is ignored
    CHECK(!titles[6].cloud_playable);
}

static void test_owned_non_cloud_user_programs() {
    json body = json::object();
    body["results"] = json::array({
        json{{"titleId", "OWNEDEMPTY"},
             {"details", {{"name", "Owned Empty"}, {"hasEntitlement", true},
                          {"userPrograms", json::array()}}}},
        json{{"titleId", "FREEEMPTY"},
             {"details", {{"name", "Free Empty"}, {"isFreeInStore", true},
                          {"userPrograms", json::array()}}}},
        json{{"titleId", "OWNEDBYOG"},
             {"details", {{"name", "Owned BYOG"}, {"hasEntitlement", true},
                          {"userPrograms", {"BYOG"}}}}},
        json{{"titleId", "OWNEDCALLISTO"},
             {"details", {{"name", "Owned Callisto"}, {"hasEntitlement", true},
                          {"userPrograms", {"CALLISTO"}}}}},
        json{{"titleId", "OWNEDUNKNOWN"},
             {"details", {{"name", "Owned Unknown"}, {"hasEntitlement", true},
                          {"userPrograms", {"UNKNOWN"}}}}},
        json{{"titleId", "TOPLEVELEMPTY"},
             {"hasEntitlement", true}, {"userPrograms", json::array()},
             {"details", {{"name", "Top-level userPrograms"}}}},
        json{{"titleId", "MALFORMEDOWNED"},
             {"details", {{"name", "Malformed Owned"}, {"hasEntitlement", true},
                          {"userPrograms", "CALLISTO"}}}},
        json{{"titleId", "MERGEDPROG"},
             {"details", {{"name", "Merged Empty"}, {"hasEntitlement", true},
                          {"userPrograms", json::array()}}}},
        json{{"titleId", "MERGEDPROG"},
             {"details", {{"name", "Merged BYOG"}, {"userPrograms", {"BYOG"}}}}},
    });
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 8u);
    CHECK(titles[0].entitlement.owned);
    CHECK(!titles[0].cloud_playable);
    CHECK(titles[1].entitlement.free_to_play);
    CHECK(!titles[1].cloud_playable);
    CHECK(titles[2].cloud_playable);
    CHECK(titles[3].cloud_playable);
    CHECK(titles[4].entitlement.owned);
    CHECK(!titles[4].cloud_playable);
    CHECK(!titles[5].cloud_playable);
    CHECK(titles[6].cloud_playable);  // malformed non-array userPrograms is not authoritative
    CHECK(titles[7].entitlement.owned);
    CHECK(titles[7].cloud_playable);
}

static void test_subscription_programs() {
    CHECK(is_ea_play_program("EAPLAY"));
    CHECK(is_ea_play_program("ea_play"));
    CHECK(is_ea_play_program("EAACCESS"));
    CHECK(is_ea_play_program("EA_ACCESS"));
    CHECK(is_ea_play_program("EAPLAYPRO"));
    CHECK(!is_ea_play_program("GPULTIMATE"));
    CHECK(!is_ea_play_program(""));
    CHECK(is_ubisoft_plus_program("UBISOFT"));
    CHECK(is_ubisoft_plus_program("UBISOFTPLUS"));
    CHECK(is_ubisoft_plus_program("UBISOFT+"));
    CHECK(is_ubisoft_plus_program("UBIPLUS"));
    CHECK(is_ubisoft_plus_program("ubi_plus"));
    CHECK(is_ubisoft_plus_program("UPLAY"));
    CHECK(!is_ubisoft_plus_program("GPULTIMATE"));
    CHECK(!is_ubisoft_plus_program("CALLISTO"));

    json body = json::object();
    body["results"] = json::array({
        json{{"titleId", "EAPLAYGAME"},
             {"details", {{"name", "EA Play"}, {"programs", {"EAPLAY"}}}}},
        json{{"titleId", "EAACCESSGAME"},
             {"details", {{"name", "EA Access"}, {"programs", {"EA_ACCESS"}}}}},
        json{{"titleId", "UBISOFTGAME"},
             {"details", {{"name", "Ubisoft+"}, {"programs", {"UBISOFT+"}}}}},
        json{{"titleId", "UBISOFTPLUSGAME"},
             {"details", {{"name", "Ubisoft Plus"}, {"programs", {"UBISOFTPLUS"}}}}},
        json{{"titleId", "UBIPLUSGAME"},
             {"details", {{"name", "Ubi+"}, {"programs", {"UBI_PLUS"}}}}},
        json{{"titleId", "UPLAYGAME"},
             {"details", {{"name", "Uplay"}, {"programs", {"UPLAY"}}}}},
        json{{"titleId", "PLAIN"},
             {"details", {{"name", "Plain"}, {"programs", {"GPULTIMATE"}}}}},
    });
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 7u);
    CHECK(titles[0].entitlement.ea_play);
    CHECK(!titles[0].entitlement.ubisoft_plus);
    CHECK(titles[1].entitlement.ea_play);
    CHECK(titles[2].entitlement.ubisoft_plus);
    CHECK(titles[3].entitlement.ubisoft_plus);
    CHECK(titles[4].entitlement.ubisoft_plus);
    CHECK(titles[5].entitlement.ubisoft_plus);
    CHECK(titles[6].entitlement.game_pass);
    CHECK(!titles[6].entitlement.ea_play);
    CHECK(!titles[6].entitlement.ubisoft_plus);

    Game into;
    into.id = "MERGED";
    into.entitlement.ea_play = true;
    Game from;
    from.id = "MERGED";
    from.programs = {"UBI_PLUS", "EA_ACCESS"};
    merge_game_record(into, from);
    CHECK(into.entitlement.ea_play);
    CHECK(into.entitlement.ubisoft_plus);
    CHECK_EQ(into.programs.size(), 2u);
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

    // Remaining playtime bounds: finite values clamp to INT_MAX; invalid/negative/NaN yield 0.
    CHECK_EQ(parse_remaining_playtime_seconds(json{{"remainingPlaytimeInSeconds", 1e20}}),
             std::numeric_limits<int>::max());
    CHECK_EQ(parse_remaining_playtime_seconds(json{{"remainingPlaytimeInSeconds", 1e300}}),
             std::numeric_limits<int>::max());
    CHECK_EQ(parse_remaining_playtime_seconds(json{{"remainingPlaytimeInSeconds", -10}}), 0);
    CHECK_EQ(parse_remaining_playtime_seconds(json{{"remainingPlaytimeInSeconds", 0}}), 0);
    CHECK_EQ(parse_remaining_playtime_seconds(json{{"remainingPlaytimeInSeconds", "nan"}}), 0);
    CHECK_EQ(parse_remaining_playtime_seconds(json{{"remainingPlaytimeInSeconds", "3600"}}), 3600);
    CHECK_EQ(parse_remaining_playtime_seconds(json{{"waitingTimes", {{"remainingPlaytimeInSeconds", 2640}}}}),
             2640);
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

static void test_keepalive_expiry() {
    CHECK(keepalive_reports_session_ended(404, ""));
    CHECK(keepalive_reports_session_ended(200, "{\"errorCode\":\"SessionNotActive\"}"));
    CHECK(keepalive_reports_session_ended(200, "{\"errorCode\":\"SessionNotFound\"}"));
    CHECK(!keepalive_reports_session_ended(200, "{\"state\":\"Active\"}"));
    CHECK(!keepalive_reports_session_ended(500, "InternalServerError"));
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
    CHECK(dz.rx > 0);
    CHECK(dz.rx < 1000);  // radial deadzone rescales the remaining travel
    GamepadState diagonal;
    diagonal.lx = 1200;
    diagonal.ly = 1200;  // each axis below 8%, radial magnitude ~5.2%
    GamepadState dz_diag = apply_deadzone(diagonal, 8);
    CHECK_EQ(dz_diag.lx, int16_t(0));
    CHECK_EQ(dz_diag.ly, int16_t(0));
    GamepadState full;
    full.lx = 32767;
    full.ly = 0;
    GamepadState dz_full = apply_deadzone(full, 15);
    CHECK_EQ(dz_full.lx, int16_t(32767));
    CHECK(is_playstation_gamepad("DualSense Wireless Controller"));
    CHECK(is_playstation_gamepad("Sony Interactive Entertainment DualSense"));
    CHECK(is_playstation_gamepad("Wireless Controller"));
    CHECK(!is_playstation_gamepad("Xbox Wireless Controller"));
    CHECK(!is_playstation_gamepad("8BitDo Pro 2"));
    CHECK(is_remote_input_name("LGE RCU"));
    CHECK(is_remote_input_name("Magic Remote"));
    CHECK(is_remote_input_name("Smart Remote RCU Input, LGE Network Input"));
    CHECK(!is_remote_input_name("Microsoft X-Box 360 pad"));
    CHECK(!is_remote_input_name("MANBA ONE"));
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

static void test_display_catalog_rich_metadata_and_merge() {
    struct FakeHttp : ports::HttpPort {
        ports::HttpResponse response;
        Result<ports::HttpResponse> send(const ports::HttpRequest &) override { return response; }
    };
    FakeHttp http;
    http.response.status = 200;
    http.response.body =
        json{{"Products",
              json::array({
                  json{{"ProductId", "P_RICH"},
                       {"LocalizedProperties",
                        json::array({json{{"ProductTitle", "Starfield"},
                                          {"PublisherName", "  Bethesda Softworks  "},
                                          {"ShortDescription", "  Explore\r\n  the   settled\tsystems.  "},
                                          {"Description", "Fallback long description"},
                                          {"Languages", json::array({"en-US", "fr-FR", "de-DE", "es-ES"})},
                                          {"Images", json::array({json{{"ImagePurpose", "BoxArt"},
                                                                       {"Uri", "//img.example/sf.jpg"}}})}}})},
                       {"Properties",
                        {{"Category", "  Role playing  "},
                         {"Attributes",
                          json::array({json{{"Name", "ConsoleGen9Optimized"}},
                                       json{{"Name", "CapabilitySmartDelivery"}},
                                       json{{"Name", "CapabilityXboxLiveAchievements"}},
                                       json{{"Name", "CapabilityXboxLiveCloudSaves"}},
                                       json{{"Name", "CapabilityKeyboardAndMouse"}},
                                       json{{"Name", "TouchControls"}}})}}},
                       {"MarketProperties",
                        json::array({json{{"ContentRatings",
                                           json::array({json{{"RatingSystem", "ESRB"}, {"RatingId", "ESRB:M"}},
                                                        json{{"RatingSystem", "PEGI"}, {"RatingId", "PEGI:18"}}})}}})}},
                  json{{"ProductId", "P_FALLBACK"},
                       {"LocalizedProperties",
                        json::array({json{{"ProductTitle", "Indie Quest"},
                                          {"PublisherName", "Small Studio"},
                                          {"Description", "A cozy adventure."},
                                          {"Images", json::array({json{{"ImagePurpose", "Poster"},
                                                                       {"Uri", "//img.example/iq.jpg"}}})}}})},
                       {"Properties",
                        {{"Category", "Adventure"},
                         {"Languages", json::array({"en-US", "ja-JP"})},
                         {"Capabilities", {{"KeyboardAndMouse", true}, {"CloudSaves", false}}}}},
                       {"MarketProperties",
                        json::array({json{{"ContentRatings",
                                           json::array({json{{"RatingSystem", "ESRB"}, {"RatingId", "ESRB:T"}}})}}})}},
              })}}
            .dump();
    XboxArtworkClient client(http);
    auto result = client.fetch_meta({"P_RICH", "P_FALLBACK"});
    CHECK(result.ok());
    if (!result.ok()) return;
    CHECK_EQ(result->size(), 2u);

    const auto &rich = (*result)[0];
    CHECK_EQ(rich.publisher, std::string("Bethesda Softworks"));
    CHECK_EQ(rich.description, std::string("Explore the settled systems."));
    CHECK_EQ(rich.genre, std::string("Role playing"));
    CHECK_EQ(rich.age_rating, std::string("PEGI 18"));
    CHECK_EQ(rich.supported_language_count, 4);
    CHECK(rich.capabilities.optimized_nextgen);
    CHECK(rich.capabilities.smart_delivery);
    CHECK(rich.capabilities.achievements);
    CHECK(rich.capabilities.cloud_saves);
    CHECK(rich.capabilities.mouse_keyboard);
    CHECK(rich.capabilities.touch_controls);

    const auto &fb = (*result)[1];
    CHECK_EQ(fb.publisher, std::string("Small Studio"));
    CHECK_EQ(fb.description, std::string("A cozy adventure."));
    CHECK_EQ(fb.genre, std::string("Adventure"));
    CHECK_EQ(fb.age_rating, std::string("ESRB T"));
    CHECK_EQ(fb.supported_language_count, 2);
    CHECK(fb.capabilities.mouse_keyboard);
    CHECK(!fb.capabilities.cloud_saves);
    CHECK(!fb.capabilities.touch_controls);

    // merge_game_record keeps non-empty strings, max language count, newest timestamp, OR capabilities.
    Game into;
    into.id = "G1";
    into.publisher = "Orig Pub";
    into.supported_language_count = 3;
    into.last_played_epoch = 1700000000;
    into.capabilities.achievements = true;

    Game from;
    from.id = "G1";
    from.publisher = "Other Pub";
    from.description = "Merged description";
    from.genre = "Action";
    from.age_rating = "PEGI 12";
    from.supported_language_count = 7;
    from.last_played_epoch = 1700000500;
    from.capabilities.cloud_saves = true;
    from.capabilities.touch_controls = true;

    merge_game_record(into, from);
    CHECK_EQ(into.publisher, std::string("Orig Pub"));
    CHECK_EQ(into.description, std::string("Merged description"));
    CHECK_EQ(into.genre, std::string("Action"));
    CHECK_EQ(into.age_rating, std::string("PEGI 12"));
    CHECK_EQ(into.supported_language_count, 7);
    CHECK_EQ(into.last_played_epoch, int64_t{1700000500});
    CHECK(into.capabilities.achievements);
    CHECK(into.capabilities.cloud_saves);
    CHECK(into.capabilities.touch_controls);
    CHECK(!into.capabilities.smart_delivery);

    // Older incoming timestamp/smaller language count must not overwrite newer/larger values.
    Game older;
    older.id = "G1";
    older.supported_language_count = 2;
    older.last_played_epoch = 1600000000;
    merge_game_record(into, older);
    CHECK_EQ(into.supported_language_count, 7);
    CHECK_EQ(into.last_played_epoch, int64_t{1700000500});
}

static void test_iso8601_and_mru_timestamps() {
    CHECK_EQ(parse_iso8601_utc_epoch("1970-01-01T00:00:01Z"), int64_t{1});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T12:30:45Z"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T12:30:45.9876543Z"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T14:30:45+02:00"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T07:00:45-05:30"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T14:30:45+0200"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T12:30:45+00"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T14:30:45+02"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T07:30:45-05"), int64_t{1709209845});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-02-29T12:30:45"), int64_t{1709209845});

    // Invalid dates, non-leap Feb 29, truncated/garbage strings, bad TZ offsets -> 0.
    CHECK_EQ(parse_iso8601_utc_epoch(""), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("not-a-date"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2023-02-29T00:00:00Z"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-13-01T00:00:00Z"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-32T00:00:00Z"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T25:00:00Z"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T00:00:00.Z"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T00:00:00+25:00"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T00:00:00+25"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T00:00:00+02:"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T00:00:00+2"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T00:00:00+02x"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("2024-01-01T00:00:00Ztrailing"), int64_t{0});
    CHECK_EQ(parse_iso8601_utc_epoch("1969-12-31T23:59:59Z"), int64_t{0});

    json mru = {
        {"results",
         json::array({
             json{{"titleId", "T1"}, {"lastPlayed", "2024-02-29T12:30:45.123Z"}},
             json{{"details", {{"titleId", "T2"}, {"lastPlayedDateTime", "2024-03-01T00:00:00Z"}}}},
             json{{"titleId", "T3"}, {"lastPlayed", "invalid"}},
         })}};
    auto recent = parse_recently_played(mru);
    CHECK_EQ(recent.entries.size(), 3u);
    CHECK_EQ(recent.entries[0].game_id, std::string("T1"));
    CHECK_EQ(recent.entries[0].rank, 0);
    CHECK_EQ(recent.entries[0].last_played_epoch, int64_t{1709209845});
    CHECK_EQ(recent.entries[1].game_id, std::string("T2"));
    CHECK_EQ(recent.entries[1].rank, 1);
    CHECK_EQ(recent.entries[1].last_played_epoch, int64_t{1709251200});
    CHECK_EQ(recent.entries[2].game_id, std::string("T3"));
    CHECK_EQ(recent.entries[2].last_played_epoch, int64_t{0});

    Game g1, g2;
    g1.id = "T1";
    g2.id = "T2";
    std::vector<Game> games = {g1, g2};
    mark_recent_entries(games, recent.entries);
    CHECK(games[0].recent);
    CHECK_EQ(games[0].recent_rank, 0);
    CHECK_EQ(games[0].last_played_epoch, int64_t{1709209845});
    CHECK(games[1].recent);
    CHECK_EQ(games[1].recent_rank, 1);
    CHECK_EQ(games[1].last_played_epoch, int64_t{1709251200});
}

static void test_input_rumble_decoding() {
    DecodedRumble out;
    // Valid v8+ (2-byte flags = 0x0080) payload with clamped intensities.
    const uint8_t v9_pkt[] = {
        0x80, 0x00,        // flags = rumble
        0x00,              // rumble_type
        0x02,              // gamepad_index = 2
        80, 150, 25, 255,  // left_motor, right_motor (clamped), left_trigger, right_trigger (clamped)
        0xF4, 0x01,        // duration_ms = 500
        0x64, 0x00,        // delay_ms = 100
        0x03               // repeat = 3
    };
    CHECK(parse_input_rumble(v9_pkt, sizeof v9_pkt, 9, out));
    CHECK_EQ(out.rumble_type, uint8_t{0});
    CHECK_EQ(out.gamepad_index, uint8_t{2});
    CHECK_EQ(out.state.left_motor, uint8_t{80});
    CHECK_EQ(out.state.right_motor, uint8_t{100});
    CHECK_EQ(out.state.left_trigger, uint8_t{25});
    CHECK_EQ(out.state.right_trigger, uint8_t{100});
    CHECK_EQ(out.state.duration_ms, uint16_t{500});
    CHECK_EQ(out.state.delay_ms, uint16_t{100});
    CHECK_EQ(out.state.repeat, uint8_t{3});

    // Valid legacy v7 (1-byte flags = 0x80).
    const uint8_t v7_pkt[] = {0x80, 0x00, 0x00, 40, 20, 10, 5, 0x20, 0x03, 0x0A, 0x00, 0x01};
    CHECK(parse_input_rumble(v7_pkt, sizeof v7_pkt, 7, out));
    CHECK_EQ(out.gamepad_index, uint8_t{0});
    CHECK_EQ(out.state.left_motor, uint8_t{40});
    CHECK_EQ(out.state.right_motor, uint8_t{20});
    CHECK_EQ(out.state.duration_ms, uint16_t{800});
    CHECK_EQ(out.state.delay_ms, uint16_t{10});
    CHECK_EQ(out.state.repeat, uint8_t{1});

    // Combined ServerMetadata (0x10) + rumble (0x80) frame.
    const uint8_t combined_pkt[] = {
        0x90, 0x00,                         // flags = ServerMetadata | Rumble
        0x38, 0x04, 0x00, 0x00,             // height = 1080
        0x80, 0x07, 0x00, 0x00,             // width = 1920
        0x00, 0x01, 50, 60, 0, 0,           // type, index 1, motors
        0xFA, 0x00, 0x00, 0x00, 0x00        // duration 250, delay 0, repeat 0
    };
    CHECK(parse_input_rumble(combined_pkt, sizeof combined_pkt, 9, out));
    CHECK_EQ(out.gamepad_index, uint8_t{1});
    CHECK_EQ(out.state.left_motor, uint8_t{50});
    CHECK_EQ(out.state.right_motor, uint8_t{60});
    CHECK_EQ(out.state.duration_ms, uint16_t{250});

    // Reject null, empty, wrong flag, truncated, combined truncated, and out-of-range gamepad_index.
    CHECK(!parse_input_rumble(nullptr, 0, 9, out));
    CHECK(!parse_input_rumble(v9_pkt, 0, 9, out));
    CHECK(!parse_input_rumble(v9_pkt, 1, 9, out));
    CHECK(!parse_input_rumble(v9_pkt, sizeof v9_pkt - 1, 9, out));
    CHECK(!parse_input_rumble(combined_pkt, sizeof combined_pkt - 1, 9, out));
    const uint8_t wrong_flag[] = {0x10, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(!parse_input_rumble(wrong_flag, sizeof wrong_flag, 9, out));
    uint8_t bad_index[sizeof v9_pkt];
    memcpy(bad_index, v9_pkt, sizeof v9_pkt);
    bad_index[3] = 4;
    CHECK(!parse_input_rumble(bad_index, sizeof bad_index, 9, out));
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

static void test_rtx_ssrc_sdp_patch() {
    // Missing explicit a=ssrc:<rtx> per FID in multiple media sections: insert per section.
    const std::string sdp =
        "v=0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=ssrc:1111 cname:audio\r\n"
        "a=ssrc-group:FID 1111 1112\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 99 100\r\n"
        "a=ssrc-group:FID 2222 2223\r\n"
        "a=ssrc-group:FID 3333 3334\r\n"
        "a=ssrc:3334 cname:existing\r\n";
    const std::string expected =
        "v=0\r\n"
        "m=audio 9 UDP/TLS/RTP/SAVPF 111\r\n"
        "a=ssrc:1111 cname:audio\r\n"
        "a=ssrc-group:FID 1111 1112\r\n"
        "a=ssrc:1112\r\n"
        "m=video 9 UDP/TLS/RTP/SAVPF 99 100\r\n"
        "a=ssrc-group:FID 2222 2223\r\n"
        "a=ssrc-group:FID 3333 3334\r\n"
        "a=ssrc:3334 cname:existing\r\n"
        "a=ssrc:2223\r\n";
    CHECK_EQ(ensure_rtx_ssrc_lines(sdp), expected);

    // Explicit RTX SSRC (with or without cname) is never duplicated; no FID leaves SDP untouched.
    const std::string explicit_rtx =
        "v=0\nm=video 9 RTP/AVP 99 100\na=ssrc-group:FID 10 20\na=ssrc:20 cname:rtx\n";
    CHECK_EQ(ensure_rtx_ssrc_lines(explicit_rtx), explicit_rtx);
    const std::string no_fid = "v=0\nm=video 9 RTP/AVP 99\nc=IN IP4 0.0.0.0\n";
    CHECK_EQ(ensure_rtx_ssrc_lines(no_fid), no_fid);
    CHECK_EQ(ensure_rtx_ssrc_lines(""), std::string(""));
    // Malformed FID/SSRC lines are ignored rather than generating bogus attributes.
    const std::string malformed =
        "m=video 9 RTP/AVP 99\na=ssrc-group:FID x 20\na=ssrc:20extra\n";
    CHECK_EQ(ensure_rtx_ssrc_lines(malformed), malformed);
}

static uint32_t read_u32(const std::vector<uint8_t> &b, size_t off) {
    return static_cast<uint32_t>(b[off]) | (static_cast<uint32_t>(b[off + 1]) << 8) |
           (static_cast<uint32_t>(b[off + 2]) << 16) | (static_cast<uint32_t>(b[off + 3]) << 24);
}

static void test_modern_input_protocol() {
    auto answer = parse_sdp_answer(json{{"status", "success"},
                                        {"sdp", "v=0"},
                                        {"input", 10},
                                        {"unreliableinput", 10},
                                        {"reliableinput", 10}});
    CHECK(answer.ok);
    CHECK_EQ(answer.sdp, std::string("v=0"));
    CHECK_EQ(answer.input_version, 10);
    CHECK_EQ(answer.unreliable_input_version, 10);
    CHECK_EQ(answer.reliable_input_version, 10);
    auto legacy = parse_sdp_answer(json{{"status", "success"}, {"sdp", "v=0"}, {"input", 9}});
    CHECK_EQ(legacy.input_version, 9);
    CHECK_EQ(legacy.unreliable_input_version, 0);
    CHECK_EQ(legacy.reliable_input_version, 0);

    const auto default_offer = make_sdp_offer_body("v=0");
    CHECK_EQ(default_offer["configuration"]["useUnreliableInput"].get<bool>(), false);
    CHECK_EQ(default_offer["configuration"]["input"]["maxVersion"].get<int>(), 10);
    InputOfferConfig offer_cfg;
    offer_cfg.use_unreliable = true;
    offer_cfg.max_version = 9;
    const auto modern_offer = make_sdp_offer_body("v=0", offer_cfg);
    CHECK_EQ(modern_offer["configuration"]["useUnreliableInput"].get<bool>(), true);
    CHECK_EQ(modern_offer["configuration"]["input"]["maxVersion"].get<int>(), 9);
    CHECK_EQ(modern_offer["configuration"]["unreliableinput"]["maxVersion"].get<int>(), 9);
    CHECK_EQ(modern_offer["configuration"]["reliableinput"]["maxVersion"].get<int>(), 9);
    const auto server_override = parse_input_offer_config(json{
        {"keepAlivePulseInSeconds", 60},
        {"clientStreamingConfigOverrides",
         R"({"inputConfiguration":{"useUnreliableInput":true,"inputChannelMaxVersion":9}})"}});
    CHECK(server_override.use_unreliable);
    CHECK_EQ(server_override.max_version, 9);
    const auto object_override = parse_input_offer_config(json{
        {"clientStreamingConfigOverrides",
         {{"inputConfiguration", {{"useUnreliableInput", false}, {"inputChannelMaxVersion", 10}}}}}});
    CHECK(!object_override.use_unreliable);
    CHECK_EQ(object_override.max_version, 10);
    const auto absent_override = parse_input_offer_config(json{{"keepAlivePulseInSeconds", 60}});
    CHECK(!absent_override.use_unreliable);
    CHECK_EQ(absent_override.max_version, 10);

    // Local co-op off keeps service-offered V2; local co-op on keeps ordered legacy.
    const auto single_v2 = resolve_input_offer(server_override, true);
    CHECK(single_v2.use_unreliable);
    CHECK_EQ(single_v2.max_version, 9);
    const auto coop_legacy = resolve_input_offer(server_override, false);
    CHECK(!coop_legacy.use_unreliable);
    CHECK_EQ(coop_legacy.max_version, 9);
    CHECK(!resolve_input_offer(absent_override, true).use_unreliable);
    CHECK(!resolve_input_offer(object_override, true).use_unreliable);

    ModernGamepadSlot slot;
    CHECK(!slot.record(GamepadState{}));
    slot.attach();
    GamepadState pressed;
    pressed.buttons = GamepadButton::kA | GamepadButton::kLB;
    pressed.lx = 100;
    pressed.lt = 500;
    CHECK(slot.record(pressed));
    ModernInputPad snap = slot.snapshot(2);
    CHECK_EQ(snap.index, 2);
    CHECK_EQ(snap.transition_counters[8], 1);   // LB
    CHECK_EQ(snap.transition_counters[12], 1);  // A
    CHECK_EQ(snap.left_trigger, 500);
    const uint32_t expected_phys = (1u << 8) | (1u << 12) | (1u << 16) | (1u << 18) | (1u << 19);
    CHECK_EQ(snap.physicality, expected_phys);
    CHECK(!slot.record(pressed));
    // Official physicality: both stick bits when hypot > threshold, threshold 0 fresh / 0.1 settle.
    CHECK_EQ(gamepad_physicality(pressed, 0.0), expected_phys);
    CHECK_EQ(gamepad_physicality(pressed, 0.1), (1u << 8) | (1u << 12) | (1u << 16));
    CHECK(slot.needs_physicality_settle());
    CHECK(slot.settle_physicality());
    snap = slot.snapshot(2);
    CHECK_EQ(snap.physicality, (1u << 8) | (1u << 12) | (1u << 16));
    CHECK_EQ(snap.left_x, int16_t(100));
    CHECK_EQ(snap.transition_counters[12], 1);
    CHECK(!slot.settle_physicality());
    CHECK(!slot.needs_physicality_settle());
    GamepadState threshold;
    threshold.lx = 3277;
    CHECK(gamepad_physicality(threshold, 0.1) == ((1u << 18) | (1u << 19)));
    threshold.lx = 3276;
    CHECK(gamepad_physicality(threshold, 0.1) == 0u);
    threshold.lx = 0;
    threshold.rx = 3276;
    CHECK(gamepad_physicality(threshold, 0.0) == ((1u << 20) | (1u << 21)));
    threshold.rx = 0;
    threshold.buttons = GamepadButton::kA;
    CHECK(gamepad_physicality(threshold, 0.1) == (1u << 12));
    GamepadState released;
    CHECK(slot.record(released));
    snap = slot.snapshot(0);
    CHECK_EQ(snap.transition_counters[8], 2);
    CHECK_EQ(snap.transition_counters[12], 2);
    CHECK_EQ(snap.physicality, 0u);
    slot.detach();

    auto meta = make_modern_input_client_metadata(9, 42, 1234.5);
    CHECK_EQ(meta.size(), 15u);
    CHECK_EQ(meta[0], 8);
    CHECK_EQ(meta[1], 0);
    CHECK_EQ(read_u32(meta, 2), 42u);
    CHECK_EQ(meta[14], 0);
    double meta_ts = 0;
    memcpy(&meta_ts, meta.data() + 6, sizeof meta_ts);
    CHECK(meta_ts == 1234.5);
    CHECK(make_modern_input_client_metadata(8, 1, 0).empty());

    ModernInputFrame frame;
    frame.frame_id = 7;
    frame.pad_count = 1;
    frame.pads[0] = snap;
    frame.pads[0].index = 3;
    frame.pads[0].transition_counters[15] = 9;
    frame.pads[0].left_trigger = 1234;
    frame.pads[0].right_trigger = 4321;
    frame.pads[0].left_x = -5;
    frame.pads[0].left_y = 6;
    frame.pads[0].right_x = -7;
    frame.pads[0].right_y = 8;
    frame.pads[0].physicality = 0x12345678u;
    frame.pads[0].virtual_physicality = 0x9abcdef0u;

    auto rep9 = make_modern_input_report(9, 99, 2000.0, frame);
    CHECK_EQ(rep9.size(), 60u);
    CHECK_EQ(rep9[0], 0);
    CHECK_EQ(rep9[1], 2);  // flags 1 << 9
    CHECK_EQ(read_u32(rep9, 2), 99u);
    CHECK_EQ(read_u32(rep9, 14), 7u);
    CHECK_EQ(rep9[18], 1);
    CHECK_EQ(rep9[19], 3);
    CHECK_EQ(rep9[20 + 15], 9);
    CHECK_EQ(rep9[36], static_cast<uint8_t>(1234 & 0xff));
    CHECK_EQ(rep9[44], static_cast<uint8_t>(-7 & 0xff));
    CHECK_EQ(read_u32(rep9, 48), 0x12345678u);
    CHECK_EQ(read_u32(rep9, 52), 0x9abcdef0u);
    for (size_t i = 56; i < 60; i++) CHECK_EQ(rep9[i], 0);

    auto rep10 = make_modern_input_report(10, 99, 2000.0, frame);
    CHECK_EQ(rep10.size(), 61u);
    CHECK_EQ(rep10[59], 0);
    CHECK_EQ(rep10[60], 0);
    CHECK(make_modern_input_report(8, 1, 0, frame).empty());
    CHECK(make_modern_input_report(11, 1, 0, frame).empty());

    const uint8_t ack[6] = {0x00, 0x04, 0x78, 0x56, 0x34, 0x12};
    uint32_t ack_frame = 0;
    CHECK(parse_modern_input_ack(ack, sizeof ack, ack_frame));
    CHECK_EQ(ack_frame, 0x12345678u);
    const uint8_t wrong[6] = {0x10, 0x00, 1, 0, 0, 0};
    CHECK(!parse_modern_input_ack(wrong, sizeof wrong, ack_frame));
    CHECK(!parse_modern_input_ack(ack, 5, ack_frame));
}

struct TestBitWriter {
    std::vector<uint8_t> bytes;
    int bits_left = 0;

    void bit(bool value) {
        if (bits_left == 0) {
            bytes.push_back(0);
            bits_left = 8;
        }
        bits_left--;
        if (value) bytes.back() |= static_cast<uint8_t>(1u << bits_left);
    }
    void bits(uint32_t value, int count) {
        for (int i = count - 1; i >= 0; i--) bit(((value >> i) & 1u) != 0);
    }
    void ue(uint32_t value) {
        const uint32_t code = value + 1;
        int width = 0;
        while ((code >> (width + 1)) != 0) width++;
        for (int i = 0; i < width; i++) bit(false);
        for (int i = width; i >= 0; i--) bit(((code >> i) & 1u) != 0);
    }
};

static std::vector<uint8_t> annexb_nal(uint8_t header, const std::vector<uint8_t> &rbsp) {
    std::vector<uint8_t> out = {0, 0, 0, 1, header};
    int zeros = 0;
    for (uint8_t b : rbsp) {
        if (zeros >= 2 && b <= 3) {
            out.push_back(3);
            zeros = 0;
        }
        out.push_back(b);
        zeros = b == 0 ? zeros + 1 : 0;
    }
    return out;
}

static std::vector<uint8_t> make_test_sps(uint8_t profile, uint32_t width, uint32_t height) {
    TestBitWriter w;
    w.bits(profile, 8);
    w.bits(0, 8);   // constraint flags + reserved
    w.bits(30, 8);  // level
    w.ue(0);        // sps id
    if (profile == 100) {
        w.ue(1);    // chroma_format_idc 4:2:0
        w.ue(0);    // bit_depth_luma_minus8
        w.ue(0);    // bit_depth_chroma_minus8
        w.bit(false);  // qpprime_y_zero_transform_bypass_flag
        w.bit(false);  // seq_scaling_matrix_present_flag
    }
    w.ue(0);        // log2_max_frame_num_minus4
    w.ue(0);        // pic_order_cnt_type
    w.ue(0);        // log2_max_pic_order_cnt_lsb_minus4
    w.ue(1);        // max_num_ref_frames
    w.bit(false);   // gaps_in_frame_num_value_allowed_flag
    w.ue(width / 16 - 1);
    w.ue(height / 16 - 1);
    w.bit(true);    // frame_mbs_only_flag
    w.bit(true);    // direct_8x8_inference_flag
    w.bit(false);   // frame_cropping_flag
    w.bit(true);    // rbsp_stop_one_bit
    return annexb_nal(0x67, w.bytes);
}

static std::vector<uint8_t> make_test_slice(uint8_t nal_type) {
    return {0, 0, 1, static_cast<uint8_t>(0x60u | nal_type), 0x80};
}

static void test_http_body_cap() {
    std::string body;
    CHECK(http::append_http_body(body, nullptr, 0, 5));
    CHECK(body.empty());
    CHECK(!http::append_http_body(body, nullptr, 1, 5));
    CHECK(http::append_http_body(body, "hello", 5, 5));
    CHECK_EQ(body, std::string("hello"));
    CHECK(!http::append_http_body(body, "x", 1, 5));
    CHECK_EQ(body, std::string("hello"));
    CHECK(!http::append_http_body(body, "x", 5, 5));
    CHECK_EQ(body, std::string("hello"));

    std::string partial("abc");
    CHECK(http::append_http_body(partial, "de", 2, 5));
    CHECK_EQ(partial, std::string("abcde"));
    CHECK(http::append_http_body(partial, "", 0, 5));

    std::string empty;
    CHECK(!http::append_http_body(empty, "123456", 6, 5));
    CHECK(empty.empty());
    CHECK_EQ(http::kMaxHttpResponseBytes, size_t(4u * 1024u * 1024u));
    CHECK(http::append_http_body(empty, "x", 1));
    CHECK_EQ(empty, std::string("x"));
}

static void test_modern_web_profile_and_resolution() {
    const json old_info = make_device_info("windows", 1920, 1080);
    CHECK_EQ(old_info["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("8.5.3"));
    CHECK(!old_info["appInfo"]["env"].contains("clientAppVersion"));
    CHECK_EQ(old_info["dev"]["displayInfo"]["dimensions"]["widthInPixels"].get<int>(), 1920);
    CHECK_EQ(old_info["dev"]["displayInfo"]["dimensions"]["heightInPixels"].get<int>(), 1080);

    const json modern = make_device_info("macOS", 2560, 1440, true);
    CHECK_EQ(modern["appInfo"]["env"]["clientAppVersion"].get<std::string>(), std::string("29.19.17"));
    CHECK_EQ(modern["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("10.6.57"));
    CHECK_EQ(modern["dev"]["displayInfo"]["dimensions"]["widthInPixels"].get<int>(), 2560);
    CHECK_EQ(modern["dev"]["displayInfo"]["dimensions"]["heightInPixels"].get<int>(), 1440);
    CHECK_EQ(modern["dev"]["os"]["name"].get<std::string>(), std::string("macOS"));
    CHECK_EQ(modern["dev"]["os"]["ver"].get<std::string>(), std::string("10.15.7"));
    CHECK_EQ(modern["dev"]["hw"]["platformType"].get<std::string>(), std::string("desktop"));

    Headers modern_headers = make_api_headers("tok", "macOS", 2560, 1440, true);
    CHECK(modern_headers.count("User-Agent") == 1);
    CHECK(std::string(modern_headers["User-Agent"]).find("Chrome/148") != std::string::npos);
    CHECK_EQ(modern_headers["X-MS-Device-Info"], modern.dump());
    CHECK_EQ(modern_headers["Authorization"], std::string("Bearer tok"));
    Headers old_headers = make_api_headers("tok", "windows", 1920, 1080, false);
    CHECK(old_headers.count("User-Agent") == 0);
    CHECK_EQ(old_headers["X-MS-Device-Info"], old_info.dump());

    auto valid_session_id = [](const std::string &id) {
        if (id.size() != 22) return false;
        for (char c : id)
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
        return true;
    };
    const json play = make_play_body("title-1", "macOS", "en-US", -300, true);
    CHECK(valid_session_id(play["clientSessionId"].get<std::string>()));
    CHECK_EQ(play["settings"]["osName"].get<std::string>(), std::string("macOS"));
    CHECK_EQ(play["settings"]["locale"].get<std::string>(), std::string("en-US"));
    const json old_play = make_play_body("title-1", "windows", "en-US", -300, false);
    CHECK_EQ(old_play["clientSessionId"].get<std::string>(), std::string(""));
    const json console_play = make_console_play_body("console-1", "macOS", "en-US", -300, true);
    CHECK(valid_session_id(console_play["clientSessionId"].get<std::string>()));
    CHECK_EQ(console_play["serverId"].get<std::string>(), std::string("console-1"));
    const json old_console_play = make_console_play_body("console-1", "windows", "en-US", -300, false);
    CHECK_EQ(old_console_play["clientSessionId"].get<std::string>(), std::string(""));

    const json resolution_msg =
        json::parse(make_user_requested_resolution_update_message("1440"), nullptr, false);
    CHECK(resolution_msg.is_object());
    CHECK_EQ(resolution_msg["message"].get<std::string>(), std::string("userRequestedResolutionUpdate"));
    CHECK_EQ(resolution_msg["resolutionAlias"].get<std::string>(), std::string("1440"));
}

static void test_h264_access_unit_inspection() {
    const std::vector<uint8_t> sps = make_test_sps(100, 2560, 1440);
    const std::vector<uint8_t> baseline_sps = make_test_sps(66, 1280, 720);
    const std::vector<uint8_t> non_idr = make_test_slice(1);
    const std::vector<uint8_t> idr = make_test_slice(5);

    // SPS carries dimensions but is not an IDR keyframe.
    H264AccessUnitInfo info = inspect_h264_access_unit(sps.data(), sps.size());
    CHECK(!info.has_idr);
    CHECK_EQ(info.width, 2560u);
    CHECK_EQ(info.height, 1440u);
    info = inspect_h264_access_unit(baseline_sps.data(), baseline_sps.size());
    CHECK(!info.has_idr);
    CHECK_EQ(info.width, 1280u);
    CHECK_EQ(info.height, 720u);

    // SPS + non-IDR slice: still no keyframe, dimensions retained.
    std::vector<uint8_t> access = sps;
    access.insert(access.end(), non_idr.begin(), non_idr.end());
    info = inspect_h264_access_unit(access.data(), access.size());
    CHECK(!info.has_idr);
    CHECK_EQ(info.width, 2560u);
    CHECK_EQ(info.height, 1440u);

    // SPS followed by the first VCL IDR slice marks the access unit as a keyframe.
    access = sps;
    access.insert(access.end(), idr.begin(), idr.end());
    info = inspect_h264_access_unit(access.data(), access.size());
    CHECK(info.has_idr);
    CHECK_EQ(info.width, 2560u);
    CHECK_EQ(info.height, 1440u);

    // SPS following the IDR is retained for access units that carry parameter sets after VCL.
    access = idr;
    access.insert(access.end(), sps.begin(), sps.end());
    info = inspect_h264_access_unit(access.data(), access.size());
    CHECK(info.has_idr);
    CHECK_EQ(info.width, 2560u);
    CHECK_EQ(info.height, 1440u);

    // An IDR alone is a keyframe; malformed/truncated SPS must not invent dimensions.
    info = inspect_h264_access_unit(idr.data(), idr.size());
    CHECK(info.has_idr);
    CHECK_EQ(info.width, 0u);
    CHECK_EQ(info.height, 0u);
    const uint8_t truncated_sps[] = {0, 0, 0, 1, 0x67, 0x64, 0x00};
    info = inspect_h264_access_unit(truncated_sps, sizeof truncated_sps);
    CHECK(!info.has_idr);
    CHECK_EQ(info.width, 0u);
    CHECK_EQ(info.height, 0u);
    const uint8_t garbage[] = {1, 2, 3, 4, 5, 6};
    info = inspect_h264_access_unit(garbage, sizeof garbage);
    CHECK(!info.has_idr);
    info = inspect_h264_access_unit(nullptr, 0);
    CHECK(!info.has_idr);
}

static void test_xbox_auth_failure_classification() {
    const char *no_profile_msg =
        "This Microsoft account doesn't have an Xbox profile yet. Sign in once at xbox.com to create a Gamertag, "
        "then try again.";
    auto f = classify_xsts_failure(401, json{{"XErr", 2148916233ULL}}, "");
    CHECK_EQ(f.code, std::string("no_xbox_profile"));
    CHECK_EQ(f.message, std::string(no_profile_msg));
    f = classify_xsts_failure(401, json{{"XErr", 2148916235ULL}}, "");
    CHECK_EQ(f.code, std::string("xbox_region_unavailable"));
    CHECK_EQ(f.message, std::string("Xbox Live isn't available in this account's region."));
    f = classify_xsts_failure(401, json{{"XErr", 2148916236ULL}}, "");
    CHECK_EQ(f.code, std::string("adult_verification_required"));
    CHECK_EQ(f.message, std::string("This account needs adult verification on xbox.com before signing in."));
    f = classify_xsts_failure(401, json{{"XErr", 2148916237ULL}}, "");
    CHECK_EQ(f.code, std::string("adult_verification_required"));
    f = classify_xsts_failure(401, json{{"XErr", 2148916238ULL}}, "");
    CHECK_EQ(f.code, std::string("child_account"));
    CHECK_EQ(f.message, std::string(
        "This is a child account and needs to be added to a Microsoft family group before signing in."));
    f = classify_xsts_failure(401, json{{"XErr", 2148916227ULL}}, "");
    CHECK_EQ(f.code, std::string("account_banned"));
    CHECK_EQ(f.message, std::string("This Xbox account is restricted or suspended."));

    // Signed int64 XErr (two's-complement 32-bit code) decodes identically.
    const int64_t signed_child = static_cast<int64_t>(static_cast<int32_t>(0x8015DC0Eu));
    CHECK_EQ(parse_xsts_xerr(json{{"XErr", signed_child}}), 2148916238ULL);
    f = classify_xsts_failure(401, json{{"XErr", signed_child}}, "");
    CHECK_EQ(f.code, std::string("child_account"));
    CHECK_EQ(parse_xsts_xerr(json{{"XErr", "2148916227"}}), 2148916227ULL);
    CHECK_EQ(parse_xsts_xerr(json{{"XErr", 2148916235ULL}}), 2148916235ULL);
    CHECK_EQ(parse_xsts_xerr(json::object()), 0ULL);
    CHECK_EQ(parse_xsts_xerr(nullptr), 0ULL);

    f = classify_xsts_failure(0, json::object(), "SSL certificate problem: unable to get local issuer certificate");
    CHECK_EQ(f.code, std::string("tls_error"));
    CHECK_EQ(f.message, std::string(
        "Couldn't verify a secure connection to Xbox. Check the TV's date, time and network, then try again."));
    f = classify_xsts_failure(0, json::object(), "TLS handshake timeout");
    CHECK_EQ(f.code, std::string("tls_error"));
    f = classify_xsts_failure(0, json::object(), "CERT verify failed");
    CHECK_EQ(f.code, std::string("tls_error"));
    f = classify_xsts_failure(0, json::object(), "Could not resolve host");
    CHECK_EQ(f.code, std::string("network"));
    CHECK_EQ(f.message, std::string("Couldn't reach Xbox Live. Check your connection and try again."));
    f = classify_xsts_failure(500, json{{"XErr", 12345}}, "");
    CHECK_EQ(f.code, std::string("xsts_failed"));
    CHECK_EQ(f.message, std::string("Xbox Live authorization failed. Check your account and try again."));

    CHECK(is_cloud_offering_denied(403, ""));
    CHECK(is_cloud_offering_denied(403, "{\"message\":\"Forbidden\"}"));
    CHECK(is_cloud_offering_denied(400, "{\"code\":\"OfferingAccessDenied\"}"));
    CHECK(is_cloud_offering_denied(401, "{\"error\":\"unsupportedmarket\"}"));
    CHECK(is_cloud_offering_denied(400, "MissingMarket"));
    CHECK(is_cloud_offering_denied(400, "UserNotAuthorized"));
    CHECK(is_cloud_offering_denied(401, "regionnotsupported"));
    CHECK(!is_cloud_offering_denied(400, "{\"message\":\"Bad request\"}"));
    CHECK(!is_cloud_offering_denied(500, "OfferingAccessDenied"));
    CHECK(!is_cloud_offering_denied(0, "SSL connect error"));
}

static void test_display_catalog_non_string_fields() {
    fake::HttpPort http;
    http.response.status = 200;
    http.response.body =
        json{{"Products",
              json::array({
                  json{{"ProductId", 12345},
                       {"LocalizedProperties",
                        json::array({json{{"ProductTitle", 999},
                                          {"Images", json::array({json{{"ImagePurpose", "BoxArt"},
                                                                       {"Uri", "//img.example/skip.jpg"}}})}}})}},
                  json{{"ProductId", "P_BAD_TYPES"},
                       {"LocalizedProperties",
                        json::array({json{{"ProductTitle", nullptr},
                                          {"ShortTitle", 42},
                                          {"Images",
                                           json::array({json{{"ImagePurpose", 7}, {"Uri", "//img.example/n.jpg"}},
                                                        json{{"ImagePurpose", nullptr}, {"Uri", nullptr}},
                                                        json{{"ImagePurpose", "BoxArt"}, {"Uri", 123}},
                                                        json{{"ImagePurpose", "BoxArt"},
                                                             {"Uri", "//img.example/ok.jpg"}}})}}})}},
              })}}
            .dump();
    XboxArtworkClient client(http);
    auto result = client.fetch_meta({"P_BAD_TYPES"});
    CHECK(result.ok());
    if (!result.ok()) return;
    CHECK_EQ(result->size(), 1u);
    CHECK_EQ((*result)[0].id, std::string("P_BAD_TYPES"));
    CHECK((*result)[0].name.empty());
    CHECK_EQ((*result)[0].tile_url, std::string("https://img.example/ok.jpg?w=360&h=540&format=jpg&q=85"));
}

static void test_social_achievements_parser() {
    json body = {
        {"titles",
         json::array({
             json{{"titleId", "1001"},
                  {"name", "Halo Infinite"},
                  {"achievement",
                   {{"currentAchievements", 40},
                    {"totalAchievements", 100},
                    {"currentGamerscore", 450},
                    {"totalGamerscore", 1000},
                    {"progressPercentage", 45}}},
                  {"titleHistory", {{"lastTimePlayed", "2024-02-29T12:30:45Z"}}}},
             json{{"titleId", "1002"},
                  {"name", "Computed Ratio"},
                  {"achievement",
                   {{"currentAchievements", 3},
                    {"totalAchievements", 10},
                    {"currentGamerscore", 120},
                    {"totalGamerscore", 1000}}}},
             json{{"titleId", "1003"},
                  {"achievement",
                   {{"currentAchievements", 0},
                    {"totalAchievements", 0},
                    {"currentGamerscore", 0},
                    {"totalGamerscore", 0}}}},
             json{{"titleId", "1004"},
                  {"name", "Clamped Bad Types"},
                  {"achievement",
                   {{"currentAchievements", 120},
                    {"totalAchievements", 50},
                    {"currentGamerscore", -15},
                    {"totalGamerscore", "not-a-number"},
                    {"progressPercentage", 180}}},
                  {"titleHistory", {{"lastTimePlayed", 12345}}}},
             json{{"titleId", "1005"},
                  {"name", "Negative Pct"},
                  {"achievement",
                   {{"currentAchievements", -2},
                    {"totalAchievements", 10},
                    {"progressPercentage", -10}}}},
             json{{"titleId", "1006"},
                  {"name", "Huge Pct 1e12"},
                  {"achievement",
                   {{"currentAchievements", 10},
                    {"totalAchievements", 10},
                    {"progressPercentage", 1e12}}}},
             json{{"titleId", "1007"},
                  {"name", "Huge Pct 1e300"},
                  {"achievement",
                   {{"currentAchievements", 10},
                    {"totalAchievements", 10},
                    {"progressPercentage", 1e300}}}},
             json{{"name", "Missing titleId"}},
             42,
             json{{"titleId", "1008"}, {"name", "Beyond Cap"}},
         })}};

    auto items = parse_achievements_response(body, 7);
    CHECK_EQ(items.size(), 7u);
    CHECK_EQ(items[0].title_id, std::string("1001"));
    CHECK_EQ(items[0].title_name, std::string("Halo Infinite"));
    CHECK_EQ(items[0].unlocked, 40);
    CHECK_EQ(items[0].total, 100);
    CHECK_EQ(items[0].current_score, 450);
    CHECK_EQ(items[0].max_score, 1000);
    CHECK_EQ(items[0].progress_pct, 45);
    CHECK_EQ(items[0].last_played_epoch, int64_t{1709209845});

    CHECK_EQ(items[1].title_id, std::string("1002"));
    CHECK_EQ(items[1].progress_pct, 30);
    CHECK_EQ(items[1].last_played_epoch, int64_t{0});

    CHECK_EQ(items[2].title_id, std::string("1003"));
    CHECK_EQ(items[2].title_name, std::string("1003"));
    CHECK_EQ(items[2].progress_pct, 0);

    CHECK_EQ(items[3].title_id, std::string("1004"));
    CHECK_EQ(items[3].unlocked, 50);
    CHECK_EQ(items[3].total, 50);
    CHECK_EQ(items[3].current_score, 0);
    CHECK_EQ(items[3].max_score, 0);
    CHECK_EQ(items[3].progress_pct, 100);
    CHECK_EQ(items[3].last_played_epoch, int64_t{0});

    CHECK_EQ(items[4].title_id, std::string("1005"));
    CHECK_EQ(items[4].unlocked, 0);
    CHECK_EQ(items[4].progress_pct, 0);

    CHECK_EQ(items[5].title_id, std::string("1006"));
    CHECK_EQ(items[5].progress_pct, 100);

    CHECK_EQ(items[6].title_id, std::string("1007"));
    CHECK_EQ(items[6].progress_pct, 100);

    CHECK(parse_achievements_response(body, 0).empty());
    CHECK(parse_achievements_response(body, -1).empty());
    CHECK(parse_achievements_response(json::object(), 10).empty());
    CHECK(parse_achievements_response(nullptr, 10).empty());
}

static void test_social_friends_parser() {
    json body = {
        {"people",
         json::array({
             json{{"xuid", "1"},
                  {"gamertag", "OfflineGuy"},
                  {"displayName", "Off Line"},
                  {"presenceState", "Offline"},
                  {"presenceText", "Last seen 2h ago:"}},
             json{{"xuid", "2"},
                  {"modernGamertag", "OnlineNoGame"},
                  {"modernGamertagSuffix", "777"},
                  {"displayPicRaw", "https://img.example/2.png"},
                  {"presenceState", "Online"},
                  {"presenceText", "Home"}},
             json{{"xuid", "3"},
                  {"gamertag", "OldFallback"},
                  {"modernGamertag", ""},
                  {"presenceState", "Online"},
                  {"presenceDetails",
                   json::array({json{{"IsGame", true},
                                     {"IsPrimary", false},
                                     {"State", "Offline"},
                                     {"TitleName", "Ignored Offline Game"}},
                                json{{"isGame", true},
                                     {"isPrimary", true},
                                     {"state", "Active"},
                                     {"titleName", "Forza Horizon 5"},
                                     {"richPresenceText", "Free Roam"}}})}},
             json{{"xuid", "4"},
                  {"gamertag", "SecondInGame"},
                  {"presenceState", "Online"},
                  {"presenceText", "Campaign:  "},
                  {"presenceDetails",
                   json::array({json{{"IsGame", true}, {"TitleName", "Halo Infinite"}}})}},
             json{{"gamertag", "NoXuid"}},
             "malformed",
             json{{"xuid", "5"}, {"gamertag", "SecondOnline"}, {"presenceState", "Online"}},
         })}};

    auto friends = parse_friends_response(body, 4);
    CHECK_EQ(friends.size(), 4u);
    // Online + in-game first (preserving relative order).
    CHECK_EQ(friends[0].id, std::string("3"));
    CHECK(friends[0].online);
    CHECK(friends[0].in_game);
    CHECK_EQ(friends[0].gamertag, std::string("OldFallback"));
    CHECK_EQ(friends[0].display_name, std::string("OldFallback"));
    CHECK_EQ(friends[0].current_title, std::string("Forza Horizon 5"));
    CHECK_EQ(friends[0].presence_text, std::string("Free Roam"));

    CHECK_EQ(friends[1].id, std::string("4"));
    CHECK(friends[1].online);
    CHECK(friends[1].in_game);
    CHECK_EQ(friends[1].current_title, std::string("Halo Infinite"));
    CHECK_EQ(friends[1].presence_text, std::string("Campaign"));

    // Online (not in-game) next.
    CHECK_EQ(friends[2].id, std::string("2"));
    CHECK(friends[2].online);
    CHECK(!friends[2].in_game);
    CHECK_EQ(friends[2].gamertag, std::string("OnlineNoGame#777"));
    CHECK_EQ(friends[2].display_name, std::string("OnlineNoGame#777"));
    CHECK_EQ(friends[2].avatar_url, std::string("https://img.example/2.png"));

    CHECK_EQ(friends[3].id, std::string("5"));
    CHECK(friends[3].online);
    CHECK(!friends[3].in_game);

    // Offline only appears when cap allows.
    auto all = parse_friends_response(body, 10);
    CHECK_EQ(all.size(), 5u);
    CHECK_EQ(all[4].id, std::string("1"));
    CHECK(!all[4].online);
    CHECK(!all[4].in_game);
    CHECK_EQ(all[4].presence_text, std::string("Last seen 2h ago"));

    CHECK(parse_friends_response(body, 0).empty());
    CHECK(parse_friends_response(json::object(), 10).empty());

    const json colon_only = {{"people",
                              json::array({json{{"xuid", "9"},
                                                {"gamertag", "ColonOnly"},
                                                {"presenceState", "Offline"},
                                                {"presenceText", "  :::  "}}})}};
    auto trimmed = parse_friends_response(colon_only, 4);
    CHECK_EQ(trimmed.size(), 1u);
    if (!trimmed.empty()) CHECK(trimmed[0].presence_text.empty());
}

static void test_playtimes_parser() {
    // Happy path: string and numeric values, string and integer title ids, dedup keeps max.
    const json body = json::parse(R"json({
        "groups": [{
            "statlistscollection": [{
                "stats": [
                    {"titleid": "100", "value": "35"},
                    {"titleid": 200, "value": 90},
                    {"titleid": "100", "value": "120"},
                    {"titleid": "300", "value": 0},
                    {"titleid": "300", "value": -5},
                    {"titleid": "300", "value": "-5"},
                    {"titleid": "300", "value": "NaN"},
                    {"titleid": "300", "value": "garbage"},
                    {"titleid": "300", "value": null},
                    {"titleid": "", "value": 10},
                    {"titleid": "400", "value": true},
                    {"titleid": "401", "value": [1]}
                ]
            }]
        }]
    })json");
    auto parsed = parse_playtimes_response(body);
    CHECK_EQ(parsed.size(), 2u);
    CHECK_EQ(parsed[0].title_id, std::string("100"));
    CHECK_EQ(parsed[0].minutes_played, 120);
    CHECK_EQ(parsed[1].title_id, std::string("200"));
    CHECK_EQ(parsed[1].minutes_played, 90);

    // Top-level statlistscollection is parsed too; huge values clamp safely.
    const json top = json::parse(R"json({
        "statlistscollection": [{"stats": [
            {"titleid": "500", "value": 10},
            {"titleid": "501", "value": 1e12},
            {"titleid": "502", "value": 1e300},
            {"titleid": "503", "value": "1e300"},
            {"titleid": "504", "value": "Infinity"},
            {"titleid": "505", "value": 2.6}
        ]}],
        "groups": [{"statlistscollection": [{"stats": [{"titleid": "500", "value": 25}]}]}]
    })json");
    auto clamped = parse_playtimes_response(top);
    CHECK_EQ(clamped.size(), 5u);
    CHECK_EQ(clamped[0].title_id, std::string("500"));
    CHECK_EQ(clamped[0].minutes_played, 25);
    CHECK_EQ(clamped[1].minutes_played, 2147483647);
    CHECK_EQ(clamped[2].minutes_played, 2147483647);
    CHECK_EQ(clamped[3].minutes_played, 2147483647);
    CHECK_EQ(clamped[4].minutes_played, 3);

    // Empty and malformed shapes never throw.
    CHECK(parse_playtimes_response(json()).empty());
    CHECK(parse_playtimes_response(json::object()).empty());
    CHECK(parse_playtimes_response(json{{"groups", "nope"}}).empty());
    CHECK(parse_playtimes_response(json{{"groups", json::array({nullptr, 5, json{{"statlistscollection", 7}}})}}).empty());
    CHECK(parse_playtimes_response(json{{"statlistscollection", json::array({json{{"stats", nullptr}}})}}).empty());
}

static void test_social_client_and_fake() {
    fake::HttpPort http;
    fake::AuthPort auth;

    // Unauthenticated fails softly without touching HTTP.
    XboxSocialClient no_auth(http, auth, []() -> Result<XblCredential> {
        return XblCredential{"2535", "uhs-1", "tok-1"};
    });
    CHECK(!no_auth.fetch_recent_achievements().ok());
    CHECK(!no_auth.fetch_friends().ok());
    CHECK(http.requests.empty());

    // Missing credential provider fails softly without touching HTTP.
    auth.signed_in = true;
    XboxSocialClient no_provider(http, auth);
    CHECK(!no_provider.fetch_recent_achievements().ok());
    CHECK(!no_provider.fetch_friends().ok());
    CHECK(http.requests.empty());

    // Empty or partial credential fails softly without touching HTTP.
    XboxSocialClient empty_cred(http, auth, []() -> Result<XblCredential> {
        return XblCredential{"", "", ""};
    });
    CHECK(!empty_cred.fetch_recent_achievements().ok());
    CHECK(!empty_cred.fetch_friends().ok());
    CHECK(http.requests.empty());

    // Valid credential sends XBL3.0 header, contract version and parses titlehub/peoplehub.
    XboxSocialClient client(http, auth, []() -> Result<XblCredential> {
        return XblCredential{"2535", "uhs-1", "tok-1"};
    });
    http.response = {200,
                     json{{"titles", json::array({json{{"titleId", "T1"}, {"name", "Game One"}}})}}.dump(),
                     ""};
    auto ach = client.fetch_recent_achievements(10);
    CHECK(ach.ok());
    CHECK_EQ(ach->size(), 1u);
    CHECK_EQ(http.requests.size(), 1u);
    CHECK_EQ(http.requests[0].url,
             std::string("https://titlehub.xboxlive.com/users/xuid(2535)/titles/titlehistory/decoration/achievement"));
    CHECK_EQ(http.requests[0].headers.at("Authorization"), std::string("XBL3.0 x=uhs-1;tok-1"));
    CHECK_EQ(http.requests[0].headers.at("x-xbl-contract-version"), std::string("2"));

    // Empty xuid falls back to "me" and peoplehub uses contract version 5.
    XboxSocialClient me_client(http, auth, []() -> Result<XblCredential> {
        return XblCredential{"", "uhs-2", "tok-2"};
    });
    http.response = {200,
                     json{{"people", json::array({json{{"xuid", "9"}, {"gamertag", "Pal"}, {"presenceState", "Online"}}})}}.dump(),
                     ""};
    auto friends = me_client.fetch_friends(10);
    CHECK(friends.ok());
    CHECK_EQ(friends->size(), 1u);
    CHECK_EQ(http.requests.size(), 2u);
    CHECK_EQ(http.requests[1].url,
             std::string("https://peoplehub.xboxlive.com/users/me/people/social/decoration/presenceDetail,preferredColor"));
    CHECK_EQ(http.requests[1].headers.at("Authorization"), std::string("XBL3.0 x=uhs-2;tok-2"));
    CHECK_EQ(http.requests[1].headers.at("x-xbl-contract-version"), std::string("5"));

    // Invalid JSON or HTTP error fails softly.
    http.response = {500, "boom", ""};
    CHECK(!client.fetch_friends(10).ok());
    http.response = {200, "{not-json", ""};
    CHECK(!client.fetch_friends(10).ok());

    // fetch_playtimes short-circuits with no title ids and makes zero HTTP calls.
    fake::HttpPort pt_http;
    fake::AuthPort pt_auth;
    pt_auth.signed_in = true;
    XboxSocialClient pt_client(pt_http, pt_auth, []() -> Result<XblCredential> {
        return XblCredential{"2535", "uhs-1", "tok-1"};
    });
    auto empty_pt = pt_client.fetch_playtimes({});
    CHECK(empty_pt.ok());
    CHECK(empty_pt->empty());
    CHECK(pt_http.requests.empty());
    auto empty_pt2 = pt_client.fetch_playtimes({"", ""});
    CHECK(empty_pt2.ok());
    CHECK(pt_http.requests.empty());

    // Missing xuid fails softly because userstats batch requires a concrete XUID.
    XboxSocialClient pt_no_xuid(pt_http, pt_auth, []() -> Result<XblCredential> {
        return XblCredential{"", "uhs-1", "tok-1"};
    });
    CHECK(!pt_no_xuid.fetch_playtimes({"100"}).ok());
    CHECK(pt_http.requests.empty());

    // Unauthenticated fails softly without HTTP.
    fake::AuthPort pt_signed_out;
    XboxSocialClient pt_no_auth(pt_http, pt_signed_out, []() -> Result<XblCredential> {
        return XblCredential{"2535", "uhs-1", "tok-1"};
    });
    CHECK(!pt_no_auth.fetch_playtimes({"100"}).ok());
    CHECK(pt_http.requests.empty());

    // Valid request: dedup/filter title ids, cap at 32, exact batch shape and headers.
    std::vector<std::string> many_titles = {"100", "100", "", "200"};
    for (int i = 0; i < 40; i++) many_titles.push_back("T" + std::to_string(i));
    pt_http.response = {200, R"json({"groups":[{"statlistscollection":[
        {"stats":[{"titleid":"100","value":"42"},{"titleid":200,"value":7}]}]}]})json", ""};
    auto pts = pt_client.fetch_playtimes(many_titles);
    CHECK(pts.ok());
    CHECK_EQ(pts->size(), 2u);
    CHECK_EQ((*pts)[0].title_id, std::string("100"));
    CHECK_EQ((*pts)[0].minutes_played, 42);
    CHECK_EQ((*pts)[1].title_id, std::string("200"));
    CHECK_EQ((*pts)[1].minutes_played, 7);
    CHECK_EQ(pt_http.requests.size(), 1u);
    const auto &pt_req = pt_http.requests[0];
    CHECK_EQ(pt_req.method, std::string("POST"));
    CHECK_EQ(pt_req.url, std::string("https://userstats.xboxlive.com/batch"));
    CHECK_EQ(pt_req.headers.at("Authorization"), std::string("XBL3.0 x=uhs-1;tok-1"));
    CHECK_EQ(pt_req.headers.at("x-xbl-contract-version"), std::string("2"));
    CHECK_EQ(pt_req.headers.at("Content-Type"), std::string("application/json"));
    json pt_body = json::parse(pt_req.body, nullptr, false);
    CHECK(pt_body.is_object());
    CHECK_EQ(pt_body.value("arrangebyfield", ""), std::string("xuid"));
    CHECK(pt_body.contains("xuids") && pt_body["xuids"].is_array());
    CHECK_EQ(pt_body["xuids"].size(), 1u);
    CHECK_EQ(pt_body["xuids"][0].get<std::string>(), std::string("2535"));
    CHECK(pt_body.contains("stats") && pt_body["stats"].is_array());
    CHECK_EQ(pt_body["stats"].size(), 32u);
    CHECK_EQ(pt_body["stats"][0].value("name", ""), std::string("MinutesPlayed"));
    CHECK_EQ(pt_body["stats"][0].value("titleid", ""), std::string("100"));
    CHECK_EQ(pt_body["stats"][1].value("titleid", ""), std::string("200"));

    // HTTP error and invalid JSON fail softly.
    pt_http.response = {500, "boom", ""};
    CHECK(!pt_client.fetch_playtimes({"100"}).ok());
    pt_http.response = {200, "{not-json", ""};
    CHECK(!pt_client.fetch_playtimes({"100"}).ok());

    // FakeSocialPort playtimes + error injection.
    fake::FakeSocialPort fake_playtime;
    fake_playtime.playtimes.push_back({"700", 55});
    auto fake_pts = fake_playtime.fetch_playtimes({"700"});
    CHECK(fake_pts.ok());
    CHECK_EQ(fake_pts->size(), 1u);
    CHECK_EQ((*fake_pts)[0].minutes_played, 55);
    fake_playtime.playtimes_error = DomainError{"offline", "social.offline"};
    CHECK(!fake_playtime.fetch_playtimes({"700"}).ok());

    // FakeSocialPort caps and error injection.
    fake::FakeSocialPort fake_social;
    fake_social.achievements.push_back({"A1", "Title A"});
    fake_social.achievements.push_back({"A2", "Title B"});
    auto capped = fake_social.fetch_recent_achievements(1);
    CHECK(capped.ok());
    CHECK_EQ(capped->size(), 1u);
    fake_social.friends_error = DomainError{"offline", "social.offline"};
    CHECK(!fake_social.fetch_friends().ok());
}

int main() {
    test_parse_titles();
    test_badges_filter_search();
    test_cloud_semantics_and_duplicate_rows();
    test_user_program_cloud_access();
    test_owned_non_cloud_user_programs();
    test_subscription_programs();
    test_wait_time_and_queue();
    test_failure();
    test_keepalive_expiry();
    test_device_info_and_play_body();
    test_session_urls();
    test_restart_console_protocol();
    test_artwork_url_selection();
    test_display_catalog_rich_metadata_and_merge();
    test_display_catalog_non_string_fields();
    test_iso8601_and_mru_timestamps();
    test_social_achievements_parser();
    test_social_friends_parser();
    test_playtimes_parser();
    test_social_client_and_fake();
    test_input_rumble_decoding();
    test_sdp_bitrate_patch();
    test_rtx_ssrc_sdp_patch();
    test_modern_input_protocol();
    test_uuid();
    test_input_domain();
    test_http_body_cap();
    test_modern_web_profile_and_resolution();
    test_h264_access_unit_inspection();
    test_xbox_auth_failure_classification();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
