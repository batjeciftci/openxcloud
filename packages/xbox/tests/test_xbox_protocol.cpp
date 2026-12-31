// Host unit tests for the pure Xbox protocol adapter + core domain/application + input state helpers.
// Build/run: tests/run-host-tests.sh (no TV, network, SDL, curl or libdatachannel needed).
#include <cstdio>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "fake_ports.hpp"
#include "artwork_client.hpp"
#include "social_client.hpp"
#include "xbox_protocol.hpp"
#include "tizen/adapters/tizen_http_policy.hpp"
#include "webos/adapters/evdev/gamepad_discovery.hpp"
#include "application/catalog_use_case.hpp"
#include "application/navigation.hpp"
#include "domain/input.hpp"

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
        json{{"titleId", "USERPROGDIA"},
             {"details", {{"name", "Dia"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {" dia "}}}}},
        json{{"titleId", "USERPROGEUROPA"},
             {"details", {{"name", "Europa"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {"Europa"}}}}},
        json{{"titleId", "USERPROGF2P"},
             {"details", {{"name", "F2P"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {"f2p"}}}}},
        json{{"titleId", "USERPROGBYOG"},
             {"details", {{"name", "BYOG"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {" BYOG "}}}}},
        json{{"titleId", "USERPROGFERDINAND"},
             {"details", {{"name", "Ferdinand"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", {"FERDINAND"}}}}},
        json{{"titleId", "USERPROGEMPTY"},
             {"details", {{"name", "Empty"}, {"hasEntitlement", false}, {"isFreeInStore", false},
                          {"userPrograms", json::array()}}}},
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
    CHECK_EQ(titles.size(), 10u);
    CHECK(titles[0].cloud_playable);
    CHECK(titles[1].cloud_playable);
    CHECK(!titles[1].entitlement.free_to_play);
    CHECK(!titles[1].entitlement.owned);
    CHECK(titles[2].cloud_playable);
    CHECK(!titles[2].entitlement.free_to_play);
    CHECK(!titles[2].entitlement.owned);
    CHECK(titles[3].cloud_playable);
    CHECK(titles[3].entitlement.free_to_play);
    CHECK(titles[4].cloud_playable);
    CHECK(titles[4].entitlement.owned);
    CHECK(titles[5].cloud_playable);
    CHECK(titles[5].entitlement.free_to_play);
    CHECK(!titles[6].cloud_playable);  // empty userPrograms does not grant cloud access
    CHECK(!titles[7].cloud_playable);  // unknown account program does not grant cloud access
    CHECK(!titles[8].cloud_playable);  // malformed non-array userPrograms is ignored
    CHECK(!titles[9].cloud_playable);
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

static void test_byog_not_mislabeled_as_game_pass() {
    // Regression test for Reddit u/Few-Oil-6886: BYOG (Stream Your Own Game) titles like 007
    // owned by a Game Pass Ultimate subscriber carry userSubscriptions/programs mentioning GP
    // tiers while userPrograms is strictly ["BYOG"]. They must NOT receive a Game Pass badge.
    json body = json::object();
    body["results"] = json::array({
        json{{"titleId", "BYOG007"},
             {"details", {{"name", "007 First Light"},
                          {"hasEntitlement", true},
                          {"isFreeInStore", false},
                          {"programs", {"BYOG"}},
                          {"userSubscriptions", {"GPULTIMATE"}},
                          {"userPrograms", {"BYOG"}}}}},
        json{{"titleId", "BYOGGATED"},
             {"details", {{"name", "BYOG With GP Gate"},
                          {"hasEntitlement", true},
                          {"isFreeInStore", false},
                          {"programs", {"BYOG", "GPULTIMATE"}},
                          {"userSubscriptions", {"XGPULTIMATE"}},
                          {"userPrograms", {"BYOG"}}}}},
        json{{"titleId", "REALGP"},
             {"details", {{"name", "Halo Infinite"},
                          {"hasEntitlement", false},
                          {"isFreeInStore", false},
                          {"programs", {"GPULTIMATE"}},
                          {"userSubscriptions", {"GPULTIMATE"}},
                          {"userPrograms", {"CALLISTO"}}}}},
        json{{"titleId", "OWNEDANDGP"},
             {"details", {{"name", "Owned Game Pass Title"},
                          {"hasEntitlement", true},
                          {"isFreeInStore", false},
                          {"programs", {"GPULTIMATE"}},
                          {"userPrograms", {"CALLISTO", "BYOG"}}}}},
    });
    auto titles = parse_titles(body);
    CHECK_EQ(titles.size(), 4u);

    // BYOG-only title with userSubscriptions=["GPULTIMATE"] -> Owned, NOT Game Pass.
    CHECK(titles[0].entitlement.owned);
    CHECK(titles[0].cloud_playable);
    CHECK(!titles[0].entitlement.game_pass);

    // BYOG-only title with GP subscription-gate in programs -> Owned, NOT Game Pass.
    CHECK(titles[1].entitlement.owned);
    CHECK(titles[1].cloud_playable);
    CHECK(!titles[1].entitlement.game_pass);

    // Merging across xgpuweb + xgpuwebf2p scopes must not resurrect a false Game Pass flag.
    Game merged = titles[1];
    merge_game_record(merged, titles[1]);
    CHECK(merged.entitlement.owned);
    CHECK(!merged.entitlement.game_pass);

    // Genuine Game Pass title (CALLISTO) -> Game Pass.
    CHECK(titles[2].entitlement.game_pass);
    CHECK(titles[2].cloud_playable);
    CHECK(!titles[2].entitlement.owned);

    // Owned title that is ALSO in Game Pass (CALLISTO + BYOG) -> both flags true.
    CHECK(titles[3].entitlement.game_pass);
    CHECK(titles[3].entitlement.owned);
    CHECK(titles[3].cloud_playable);
}

static void test_wait_time_and_queue() {
    CHECK_EQ(format_wait_time(json{{"estimatedTotalWaitTimeInSeconds", 90}}), std::string("Estimated wait: ~2 min"));
    CHECK_EQ(format_wait_time(json{{"estimatedAllocationTimeInSeconds", 20},
                                   {"estimatedProvisioningTimeInSeconds", 10}}),
             std::string("Estimated wait: ~30 s"));
    CHECK_EQ(format_wait_time(json{{"estimatedTotalWaitTimeInSeconds", 3}}),
             std::string("Estimated wait: < 1 min"));
    CHECK_EQ(format_wait_time(json{{"waitingTimes", {{"estimatedTotalWaitTimeInSeconds", 125}}}}),
             std::string("Estimated wait: ~3 min"));
    CHECK_EQ(format_wait_time(json{{"queuePosition", 7}}), std::string("Queue position 7"));
    CHECK_EQ(format_wait_time(json{{"estimatedTotalWaitTimeInSeconds", 0}}), std::string(""));
    CHECK_EQ(format_wait_time(nullptr), std::string(""));

    auto d = queue_detail(json{{"state", "WaitingForResources"},
                               {"estimatedAllocationTimeInSeconds", 60},
                               {"queuePosition", 3},
                               {"remainingPlaytimeInSeconds", 3600}});
    CHECK(d.find("about 1 min") != std::string::npos);
    CHECK(d.find("queue position 3") != std::string::npos);
    CHECK(d.find("playtime remaining") == std::string::npos);
    CHECK_EQ(queue_detail(json{{"state", "WaitingForResources"}}), std::string(""));

    // Session state polling captures waitTime / waitingTimes during both Queued and Provisioning phases,
    // while a non-queued Provisioning state with ONLY remainingPlaytimeInSeconds emits empty queue_detail.
    {
        const json queued_state = {{"state", "WaitingForResources"},
                                   {"waitingTimes", {{"estimatedTotalWaitTimeInSeconds", 120}}}};
        const SessionStatus qs = parse_session_status(queued_state, queued_state.dump());
        CHECK(qs.phase == SessionPhase::Queued);
        CHECK(qs.queue_detail.find("about 2 min") != std::string::npos);

        const json prov_state = {{"state", "Provisioning"},
                                 {"waitTime", {{"estimatedTotalWaitTimeInSeconds", 45}}}};
        const SessionStatus ps = parse_session_status(prov_state, prov_state.dump());
        CHECK(ps.phase == SessionPhase::Starting);
        CHECK(ps.queue_detail.find("about 45 s") != std::string::npos);

        const json playtime_only = {{"state", "Provisioning"},
                                    {"waitingTimes", {{"remainingPlaytimeInSeconds", 3600}}}};
        const SessionStatus pto = parse_session_status(playtime_only, playtime_only.dump());
        CHECK(pto.phase == SessionPhase::Starting);
        CHECK(pto.queue_detail.empty());
        CHECK_EQ(pto.remaining_playtime_seconds, 3600);
    }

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
    auto device_type = describe_session_failure(
        json{{"state", "Failed"},
             {"errorDetails", {{"code", "DeviceTypeNotAllowed"}, {"message", "title restricted"}}}},
        "");
    CHECK(device_type.find("supported Xbox consoles") != std::string::npos);
    CHECK(device_type.find("certified Samsung TVs") != std::string::npos);
    CHECK(device_type.find("Remote Play from your own Xbox") != std::string::npos);
    CHECK(device_type.find("DeviceTypeNotAllowed") != std::string::npos);

    auto play_denied =
        describe_cloud_failure(400, json{{"code", "DeviceTypeNotAllowed"}, {"message", "title restricted"}}, "");
    CHECK(play_denied.find("supported Xbox consoles") != std::string::npos);
    CHECK(play_denied.find("certified Samsung TVs") != std::string::npos);
    CHECK(play_denied.find("Remote Play from your own Xbox") != std::string::npos);
    CHECK(play_denied.find("(DeviceTypeNotAllowed") != std::string::npos);
    // 1440p cloud /play must skip the wasted 1080p retry on 400 DeviceTypeNotAllowed,
    // while still retrying other 4xx profile rejections.
    CHECK(!should_retry_cloud_play_1080p(
        true, 400, json{{"code", "DeviceTypeNotAllowed"}, {"message", "title restricted"}}, ""));
    CHECK(!should_retry_cloud_play_1080p(
        true, 400, json{{"errorDetails", {{"code", "DeviceTypeNotAllowed"}, {"message", "restricted"}}}}, ""));
    CHECK(!should_retry_cloud_play_1080p(true, 400, json{}, "DeviceTypeNotAllowed"));
    // GSSV JSON variants using errorCode/reason alongside non-empty message or generic code.
    {
        const json err_code_body = {{"errorCode", "DeviceTypeNotAllowed"}, {"message", "Not supported"}};
        CHECK(!should_retry_cloud_play_1080p(true, 400, err_code_body, err_code_body.dump()));
        CHECK(!should_retry_cloud_play_1080p(true, 400, err_code_body, ""));
        CHECK(describe_cloud_failure(400, err_code_body, err_code_body.dump()).find("(DeviceTypeNotAllowed") !=
              std::string::npos);

        const json mixed_body = {
            {"code", "BadRequest"}, {"errorCode", "DeviceTypeNotAllowed"}, {"message", "Rejected"}};
        CHECK(!should_retry_cloud_play_1080p(true, 400, mixed_body, mixed_body.dump()));
        CHECK(!should_retry_cloud_play_1080p(true, 400, mixed_body, ""));
        CHECK(describe_cloud_failure(400, mixed_body, mixed_body.dump()).find("(DeviceTypeNotAllowed") !=
              std::string::npos);

        const json reason_body = {{"reason", "DeviceTypeNotAllowed"}, {"message", "Denied"}};
        CHECK(!should_retry_cloud_play_1080p(true, 400, reason_body, ""));
        CHECK(describe_cloud_failure(400, reason_body, "").find("(DeviceTypeNotAllowed") != std::string::npos);

        // Non-empty message must never suppress scanning raw body text.
        const json msg_only = {{"message", "Request rejected"}};
        CHECK(!should_retry_cloud_play_1080p(true, 400, msg_only, "detail: DeviceTypeNotAllowed"));
    }
    CHECK(should_retry_cloud_play_1080p(true, 400, json{{"code", "InvalidResolution"}}, ""));
    CHECK(should_retry_cloud_play_1080p(true, 400, json::object(), ""));
    CHECK(!should_retry_cloud_play_1080p(false, 400, json{{"code", "InvalidResolution"}}, ""));
    CHECK(!should_retry_cloud_play_1080p(true, 500, json::object(), ""));
    auto play_other = describe_cloud_failure(500, json{{"code", "InternalError"}, {"message", "boom"}}, "");
    CHECK(play_other.find("Cloud session start failed (500)") != std::string::npos);
    CHECK(play_other.find("InternalError") != std::string::npos);

    auto kick = describe_console_disconnect(R"({"reason":"KickForOutOfStreamingTime"})");
    CHECK(kick.find("Xbox Cloud Gaming streaming time limit was reached") != std::string::npos);
    CHECK(kick.find("KickForOutOfStreamingTime") != std::string::npos);

    using xs::application::DisconnectReason;
    CHECK(classify_console_disconnect_reason(R"({"reason":"KickByNewSession"})") ==
          DisconnectReason::KickedByNewSession);
    CHECK(classify_console_disconnect_reason(R"({"reason":"KickForBeingIdle"})") ==
          DisconnectReason::KickedForIdle);
    CHECK(classify_console_disconnect_reason(R"({"reason":"KickForStopCommand"})") ==
          DisconnectReason::KickedForStop);
    CHECK(classify_console_disconnect_reason(R"({"reason":"KickForServerShutdown"})") ==
          DisconnectReason::KickedForServerShutdown);
    CHECK(classify_console_disconnect_reason(R"({"reason":"KickForOutOfStreamingTime"})") ==
          DisconnectReason::KickedForPlaytimeLimit);
    CHECK(classify_console_disconnect_reason(R"({"reason":"UnknownFutureCode"})") ==
          DisconnectReason::RemoteEnded);
    CHECK(classify_console_disconnect_reason("") == DisconnectReason::RemoteEnded);
    CHECK(classify_console_disconnect_reason("not-json") == DisconnectReason::RemoteEnded);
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
    CHECK_EQ(d["dev"]["hw"]["sdkType"].get<std::string>(), std::string("web"));
    CHECK(!d["dev"]["hw"].contains("sdktype"));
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

static uint32_t candidate_priority(const std::string &candidate) {
    std::istringstream iss(candidate);
    std::string f0, f1, f2;
    uint32_t prio = 0;
    if (!(iss >> f0 >> f1 >> f2 >> prio)) return 0;
    return prio;
}

static void test_remote_play_console_server_candidates() {
    const json configuration = {
        {"keepAlivePulseInSeconds", 300},
        {"serverDetails",
         {{"ipAddress", "203.0.113.7"},
          {"port", 51234},
          {"ipV4Address", "203.0.113.7"},
          {"ipV4Port", 51234},
          {"ipV6Address", nullptr},
          {"ipV6Port", 0}}}};
    const auto candidates = console_server_candidates(configuration);
    CHECK_EQ(candidates.size(), 2u);
    CHECK_EQ(candidates[0], std::string("candidate:12 1 UDP 2122260223 203.0.113.7 51234 typ host"));
    CHECK_EQ(candidates[1], std::string("candidate:13 1 UDP 2122259223 203.0.113.7 9002 typ host"));

    const json dual = {
        {"serverDetails",
         {{"ipAddress", "not-an-ip"},
          {"port", 1234},
          {"ipV4Address", "192.168.1.50"},
          {"ipV4Port", 9002},
          {"ipV6Address", "2001:db8::10"},
          {"ipV6Port", "9002"}}}};
    const auto dual_candidates = console_server_candidates(dual);
    CHECK_EQ(dual_candidates.size(), 2u);
    CHECK_EQ(dual_candidates[0], std::string("candidate:12 1 UDP 2130706431 192.168.1.50 9002 typ host"));
    CHECK_EQ(dual_candidates[1], std::string("candidate:13 1 UDP 2122260223 2001:db8::10 9002 typ host"));

    // RFC1918 and ULA LAN host priorities rank above public console hosts, Teredo-decoded IPv4,
    // typ srflx (~1.69e9), and typ relay (~16.7M-41.8M).
    const json lan_ula = {
        {"serverDetails",
         {{"ipAddress", "10.0.0.42"},
          {"port", 5050},
          {"ipV6Address", "fd12:3456::5"},
          {"ipV6Port", 9002}}}};
    const auto lan_ula_candidates = console_server_candidates(lan_ula);
    CHECK_EQ(lan_ula_candidates.size(), 3u);
    CHECK_EQ(candidate_priority(lan_ula_candidates[0]), 2130706431u);
    CHECK_EQ(candidate_priority(lan_ula_candidates[1]), 2130705431u);
    CHECK_EQ(candidate_priority(lan_ula_candidates[2]), 2130704431u);

    CHECK(console_server_candidates(json::object()).empty());
    CHECK(console_server_candidates(json{{"serverDetails", "bad"}}).empty());
    CHECK(console_server_candidates(json{{"serverDetails", {{"ipV4Address", "192.168.1.50"}}}}).size() == 1u);

    // Out-of-range floating ports fall back without converting a non-finite value.
    const json huge_float_port = {
        {"serverDetails", {{"ipV4Address", "192.168.1.50"}, {"ipV4Port", 1e300}}}};
    const auto default_port = console_server_candidates(huge_float_port);
    CHECK_EQ(default_port.size(), 1u);
    CHECK_EQ(default_port[0], std::string("candidate:12 1 UDP 2130706431 192.168.1.50 9002 typ host"));

    std::string nul_ip = "192.168.1.50";
    nul_ip.push_back('\0');
    nul_ip += "junk";
    CHECK(console_server_candidates(
              json{{"serverDetails", {{"ipV4Address", nul_ip}, {"ipV4Port", 9002}}}})
              .empty());

    // Teredo expansion only applies to 2001:0000::/32, never to other 2001:: IPv6 addresses.
    CHECK(teredo_candidates("candidate:1 1 UDP 2130706431 2001:db8::1 5000 typ host").empty());
    CHECK(teredo_candidates("candidate:1 1 UDP 2130706431 2001:4860:4860::8888 5000 typ host").empty());
    std::string nul_teredo =
        "candidate:1 1 UDP 2130706431 2001:0000:4136:e378:8000:63bf:3fff:fdd2";
    nul_teredo.push_back('\0');
    nul_teredo += " 9002 typ host";
    CHECK(teredo_candidates(nul_teredo).empty());
    const auto teredo =
        teredo_candidates("candidate:1 1 UDP 2130706431 2001:0000:4136:e378:8000:63bf:3fff:fdd2 9002 typ host");
    CHECK_EQ(teredo.size(), 2u);
    CHECK_EQ(teredo[0], std::string("candidate:10 1 UDP 1850000000 192.0.2.45 9002 typ host"));
    CHECK_EQ(teredo[1], std::string("candidate:11 1 UDP 1849000000 192.0.2.45 40000 typ host"));

    // Strict RFC 8445 priority hierarchy: LAN host > public host > Teredo IPv4 > srflx > relay.
    const uint32_t lan_prio = candidate_priority(dual_candidates[0]);
    const uint32_t pub_prio = candidate_priority(candidates[0]);
    const uint32_t teredo_prio_0 = candidate_priority(teredo[0]);
    const uint32_t teredo_prio_1 = candidate_priority(teredo[1]);
    constexpr uint32_t kTypicalSrflxPrio = 1694498815u;
    constexpr uint32_t kTypicalRelayPrio = 41885439u;
    CHECK(lan_prio > pub_prio);
    CHECK(pub_prio > teredo_prio_0);
    CHECK(teredo_prio_0 > teredo_prio_1);
    CHECK(teredo_prio_1 > kTypicalSrflxPrio);
    CHECK(kTypicalSrflxPrio > kTypicalRelayPrio);

    // order_xhome_remote_candidates: LAN IPv4 host first, Teredo IPv6 demoted when prefer_ipv6=false,
    // IPv6 priority preserved when prefer_ipv6=true, and IP:port deduplicated keeping highest priority.
    const std::vector<RemoteCandidate> ice_cands = {
        {"candidate:1 1 UDP 41885439 198.51.100.10 50000 typ relay", "0"},
        {"candidate:2 1 UDP 1694498815 198.51.100.20 50001 typ srflx", "0"},
        {"candidate:3 1 UDP 2130706431 2001:0000:4136:e378:8000:63bf:3fff:fdd2 9002 typ host", "0"},
        {"candidate:4 1 UDP 2122260223 192.168.1.50 9002 typ host", "0"},  // lower-prio duplicate of LAN console
        {"candidate:5 1 UDP 1 192.168.1.51 9002 typ host", "0"},           // low-prio entry shadowed by higher one
        {"candidate:6 1 UDP 2122260223 192.168.1.51 9002 typ host", "0"},
    };
    const std::vector<std::string> console_cands = {
        "candidate:12 1 UDP 2130706431 192.168.1.50 9002 typ host",
    };

    const auto ordered_v4 = order_xhome_remote_candidates(ice_cands, console_cands, false);
    // Expected unique endpoints: 192.168.1.50:9002, 192.168.1.51:9002, 192.0.2.45:9002,
    // 192.0.2.45:40000, 198.51.100.20:50001 (srflx), 198.51.100.10:50000 (relay), raw Teredo IPv6.
    CHECK_EQ(ordered_v4.size(), 7u);
    CHECK_EQ(candidate_endpoint(ordered_v4[0].candidate), std::string("192.168.1.50:9002/host"));
    CHECK_EQ(candidate_priority(ordered_v4[0].candidate), 2130706431u);  // Tier 0 #0
    CHECK_EQ(candidate_endpoint(ordered_v4[1].candidate), std::string("192.168.1.51:9002/host"));
    CHECK(ordered_v4[1].candidate.rfind("candidate:6 ", 0) == 0);  // priority-1 duplicate replaced
    CHECK(candidate_priority(ordered_v4[1].candidate) < candidate_priority(ordered_v4[0].candidate));
    CHECK(candidate_priority(ordered_v4[1].candidate) > 2116026367u);
    CHECK_EQ(candidate_endpoint(ordered_v4[2].candidate), std::string("192.0.2.45:9002/host"));
    CHECK_EQ(candidate_priority(ordered_v4[2].candidate), 1850000000u);
    CHECK_EQ(candidate_endpoint(ordered_v4[3].candidate), std::string("192.0.2.45:40000/host"));
    CHECK(candidate_priority(ordered_v4[3].candidate) < candidate_priority(ordered_v4[2].candidate));
    CHECK_EQ(candidate_endpoint(ordered_v4[4].candidate), std::string("198.51.100.20:50001/srflx"));
    CHECK_EQ(candidate_endpoint(ordered_v4[5].candidate), std::string("198.51.100.10:50000/relay"));
    CHECK(ordered_v4[6].candidate.find("2001:0000:4136:e378:8000:63bf:3fff:fdd2") != std::string::npos);
    CHECK_EQ(candidate_priority(ordered_v4[6].candidate), 1000000u);
    CHECK(candidate_priority(ordered_v4[6].candidate) < candidate_priority(ordered_v4[5].candidate));
    // Strictly monotonically decreasing priority across all ordered candidates.
    for (size_t i = 1; i < ordered_v4.size(); ++i) {
        CHECK(candidate_priority(ordered_v4[i - 1].candidate) > candidate_priority(ordered_v4[i].candidate));
    }

    // Falsifying test for libjuice's AF_INET6 (+8191 vs +4095) local priority bonus:
    // RFC 8445 pair priority = (min(local, remote) << 32) + (max(local, remote) << 1) + (local > remote).
    // Even when the console advertises ULA/global IPv6 hosts with higher raw SDP priority than
    // RFC1918 IPv4 host, prefer_ipv6=false must rewrite priorities so RFC1918 IPv4 LAN wins pair priority.
    {
        auto rfc8445_pair_prio = [](uint64_t local, uint64_t remote) -> uint64_t {
            const uint64_t lo = local < remote ? local : remote;
            const uint64_t hi = local > remote ? local : remote;
            return (lo << 32) + (hi << 1) + (local > remote ? 1ull : 0ull);
        };
        constexpr uint64_t kLibjuiceLocalHostV4 = (126ull << 24) + (4095ull << 8) + 255ull;  // 2114977791
        constexpr uint64_t kLibjuiceLocalHostV6 = (126ull << 24) + (8191ull << 8) + 255ull;  // 2116026367

        const std::vector<RemoteCandidate> dual_stack = {
            {"candidate:1 1 UDP 2130706431 fd00::50 9002 typ host", "0"},
            {"candidate:2 1 UDP 2130706431 2400:cb00:2048:1::50 9002 typ host", "0"},
            {"candidate:3 1 UDP 2130706431 2001:0000:4136:e378:8000:63bf:3fff:fdd2 9002 typ host", "0"},
            {"candidate:4 1 UDP 2122260223 192.168.1.50 9002 typ host", "0"},
        };
        const auto v4_pref = order_xhome_remote_candidates(dual_stack, {}, false);
        uint32_t p_v4_lan = 0, p_v6_ula = 0, p_v6_global = 0, p_v6_teredo = 0;
        for (const auto &rc : v4_pref) {
            if (rc.candidate.find("192.168.1.50") != std::string::npos) p_v4_lan = candidate_priority(rc.candidate);
            if (rc.candidate.find("fd00::50") != std::string::npos) p_v6_ula = candidate_priority(rc.candidate);
            if (rc.candidate.find("2400:cb00:2048:1::50") != std::string::npos) p_v6_global = candidate_priority(rc.candidate);
            if (rc.candidate.find("2001:0000:4136") != std::string::npos) p_v6_teredo = candidate_priority(rc.candidate);
        }
        CHECK(v4_pref[0].candidate.find("192.168.1.50") != std::string::npos);
        CHECK(p_v4_lan > p_v6_ula);
        CHECK(p_v6_ula > p_v6_global);
        CHECK_EQ(p_v6_teredo, 1000000u);
        CHECK(rfc8445_pair_prio(kLibjuiceLocalHostV4, p_v4_lan) >
              rfc8445_pair_prio(kLibjuiceLocalHostV6, p_v6_ula));
        CHECK(rfc8445_pair_prio(kLibjuiceLocalHostV4, p_v4_lan) >
              rfc8445_pair_prio(kLibjuiceLocalHostV6, p_v6_global));

        // When prefer_ipv6=true, ULA IPv6 host takes Tier 0 ahead of RFC1918 IPv4 LAN.
        const auto v6_pref = order_xhome_remote_candidates(dual_stack, {}, true);
        uint32_t p6_ula = 0, p6_v4 = 0, p6_teredo = 0;
        for (const auto &rc : v6_pref) {
            if (rc.candidate.find("fd00::50") != std::string::npos) p6_ula = candidate_priority(rc.candidate);
            if (rc.candidate.find("192.168.1.50") != std::string::npos) p6_v4 = candidate_priority(rc.candidate);
            if (rc.candidate.find("2001:0000:4136") != std::string::npos) p6_teredo = candidate_priority(rc.candidate);
        }
        CHECK(v6_pref[0].candidate.find("fd00::50") != std::string::npos);
        CHECK(p6_ula > p6_v4);
        CHECK(p6_teredo > 1000000u);
        CHECK(rfc8445_pair_prio(kLibjuiceLocalHostV6, p6_ula) >
              rfc8445_pair_prio(kLibjuiceLocalHostV4, p6_v4));
    }

    // When prefer_ipv6=true, raw Teredo IPv6 is not demoted to 1000000 and stays above public IPv4/srflx/relay.
    const auto ordered_v6 = order_xhome_remote_candidates(ice_cands, console_cands, true);
    CHECK_EQ(ordered_v6.size(), 7u);
    bool found_teredo_v6 = false;
    for (const auto &rc : ordered_v6) {
        if (rc.candidate.find("2001:0000:4136:e378:8000:63bf:3fff:fdd2") != std::string::npos) {
            found_teredo_v6 = true;
            CHECK_EQ(candidate_priority(rc.candidate), 1850000000u);
        }
    }
    CHECK(found_teredo_v6);

    // Canonical IPv6 dedup collapses expanded vs compressed representations, keeping higher-priority entry.
    const std::vector<RemoteCandidate> v6_dups = {
        {"candidate:1 1 UDP 100 fd00:0000:0000:0000::5 9002 typ host", "0"},
        {"candidate:2 1 UDP 2130706431 fd00::5 9002 typ host", "0"},
    };
    const auto dedup_v6 = order_xhome_remote_candidates(v6_dups, {}, false);
    CHECK_EQ(dedup_v6.size(), 1u);
    CHECK(dedup_v6[0].candidate.rfind("candidate:2 ", 0) == 0);
    CHECK_EQ(candidate_priority(dedup_v6[0].candidate), 2000000000u);

    // Selected ICE candidate pair classification: sanitized summary (no IPs) + direct_lan detection.
    {
        const auto lan4 = classify_selected_candidate_pair(
            "candidate:1 1 UDP 2114977535 192.168.1.10 54321 typ host",
            "candidate:12 1 UDP 2130706431 192.168.1.50 9002 typ host");
        CHECK(lan4.valid);
        CHECK(lan4.direct_lan);
        CHECK(lan4.path_type == StreamPathType::Lan);
        CHECK_EQ(lan4.summary, std::string("host -> host (IPv4 LAN)"));
        CHECK(lan4.summary.find("192.168") == std::string::npos);

        const auto lan6 = classify_selected_candidate_pair(
            "candidate:1 1 UDP 2116026111 fd00::1 54321 typ host",
            "candidate:12 1 UDP 2130706431 fd00::2 9002 typ host");
        CHECK(lan6.valid);
        CHECK(lan6.direct_lan);
        CHECK(lan6.path_type == StreamPathType::Lan);
        CHECK_EQ(lan6.summary, std::string("host -> host (IPv6 LAN)"));

        const auto relay4 = classify_selected_candidate_pair(
            "candidate:1 1 UDP 2114977535 192.168.1.10 54321 typ host",
            "candidate:9 1 UDP 41885439 198.51.100.10 50000 typ relay");
        CHECK(relay4.valid);
        CHECK(!relay4.direct_lan);
        CHECK(relay4.path_type == StreamPathType::Relay);
        CHECK_EQ(relay4.summary, std::string("host -> relay (IPv4)"));
        CHECK(relay4.summary.find("198.51") == std::string::npos);

        const auto local_relay4 = classify_selected_candidate_pair(
            "candidate:2 1 UDP 41885439 198.51.100.20 50001 typ relay",
            "candidate:12 1 UDP 2130706431 192.168.1.50 9002 typ host");
        CHECK(local_relay4.valid);
        CHECK(!local_relay4.direct_lan);
        CHECK(local_relay4.path_type == StreamPathType::Relay);

        const auto teredo6 = classify_selected_candidate_pair(
            "candidate:1 1 UDP 2116026111 2001:db8::1 54321 typ host",
            "candidate:3 1 UDP 1000000 2001:0000:4136:e378:8000:63bf:3fff:fdd2 9002 typ host");
        CHECK(teredo6.valid);
        CHECK(!teredo6.direct_lan);
        CHECK(teredo6.path_type == StreamPathType::Wan);
        CHECK_EQ(teredo6.summary, std::string("host -> host (IPv6 Teredo)"));

        const auto pub4 = classify_selected_candidate_pair(
            "candidate:1 1 UDP 1694498815 203.0.113.5 54321 typ srflx",
            "candidate:2 1 UDP 2122260223 203.0.113.7 9002 typ host");
        CHECK(pub4.valid);
        CHECK(!pub4.direct_lan);
        CHECK(pub4.path_type == StreamPathType::Wan);
        CHECK_EQ(pub4.summary, std::string("srflx -> host (IPv4)"));

        const auto invalid_pair = classify_selected_candidate_pair("not a candidate", "");
        CHECK(!invalid_pair.valid);
        CHECK(invalid_pair.path_type == StreamPathType::Unknown);
    }

    const json pref = json::parse(make_video_preference_message(1920, 1080, 60));
    CHECK_EQ(pref.value("message", ""), std::string("VideoPreference"));
    CHECK_EQ(pref.value("type", ""), std::string("VideoPreference"));
    CHECK_EQ(pref["resolution"]["width"].get<int>(), 1920);
    CHECK_EQ(pref["resolution"]["height"].get<int>(), 1080);
    CHECK_EQ(pref["dimensions"]["width"].get<int>(), 1920);
    CHECK_EQ(pref["maxFPS"].get<int>(), 60);
    CHECK_EQ(json::parse(make_video_preference_message(1280, 720, 0)).value("maxFPS", 0), 60);
    CHECK_EQ(json::parse(make_video_preference_message(1280, 720, 30)).value("maxFPS", 0), 30);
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

    // Without a service V2 override only the legacy ordered input channel is offered, at
    // the reference home max version 8; V2 channels stay out of the SDP configuration.
    const auto default_offer = make_sdp_offer_body("v=0");
    CHECK_EQ(default_offer["configuration"]["useUnreliableInput"].get<bool>(), false);
    CHECK_EQ(default_offer["configuration"]["input"]["maxVersion"].get<int>(), 8);
    CHECK(!default_offer["configuration"].contains("unreliableinput"));
    CHECK(!default_offer["configuration"].contains("reliableinput"));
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
    const auto legacy_offer = make_sdp_offer_body("v=0", object_override);
    CHECK_EQ(legacy_offer["configuration"]["input"]["maxVersion"].get<int>(), 8);
    CHECK(!legacy_offer["configuration"].contains("unreliableinput"));
    CHECK(!legacy_offer["configuration"].contains("reliableinput"));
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

static std::vector<uint8_t> make_test_sps(uint8_t profile, uint32_t width, uint32_t height,
                                        uint8_t level = 30) {
    TestBitWriter w;
    w.bits(profile, 8);
    w.bits(0, 8);      // constraint flags + reserved
    w.bits(level, 8);  // level_idc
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
    CHECK_EQ(http::kMaxHttpResponseBytes, size_t(16u * 1024u * 1024u));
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

static void test_samsung_tv_cloud_headers() {
    CHECK(std::string(kSamsungTvUserAgent).find("SMART-TV") != std::string::npos);
    CHECK(std::string(kSamsungTvUserAgent).find("Tizen 6.5") != std::string::npos);
    set_samsung_tv_identity(false, "");
    {
        auto login = make_gssv_cloud_login_headers();
        CHECK(!login.prefer_system_tls);
        CHECK_EQ(login.headers.size(), size_t{2});
        CHECK_EQ(login.headers.at("x-gssv-client"), std::string("XboxComBrowser"));
        CHECK_EQ(login.headers.at("Cache-Control"), std::string("no-store"));
        CHECK(login.headers.count("X-MS-Device-Info") == 0);
        CHECK(login.headers.count("User-Agent") == 0);
        CHECK_EQ(login.native_headers, login.headers);
        auto api = make_gssv_cloud_api_headers("tok", "windows", 1920, 1080, false, true, false);
        CHECK(!api.prefer_system_tls);
        CHECK_EQ(api.headers, make_api_headers("tok", "windows", 1920, 1080, false));
        CHECK_EQ(api.native_headers, api.headers);
        CHECK(api.headers.at("X-MS-Device-Info").find("4.55.962") == std::string::npos);
        CHECK(api.headers.count("User-Agent") == 0);
    }
    set_samsung_tv_identity(true, "");
    {
        auto login = make_gssv_cloud_login_headers();
        CHECK(login.prefer_system_tls);
        http::RequestOptions login_opts;
        login.apply(login_opts);
        CHECK(login_opts.prefer_system_tls);
        CHECK(!login_opts.allow_native_fallback);
        const json info = json::parse(login.headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK(info.is_object());
        CHECK_EQ(info["appInfo"]["env"]["clientAppId"].get<std::string>(), std::string("www.xbox.com"));
        CHECK_EQ(info["appInfo"]["env"]["clientAppType"].get<std::string>(), std::string("browser"));
        CHECK_EQ(info["appInfo"]["env"]["clientAppVersion"].get<std::string>(), std::string("29.19.17"));
        CHECK_EQ(info["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("10.6.57"));
        CHECK_EQ(info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
        CHECK_EQ(info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(info["dev"]["os"]["ver"].get<std::string>(), std::string("6.5"));
        CHECK_EQ(info["dev"]["os"]["platform"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
        CHECK_EQ(info["dev"]["hw"]["platformType"].get<std::string>(), std::string("tv"));
        CHECK_EQ(info["dev"]["hw"]["sdkType"].get<std::string>(), std::string("web"));
        CHECK(!info["dev"]["hw"].contains("id"));
        CHECK(login.native_headers.count("X-MS-Device-Info") == 0);
        CHECK_EQ(login.headers.at("User-Agent"), std::string(kSamsungTvUserAgent));
        CHECK(login.native_headers.count("User-Agent") == 0);
        const auto web_headers = tizen::filter_browser_headers(login.headers);
        CHECK(web_headers.count("User-Agent") == 0);
        CHECK(web_headers.count("X-MS-Device-Info") == 1);
        auto api = make_gssv_cloud_api_headers("tok", "windows", 1920, 1080, false, true, true);
        CHECK(api.prefer_system_tls);
        http::RequestOptions api_opts;
        api.apply(api_opts);
        CHECK(api_opts.prefer_system_tls);
        CHECK(!api_opts.allow_native_fallback);
        CHECK(!api_opts.require_fresh_tls);
        CHECK_EQ(api.headers.at("User-Agent"), std::string(kSamsungTvUserAgent));
        CHECK(api.native_headers.count("User-Agent") == 0);
        const json api_info = json::parse(api.headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK_EQ(api_info["appInfo"]["env"]["clientAppVersion"].get<std::string>(), std::string("29.19.17"));
        CHECK_EQ(api_info["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("10.6.57"));
        CHECK_EQ(api_info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
        CHECK_EQ(api_info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(api_info["dev"]["os"]["platform"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(api_info["dev"]["os"]["ver"].get<std::string>(), std::string("6.5"));
        CHECK_EQ(api_info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
        CHECK_EQ(api_info["dev"]["hw"]["platformType"].get<std::string>(), std::string("tv"));
        CHECK_EQ(api_info["dev"]["hw"]["sdkType"].get<std::string>(), std::string("web"));
        CHECK(!api_info["dev"]["hw"].contains("id"));
        CHECK_EQ(api.native_headers, make_api_headers("tok", "windows", 1920, 1080, false));
    }
    set_samsung_tv_identity(true, "DUID-TEST-1234", "8.0");
    {
        CHECK_EQ(samsung_tv_identity().os_version, std::string("8.0"));
        auto login = make_gssv_cloud_login_headers();
        CHECK(login.prefer_system_tls);
        const json info = json::parse(login.headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK_EQ(info["appInfo"]["env"]["clientAppVersion"].get<std::string>(), std::string("29.19.17"));
        CHECK_EQ(info["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("10.6.57"));
        CHECK_EQ(info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
        CHECK_EQ(info["dev"]["os"]["ver"].get<std::string>(), std::string("8.0"));
        CHECK_EQ(info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
        CHECK(!info["dev"]["hw"].contains("id"));
        CHECK(login.headers.at("X-MS-Device-Info").find("DUID-TEST-1234") == std::string::npos);
        CHECK(login.native_headers.count("X-MS-Device-Info") == 0);
        CHECK_EQ(login.native_headers.at("x-gssv-client"), std::string("XboxComBrowser"));
        CHECK_EQ(login.native_headers.at("Cache-Control"), std::string("no-store"));
        CHECK(login.headers.at("User-Agent").find("Tizen 8.0") != std::string::npos);
        CHECK(login.headers.at("User-Agent").find("85.0.4183.93/8.0") != std::string::npos);
        CHECK(login.native_headers.count("User-Agent") == 0);

        auto play = make_gssv_cloud_api_headers("tok", "windows", 1920, 1080, false, true, true);
        CHECK(play.prefer_system_tls);
        CHECK(play.headers.at("User-Agent").find("Tizen 8.0") != std::string::npos);
        CHECK(play.native_headers.count("User-Agent") == 0);
        const json play_info = json::parse(play.headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK_EQ(play_info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
        CHECK_EQ(play_info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(play_info["dev"]["os"]["platform"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(play_info["dev"]["os"]["ver"].get<std::string>(), std::string("8.0"));
        CHECK_EQ(play_info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
        CHECK_EQ(play_info["dev"]["hw"]["platformType"].get<std::string>(), std::string("tv"));
        CHECK_EQ(play_info["dev"]["hw"]["sdkType"].get<std::string>(), std::string("web"));
        CHECK_EQ(play_info["dev"]["hw"]["id"].get<std::string>(), std::string("DUID-TEST-1234"));
        CHECK_EQ(play_info["dev"]["displayInfo"]["dimensions"]["widthInPixels"].get<int>(), 1920);
        CHECK_EQ(play.native_headers, make_api_headers("tok", "windows", 1920, 1080, false));
        CHECK(play.native_headers.at("X-MS-Device-Info").find("DUID-TEST-1234") == std::string::npos);

        auto state = make_gssv_cloud_api_headers("tok", "windows", 1920, 1080, false, false, true);
        const json state_info = json::parse(state.headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK_EQ(state_info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(state_info["dev"]["os"]["ver"].get<std::string>(), std::string("8.0"));
        CHECK(!state_info["dev"]["hw"].contains("id"));
        CHECK_EQ(state.native_headers, make_api_headers("tok", "windows", 1920, 1080, false));

        auto modern = make_gssv_cloud_api_headers("tok", "macOS", 2560, 1440, true, true, true);
        const json modern_info = json::parse(modern.headers.at("X-MS-Device-Info"), nullptr, false);
        CHECK_EQ(modern_info["appInfo"]["env"]["clientAppVersion"].get<std::string>(), std::string("29.19.17"));
        CHECK_EQ(modern_info["appInfo"]["env"]["clientSdkVersion"].get<std::string>(), std::string("10.6.57"));
        CHECK_EQ(modern_info["appInfo"]["env"]["nativeAppVersion"].get<std::string>(), std::string("4.55.962"));
        CHECK_EQ(modern_info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(modern_info["dev"]["os"]["platform"].get<std::string>(), std::string("tizen"));
        CHECK_EQ(modern_info["dev"]["os"]["ver"].get<std::string>(), std::string("8.0"));
        CHECK_EQ(modern_info["dev"]["hw"]["make"].get<std::string>(), std::string("Samsung"));
        CHECK_EQ(modern_info["dev"]["hw"]["platformType"].get<std::string>(), std::string("tv"));
        CHECK_EQ(modern_info["dev"]["hw"]["id"].get<std::string>(), std::string("DUID-TEST-1234"));
        CHECK_EQ(modern_info["dev"]["displayInfo"]["dimensions"]["widthInPixels"].get<int>(), 2560);
        CHECK_EQ(modern_info["dev"]["displayInfo"]["dimensions"]["heightInPixels"].get<int>(), 1440);
        const std::string modern_dump = modern.headers.at("X-MS-Device-Info");
        CHECK(modern_dump.find("Apple") == std::string::npos);
        CHECK(modern_dump.find("desktop") == std::string::npos);
        CHECK(modern_dump.find("10.15.7") == std::string::npos);
        CHECK_EQ(modern.native_headers, make_api_headers("tok", "macOS", 2560, 1440, true));
        CHECK(modern.native_headers.at("X-MS-Device-Info").find("DUID-TEST-1234") == std::string::npos);
        CHECK_EQ(kSamsungTvNativeAppVersion, std::string("4.55.962"));

        // Clean fallback credential on an active Samsung TV identity must not send Samsung
        // headers or prefer the WebView system TLS stack against standard GSSV hosts.
        auto clean = make_gssv_cloud_api_headers("tok", "windows", 1920, 1080, false, true, false);
        CHECK(!clean.prefer_system_tls);
        http::RequestOptions clean_opts;
        clean.apply(clean_opts);
        CHECK(!clean_opts.prefer_system_tls);
        CHECK(clean_opts.allow_native_fallback);
        CHECK_EQ(clean.headers, make_api_headers("tok", "windows", 1920, 1080, false));
        CHECK_EQ(clean.headers, clean.native_headers);
        CHECK(clean.headers.count("User-Agent") == 0);
        CHECK(clean.headers.at("X-MS-Device-Info").find("4.55.962") == std::string::npos);
        CHECK(clean.headers.at("X-MS-Device-Info").find("DUID-TEST-1234") == std::string::npos);
    }
    // Invalid / header-injection OS version strings fall back cleanly to default "6.5".
    set_samsung_tv_identity(true, "", "8.0\r\nX-Injected: 1");
    CHECK_EQ(samsung_tv_identity().os_version, std::string("6.5"));
    CHECK_EQ(make_gssv_cloud_login_headers().headers.at("User-Agent"), std::string(kSamsungTvUserAgent));
    set_samsung_tv_identity(false, "");
}

static void test_samsung_tv_cloud_play_os_name() {
    set_samsung_tv_identity(false, "");
    const json inactive_play = make_play_body("title-1", "windows", "en-US", -300, false);
    const json inactive_console = make_console_play_body("console-1", "windows", "en-US", -300, false);
    CHECK_EQ(inactive_play["settings"]["osName"].get<std::string>(), std::string("windows"));
    CHECK_EQ(inactive_console["settings"]["osName"].get<std::string>(), std::string("windows"));
    CHECK_EQ(make_play_body("title-1", "android", "en-US", -300, false)["settings"]["osName"].get<std::string>(),
             std::string("android"));
    CHECK_EQ(make_play_body("title-1", "macOS", "en-US", -300, false)["settings"]["osName"].get<std::string>(),
             std::string("macOS"));

    set_samsung_tv_identity(true, "DUID-TEST-1234");
    for (const char *profile : {"windows", "android", "tizen", "macOS"}) {
        CHECK_EQ(make_play_body("title-1", profile, "en-US", -300, false)["settings"]["osName"].get<std::string>(),
                 std::string("tizen"));
    }
    CHECK_EQ(make_play_body("title-1", "macOS", "en-US", -300, true)["settings"]["osName"].get<std::string>(),
             std::string("tizen"));
    // Clean fallback credentials do not claim Samsung cloud mode in the /play body.
    CHECK_EQ(cloud_play_os_name("windows", false), std::string("windows"));
    CHECK_EQ(cloud_play_os_name("windows", true), std::string("tizen"));
    CHECK_EQ(make_play_body("title-1", "windows", "en-US", -300, false, false)["settings"]["osName"]
                 .get<std::string>(),
             std::string("windows"));

    json active_play = make_play_body("title-1", "windows", "en-US", -300, false);
    CHECK_EQ(active_play["settings"]["osName"].get<std::string>(), std::string("tizen"));
    json expected_play = inactive_play;
    expected_play["settings"]["osName"] = "tizen";
    CHECK_EQ(active_play, expected_play);
    // xHome/console play body stays on the selected profile.
    CHECK_EQ(make_console_play_body("console-1", "windows", "en-US", -300, false), inactive_console);
    CHECK_EQ(make_console_play_body("console-1", "macOS", "en-US", -300, true)["settings"]["osName"].get<std::string>(),
             std::string("macOS"));
    // Direct device-info and native header builders are untouched; Samsung API headers still
    // advertise tizen in X-MS-Device-Info as before.
    CHECK_EQ(make_device_info("windows", 1920, 1080, false)["dev"]["os"]["name"].get<std::string>(),
             std::string("windows"));
    CHECK_EQ(make_api_headers("tok", "windows", 1920, 1080, false),
             make_gssv_cloud_api_headers("tok", "windows", 1920, 1080, false, true, true).native_headers);
    const json header_info = json::parse(
        make_gssv_cloud_api_headers("tok", "windows", 1920, 1080, false, true, true)
            .headers.at("X-MS-Device-Info"),
        nullptr, false);
    CHECK_EQ(header_info["dev"]["os"]["name"].get<std::string>(), std::string("tizen"));
    set_samsung_tv_identity(false, "");
}

static void test_h264_access_unit_inspection() {
    const std::vector<uint8_t> sps = make_test_sps(100, 2560, 1440, 51);
    const std::vector<uint8_t> baseline_sps = make_test_sps(66, 1280, 720, 31);
    const std::vector<uint8_t> non_idr = make_test_slice(1);
    const std::vector<uint8_t> idr = make_test_slice(5);

    // SPS carries dimensions, profile_idc and level_idc but is not an IDR keyframe.
    H264AccessUnitInfo info = inspect_h264_access_unit(sps.data(), sps.size());
    CHECK(!info.has_idr);
    CHECK_EQ(info.width, 2560u);
    CHECK_EQ(info.height, 1440u);
    CHECK_EQ(info.profile_idc, uint8_t{100});
    CHECK_EQ(info.level_idc, uint8_t{51});
    info = inspect_h264_access_unit(baseline_sps.data(), baseline_sps.size());
    CHECK(!info.has_idr);
    CHECK_EQ(info.width, 1280u);
    CHECK_EQ(info.height, 720u);
    CHECK_EQ(info.profile_idc, uint8_t{66});
    CHECK_EQ(info.level_idc, uint8_t{31});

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

    // An IDR alone is a keyframe; malformed/truncated SPS must not invent dimensions or profile/level.
    info = inspect_h264_access_unit(idr.data(), idr.size());
    CHECK(info.has_idr);
    CHECK_EQ(info.width, 0u);
    CHECK_EQ(info.height, 0u);
    CHECK_EQ(info.profile_idc, uint8_t{0});
    CHECK_EQ(info.level_idc, uint8_t{0});
    const uint8_t truncated_sps[] = {0, 0, 0, 1, 0x67, 0x64, 0x00, 0x33};
    info = inspect_h264_access_unit(truncated_sps, sizeof truncated_sps);
    CHECK(!info.has_idr);
    CHECK_EQ(info.width, 0u);
    CHECK_EQ(info.height, 0u);
    CHECK_EQ(info.profile_idc, uint8_t{0});
    CHECK_EQ(info.level_idc, uint8_t{0});
    const uint8_t garbage[] = {1, 2, 3, 4, 5, 6};
    info = inspect_h264_access_unit(garbage, sizeof garbage);
    CHECK(!info.has_idr);
    // Real 1920x1080 H.264 High Profile L4.2 (profile_idc=100, level=42, crop_bottom=4 -> 1088-8=1080)
    // encoded with Annex B start code and no scaling matrix.
    {
        // Standard x264/FFmpeg 1920x1080 High L4.2 SPS NAL (67 64 00 2a ...):
        // profile_idc=100 (0x64), constraint=0x00, level=42 (0x2a), sps_id=0, chroma=1 (4:2:0),
        // bit_depth_luma/chroma=0, qpprime=0, seq_scaling_matrix=0, log2_max_frame_num=0,
        // poc_type=0, log2_max_poc=0, max_ref=1, gaps=0, w_mbs=119 (1920), h_mbs=67 (1088),
        // frame_mbs_only=1, direct_8x8=1, crop=1 (0, 0, 0, 4 -> 1080).
        TestBitWriter w;
        w.bits(100, 8);  // High profile
        w.bits(0, 8);
        w.bits(42, 8);   // Level 4.2
        w.ue(0);
        w.ue(1);         // chroma_format_idc = 1 (4:2:0)
        w.ue(0);         // bit_depth_luma_minus8
        w.ue(0);         // bit_depth_chroma_minus8
        w.bit(false);    // qpprime_y_zero_transform_bypass_flag
        w.bit(false);    // seq_scaling_matrix_present_flag
        w.ue(0);         // log2_max_frame_num_minus4
        w.ue(0);         // pic_order_cnt_type
        w.ue(0);         // log2_max_pic_order_cnt_lsb_minus4
        w.ue(1);         // max_num_ref_frames
        w.bit(false);    // gaps_in_frame_num_value_allowed_flag
        w.ue(119);       // pic_width_in_mbs_minus1 -> 120 * 16 = 1920
        w.ue(67);        // pic_height_in_map_units_minus1 -> 68 * 16 = 1088
        w.bit(true);     // frame_mbs_only_flag
        w.bit(true);     // direct_8x8_inference_flag
        w.bit(true);     // frame_cropping_flag
        w.ue(0);         // crop_left
        w.ue(0);         // crop_right
        w.ue(0);         // crop_top
        w.ue(4);         // crop_bottom -> 4 * 2 = 8 -> 1088 - 8 = 1080
        w.bit(true);     // rbsp_stop_one_bit
        const std::vector<uint8_t> high_1080 = annexb_nal(0x67, w.bytes);
        H264AccessUnitInfo hi = inspect_h264_access_unit(high_1080.data(), high_1080.size());
        CHECK(!hi.has_idr);
        CHECK_EQ(hi.width, 1920u);
        CHECK_EQ(hi.height, 1080u);
        CHECK_EQ(hi.profile_idc, uint8_t{100});
        CHECK_EQ(hi.level_idc, uint8_t{42});
    }

    // Real 1920x1080 H.264 High Profile L4.2 SPS with seq_scaling_matrix_present_flag=1
    // (1 present 4x4 scaling list using default-matrix delta -8, 1 present 8x8 list).
    {
        TestBitWriter w;
        w.bits(100, 8);  // High profile
        w.bits(0, 8);
        w.bits(42, 8);   // Level 4.2
        w.ue(0);
        w.ue(1);         // chroma_format_idc = 1 (4:2:0 -> 8 scaling lists)
        w.ue(0);         // bit_depth_luma_minus8
        w.ue(0);         // bit_depth_chroma_minus8
        w.bit(false);    // qpprime_y_zero_transform_bypass_flag
        w.bit(true);     // seq_scaling_matrix_present_flag
        for (int i = 0; i < 8; ++i) {
            if (i == 0 || i == 6) {
                w.bit(true);   // seq_scaling_list_present_flag[i]
                // se(v) for -8 is ue(16): nextScale = (8 + (-8) + 256) % 256 = 0 -> terminates early.
                w.ue(16);
            } else {
                w.bit(false);
            }
        }
        w.ue(0);
        w.ue(0);
        w.ue(0);
        w.ue(1);
        w.bit(false);
        w.ue(119);
        w.ue(67);
        w.bit(true);
        w.bit(true);
        w.bit(true);
        w.ue(0);
        w.ue(0);
        w.ue(0);
        w.ue(4);
        w.bit(true);
        std::vector<uint8_t> high_scaled = annexb_nal(0x67, w.bytes);
        high_scaled.insert(high_scaled.end(), idr.begin(), idr.end());
        H264AccessUnitInfo hi = inspect_h264_access_unit(high_scaled.data(), high_scaled.size());
        CHECK(hi.has_idr);
        CHECK_EQ(hi.width, 1920u);
        CHECK_EQ(hi.height, 1080u);
        CHECK_EQ(hi.profile_idc, uint8_t{100});
        CHECK_EQ(hi.level_idc, uint8_t{42});
    }

    // parse_h264_info and SDP offer ordering for High/Main/Baseline across modern & legacy hardware.
    CHECK_EQ(parse_h264_info("a=fmtp:109 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640033"),
             std::string("H.264 High L5.1"));
    CHECK_EQ(parse_h264_info("a=fmtp:107 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=4d0033"),
             std::string("H.264 Main L5.1"));
    CHECK_EQ(parse_h264_info("a=fmtp:105 level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=64002a"),
             std::string("H.264 High L4.2"));
    CHECK_EQ(parse_h264_info("a=fmtp:105 profile-level-id=64001F"), std::string("H.264 High L3.1"));
    CHECK_EQ(parse_h264_info("a=fmtp:103 profile-level-id=4D002A"), std::string("H.264 Main L4.2"));
    CHECK_EQ(parse_h264_info("a=fmtp:101 profile-level-id=42e01f"), std::string("H.264 Baseline L3.1"));

    // Modern 1440p60 Auto: prepends High L5.1 (640033) and Main L5.1 (4d0033) ahead of L4.2 and Baseline.
    {
        const auto offers = select_h264_offers(true, 0, 60, 2560, 1440);
        CHECK_EQ(offers.size(), 6u);
        CHECK_EQ(offers[0].pt, 109);
        CHECK_EQ(offers[0].rtx, 110);
        CHECK(std::string(offers[0].fmtp).find("profile-level-id=640033") != std::string::npos);
        CHECK_EQ(offers[1].pt, 107);
        CHECK_EQ(offers[1].rtx, 108);
        CHECK(std::string(offers[1].fmtp).find("profile-level-id=4d0033") != std::string::npos);
        CHECK_EQ(offers[2].pt, 105);
        CHECK(std::string(offers[2].fmtp).find("profile-level-id=64002a") != std::string::npos);
        CHECK_EQ(offers[3].pt, 103);
        CHECK(std::string(offers[3].fmtp).find("profile-level-id=4d002a") != std::string::npos);
        CHECK_EQ(offers[4].pt, 101);
        CHECK_EQ(offers[5].pt, 99);
    }
    // Modern 1440p30 Auto: also prepends High/Main L5.1 (14,400 MBs exceeds L4.2 even at 30 fps);
    // Compatibility mode stays strictly Baseline.
    {
        const auto offers30 = select_h264_offers(true, 0, 30, 2560, 1440);
        CHECK_EQ(offers30.size(), 6u);
        CHECK_EQ(offers30[0].pt, 109);
        CHECK_EQ(offers30[1].pt, 107);
        const auto compat1440 = select_h264_offers(true, 1, 30, 2560, 1440);
        CHECK_EQ(compat1440.size(), 2u);
        CHECK_EQ(compat1440[0].pt, 99);
        CHECK_EQ(compat1440[1].pt, 101);
    }
    // Modern 1080p60 Auto: keeps L4.2 first with no L5.1 offers.
    {
        const auto offers = select_h264_offers(true, 0, 60, 1920, 1080);
        CHECK_EQ(offers.size(), 4u);
        CHECK_EQ(offers[0].pt, 105);
        CHECK_EQ(offers[0].rtx, 106);
        CHECK(std::string(offers[0].fmtp).find("profile-level-id=64002a") != std::string::npos);
        CHECK_EQ(offers[1].pt, 103);
        CHECK_EQ(offers[2].pt, 101);
        CHECK_EQ(offers[3].pt, 99);
        for (const auto &o : offers) CHECK(o.pt != 107 && o.pt != 109);
    }
    // Modern Higher quality (even at 30fps): High L4.2 first.
    {
        const auto offers = select_h264_offers(true, 2, 30);
        CHECK_EQ(offers.size(), 4u);
        CHECK_EQ(offers[0].pt, 105);
        CHECK_EQ(offers[1].pt, 103);
    }
    // 1080p@30 Auto with !capable_1080p60: Baseline L3.1 cannot decode 1080p, so Main L4.2 leads
    // and High L4.2 stays omitted.
    {
        const auto offers = select_h264_offers(false, 0, 30, 1920, 1080);
        CHECK_EQ(offers.size(), 3u);
        CHECK_EQ(offers[0].pt, 103);
        CHECK_EQ(offers[0].rtx, 104);
        CHECK(std::string(offers[0].fmtp).find("profile-level-id=4d002a") != std::string::npos);
        CHECK_EQ(offers[1].pt, 101);
        CHECK_EQ(offers[2].pt, 99);
        for (const auto &o : offers) CHECK(o.pt != 105);
    }
    // 1080p@30 Auto with capable_1080p60=true: High L4.2 leads, then Main L4.2.
    {
        const auto offers = select_h264_offers(true, 0, 30, 1920, 1080);
        CHECK_EQ(offers.size(), 4u);
        CHECK_EQ(offers[0].pt, 105);
        CHECK_EQ(offers[1].pt, 103);
    }
    // 720p@30 Auto: Baseline L3.1 leads with Main L4.2 fallback and no High profile.
    {
        const auto offers = select_h264_offers(false, 0, 30, 1280, 720);
        CHECK_EQ(offers.size(), 3u);
        CHECK_EQ(offers[0].pt, 101);
        CHECK_EQ(offers[1].pt, 99);
        CHECK_EQ(offers[2].pt, 103);
        for (const auto &o : offers) CHECK(o.pt != 105);
    }
    // Modern Auto at 30fps without explicit >=1080p dims: High omitted, Baseline preferred with Main fallback.
    {
        const auto offers = select_h264_offers(true, 0, 30);
        CHECK_EQ(offers.size(), 3u);
        CHECK_EQ(offers[0].pt, 101);
        for (const auto &o : offers) CHECK(o.pt != 105);
    }
    // Compatibility: strictly Baseline on both modern and legacy hardware, even at 1080p.
    for (bool modern : {true, false}) {
        const auto offers = select_h264_offers(modern, 1, 60, 1920, 1080);
        CHECK_EQ(offers.size(), 2u);
        CHECK_EQ(offers[0].pt, 99);
        CHECK_EQ(offers[1].pt, 101);
        const auto offers30 = select_h264_offers(modern, 1, 30, 1920, 1080);
        CHECK_EQ(offers30.size(), 2u);
        CHECK_EQ(offers30[0].pt, 99);
        CHECK_EQ(offers30[1].pt, 101);
    }
    // Legacy webOS 4 (!capable_1080p60): NEVER offers High profile or L5.1, even on Auto, Higher quality, or 1440p dims.
    for (int profile : {0, 2}) {
        const auto offers = select_h264_offers(false, profile, 30);
        CHECK_EQ(offers.size(), 3u);
        for (const auto &o : offers) CHECK(o.pt != 105 && o.pt != 107 && o.pt != 109);
        const auto offers_1440 = select_h264_offers(false, profile, 30, 2560, 1440);
        CHECK_EQ(offers_1440.size(), 3u);
        for (const auto &o : offers_1440) CHECK(o.pt != 105 && o.pt != 107 && o.pt != 109);
    }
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

    CHECK(!is_cloud_offering_denied(403, ""));
    CHECK(!is_cloud_offering_denied(403, "   "));
    CHECK(!is_cloud_offering_denied(403, "<html><body>403 Forbidden</body></html>"));
    CHECK(!is_cloud_offering_denied(403, "Forbidden"));
    CHECK(!is_cloud_offering_denied(403, "{}"));
    CHECK(!is_cloud_offering_denied(403, "{\"message\":\"Rate limit exceeded\"}"));
    CHECK(is_cloud_offering_denied(403, "{\"message\":\"Forbidden\"}"));
    CHECK(is_cloud_offering_denied(403, "{\"code\":\"InvalidCountry\"}"));
    CHECK(is_cloud_offering_denied(403, "{\"errorDetails\":{\"code\":\"RegionNotSupported\"}}"));
    CHECK(is_cloud_offering_denied(400, "{\"code\":\"OfferingAccessDenied\"}"));
    CHECK(is_cloud_offering_denied(401, "{\"error\":\"unsupportedmarket\"}"));
    CHECK(is_cloud_offering_denied(400, "MissingMarket"));
    CHECK(is_cloud_offering_denied(400, "UserNotAuthorized"));
    CHECK(is_cloud_offering_denied(401, "regionnotsupported"));
    CHECK(!is_cloud_offering_denied(400, "{\"message\":\"Bad request\"}"));
    CHECK(!is_cloud_offering_denied(400, "{\"message\":\"Forbidden\"}"));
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

    // Own presence parser: cloaked overrides Online, all states, case-insensitivity, malformed JSON.
    CHECK(parse_own_presence_response(json{{"state", "Online"}, {"cloaked", true}}) ==
          OwnPresenceStatus::AppearOffline);
    CHECK(parse_own_presence_response(json{{"state", "Online"}, {"Cloaked", true}}) ==
          OwnPresenceStatus::AppearOffline);
    CHECK(parse_own_presence_response(json{{"state", "Online"}, {"cloaked", false}}) ==
          OwnPresenceStatus::Online);
    CHECK(parse_own_presence_response(json{{"state", "ONLINE"}}) == OwnPresenceStatus::Online);
    CHECK(parse_own_presence_response(json{{"state", "Active"}}) == OwnPresenceStatus::Online);
    CHECK(parse_own_presence_response(json{{"state", "Away"}}) == OwnPresenceStatus::Away);
    CHECK(parse_own_presence_response(json{{"state", "away"}}) == OwnPresenceStatus::Away);
    CHECK(parse_own_presence_response(json{{"state", "Offline"}}) == OwnPresenceStatus::Offline);
    CHECK(parse_own_presence_response(json{{"state", "Inactive"}}) == OwnPresenceStatus::Offline);
    CHECK(parse_own_presence_response(json{{"state", "Cloaked"}}) == OwnPresenceStatus::AppearOffline);
    CHECK(parse_own_presence_response(json{{"state", "AppearOffline"}}) == OwnPresenceStatus::AppearOffline);
    CHECK(parse_own_presence_response(json{{"state", "appear_offline"}}) == OwnPresenceStatus::AppearOffline);
    CHECK(parse_own_presence_response(json{{"state", "invisible"}}) == OwnPresenceStatus::AppearOffline);
    CHECK(parse_own_presence_response(json{{"state", "SomethingElse"}}) == OwnPresenceStatus::Unknown);
    CHECK(parse_own_presence_response(json::object()) == OwnPresenceStatus::Unknown);
    CHECK(parse_own_presence_response(json::array()) == OwnPresenceStatus::Unknown);
    CHECK(parse_own_presence_response(json(nullptr)) == OwnPresenceStatus::Unknown);
    CHECK(parse_own_presence_response(json{{"cloaked", "true"}, {"state", 123}}) == OwnPresenceStatus::Unknown);

    // XboxSocialClient::fetch_own_presence HTTP contract (v3, xuid vs me, error handling).
    fake::HttpPort op_http;
    fake::AuthPort op_auth;
    op_auth.signed_in = true;
    XboxSocialClient op_client(op_http, op_auth, []() -> Result<XblCredential> {
        return XblCredential{"2535", "uhs-1", "tok-1"};
    });
    op_http.response = {200, R"json({"xuid":"2535","state":"Online","cloaked":true})json", ""};
    auto op_res = op_client.fetch_own_presence();
    CHECK(op_res.ok());
    CHECK(*op_res == OwnPresenceStatus::AppearOffline);
    CHECK_EQ(op_http.requests.size(), 1u);
    CHECK_EQ(op_http.requests[0].method, std::string("GET"));
    CHECK_EQ(op_http.requests[0].url,
             std::string("https://userpresence.xboxlive.com/users/xuid(2535)?level=user"));
    CHECK_EQ(op_http.requests[0].headers.at("Authorization"), std::string("XBL3.0 x=uhs-1;tok-1"));
    CHECK_EQ(op_http.requests[0].headers.at("x-xbl-contract-version"), std::string("3"));

    XboxSocialClient op_me_client(op_http, op_auth, []() -> Result<XblCredential> {
        return XblCredential{"", "uhs-2", "tok-2"};
    });
    op_http.response = {200, R"json({"state":"Away"})json", ""};
    auto op_me_res = op_me_client.fetch_own_presence();
    CHECK(op_me_res.ok());
    CHECK(*op_me_res == OwnPresenceStatus::Away);
    CHECK_EQ(op_http.requests.size(), 2u);
    CHECK_EQ(op_http.requests[1].url,
             std::string("https://userpresence.xboxlive.com/users/me?level=user"));

    op_http.response = {503, "unavailable", ""};
    CHECK(!op_client.fetch_own_presence().ok());
    op_http.response = {200, "{broken", ""};
    CHECK(!op_client.fetch_own_presence().ok());

    // FakeSocialPort own presence + error injection.
    fake_social.own_presence = OwnPresenceStatus::AppearOffline;
    auto fake_op = fake_social.fetch_own_presence();
    CHECK(fake_op.ok());
    CHECK(*fake_op == OwnPresenceStatus::AppearOffline);
    fake_social.own_presence_error = DomainError{"offline", "social.offline"};
    CHECK(!fake_social.fetch_own_presence().ok());
}

int main() {
    test_parse_titles();
    test_badges_filter_search();
    test_cloud_semantics_and_duplicate_rows();
    test_user_program_cloud_access();
    test_owned_non_cloud_user_programs();
    test_subscription_programs();
    test_byog_not_mislabeled_as_game_pass();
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
    test_remote_play_console_server_candidates();
    test_uuid();
    test_input_domain();
    test_http_body_cap();
    test_modern_web_profile_and_resolution();
    test_samsung_tv_cloud_headers();
    test_samsung_tv_cloud_play_os_name();
    test_h264_access_unit_inspection();
    test_xbox_auth_failure_classification();
    printf("%d checks, %d failures\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
