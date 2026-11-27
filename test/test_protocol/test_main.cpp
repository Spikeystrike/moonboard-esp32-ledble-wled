#include <unity.h>

#include <cstring>
#include <string>
#include <vector>

#include "ble_identity.h"
#include "boardsesh_protocol.h"
#include "config.h"
#include "led_mapping.h"
#include "live_log.h"
#include "moonboard_protocol.h"
#include "route_timeout.h"
#include "runtime_settings.h"
#include "sparse_led_buffer.h"
#include "web_session.h"
#include "wled_payload.h"

void setUp() {}
void tearDown() {}

RuntimeSettings validRuntimeSettings()
{
    RuntimeSettings settings = {};
    std::strcpy(settings.wledHost, "192.0.2.10");
    settings.physicalLedCount = 20;
    settings.segmentId = 0;
    settings.boulderBrightnessPercent = 80;
    settings.aboveHoldBrightnessPercent = 10;
    settings.routeTimeoutMinutes = 15;
    settings.kickerLedsEnabled = true;
    settings.kickerLedColor = RgbColor(255, 255, 255);
    settings.logicalMappingCount = 4;
    settings.logicalMapping[0] = 10;
    settings.logicalMapping[1] = 11;
    settings.logicalMapping[2] = 15;
    settings.logicalMapping[3] = 14;
    settings.kickerLedCount = 3;
    settings.kickerLedIds[0] = 0;
    settings.kickerLedIds[1] = 3;
    settings.kickerLedIds[2] = 9;
    return settings;
}

void test_ble_identity_preserves_all_mac_bytes_and_leading_zeros()
{
    const uint8_t mac[6] = {0x00, 0x01, 0x02, 0x0A, 0xBE, 0xFF};
    const BleDeviceIdentity identity = makeBleDeviceIdentity("MoonBoard", mac);
    TEST_ASSERT_EQUAL_STRING("0001020ABEFF", identity.serial.c_str());
    TEST_ASSERT_EQUAL_STRING("MoonBoard#0001020ABEFF", identity.name.c_str());
    TEST_ASSERT_EQUAL_UINT32(12, identity.serial.size());
    // Two bytes of AD overhead; the full name fits a 31-byte scan response.
    TEST_ASSERT_TRUE(identity.name.size() + 2 <= 31);
}

void test_ble_identity_changes_when_any_factory_mac_byte_changes()
{
    const uint8_t mac[6] = {0xA0, 0xB1, 0xC2, 0xD3, 0xE4, 0xF5};
    const BleDeviceIdentity original = makeBleDeviceIdentity("MoonBoard", mac);
    const BleDeviceIdentity repeated = makeBleDeviceIdentity("MoonBoard", mac);
    TEST_ASSERT_EQUAL_STRING(original.serial.c_str(), repeated.serial.c_str());
    TEST_ASSERT_EQUAL_STRING(original.name.c_str(), repeated.name.c_str());
    for (size_t index = 0; index < 6; ++index)
    {
        uint8_t changed[6];
        std::memcpy(changed, mac, sizeof(mac));
        changed[index] ^= 0x80;
        const BleDeviceIdentity other = makeBleDeviceIdentity("MoonBoard", changed);
        TEST_ASSERT_TRUE(other.serial != original.serial);
        TEST_ASSERT_TRUE(other.name != original.name);
    }
    const BleDeviceIdentity renamed = makeBleDeviceIdentity("Other", mac);
    TEST_ASSERT_EQUAL_STRING(original.serial.c_str(), renamed.serial.c_str());
}

void test_boardsesh_boot_mode_migrates_key_and_respects_explicit_choice()
{
    using Mode = BoardSeshOperatingMode;
    TEST_ASSERT_TRUE(boardseshBootMode(false, false, false, false) == Mode::Bluetooth);
    TEST_ASSERT_TRUE(boardseshBootMode(false, false, false, true) == Mode::Network);
    TEST_ASSERT_TRUE(boardseshBootMode(true, false, false, true) == Mode::Bluetooth);
    TEST_ASSERT_TRUE(boardseshBootMode(true, true, false, false) == Mode::Network);
    TEST_ASSERT_TRUE(boardseshBootMode(true, true, false, true) == Mode::Network); // Keep working 1.6.3 mode.
    TEST_ASSERT_TRUE(boardseshBootMode(true, true, true, true) == Mode::Hybrid);
    TEST_ASSERT_TRUE(boardseshBootMode(true, true, true, false) == Mode::Hybrid); // Hybrid awaiting a key.
}

void test_boardsesh_tls_defers_when_heap_is_fragmented_or_too_small()
{
    // Values observed in the 1.6.2 connection failure logs.
    TEST_ASSERT_FALSE(boardseshTlsMemoryReady(38884, 11252));
    TEST_ASSERT_FALSE(boardseshTlsMemoryReady(38928, 19444));
    TEST_ASSERT_FALSE(boardseshTlsMemoryReady(98000, 12000));
    TEST_ASSERT_TRUE(boardseshTlsMemoryReady(98000, 41000));
}

void test_boardsesh_frames_map_row_major_ids_to_moonboard_snake()
{
    std::string problem;
    TEST_ASSERT_EQUAL_UINT8(12, boardseshRowsForLayout(6));
    TEST_ASSERT_EQUAL_UINT8(12, boardseshRowsForLayout(7));
    for (int layout = 1; layout <= 5; ++layout)
        TEST_ASSERT_EQUAL_UINT8(18, boardseshRowsForLayout(layout));
    TEST_ASSERT_EQUAL_UINT8(0, boardseshRowsForLayout(99));

    TEST_ASSERT_TRUE(boardseshFramesToProblem("p132r44p2r43p1r42p12r43p123r43", 12, problem));
    TEST_ASSERT_EQUAL_STRING("S0,P1,P12,P23,E131", problem.c_str());
    TEST_ASSERT_TRUE(boardseshFramesToProblem("p198r44p2r43p1r42", 18, problem));
    TEST_ASSERT_EQUAL_STRING("S0,P35,E197", problem.c_str());
}

void test_boardsesh_websocket_assembles_sdk_chunks_and_continuation_frames()
{
    using Result = BoardSeshFrameResult;
    BoardSeshFrameAssembler assembler;
    std::string completed;
    const std::string text = R"JSON({"type":"next","payload":{"text":"escaped \" and } [","data":[1,2]}})JSON";
    const int firstFrame = 25, firstChunk = 9;
    const int secondFrame = static_cast<int>(text.size()) - firstFrame;
    TEST_ASSERT_TRUE(assembler.append(1, firstFrame, 0, text.data(), firstChunk, completed) == Result::Pending);
    TEST_ASSERT_TRUE(assembler.append(1, firstFrame, firstChunk, text.data() + firstChunk, firstFrame - firstChunk, completed) == Result::Pending);
    TEST_ASSERT_TRUE(assembler.append(9, 0, 0, nullptr, 0, completed) == Result::Pending); // interleaved ping
    TEST_ASSERT_TRUE(assembler.append(0, secondFrame, 0, nullptr, 0, completed) == Result::Pending);
    TEST_ASSERT_TRUE(assembler.append(0, secondFrame, 0, text.data() + firstFrame, 7, completed) == Result::Pending);
    TEST_ASSERT_TRUE(assembler.append(0, secondFrame, 7, text.data() + firstFrame + 7, secondFrame - 7, completed) == Result::Complete);
    TEST_ASSERT_EQUAL_STRING(text.c_str(), completed.c_str());
    const std::string next = "{\"type\":\"complete\",\"id\":\"history\"}";
    TEST_ASSERT_TRUE(assembler.append(1, next.size(), 0, next.data(), next.size(), completed) == Result::Complete);
    TEST_ASSERT_EQUAL_STRING(next.c_str(), completed.c_str());
}

void test_boardsesh_websocket_ignores_empty_callbacks_and_checks_frame_boundaries()
{
    using Result = BoardSeshFrameResult;
    BoardSeshFrameAssembler assembler;
    std::string completed;
    TEST_ASSERT_TRUE(assembler.append(1, 0, 0, nullptr, 0, completed) == Result::Pending);
    const std::string text = " {\"type\":\"ping\"} \r\n";
    TEST_ASSERT_TRUE(assembler.append(1, text.size(), 0, text.data(), 4, completed) == Result::Pending);
    TEST_ASSERT_TRUE(assembler.append(1, text.size(), 4, text.data() + 4, 0, completed) == Result::Pending);
    TEST_ASSERT_TRUE(assembler.append(1, text.size(), 4, text.data() + 4, text.size() - 4, completed) == Result::Complete);
    TEST_ASSERT_EQUAL_STRING(text.c_str(), completed.c_str());
    assembler.reset();
    TEST_ASSERT_TRUE(assembler.append(1, BoardSeshFrameAssembler::MAX_MESSAGE + 1, 0, "{", 1, completed) == Result::TooLarge);
    assembler.reset();
    TEST_ASSERT_TRUE(assembler.append(1, 8, 0, "{\"a\":[]}", 8, completed) == Result::Complete);
    TEST_ASSERT_TRUE(assembler.append(1, 3, 0, "{]}", 3, completed) == Result::Invalid);
}

void test_boardsesh_history_keeps_newest_entry_without_copying_all_routes()
{
    const std::string prefix = R"JSON({"type":"next","id":"history","payload":{"data":{"boardRecentClimbs":[)JSON";
    const std::string first = R"JSON({"climbUuid":"first","seq":100,"note":"escaped \" , ] }"})JSON";
    const std::string suffix = R"JSON(]},"extensions":{"message":"keep me"}}})JSON";
    std::string history = prefix + first;
    for (int seq = 99; seq >= 51; --seq)
        history += "," + std::string("{\"climbUuid\":\"older\",\"seq\":") + std::to_string(seq) + "}";
    history += suffix;
    TEST_ASSERT_TRUE(boardseshKeepNewestHistoryEntry(history));
    TEST_ASSERT_EQUAL_STRING((prefix + first + suffix).c_str(), history.c_str());
    std::string empty = prefix + suffix;
    TEST_ASSERT_TRUE(boardseshKeepNewestHistoryEntry(empty));
    TEST_ASSERT_EQUAL_STRING((prefix + suffix).c_str(), empty.c_str());
    std::string live = R"JSON({"type":"next","id":"wall","payload":{"message":"\"boardRecentClimbs\":[1,2]"}})JSON";
    const std::string original = live;
    TEST_ASSERT_FALSE(boardseshKeepNewestHistoryEntry(live));
    TEST_ASSERT_EQUAL_STRING(original.c_str(), live.c_str());
}

void test_boardsesh_frames_reject_unknown_roles_and_invalid_holds()
{
    std::string problem;
    TEST_ASSERT_FALSE(boardseshFramesToProblem("p133r43", 12, problem));
    TEST_ASSERT_FALSE(boardseshFramesToProblem("p199r42", 18, problem));
    TEST_ASSERT_FALSE(boardseshFramesToProblem("p0r43", 12, problem));
    TEST_ASSERT_FALSE(boardseshFramesToProblem("p1r45", 12, problem));
    TEST_ASSERT_FALSE(boardseshFramesToProblem("p1r43p1r42", 12, problem));
    TEST_ASSERT_FALSE(boardseshFramesToProblem("p1r42,p2r44", 12, problem));
    TEST_ASSERT_FALSE(boardseshFramesToProblem("p1r", 12, problem));
    TEST_ASSERT_FALSE(boardseshFramesToProblem("", 12, problem));
    TEST_ASSERT_TRUE(boardseshFramesToProblem("p1r42p1r42", 12, problem));
    TEST_ASSERT_EQUAL_STRING("S0", problem.c_str());
}

void test_boardsesh_kicker_follows_moonboard_foot_rules()
{
    TEST_ASSERT_TRUE(boardseshAllowsKicker({}));
    TEST_ASSERT_TRUE(boardseshAllowsKicker({"no_match"}));
    TEST_ASSERT_TRUE(boardseshAllowsKicker({"method_footless_kickboard"}));
    TEST_ASSERT_FALSE(boardseshAllowsKicker({"no_kickboard"}));
    TEST_ASSERT_FALSE(boardseshAllowsKicker({"method_no_kickboard"}));
    TEST_ASSERT_FALSE(boardseshAllowsKicker({"campus"}));
    TEST_ASSERT_FALSE(boardseshAllowsKicker({"method_footless"}));
    TEST_ASSERT_FALSE(boardseshAllowsKicker({"method_footless_kickboard", "no_kickboard"}));
}

void test_web_session_accepts_shared_cookie_and_requires_current_token()
{
    WebSession session;
    const std::string before = "moonboard_session=first-session";
    const std::string current = "moonboard_session=second-session";
    TEST_ASSERT_TRUE(session.check(before, 0) == SessionState::NotStarted);
    session.start("first-session", 100);
    TEST_ASSERT_EQUAL_STRING("moonboard_session=first-session; Path=/; HttpOnly; SameSite=Lax", session.setCookieHeader().c_str());
    TEST_ASSERT_TRUE(session.check("other=123;\t" + before + " ; another=blue", 110) == SessionState::Valid);
    TEST_ASSERT_TRUE(session.check("ota_session=first-session", 120) == SessionState::Missing);
    TEST_ASSERT_TRUE(session.check(current, 130) == SessionState::Mismatch);
    TEST_ASSERT_TRUE(session.check(before + "; " + current, 140) == SessionState::Mismatch);
    session.start("second-session", 150);
    TEST_ASSERT_TRUE(session.check(before, 160) == SessionState::Mismatch);
    TEST_ASSERT_TRUE(session.check(current, 170) == SessionState::Valid);
    session.clear();
    TEST_ASSERT_TRUE(session.check(current, 180) == SessionState::NotStarted);
    TEST_ASSERT_TRUE(session.setCookieHeader().empty());
}

void test_web_session_expires_and_only_authenticated_activity_refreshes_it()
{
    WebSession session;
    const std::string cookie = "moonboard_session=valid";
    const uint32_t start = UINT32_MAX - 100;
    session.start("valid", start);
    const uint32_t refreshed = start + 1000;
    TEST_ASSERT_TRUE(session.check(cookie, refreshed) == SessionState::Valid);
    TEST_ASSERT_TRUE(session.check("", refreshed + 500) == SessionState::Missing);
    TEST_ASSERT_TRUE(session.check("moonboard_session=invalid", refreshed + 600) == SessionState::Mismatch);
    TEST_ASSERT_TRUE(session.check(cookie, refreshed + WebSession::TIMEOUT_MS - 1, false) == SessionState::Valid);
    TEST_ASSERT_TRUE(session.check(cookie, refreshed + WebSession::TIMEOUT_MS) == SessionState::Expired);
    TEST_ASSERT_TRUE(session.check(cookie, refreshed + WebSession::TIMEOUT_MS + 1) == SessionState::NotStarted);
}

void test_parser_emits_configuration_and_problem()
{
    MoonboardProtocolParser parser;
    std::vector<ProtocolMessage> messages;
    const std::string input = "~D,M*l#S69,P82,E54#";

    for (char value : input)
    {
        ProtocolMessage message;
        if (parser.feed(value, message))
            messages.push_back(message);
    }

    TEST_ASSERT_EQUAL_UINT32(2, messages.size());
    TEST_ASSERT_TRUE(
        messages[0].type == ProtocolMessageType::Configuration);
    TEST_ASSERT_EQUAL_STRING("~D,M*", messages[0].payload.c_str());
    TEST_ASSERT_TRUE(messages[1].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S69,P82,E54", messages[1].payload.c_str());
}

void test_parser_accepts_compact_additional_led_prefix()
{
    MoonboardProtocolParser parser;
    ProtocolMessage message;
    TEST_ASSERT_FALSE(parser.feed('~', message));
    TEST_ASSERT_FALSE(parser.feed('D', message));

    TEST_ASSERT_FALSE(parser.feed('l', message));

    for (char value : std::string("#S0,P35,E197"))
        TEST_ASSERT_FALSE(parser.feed(value, message));

    TEST_ASSERT_TRUE(parser.feed('#', message));
    TEST_ASSERT_TRUE(message.type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S0,P35,E197", message.payload.c_str());
    TEST_ASSERT_TRUE(message.additionalLight);

    std::vector<MoonboardHold> holds;
    TEST_ASSERT_TRUE(parseProblem(message.payload, holds));
    TEST_ASSERT_EQUAL_UINT32(3, holds.size());
    TEST_ASSERT_EQUAL_UINT16(0, holds[0].position);
    TEST_ASSERT_EQUAL_UINT16(35, holds[1].position);
    TEST_ASSERT_EQUAL_UINT16(197, holds[2].position);
}

void test_parser_keeps_compact_prefix_across_ble_fragments()
{
    MoonboardProtocolParser parser;
    std::vector<ProtocolMessage> messages;
    const std::vector<std::string> fragments = {
        "~", "D", "l", "#S0,P", "35,E197", "#l#S1,E2#", "l#", "#"};

    for (const std::string &fragment : fragments)
    {
        for (char value : fragment)
        {
            ProtocolMessage message;
            if (parser.feed(value, message))
                messages.push_back(message);
        }
    }

    TEST_ASSERT_EQUAL_UINT32(3, messages.size());
    TEST_ASSERT_TRUE(messages[0].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S0,P35,E197", messages[0].payload.c_str());
    TEST_ASSERT_TRUE(messages[0].additionalLight);
    TEST_ASSERT_TRUE(messages[1].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S1,E2", messages[1].payload.c_str());
    TEST_ASSERT_FALSE(messages[1].additionalLight);
    TEST_ASSERT_TRUE(messages[2].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("", messages[2].payload.c_str());
    TEST_ASSERT_FALSE(messages[2].additionalLight);
}

void test_parser_discards_compact_prefix_when_route_is_replaced()
{
    MoonboardProtocolParser parser;
    ProtocolMessage message;
    for (char value : std::string("~Dl#S0,P35"))
        TEST_ASSERT_FALSE(parser.feed(value, message));

    std::vector<ProtocolMessage> messages;
    for (char value : std::string("l#S1,E2#"))
    {
        if (parser.feed(value, message))
            messages.push_back(message);
    }

    TEST_ASSERT_EQUAL_UINT32(1, messages.size());
    TEST_ASSERT_TRUE(messages[0].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S1,E2", messages[0].payload.c_str());
    TEST_ASSERT_FALSE(messages[0].additionalLight);
}

void test_parser_reset_discards_incomplete_compact_prefix()
{
    MoonboardProtocolParser parser;
    ProtocolMessage message;
    for (char value : std::string("~Dl#S0,P35"))
        TEST_ASSERT_FALSE(parser.feed(value, message));

    parser.reset();
    std::vector<ProtocolMessage> messages;
    for (char value : std::string("l#S1,E2#"))
    {
        if (parser.feed(value, message))
            messages.push_back(message);
    }

    TEST_ASSERT_EQUAL_UINT32(1, messages.size());
    TEST_ASSERT_TRUE(messages[0].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S1,E2", messages[0].payload.c_str());
    TEST_ASSERT_FALSE(messages[0].additionalLight);
}

void test_parser_preserves_terminated_configuration_commands()
{
    MoonboardProtocolParser parser;
    std::vector<ProtocolMessage> messages;
    const std::string input = "~D*l#S0,E1#~Z*l#S2,E3#";

    for (char value : input)
    {
        ProtocolMessage message;
        if (parser.feed(value, message))
            messages.push_back(message);
    }

    TEST_ASSERT_EQUAL_UINT32(4, messages.size());
    TEST_ASSERT_TRUE(messages[0].type == ProtocolMessageType::Configuration);
    TEST_ASSERT_EQUAL_STRING("~D*", messages[0].payload.c_str());
    TEST_ASSERT_FALSE(messages[0].additionalLight);
    TEST_ASSERT_TRUE(messages[1].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S0,E1", messages[1].payload.c_str());
    TEST_ASSERT_FALSE(messages[1].additionalLight);
    TEST_ASSERT_TRUE(messages[2].type == ProtocolMessageType::Configuration);
    TEST_ASSERT_EQUAL_STRING("~Z*", messages[2].payload.c_str());
    TEST_ASSERT_FALSE(messages[2].additionalLight);
    TEST_ASSERT_TRUE(messages[3].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S2,E3", messages[3].payload.c_str());
    TEST_ASSERT_FALSE(messages[3].additionalLight);
}

void test_parser_recovers_from_truncated_route_at_next_route_marker()
{
    MoonboardProtocolParser parser;
    ProtocolMessage message;
    const std::string truncated = "l#S1,P2";
    for (char value : truncated)
        TEST_ASSERT_FALSE(parser.feed(value, message));

    std::vector<ProtocolMessage> messages;
    const std::string complete = "l#S3,P4,E5#";
    for (char value : complete)
    {
        if (parser.feed(value, message))
            messages.push_back(message);
    }

    TEST_ASSERT_EQUAL_UINT32(1, messages.size());
    TEST_ASSERT_TRUE(messages[0].type == ProtocolMessageType::Problem);
    TEST_ASSERT_EQUAL_STRING("S3,P4,E5", messages[0].payload.c_str());
}

void test_parser_reset_discards_partial_ble_frame()
{
    MoonboardProtocolParser parser;
    ProtocolMessage message;
    for (char value : std::string("l#S1,P2"))
        TEST_ASSERT_FALSE(parser.feed(value, message));

    parser.reset();
    std::vector<ProtocolMessage> messages;
    for (char value : std::string("l#S7,E8#"))
    {
        if (parser.feed(value, message))
            messages.push_back(message);
    }

    TEST_ASSERT_EQUAL_UINT32(1, messages.size());
    TEST_ASSERT_EQUAL_STRING("S7,E8", messages[0].payload.c_str());
}

void test_problem_parser_accepts_known_hold_types()
{
    std::vector<MoonboardHold> holds;

    TEST_ASSERT_TRUE(parseProblem("S0,P12,F23,L24,R25,M26,E149", holds));
    TEST_ASSERT_EQUAL_UINT32(7, holds.size());
    TEST_ASSERT_EQUAL_CHAR('S', holds.front().type);
    TEST_ASSERT_EQUAL_UINT16(0, holds.front().position);
    TEST_ASSERT_EQUAL_CHAR('E', holds.back().type);
    TEST_ASSERT_EQUAL_UINT16(149, holds.back().position);
}

void test_problem_parser_rejects_malformed_tokens()
{
    std::vector<MoonboardHold> holds;

    TEST_ASSERT_FALSE(parseProblem("", holds));
    TEST_ASSERT_FALSE(parseProblem("X12", holds));
    TEST_ASSERT_FALSE(parseProblem("S12,P", holds));
    TEST_ASSERT_FALSE(parseProblem("S12,", holds));
    TEST_ASSERT_FALSE(parseProblem("S-1", holds));
}

void test_snake_coordinates_and_above_hold_mapping()
{
    TEST_ASSERT_EQUAL_STRING("K12", positionToCoordinates(131, 12).c_str());
    TEST_ASSERT_EQUAL_STRING("A1", positionToCoordinates(0, 18).c_str());
    TEST_ASSERT_EQUAL_STRING("A18", positionToCoordinates(17, 18).c_str());
    TEST_ASSERT_EQUAL_STRING("B18", positionToCoordinates(18, 18).c_str());
    TEST_ASSERT_EQUAL_STRING("B1", positionToCoordinates(35, 18).c_str());
    TEST_ASSERT_EQUAL_STRING("C1", positionToCoordinates(36, 18).c_str());
    TEST_ASSERT_EQUAL_STRING("K18", positionToCoordinates(197, 18).c_str());

    TEST_ASSERT_EQUAL_INT(1, aboveHoldPosition(0, 18));
    TEST_ASSERT_EQUAL_INT(-1, aboveHoldPosition(17, 18));
    TEST_ASSERT_EQUAL_INT(-1, aboveHoldPosition(18, 18));
    TEST_ASSERT_EQUAL_INT(34, aboveHoldPosition(35, 18));
}

void test_wled_payload_uses_local_ids_and_scaled_hex_colors()
{
    SparseLedBuffer<3> leds;
    TEST_ASSERT_TRUE(leds.set(102, RgbColor(0, 0, 255)));
    TEST_ASSERT_TRUE(leds.set(100, RgbColor(255, 0, 0)));
    TEST_ASSERT_TRUE(leds.set(99, RgbColor(255, 255, 255))); // Outside controller range.
    const WledControllerConfig controller = {
        "192.0.2.10",
        100,
        102,
        0,
    };
    size_t litLedCount = 0;

    const std::string payload = buildWledStatePayload(
        leds.view(),
        103,
        controller,
        50,
        litLedCount);

    TEST_ASSERT_EQUAL_UINT32(2, litLedCount);
    TEST_ASSERT_EQUAL_STRING(
        "{\"seg\":{\"id\":0,\"start\":0,\"stop\":3,\"fx\":0,"
        "\"i\":[0,3,\"000000\",0,\"800000\",2,\"000080\"]}}",
        payload.c_str());
}

void test_wled_payload_clears_complete_range_without_lit_pixels()
{
    SparseLedBuffer<3> leds;
    const WledControllerConfig controller = {
        "192.0.2.10",
        0,
        2,
        0,
    };
    size_t litLedCount = 99;

    const std::string payload = buildWledStatePayload(
        leds.view(),
        3,
        controller,
        100,
        litLedCount);

    TEST_ASSERT_EQUAL_UINT32(0, litLedCount);
    TEST_ASSERT_EQUAL_STRING(
        "{\"seg\":{\"id\":0,\"start\":0,\"stop\":3,\"fx\":0,"
        "\"i\":[0,3,\"000000\"]}}",
        payload.c_str());
}

void test_wled_sparse_route_does_not_reserve_for_the_entire_strip()
{
    SparseLedBuffer<2> leds;
    TEST_ASSERT_TRUE(leds.set(100, RgbColor(255, 0, 0)));
    TEST_ASSERT_TRUE(leds.set(2047, RgbColor(0, 0, 255)));
    const WledControllerConfig controller = {"192.0.2.10", 0, 2047, 0};
    size_t litLedCount = 0;
    const std::string payload = buildWledStatePayload(leds.view(), 2048, controller, 100, litLedCount);
    TEST_ASSERT_EQUAL_UINT32(2, litLedCount);
    TEST_ASSERT_EQUAL_STRING("{\"seg\":{\"id\":0,\"start\":0,\"stop\":2048,\"fx\":0,\"i\":[0,2048,\"000000\",100,\"FF0000\",2047,\"0000FF\"]}}", payload.c_str());
    TEST_ASSERT_TRUE(payload.capacity() < 512);
}

void test_sparse_led_buffer_supports_all_standard_holds_and_extra_foot_lights()
{
    SparseLedBuffer<MAX_LOGICAL_LED_COUNT + MAX_KICKER_LED_COUNT> leds;
    // 198 MoonBoard positions at sparse high physical IDs (including foot
    // roles and above-hold positions) plus 64 distinct extra foot/kicker IDs.
    for (uint16_t i = 0; i < MAX_LOGICAL_LED_COUNT; ++i)
        TEST_ASSERT_TRUE(leds.set(2047 - i * 2, RgbColor(0, 128, 128)));
    for (uint16_t i = 0; i < MAX_KICKER_LED_COUNT; ++i)
        TEST_ASSERT_TRUE(leds.set(i, RgbColor(255, 255, 255)));
    TEST_ASSERT_EQUAL_UINT32(262, leds.size());
    TEST_ASSERT_TRUE(leds.isBlack(1024));
    TEST_ASSERT_FALSE(leds.isBlack(2047));
    // Overwriting a hold at capacity must never add a duplicate.
    TEST_ASSERT_TRUE(leds.set(2047, RgbColor(255, 0, 0)));
    TEST_ASSERT_FALSE(leds.set(1024, RgbColor(1, 1, 1)));
    TEST_ASSERT_EQUAL_UINT32(262, leds.size());
    const WledControllerConfig controller = {"192.0.2.10", 0, 2047, 0};
    size_t litLedCount = 0;
    const auto payload = buildWledStatePayload(leds.view(), 2048, controller, 100, litLedCount);
    TEST_ASSERT_EQUAL_UINT32(262, litLedCount);
    TEST_ASSERT_TRUE(payload.find("0,2048,\"000000\"") != std::string::npos);
    TEST_ASSERT_TRUE(payload.find(",0,\"FFFFFF\"") != std::string::npos);
    TEST_ASSERT_TRUE(payload.find(",2047,\"FF0000\"") != std::string::npos);
    for (uint16_t i = 0; i < MAX_KICKER_LED_COUNT; ++i)
        TEST_ASSERT_TRUE(leds.set(i, RgbColor()));
    TEST_ASSERT_EQUAL_UINT32(198, leds.size());
    TEST_ASSERT_TRUE(leds.isBlack(0));
    TEST_ASSERT_FALSE(leds.isBlack(2047));
    leds.clear();
    TEST_ASSERT_EQUAL_UINT32(0, leds.size());
    // Calibration can light any physical ID, even outside the mapping.
    TEST_ASSERT_TRUE(leds.set(1024, RgbColor(255, 255, 255)));
    TEST_ASSERT_EQUAL_UINT32(1, leds.size());
    TEST_ASSERT_EQUAL_UINT16(1024, leds.view().ids[0]);
}

void test_wled_clear_payload_uses_local_range_and_segment()
{
    const WledControllerConfig controller = {
        "192.0.2.10",
        100,
        102,
        4,
    };

    const std::string payload = buildWledClearPayload(controller);

    TEST_ASSERT_EQUAL_STRING(
        "{\"seg\":{\"id\":4,\"start\":0,\"stop\":3,\"fx\":0,"
        "\"i\":[0,3,\"000000\"]}}",
        payload.c_str());
}

void test_explicit_led_mapping_supports_leading_leds_and_gaps()
{
    const uint16_t mapping[] = {10, 11, 15, 14};
    uint16_t physicalPosition = 0;

    TEST_ASSERT_TRUE(logicalToPhysicalLed(0, mapping, 4, 20, physicalPosition));
    TEST_ASSERT_EQUAL_UINT16(10, physicalPosition);
    TEST_ASSERT_TRUE(logicalToPhysicalLed(2, mapping, 4, 20, physicalPosition));
    TEST_ASSERT_EQUAL_UINT16(15, physicalPosition);
    TEST_ASSERT_TRUE(logicalToPhysicalLed(3, mapping, 4, 20, physicalPosition));
    TEST_ASSERT_EQUAL_UINT16(14, physicalPosition);
    TEST_ASSERT_FALSE(logicalToPhysicalLed(4, mapping, 4, 20, physicalPosition));
}

void test_led_mapping_validation_rejects_duplicates_and_invalid_ids()
{
    const uint16_t validMapping[] = {10, 11, 15, 14};
    const uint16_t duplicateMapping[] = {10, 11, 10};
    const uint16_t outOfRangeMapping[] = {10, 20};

    TEST_ASSERT_TRUE(validateLedMapping(validMapping, 4, 20));
    TEST_ASSERT_FALSE(validateLedMapping(duplicateMapping, 3, 20));
    TEST_ASSERT_FALSE(validateLedMapping(outOfRangeMapping, 2, 20));
}

void test_checked_in_example_mapping_is_valid()
{
    TEST_ASSERT_TRUE(validateLedMapping(
        LOGICAL_TO_PHYSICAL_LED,
        LED_MAPPING_COUNT,
        PHYSICAL_LED_COUNT));
    TEST_ASSERT_EQUAL_UINT16(10, LOGICAL_TO_PHYSICAL_LED[0]);
}

void test_unmapped_physical_led_validation()
{
    const uint16_t logicalMapping[] = {10, 11, 15, 14};
    const uint16_t validAlwaysOn[] = {0, 3, 9};
    const uint16_t duplicateAlwaysOn[] = {0, 3, 3};
    const uint16_t overlappingAlwaysOn[] = {0, 15};
    const uint16_t outOfRangeAlwaysOn[] = {0, 20};

    TEST_ASSERT_TRUE(validateUnmappedPhysicalLeds(
        validAlwaysOn, 3, 20, logicalMapping, 4));
    TEST_ASSERT_TRUE(validateUnmappedPhysicalLeds(
        nullptr, 0, 20, logicalMapping, 4));
    TEST_ASSERT_FALSE(validateUnmappedPhysicalLeds(
        duplicateAlwaysOn, 3, 20, logicalMapping, 4));
    TEST_ASSERT_FALSE(validateUnmappedPhysicalLeds(
        overlappingAlwaysOn, 2, 20, logicalMapping, 4));
    TEST_ASSERT_FALSE(validateUnmappedPhysicalLeds(
        outOfRangeAlwaysOn, 2, 20, logicalMapping, 4));
}

void test_checked_in_always_on_led_list_is_valid()
{
    TEST_ASSERT_TRUE(validateUnmappedPhysicalLeds(
        ROUTE_ALWAYS_ON_LED_IDS,
        ROUTE_ALWAYS_ON_LED_COUNT,
        PHYSICAL_LED_COUNT,
        LOGICAL_TO_PHYSICAL_LED,
        LED_MAPPING_COUNT));
}

void test_route_timeout_can_be_disabled_and_restarts_per_route()
{
    TEST_ASSERT_FALSE(routeTimeoutExpired(false, 15, 1000, 901000));
    TEST_ASSERT_FALSE(routeTimeoutExpired(true, 0, 1000, 901000));
    TEST_ASSERT_FALSE(routeTimeoutExpired(true, 15, 1000, 900999));
    TEST_ASSERT_TRUE(routeTimeoutExpired(true, 15, 1000, 901000));

    // A newly selected route gets a new start time.
    TEST_ASSERT_FALSE(routeTimeoutExpired(true, 15, 500000, 901000));
}

void test_route_timeout_handles_millis_wraparound()
{
    const uint32_t startedAt = 0xFFFFFFFFu - 30000u;
    TEST_ASSERT_FALSE(routeTimeoutExpired(true, 1, startedAt, 29998u));
    TEST_ASSERT_TRUE(routeTimeoutExpired(true, 1, startedAt, 30000u));
}

void test_runtime_settings_validation_accepts_valid_configuration()
{
    const RuntimeSettings settings = validRuntimeSettings();
    std::string error;

    TEST_ASSERT_TRUE(validateRuntimeSettings(settings, error));
    TEST_ASSERT_TRUE(error.empty());
}

void test_runtime_settings_validation_rejects_invalid_led_assignments()
{
    std::string error;
    RuntimeSettings settings = validRuntimeSettings();
    settings.logicalMapping[2] = settings.logicalMapping[0];
    TEST_ASSERT_FALSE(validateRuntimeSettings(settings, error));

    settings = validRuntimeSettings();
    settings.kickerLedIds[1] = settings.logicalMapping[2];
    TEST_ASSERT_FALSE(validateRuntimeSettings(settings, error));

    settings = validRuntimeSettings();
    settings.logicalMapping[3] = settings.physicalLedCount;
    TEST_ASSERT_FALSE(validateRuntimeSettings(settings, error));
}

void test_led_id_list_parser_handles_csv_and_rejects_bad_input()
{
    uint16_t values[4] = {};
    uint16_t count = 0;
    std::string error;

    TEST_ASSERT_TRUE(parseLedIdList("10, 11,\n15", values, 4, count, error));
    TEST_ASSERT_EQUAL_UINT16(3, count);
    TEST_ASSERT_EQUAL_UINT16(10, values[0]);
    TEST_ASSERT_EQUAL_UINT16(11, values[1]);
    TEST_ASSERT_EQUAL_UINT16(15, values[2]);

    TEST_ASSERT_TRUE(parseLedIdList("", values, 4, count, error));
    TEST_ASSERT_EQUAL_UINT16(0, count);
    TEST_ASSERT_FALSE(parseLedIdList("10,   ", values, 4, count, error));
    TEST_ASSERT_FALSE(parseLedIdList("10;11", values, 4, count, error));
    TEST_ASSERT_FALSE(parseLedIdList("1,2,3,4,5", values, 4, count, error));
}

void test_live_log_returns_only_new_entries_and_escapes_json()
{
    LiveLogBuffer log;
    log.append(100, "first \"message\"");
    log.append(250, "second message");

    TEST_ASSERT_EQUAL_UINT32(2, log.size());
    TEST_ASSERT_EQUAL_UINT32(2, log.latestSequence());

    const std::string all = log.jsonSince(0);
    TEST_ASSERT_TRUE(all.find("first \\\"message\\\"") != std::string::npos);
    TEST_ASSERT_TRUE(all.find("second message") != std::string::npos);

    const std::string newEntries = log.jsonSince(1);
    TEST_ASSERT_TRUE(newEntries.find("first") == std::string::npos);
    TEST_ASSERT_TRUE(newEntries.find("second message") != std::string::npos);
}

void test_live_log_paginates_without_skipping_entries_and_empty_poll_stays_small()
{
    LiveLogBuffer log;
    for (size_t i = 1; i <= LIVE_LOG_ENTRY_CAPACITY; ++i)
        log.append(i * 10, ("message-" + std::to_string(i)).c_str());
    const std::string first = log.jsonSince(0, 12);
    TEST_ASSERT_TRUE(first.find("\"next\":12,\"more\":true") != std::string::npos);
    TEST_ASSERT_TRUE(first.find("\"seq\":12,") != std::string::npos);
    TEST_ASSERT_TRUE(first.find("\"seq\":13,") == std::string::npos);
    const std::string second = log.jsonSince(12, 12);
    TEST_ASSERT_TRUE(second.find("\"next\":24,\"more\":true") != std::string::npos);
    TEST_ASSERT_TRUE(second.find("\"seq\":13,") != std::string::npos);
    const std::string last = log.jsonSince(48, 12);
    const std::string endSequence = std::to_string(LIVE_LOG_ENTRY_CAPACITY);
    TEST_ASSERT_TRUE(last.find("\"next\":" + endSequence + ",\"more\":false") != std::string::npos);
    const std::string idle = log.jsonSince(LIVE_LOG_ENTRY_CAPACITY, 12);
    TEST_ASSERT_EQUAL_STRING(("{\"next\":" + endSequence + ",\"more\":false,\"entries\":[]}").c_str(), idle.c_str());
    TEST_ASSERT_TRUE(idle.capacity() < 256);
}

void test_live_log_is_bounded_and_recovers_after_device_restart()
{
    TEST_ASSERT_EQUAL_UINT32(50, LIVE_LOG_ENTRY_CAPACITY);
    LiveLogBuffer log;
    log.append(1, "discard-me");
    for (size_t index = 0; index < LIVE_LOG_ENTRY_CAPACITY; ++index)
    {
        const std::string message = "retained-" + std::to_string(index);
        log.append(static_cast<uint32_t>(index + 2), message.c_str());
    }

    TEST_ASSERT_EQUAL_UINT32(LIVE_LOG_ENTRY_CAPACITY, log.size());
    const std::string entries = log.jsonSince(9999);
    TEST_ASSERT_TRUE(entries.find("discard-me") == std::string::npos);
    TEST_ASSERT_TRUE(entries.find("retained-0") != std::string::npos);
    TEST_ASSERT_TRUE(entries.find("retained-" + std::to_string(LIVE_LOG_ENTRY_CAPACITY - 1)) != std::string::npos);
}

int main(int argc, char **argv)
{
    UNITY_BEGIN();
    RUN_TEST(test_ble_identity_preserves_all_mac_bytes_and_leading_zeros);
    RUN_TEST(test_ble_identity_changes_when_any_factory_mac_byte_changes);
    RUN_TEST(test_boardsesh_frames_map_row_major_ids_to_moonboard_snake);
    RUN_TEST(test_boardsesh_websocket_assembles_sdk_chunks_and_continuation_frames);
    RUN_TEST(test_boardsesh_websocket_ignores_empty_callbacks_and_checks_frame_boundaries);
    RUN_TEST(test_boardsesh_history_keeps_newest_entry_without_copying_all_routes);
    RUN_TEST(test_boardsesh_boot_mode_migrates_key_and_respects_explicit_choice);
    RUN_TEST(test_boardsesh_tls_defers_when_heap_is_fragmented_or_too_small);
    RUN_TEST(test_boardsesh_frames_reject_unknown_roles_and_invalid_holds);
    RUN_TEST(test_boardsesh_kicker_follows_moonboard_foot_rules);
    RUN_TEST(test_web_session_accepts_shared_cookie_and_requires_current_token);
    RUN_TEST(test_web_session_expires_and_only_authenticated_activity_refreshes_it);
    RUN_TEST(test_parser_emits_configuration_and_problem);
    RUN_TEST(test_parser_accepts_compact_additional_led_prefix);
    RUN_TEST(test_parser_keeps_compact_prefix_across_ble_fragments);
    RUN_TEST(test_parser_discards_compact_prefix_when_route_is_replaced);
    RUN_TEST(test_parser_reset_discards_incomplete_compact_prefix);
    RUN_TEST(test_parser_preserves_terminated_configuration_commands);
    RUN_TEST(test_parser_recovers_from_truncated_route_at_next_route_marker);
    RUN_TEST(test_parser_reset_discards_partial_ble_frame);
    RUN_TEST(test_problem_parser_accepts_known_hold_types);
    RUN_TEST(test_problem_parser_rejects_malformed_tokens);
    RUN_TEST(test_snake_coordinates_and_above_hold_mapping);
    RUN_TEST(test_wled_payload_uses_local_ids_and_scaled_hex_colors);
    RUN_TEST(test_wled_payload_clears_complete_range_without_lit_pixels);
    RUN_TEST(test_wled_sparse_route_does_not_reserve_for_the_entire_strip);
    RUN_TEST(test_sparse_led_buffer_supports_all_standard_holds_and_extra_foot_lights);
    RUN_TEST(test_wled_clear_payload_uses_local_range_and_segment);
    RUN_TEST(test_explicit_led_mapping_supports_leading_leds_and_gaps);
    RUN_TEST(test_led_mapping_validation_rejects_duplicates_and_invalid_ids);
    RUN_TEST(test_checked_in_example_mapping_is_valid);
    RUN_TEST(test_unmapped_physical_led_validation);
    RUN_TEST(test_checked_in_always_on_led_list_is_valid);
    RUN_TEST(test_route_timeout_can_be_disabled_and_restarts_per_route);
    RUN_TEST(test_route_timeout_handles_millis_wraparound);
    RUN_TEST(test_runtime_settings_validation_accepts_valid_configuration);
    RUN_TEST(test_runtime_settings_validation_rejects_invalid_led_assignments);
    RUN_TEST(test_led_id_list_parser_handles_csv_and_rejects_bad_input);
    RUN_TEST(test_live_log_returns_only_new_entries_and_escapes_json);
    RUN_TEST(test_live_log_paginates_without_skipping_entries_and_empty_poll_stays_small);
    RUN_TEST(test_live_log_is_bounded_and_recovers_after_device_restart);
    return UNITY_END();
}
