// lib/bridge_core のテスト（PC 上で `pio test -e native` で実行）
#include <unity.h>

#include <stdint.h>
#include <string.h>

#include "device_filter.h"
#include "key_report.h"
#include "report_queue.h"

using namespace bridge;

static const uint16_t PAGE_DESKTOP = 0x01;
static const uint16_t PAGE_KEYBOARD = 0x07;
static const uint16_t PAGE_CONSUMER = 0x0C;

void setUp() {}
void tearDown() {}

static KeyReport make_report(uint8_t mods, uint8_t k0 = 0, uint8_t k1 = 0) {
    KeyReport r;
    r.modifiers = mods;
    r.keys[0] = k0;
    r.keys[1] = k1;
    return r;
}

// ---------------------------------------------------------------------------
// KeyReportBuilder
// ---------------------------------------------------------------------------

static void test_builder_without_keyboard_fields_returns_false() {
    KeyReportBuilder b;
    b.add(PAGE_CONSUMER, 0xE9, 1);  // 音量アップなど、キーボード以外のレポート
    b.add(PAGE_DESKTOP, 0x30, 5);
    KeyReport r;
    TEST_ASSERT_FALSE(b.finish(&r));
}

static void test_builder_empty_keyboard_report_is_all_zero() {
    KeyReportBuilder b;
    for (uint16_t u = 0xE0; u <= 0xE7; u++) {
        b.add(PAGE_KEYBOARD, u, 0);
    }
    for (int i = 0; i < 6; i++) {
        b.add(PAGE_KEYBOARD, 0x00, 1);  // 配列の空きスロットは usage 0
    }
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    TEST_ASSERT_TRUE(r == KeyReport());
}

static void test_builder_maps_modifiers_to_bits() {
    KeyReportBuilder b;
    b.add(PAGE_KEYBOARD, 0xE0, 1);  // 左 Ctrl
    b.add(PAGE_KEYBOARD, 0xE1, 0);  // 左 Shift（離している）
    b.add(PAGE_KEYBOARD, 0xE5, 1);  // 右 Shift
    b.add(PAGE_KEYBOARD, 0xE7, 1);  // 右 GUI
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    TEST_ASSERT_EQUAL_HEX8(0x01 | 0x20 | 0x80, r.modifiers);
    TEST_ASSERT_EQUAL_HEX8(0, r.keys[0]);
}

static void test_builder_collects_keys_in_order() {
    KeyReportBuilder b;
    b.add(PAGE_KEYBOARD, 0x04, 1);  // a
    b.add(PAGE_KEYBOARD, 0x00, 1);  // 空きスロット
    b.add(PAGE_KEYBOARD, 0x1E, 1);  // 1
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    TEST_ASSERT_EQUAL_HEX8(0x04, r.keys[0]);
    TEST_ASSERT_EQUAL_HEX8(0x1E, r.keys[1]);
    TEST_ASSERT_EQUAL_HEX8(0x00, r.keys[2]);
}

static void test_builder_passes_jis_keys_through() {
    KeyReportBuilder b;
    b.add(PAGE_KEYBOARD, 0x87, 1);  // International1（ろ）
    b.add(PAGE_KEYBOARD, 0x89, 1);  // International3（¥）
    b.add(PAGE_KEYBOARD, 0x8A, 1);  // International4（変換）
    b.add(PAGE_KEYBOARD, 0x8B, 1);  // International5（無変換）
    b.add(PAGE_KEYBOARD, 0x88, 1);  // International2（カタカナ/ひらがな）
    b.add(PAGE_KEYBOARD, 0x35, 1);  // 半角/全角
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    const uint8_t expected[6] = {0x87, 0x89, 0x8A, 0x8B, 0x88, 0x35};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, r.keys, 6);
}

static void test_builder_ignores_released_and_reserved_usages() {
    KeyReportBuilder b;
    b.add(PAGE_KEYBOARD, 0x04, 0);  // NKRO ビットマップで離しているキー
    b.add(PAGE_KEYBOARD, 0x02, 1);  // POSTFail
    b.add(PAGE_KEYBOARD, 0x03, 1);  // 未定義
    b.add(PAGE_KEYBOARD, 0xE8, 1);  // 予約域
    b.add(PAGE_KEYBOARD, 0x05, 1);  // b
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    TEST_ASSERT_EQUAL_HEX8(0x05, r.keys[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00, r.keys[1]);
}

static void test_builder_deduplicates_keys() {
    KeyReportBuilder b;
    b.add(PAGE_KEYBOARD, 0x04, 1);
    b.add(PAGE_KEYBOARD, 0x04, 1);  // 同じキーが配列とビットマップの両方に出る機種がある
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    TEST_ASSERT_EQUAL_HEX8(0x04, r.keys[0]);
    TEST_ASSERT_EQUAL_HEX8(0x00, r.keys[1]);
}

static void test_builder_more_than_six_keys_reports_rollover() {
    KeyReportBuilder b;
    b.add(PAGE_KEYBOARD, 0xE1, 1);
    for (uint16_t u = 0x04; u < 0x04 + 7; u++) {
        b.add(PAGE_KEYBOARD, u, 1);
    }
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    TEST_ASSERT_EQUAL_HEX8(0x02, r.modifiers);  // 修飾キーは保つ
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQUAL_HEX8(0x01, r.keys[i]);  // ErrorRollOver
    }
}

static void test_builder_forwards_keyboard_rollover_error() {
    KeyReportBuilder b;
    for (int i = 0; i < 6; i++) {
        b.add(PAGE_KEYBOARD, 0x01, 1);  // キーボード自身が ErrorRollOver を送ってきた
    }
    KeyReport r;
    TEST_ASSERT_TRUE(b.finish(&r));
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQUAL_HEX8(0x01, r.keys[i]);
    }
}

static void test_builder_reset_clears_state() {
    KeyReportBuilder b;
    b.add(PAGE_KEYBOARD, 0xE0, 1);
    b.add(PAGE_KEYBOARD, 0x04, 1);
    b.reset();
    KeyReport r;
    TEST_ASSERT_FALSE(b.finish(&r));
    b.add(PAGE_KEYBOARD, 0x05, 1);
    TEST_ASSERT_TRUE(b.finish(&r));
    TEST_ASSERT_EQUAL_HEX8(0x00, r.modifiers);
    TEST_ASSERT_EQUAL_HEX8(0x05, r.keys[0]);
}

static void test_report_any_pressed() {
    TEST_ASSERT_FALSE(KeyReport().any_pressed());
    TEST_ASSERT_TRUE(make_report(0x02).any_pressed());
    TEST_ASSERT_TRUE(make_report(0, 0x04).any_pressed());
}

// ---------------------------------------------------------------------------
// ReportQueue
// ---------------------------------------------------------------------------

static void test_queue_is_fifo() {
    ReportQueue<4> q;
    KeyReport out;
    TEST_ASSERT_FALSE(q.pop(&out));
    TEST_ASSERT_TRUE(q.push(make_report(0, 0x04)));
    TEST_ASSERT_TRUE(q.push(make_report(0, 0x05)));
    TEST_ASSERT_TRUE(q.pop(&out));
    TEST_ASSERT_EQUAL_HEX8(0x04, out.keys[0]);
    TEST_ASSERT_TRUE(q.pop(&out));
    TEST_ASSERT_EQUAL_HEX8(0x05, out.keys[0]);
    TEST_ASSERT_FALSE(q.pop(&out));
}

static void test_queue_overflow_delivers_latest_state_last() {
    ReportQueue<2> q;
    TEST_ASSERT_TRUE(q.push(make_report(0, 0x04)));
    TEST_ASSERT_TRUE(q.push(make_report(0, 0x05)));
    TEST_ASSERT_FALSE(q.push(make_report(0, 0x06)));  // 溢れた
    TEST_ASSERT_FALSE(q.push(KeyReport()));           // 最後は「全部離した」状態

    KeyReport out;
    TEST_ASSERT_TRUE(q.pop(&out));
    TEST_ASSERT_EQUAL_HEX8(0x04, out.keys[0]);
    TEST_ASSERT_TRUE(q.pop(&out));
    TEST_ASSERT_EQUAL_HEX8(0x05, out.keys[0]);
    // 溢れて捨てた分の代わりに、最新の状態が最後に一度だけ出てくる（キーが押しっぱなしにならない）
    TEST_ASSERT_TRUE(q.pop(&out));
    TEST_ASSERT_TRUE(out == KeyReport());
    TEST_ASSERT_FALSE(q.pop(&out));
}

static void test_queue_wraps_around() {
    ReportQueue<3> q;
    KeyReport out;
    for (uint8_t i = 0; i < 10; i++) {
        TEST_ASSERT_TRUE(q.push(make_report(0, 0x04 + i)));
        TEST_ASSERT_TRUE(q.pop(&out));
        TEST_ASSERT_EQUAL_HEX8(0x04 + i, out.keys[0]);
    }
}

static void test_queue_clear() {
    ReportQueue<2> q;
    q.push(make_report(0, 0x04));
    q.push(make_report(0, 0x05));
    q.push(make_report(0, 0x06));
    q.clear();
    KeyReport out;
    TEST_ASSERT_FALSE(q.pop(&out));
}

// ---------------------------------------------------------------------------
// device_filter: Classic
// ---------------------------------------------------------------------------

static void test_cod_keyboard() {
    TEST_ASSERT_TRUE(cod_is_keyboard(0x002540));   // キーボード
    TEST_ASSERT_TRUE(cod_is_keyboard(0x0025C0));   // キーボード + ポインティング（タッチパッド付き）
    TEST_ASSERT_TRUE(cod_is_keyboard(0x000540));   // サービスビットなし
    TEST_ASSERT_FALSE(cod_is_keyboard(0x002580));  // マウス
    TEST_ASSERT_FALSE(cod_is_keyboard(0x002508));  // ゲームパッド
    TEST_ASSERT_FALSE(cod_is_keyboard(0x5A020C));  // スマホ
    TEST_ASSERT_FALSE(cod_is_keyboard(0x000000));
}

// ---------------------------------------------------------------------------
// device_filter: BLE
// ---------------------------------------------------------------------------

// AD 構造: [len][type][data...]
static const uint8_t ADV_KEYBOARD[] = {
    0x02, 0x01, 0x05,              // Flags: LE Limited Discoverable + BR/EDR Not Supported
    0x03, 0x19, 0xC1, 0x03,        // Appearance: Keyboard
    0x03, 0x03, 0x12, 0x18,        // Complete 16-bit UUIDs: HID
    0x06, 0x09, 'K', 'B', '-', '0', '1',  // Complete Local Name
};

static void test_le_parse_keyboard_adv() {
    LeAdvInfo info;
    le_adv_parse(ADV_KEYBOARD, sizeof(ADV_KEYBOARD), &info);
    TEST_ASSERT_TRUE(info.discoverable);
    TEST_ASSERT_TRUE(info.has_hid_uuid);
    TEST_ASSERT_TRUE(info.has_appearance);
    TEST_ASSERT_EQUAL_HEX16(0x03C1, info.appearance);
    TEST_ASSERT_EQUAL_STRING("KB-01", info.name);
    TEST_ASSERT_TRUE(le_adv_is_keyboard(info));
}

static void test_le_mouse_is_not_keyboard() {
    const uint8_t adv[] = {
        0x02, 0x01, 0x06,
        0x03, 0x19, 0xC2, 0x03,  // Appearance: Mouse
        0x03, 0x03, 0x12, 0x18,
    };
    LeAdvInfo info;
    le_adv_parse(adv, sizeof(adv), &info);
    TEST_ASSERT_FALSE(le_adv_is_keyboard(info));
}

static void test_le_hid_uuid_without_appearance_is_keyboard_candidate() {
    const uint8_t adv[] = {
        0x02, 0x01, 0x06,
        0x05, 0x02, 0x0F, 0x18, 0x12, 0x18,  // Incomplete 16-bit UUIDs: Battery, HID
    };
    LeAdvInfo info;
    le_adv_parse(adv, sizeof(adv), &info);
    TEST_ASSERT_TRUE(info.has_hid_uuid);
    TEST_ASSERT_FALSE(info.has_appearance);
    TEST_ASSERT_TRUE(le_adv_is_keyboard(info));
}

static void test_le_generic_hid_appearance_needs_hid_uuid() {
    const uint8_t with_uuid[] = {
        0x02, 0x01, 0x06,
        0x03, 0x19, 0xC0, 0x03,  // Appearance: Generic HID
        0x03, 0x03, 0x12, 0x18,
    };
    const uint8_t without_uuid[] = {
        0x02, 0x01, 0x06,
        0x03, 0x19, 0xC0, 0x03,
    };
    LeAdvInfo a, b;
    le_adv_parse(with_uuid, sizeof(with_uuid), &a);
    le_adv_parse(without_uuid, sizeof(without_uuid), &b);
    TEST_ASSERT_TRUE(le_adv_is_keyboard(a));
    TEST_ASSERT_FALSE(le_adv_is_keyboard(b));
}

static void test_le_not_discoverable_is_ignored() {
    // ペアリングモードでない（Discoverable フラグなし）キーボードは対象外
    const uint8_t adv[] = {
        0x02, 0x01, 0x04,  // BR/EDR Not Supported のみ
        0x03, 0x19, 0xC1, 0x03,
        0x03, 0x03, 0x12, 0x18,
    };
    LeAdvInfo info;
    le_adv_parse(adv, sizeof(adv), &info);
    TEST_ASSERT_FALSE(info.discoverable);
    TEST_ASSERT_FALSE(le_adv_is_keyboard(info));
}

static void test_le_scan_response_is_merged() {
    // 広告本体は Flags だけ、Appearance や UUID はスキャン応答に入っている機種
    const uint8_t adv[] = {0x02, 0x01, 0x06};
    const uint8_t scan_rsp[] = {
        0x03, 0x19, 0xC1, 0x03,
        0x04, 0x08, 'K', 'B', 'D',  // Shortened Local Name
    };
    LeAdvInfo info;
    le_adv_parse(adv, sizeof(adv), &info);
    TEST_ASSERT_FALSE(le_adv_is_keyboard(info));
    le_adv_parse(scan_rsp, sizeof(scan_rsp), &info, /*merge=*/true);
    TEST_ASSERT_TRUE(info.discoverable);
    TEST_ASSERT_TRUE(le_adv_is_keyboard(info));
    TEST_ASSERT_EQUAL_STRING("KBD", info.name);
}

static void test_le_parse_truncated_data_is_safe() {
    // 長さバイトがデータ末尾を越えている壊れた広告
    const uint8_t adv[] = {0x02, 0x01, 0x06, 0x10, 0x03, 0x12};
    LeAdvInfo info;
    le_adv_parse(adv, sizeof(adv), &info);
    TEST_ASSERT_TRUE(info.discoverable);
    TEST_ASSERT_FALSE(info.has_hid_uuid);
}

static void test_le_long_name_is_truncated() {
    uint8_t adv[2 + 40];
    adv[0] = 41;
    adv[1] = 0x09;
    for (int i = 0; i < 40; i++) {
        adv[2 + i] = 'a';
    }
    LeAdvInfo info;
    le_adv_parse(adv, sizeof(adv), &info);
    TEST_ASSERT_EQUAL_size_t(sizeof(info.name) - 1, strlen(info.name));
}

int main(int, char **) {
    UNITY_BEGIN();
    RUN_TEST(test_builder_without_keyboard_fields_returns_false);
    RUN_TEST(test_builder_empty_keyboard_report_is_all_zero);
    RUN_TEST(test_builder_maps_modifiers_to_bits);
    RUN_TEST(test_builder_collects_keys_in_order);
    RUN_TEST(test_builder_passes_jis_keys_through);
    RUN_TEST(test_builder_ignores_released_and_reserved_usages);
    RUN_TEST(test_builder_deduplicates_keys);
    RUN_TEST(test_builder_more_than_six_keys_reports_rollover);
    RUN_TEST(test_builder_forwards_keyboard_rollover_error);
    RUN_TEST(test_builder_reset_clears_state);
    RUN_TEST(test_report_any_pressed);
    RUN_TEST(test_queue_is_fifo);
    RUN_TEST(test_queue_overflow_delivers_latest_state_last);
    RUN_TEST(test_queue_wraps_around);
    RUN_TEST(test_queue_clear);
    RUN_TEST(test_cod_keyboard);
    RUN_TEST(test_le_parse_keyboard_adv);
    RUN_TEST(test_le_mouse_is_not_keyboard);
    RUN_TEST(test_le_hid_uuid_without_appearance_is_keyboard_candidate);
    RUN_TEST(test_le_generic_hid_appearance_needs_hid_uuid);
    RUN_TEST(test_le_not_discoverable_is_ignored);
    RUN_TEST(test_le_scan_response_is_merged);
    RUN_TEST(test_le_parse_truncated_data_is_safe);
    RUN_TEST(test_le_long_name_is_truncated);
    return UNITY_END();
}
