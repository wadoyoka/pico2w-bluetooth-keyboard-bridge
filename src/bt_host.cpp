// Bluetooth HID ホスト（Classic + BLE）
//
// 参考: BTstack の example/hid_host_demo.c（Classic）と example/hog_host_demo.c（BLE）、
//       arduino-pico の BluetoothHIDMaster。
//
// BTstack のコールバックは arduino-pico では割り込み（async_context）の中で呼ばれる。
// このファイルの状態はすべてその中で触る。loop() から触るのは bt_host_forget() だけで、
// そこでは BluetoothLock でロックを取る。
#include "bt_host.h"

#include <Arduino.h>
#include <BluetoothLock.h>
#include <btstack.h>
#include <btstack_tlv.h>
#include <string.h>

#include "debug_log.h"
#include "device_filter.h"
#include "key_report.h"

using bridge::KeyReport;
using bridge::KeyReportBuilder;

namespace {

// ---------------------------------------------------------------------------
// 設定
// ---------------------------------------------------------------------------

#define BRIDGE_NAME "Pico KB Bridge"

constexpr uint8_t kInquiryDuration = 4;                 // ×1.28 秒 ≒ 5 秒、Classic を探す
constexpr uint32_t kLeScanMs = 5000;                    // BLE を探す時間
constexpr uint32_t kLePairingConnectTimeoutMs = 10000;  // 見つけた BLE キーボードへの接続の時間切れ
constexpr uint32_t kLeSecuringTimeoutMs = 60000;        // BLE のペアリング（パスキー入力を含む）の時間切れ
constexpr uint32_t kRetryMs = 1000;                     // 失敗したあと、やり直すまで
constexpr uint32_t kClassicReconnectIntervalMs = 10000; // Classic キーボードへこちらから呼びかける間隔
constexpr uint32_t kForgetSettleMs = 1500;              // 記憶を消したあと、切断が落ち着くまで

// 記憶しているキーボードを BTstack の TLV（フラッシュ）に保存するときのタグ
constexpr uint32_t kTlvTagBond = (uint32_t('P') << 24) | (uint32_t('K') << 16) | (uint32_t('B') << 8) | uint32_t('R');
constexpr uint8_t kBondVersion = 1;

enum class Transport : uint8_t {
    Classic = 1,
    Le = 2,
};

struct BondRecord {
    uint8_t version;
    uint8_t transport;
    uint8_t addr_type;
    uint8_t addr[6];
};

enum class State : uint8_t {
    Off,                // HCI の起動待ち
    Inquiry,            // ペアリング待ち: Classic キーボードを探している
    InquiryStopping,    // ペアリング待ち: Classic キーボードを見つけた。問い合わせの停止待ち
    LeScan,             // ペアリング待ち: BLE キーボードを探している
    Waiting,            // タイマー待ち（失敗後のやり直し、再接続の間隔）
    ClassicConnecting,  // Classic HID 接続中（ペアリングを含む）
    LeConnecting,       // BLE 接続中
    LeSecuring,         // BLE ペアリング / 暗号化中
    LeHidsConnecting,   // BLE HID サービス接続中
    Connected,
    Forgetting,         // 記憶を消して、切断が落ち着くのを待っている
};

// GAP サービスと端末名だけの GATT データベース（BLE キーボードがホスト名を読みに来ることがある）
// 形式は BTstack の compile_gatt.py の出力と同じ（arduino-pico の BluetoothHCI::setBLEName も参照）
const uint8_t kAttDb[] = {
    // ATT DB Version
    1,
    // 0x0001 PRIMARY_SERVICE-GAP_SERVICE
    0x0a, 0x00, 0x02, 0x00, 0x01, 0x00, 0x00, 0x28, 0x00, 0x18,
    // 0x0002 CHARACTERISTIC-GAP_DEVICE_NAME - READ
    0x0d, 0x00, 0x02, 0x00, 0x02, 0x00, 0x03, 0x28, 0x02, 0x03, 0x00, 0x00, 0x2a,
    // 0x0003 VALUE-GAP_DEVICE_NAME - READ - "Pico KB Bridge"
    0x16, 0x00, 0x02, 0x00, 0x03, 0x00, 0x00, 0x2a,
    'P', 'i', 'c', 'o', ' ', 'K', 'B', ' ', 'B', 'r', 'i', 'd', 'g', 'e',
    // END
    0x00, 0x00,
};
static_assert(sizeof(BRIDGE_NAME) - 1 == 14, "update kAttDb when changing BRIDGE_NAME");

// ---------------------------------------------------------------------------
// 状態
// ---------------------------------------------------------------------------

KeyQueue *g_queue = nullptr;
volatile BtStatus g_status = BtStatus::Starting;
State g_state = State::Off;

bool g_has_bond = false;
BondRecord g_bond = {};

// 今つなごうとしている / つないでいる相手
bd_addr_t g_peer_addr = {};
bd_addr_type_t g_peer_addr_type = BD_ADDR_TYPE_ACL;
Transport g_peer_transport = Transport::Classic;

uint16_t g_hid_cid = 0;                                  // Classic HID
hci_con_handle_t g_le_handle = HCI_CON_HANDLE_INVALID;   // BLE 接続
uint16_t g_hids_cid = 0;                                 // BLE HID サービス

KeyReport g_last_report;
KeyReportBuilder g_builder;

uint8_t g_hid_descriptor_storage[1024];
uint8_t g_hids_descriptor_storage[1024];

btstack_packet_callback_registration_t g_hci_cb;
btstack_packet_callback_registration_t g_sm_cb;

btstack_timer_source_t g_timer;
void (*g_timer_action)() = nullptr;

// BLE: 広告本体とスキャン応答をまとめて判定するための小さな表
struct AdvSeen {
    bool used;
    bd_addr_t addr;
    bridge::LeAdvInfo info;
};
AdvSeen g_adv_seen[8];
uint8_t g_adv_next = 0;

// ---------------------------------------------------------------------------
// 補助
// ---------------------------------------------------------------------------

const char *state_name(State s) {
    switch (s) {
    case State::Off: return "Off";
    case State::Inquiry: return "Inquiry";
    case State::InquiryStopping: return "InquiryStopping";
    case State::LeScan: return "LeScan";
    case State::Waiting: return "Waiting";
    case State::ClassicConnecting: return "ClassicConnecting";
    case State::LeConnecting: return "LeConnecting";
    case State::LeSecuring: return "LeSecuring";
    case State::LeHidsConnecting: return "LeHidsConnecting";
    case State::Connected: return "Connected";
    case State::Forgetting: return "Forgetting";
    }
    return "?";
}

void set_state(State s) {
    if (s != g_state) {
        LOGF("[bt] %s -> %s\n", state_name(g_state), state_name(s));
    }
    g_state = s;
    switch (s) {
    case State::Off:
        g_status = BtStatus::Starting;
        break;
    case State::Connected:
        g_status = BtStatus::Connected;
        break;
    case State::Inquiry:
    case State::InquiryStopping:
    case State::LeScan:
    case State::Forgetting:
        g_status = BtStatus::Pairing;
        break;
    default:
        g_status = g_has_bond ? BtStatus::Reconnecting : BtStatus::Pairing;
        break;
    }
}

void timer_handler(btstack_timer_source_t *) {
    void (*action)() = g_timer_action;
    g_timer_action = nullptr;
    if (action) {
        action();
    }
}

void start_timer(uint32_t ms, void (*action)()) {
    btstack_run_loop_remove_timer(&g_timer);
    g_timer_action = action;
    btstack_run_loop_set_timer_handler(&g_timer, timer_handler);
    btstack_run_loop_set_timer(&g_timer, ms);
    btstack_run_loop_add_timer(&g_timer);
}

void stop_timer() {
    btstack_run_loop_remove_timer(&g_timer);
    g_timer_action = nullptr;
}

void publish(const KeyReport &r) {
    if (r == g_last_report) {
        return;
    }
    g_last_report = r;
    if (g_queue) {
        g_queue->push(r);
    }
}

void release_all_keys() {
    publish(KeyReport());
}

void handle_input_report(const uint8_t *descriptor, uint16_t descriptor_len, const uint8_t *report, uint16_t report_len) {
    if (!descriptor || descriptor_len == 0 || report_len == 0) {
        return;
    }
    btstack_hid_parser_t parser;
    btstack_hid_parser_init(&parser, descriptor, descriptor_len, HID_REPORT_TYPE_INPUT, report, report_len);
    g_builder.reset();
    while (btstack_hid_parser_has_more(&parser)) {
        uint16_t usage_page;
        uint16_t usage;
        int32_t value;
        btstack_hid_parser_get_field(&parser, &usage_page, &usage, &value);
        g_builder.add(usage_page, usage, value);
    }
    KeyReport r;
    if (g_builder.finish(&r)) {
        publish(r);
    }
}

// ---------------------------------------------------------------------------
// 記憶（TLV）
// ---------------------------------------------------------------------------

bool tlv(const btstack_tlv_t **impl, void **ctx) {
    btstack_tlv_get_instance(impl, ctx);
    return *impl != nullptr;
}

bool load_bond() {
    const btstack_tlv_t *impl;
    void *ctx;
    if (!tlv(&impl, &ctx)) {
        return false;
    }
    BondRecord rec;
    int len = impl->get_tag(ctx, kTlvTagBond, reinterpret_cast<uint8_t *>(&rec), sizeof(rec));
    if (len != sizeof(rec) || rec.version != kBondVersion) {
        return false;
    }
    if (rec.transport != uint8_t(Transport::Classic) && rec.transport != uint8_t(Transport::Le)) {
        return false;
    }
    g_bond = rec;
    return true;
}

void store_bond() {
    g_bond.version = kBondVersion;
    g_bond.transport = uint8_t(g_peer_transport);
    g_bond.addr_type = uint8_t(g_peer_addr_type);
    memcpy(g_bond.addr, g_peer_addr, sizeof(g_bond.addr));
    g_has_bond = true;

    const btstack_tlv_t *impl;
    void *ctx;
    if (tlv(&impl, &ctx)) {
        impl->store_tag(ctx, kTlvTagBond, reinterpret_cast<const uint8_t *>(&g_bond), sizeof(g_bond));
    }
    LOGF("[bt] remembered %s keyboard %s\n", g_peer_transport == Transport::Classic ? "Classic" : "BLE",
         bd_addr_to_str(g_peer_addr));
}

void erase_all_bonds() {
    const btstack_tlv_t *impl;
    void *ctx;
    if (tlv(&impl, &ctx)) {
        impl->delete_tag(ctx, kTlvTagBond);
    }
    g_has_bond = false;
    memset(&g_bond, 0, sizeof(g_bond));

    // Classic のリンクキー
    gap_delete_all_link_keys();
    // BLE のボンディング情報
    for (int i = 0; i < le_device_db_max_count(); i++) {
        int addr_type = BD_ADDR_TYPE_UNKNOWN;
        bd_addr_t addr;
        sm_key_t irk;
        le_device_db_info(i, &addr_type, addr, irk);
        if (addr_type != BD_ADDR_TYPE_UNKNOWN) {
            gap_delete_bonding(static_cast<bd_addr_type_t>(addr_type), addr);
        }
    }
    LOGF("[bt] all pairings erased\n");
}

// ---------------------------------------------------------------------------
// 接続の流れ
// ---------------------------------------------------------------------------

void start_inquiry();
void start_le_scan();
void reconnect_now();
void hids_client_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size);

void on_connected() {
    stop_timer();
    g_last_report = KeyReport();
    bool same = g_has_bond && g_bond.transport == uint8_t(g_peer_transport) &&
                memcmp(g_bond.addr, g_peer_addr, sizeof(g_bond.addr)) == 0;
    if (!same) {
        store_bond();
    }
    set_state(State::Connected);
    LOGF("[bt] connected to %s - ready\n", bd_addr_to_str(g_peer_addr));
}

// 接続の途中で失敗した / 接続中に切れた
void on_link_lost(bool was_connected) {
    release_all_keys();
    if (g_has_bond) {
        set_state(State::Waiting);
        uint32_t wait = kRetryMs;
        if (!was_connected && g_bond.transport == uint8_t(Transport::Classic)) {
            // こちらから呼びかけ続けると、キーボードからの再接続を受けられる時間が減るので間を空ける
            wait = kClassicReconnectIntervalMs;
        }
        start_timer(wait, reconnect_now);
    } else {
        set_state(State::Waiting);
        start_timer(kRetryMs, start_inquiry);
    }
}

void classic_connect() {
    g_peer_transport = Transport::Classic;
    g_peer_addr_type = BD_ADDR_TYPE_ACL;
    if (!g_has_bond) {
        // ペアリング待ちで見つけた相手: 古いリンクキーが残っていれば消して、必ずペアリングし直す
        gap_drop_link_key_for_bd_addr(g_peer_addr);
    }
    set_state(State::ClassicConnecting);
    uint8_t status = hid_host_connect(g_peer_addr, HID_PROTOCOL_MODE_REPORT, &g_hid_cid);
    if (status != ERROR_CODE_SUCCESS) {
        LOGF("[bt] hid_host_connect failed 0x%02x\n", status);
        g_hid_cid = 0;
        on_link_lost(false);
    }
}

void on_le_connect_timeout() {
    if (g_state != State::LeConnecting) {
        return;
    }
    LOGF("[bt] LE connect timeout\n");
    gap_connect_cancel();
    on_link_lost(false);
}

void on_le_securing_timeout() {
    if (g_state != State::LeSecuring && g_state != State::LeHidsConnecting) {
        return;
    }
    LOGF("[bt] LE pairing timeout\n");
    gap_disconnect(g_le_handle);  // HCI_EVENT_DISCONNECTION_COMPLETE で後始末
}

void le_connect(bool pairing) {
    g_peer_transport = Transport::Le;
    set_state(State::LeConnecting);
    uint8_t status = gap_connect(g_peer_addr, g_peer_addr_type);
    if (status != ERROR_CODE_SUCCESS) {
        LOGF("[bt] gap_connect failed 0x%02x\n", status);
        on_link_lost(false);
        return;
    }
    if (pairing) {
        start_timer(kLePairingConnectTimeoutMs, on_le_connect_timeout);
    }
    // 再接続のときは時間切れにしない。キーボードがキー入力で起きて広告を出すまで待ち続ける。
}

void hids_connect() {
    set_state(State::LeHidsConnecting);
    uint8_t status = hids_client_connect(g_le_handle, hids_client_handler, HID_PROTOCOL_MODE_REPORT, &g_hids_cid);
    if (status != ERROR_CODE_SUCCESS) {
        LOGF("[bt] hids_client_connect failed 0x%02x\n", status);
        gap_disconnect(g_le_handle);  // HCI_EVENT_DISCONNECTION_COMPLETE で後始末
    }
}

void reconnect_now() {
    if (!g_has_bond) {
        start_inquiry();
        return;
    }
    memcpy(g_peer_addr, g_bond.addr, sizeof(g_peer_addr));
    if (g_bond.transport == uint8_t(Transport::Classic)) {
        LOGF("[bt] reconnecting to Classic keyboard %s\n", bd_addr_to_str(g_peer_addr));
        classic_connect();
    } else {
        g_peer_addr_type = static_cast<bd_addr_type_t>(g_bond.addr_type);
        LOGF("[bt] waiting for BLE keyboard %s (press a key to wake it)\n", bd_addr_to_str(g_peer_addr));
        le_connect(false);
    }
}

void start_inquiry() {
    set_state(State::Inquiry);
    if (gap_inquiry_start(kInquiryDuration) != ERROR_CODE_SUCCESS) {
        LOGF("[bt] gap_inquiry_start failed\n");
        start_le_scan();
    }
}

void on_le_scan_timeout() {
    if (g_state != State::LeScan) {
        return;
    }
    gap_stop_scan();
    start_inquiry();
}

void start_le_scan() {
    set_state(State::LeScan);
    memset(g_adv_seen, 0, sizeof(g_adv_seen));
    g_adv_next = 0;
    // アクティブスキャン（スキャン応答も受け取る）、インターバル = ウィンドウ = 30ms
    gap_set_scan_params(1, 48, 48, 0);
    gap_start_scan();
    start_timer(kLeScanMs, on_le_scan_timeout);
}

void finish_forget() {
    g_hid_cid = 0;
    g_hids_cid = 0;
    g_le_handle = HCI_CON_HANDLE_INVALID;
    start_inquiry();
}

AdvSeen *adv_find(const bd_addr_t addr) {
    for (auto &e : g_adv_seen) {
        if (e.used && bd_addr_cmp(e.addr, addr) == 0) {
            return &e;
        }
    }
    return nullptr;
}

AdvSeen *adv_alloc(const bd_addr_t addr) {
    AdvSeen *e = &g_adv_seen[g_adv_next];
    g_adv_next = (g_adv_next + 1) % (sizeof(g_adv_seen) / sizeof(g_adv_seen[0]));
    e->used = true;
    memcpy(e->addr, addr, sizeof(e->addr));
    return e;
}

// ---------------------------------------------------------------------------
// イベント処理
// ---------------------------------------------------------------------------

void handle_advertising_report(const uint8_t *packet) {
    // 0: ADV_IND（接続可能な広告）, 4: SCAN_RSP（スキャン応答）
    const uint8_t event_type = gap_event_advertising_report_get_advertising_event_type(packet);
    bd_addr_t addr;
    gap_event_advertising_report_get_address(packet, addr);
    const uint8_t *data = gap_event_advertising_report_get_data(packet);
    const uint8_t len = gap_event_advertising_report_get_data_length(packet);

    AdvSeen *e = adv_find(addr);
    if (event_type == 0) {
        if (!e) {
            e = adv_alloc(addr);
        }
        bridge::le_adv_parse(data, len, &e->info);
    } else if (event_type == 4) {
        if (!e) {
            return;
        }
        bridge::le_adv_parse(data, len, &e->info, true);
    } else {
        return;
    }
    if (!bridge::le_adv_is_keyboard(e->info)) {
        return;
    }

    LOGF("[bt] found BLE keyboard '%s' %s\n", e->info.name, bd_addr_to_str(addr));
    stop_timer();
    gap_stop_scan();
    memcpy(g_peer_addr, addr, sizeof(g_peer_addr));
    g_peer_addr_type = static_cast<bd_addr_type_t>(gap_event_advertising_report_get_address_type(packet));
    // 古い鍵が残っていると sm_request_pairing がペアリングではなく再暗号化を試み、
    // キーボード側が鍵を忘れていると失敗を繰り返す。消してから必ずペアリングし直す
    gap_delete_bonding(g_peer_addr_type, g_peer_addr);
    le_connect(true);
}

void hci_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET) {
        return;
    }

    bd_addr_t addr;
    switch (hci_event_packet_get_type(packet)) {
    case BTSTACK_EVENT_STATE:
        if (btstack_event_state_get_state(packet) != HCI_STATE_WORKING || g_state != State::Off) {
            break;
        }
        gap_local_bd_addr(addr);
        LOGF("[bt] HCI up, local address %s\n", bd_addr_to_str(addr));
        g_has_bond = load_bond();
        if (g_has_bond) {
            reconnect_now();
        } else {
            // 中途半端に残ったペアリング情報を消してからペアリング待ちに入る
            erase_all_bonds();
            start_inquiry();
        }
        break;

    // ---- Classic: 探す ----
    case GAP_EVENT_INQUIRY_RESULT: {
        if (g_state != State::Inquiry) {
            break;
        }
        uint32_t cod = gap_event_inquiry_result_get_class_of_device(packet);
        gap_event_inquiry_result_get_bd_addr(packet, addr);
        if (!bridge::cod_is_keyboard(cod)) {
            LOGF("[bt] skip Classic device %s (CoD 0x%06lx)\n", bd_addr_to_str(addr), (unsigned long)cod);
            break;
        }
        char name[32] = "";
        if (gap_event_inquiry_result_get_name_available(packet)) {
            int n = gap_event_inquiry_result_get_name_len(packet);
            if (n > int(sizeof(name)) - 1) {
                n = sizeof(name) - 1;
            }
            memcpy(name, gap_event_inquiry_result_get_name(packet), n);
            name[n] = '\0';
        }
        LOGF("[bt] found Classic keyboard '%s' %s\n", name, bd_addr_to_str(addr));
        memcpy(g_peer_addr, addr, sizeof(g_peer_addr));
        set_state(State::InquiryStopping);
        gap_inquiry_stop();
        break;
    }
    case GAP_EVENT_INQUIRY_COMPLETE:
        if (g_state == State::InquiryStopping) {
            classic_connect();
        } else if (g_state == State::Inquiry) {
            start_le_scan();
        }
        break;

    // ---- Classic: ペアリング ----
    case HCI_EVENT_PIN_CODE_REQUEST:
        // 古い方式（SSP 非対応）のキーボード: キーボードで 0000 と Enter を打つ
        hci_event_pin_code_request_get_bd_addr(packet, addr);
        LOGF("[bt] PIN request: type 0000 then Enter on the keyboard\n");
        gap_pin_code_response(addr, "0000");
        break;
    case HCI_EVENT_USER_PASSKEY_NOTIFICATION:
        LOGF("[bt] *** PASSKEY: %06lu  (type it on the keyboard, then Enter) ***\n",
             (unsigned long)hci_event_user_passkey_notification_get_numeric_value(packet));
        break;
    case HCI_EVENT_USER_CONFIRMATION_REQUEST:
        // BTstack が自動で承認する（gap_ssp_set_auto_accept の既定値）
        LOGF("[bt] SSP confirmation auto-accepted\n");
        break;

    // ---- BLE: 探す ----
    case GAP_EVENT_ADVERTISING_REPORT:
        if (g_state == State::LeScan) {
            handle_advertising_report(packet);
        }
        break;

    // ---- BLE: 接続 ----
    case HCI_EVENT_META_GAP: {
        if (hci_event_gap_meta_get_subevent_code(packet) != GAP_SUBEVENT_LE_CONNECTION_COMPLETE) {
            break;
        }
        uint8_t status = gap_subevent_le_connection_complete_get_status(packet);
        if (g_state != State::LeConnecting) {
            // 取り消しが間に合わずにつながってしまった接続（記憶を消した直後など）は切る
            if (status == ERROR_CODE_SUCCESS) {
                gap_disconnect(gap_subevent_le_connection_complete_get_connection_handle(packet));
            }
            break;
        }
        if (status != ERROR_CODE_SUCCESS) {
            LOGF("[bt] LE connection failed 0x%02x\n", status);
            stop_timer();
            on_link_lost(false);
            break;
        }
        g_le_handle = gap_subevent_le_connection_complete_get_connection_handle(packet);
        set_state(State::LeSecuring);
        start_timer(kLeSecuringTimeoutMs, on_le_securing_timeout);
        sm_request_pairing(g_le_handle);
        break;
    }
    case HCI_EVENT_DISCONNECTION_COMPLETE: {
        hci_con_handle_t handle = hci_event_disconnection_complete_get_connection_handle(packet);
        if (handle != g_le_handle) {
            break;  // Classic の切断は HID_SUBEVENT_CONNECTION_CLOSED で扱う
        }
        LOGF("[bt] LE disconnected\n");
        g_le_handle = HCI_CON_HANDLE_INVALID;
        g_hids_cid = 0;
        if (g_state == State::Connected) {
            on_link_lost(true);
        } else if (g_state == State::LeSecuring || g_state == State::LeHidsConnecting) {
            stop_timer();
            on_link_lost(false);
        }
        break;
    }

    default:
        break;
    }
}

// BLE HID サービス（hids_client）のイベント。
// 入力レポートは packet_type = HCI_EVENT_GATTSERVICE_META で届くので、packet_type では弾かない
void hids_client_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)packet_type;
    (void)channel;
    (void)size;
    if (hci_event_packet_get_type(packet) != HCI_EVENT_GATTSERVICE_META) {
        return;
    }

    switch (hci_event_gattservice_meta_get_subevent_code(packet)) {
    case GATTSERVICE_SUBEVENT_HID_SERVICE_CONNECTED: {
        if (g_state != State::LeHidsConnecting) {
            break;
        }
        uint8_t status = gattservice_subevent_hid_service_connected_get_status(packet);
        if (status != ERROR_CODE_SUCCESS) {
            LOGF("[bt] HID service connection failed 0x%02x\n", status);
            gap_disconnect(g_le_handle);  // HCI_EVENT_DISCONNECTION_COMPLETE で後始末
            break;
        }
        on_connected();
        break;
    }
    case GATTSERVICE_SUBEVENT_HID_REPORT: {
        if (g_state != State::Connected) {
            break;
        }
        uint8_t idx = gattservice_subevent_hid_report_get_service_index(packet);
        const uint8_t *descriptor = hids_client_descriptor_storage_get_descriptor_data(g_hids_cid, idx);
        uint16_t descriptor_len = hids_client_descriptor_storage_get_descriptor_len(g_hids_cid, idx);
        const uint8_t *report = gattservice_subevent_hid_report_get_report(packet);
        uint16_t report_len = gattservice_subevent_hid_report_get_report_len(packet);
        // hids_client はレポートの先頭に必ずレポート ID（なければ 0）を付けて渡してくる。
        // パーサーはディスクリプターがレポート ID を宣言しているときしか先頭を読み飛ばさないので、
        // 宣言がないキーボードでは自分で外す
        if (descriptor && !btstack_hid_report_id_declared(descriptor, descriptor_len)) {
            if (report_len < 1) {
                break;
            }
            report++;
            report_len--;
        }
        handle_input_report(descriptor, descriptor_len, report, report_len);
        break;
    }
    default:
        break;
    }
}

void sm_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET) {
        return;
    }

    switch (hci_event_packet_get_type(packet)) {
    case SM_EVENT_JUST_WORKS_REQUEST:
        sm_just_works_confirm(sm_event_just_works_request_get_handle(packet));
        break;
    case SM_EVENT_NUMERIC_COMPARISON_REQUEST:
        sm_numeric_comparison_confirm(sm_event_numeric_comparison_request_get_handle(packet));
        break;
    case SM_EVENT_PASSKEY_DISPLAY_NUMBER:
        LOGF("[bt] *** PASSKEY: %06lu  (type it on the keyboard, then Enter) ***\n",
             (unsigned long)sm_event_passkey_display_number_get_passkey(packet));
        break;
    case SM_EVENT_PAIRING_COMPLETE:
        if (g_state != State::LeSecuring || sm_event_pairing_complete_get_handle(packet) != g_le_handle) {
            break;
        }
        if (sm_event_pairing_complete_get_status(packet) == ERROR_CODE_SUCCESS) {
            LOGF("[bt] LE pairing complete\n");
            hids_connect();
        } else {
            LOGF("[bt] LE pairing failed status 0x%02x reason 0x%02x\n", sm_event_pairing_complete_get_status(packet),
                 sm_event_pairing_complete_get_reason(packet));
            gap_disconnect(g_le_handle);
        }
        break;
    case SM_EVENT_REENCRYPTION_COMPLETE:
        if (g_state != State::LeSecuring || sm_event_reencryption_complete_get_handle(packet) != g_le_handle) {
            break;
        }
        if (sm_event_reencryption_complete_get_status(packet) == ERROR_CODE_SUCCESS) {
            LOGF("[bt] LE re-encryption complete\n");
            hids_connect();
        } else {
            // キーボード側がペアリングを忘れている。BOOTSEL 長押しで記憶を消してやり直す必要がある
            LOGF("[bt] LE re-encryption failed 0x%02x (re-pair: hold BOOTSEL 3s)\n",
                 sm_event_reencryption_complete_get_status(packet));
            gap_disconnect(g_le_handle);
        }
        break;
    default:
        break;
    }
}

void hid_packet_handler(uint8_t packet_type, uint16_t channel, uint8_t *packet, uint16_t size) {
    (void)channel;
    (void)size;
    if (packet_type != HCI_EVENT_PACKET || hci_event_packet_get_type(packet) != HCI_EVENT_HID_META) {
        return;
    }

    switch (hci_event_hid_meta_get_subevent_code(packet)) {
    case HID_SUBEVENT_INCOMING_CONNECTION: {
        // 記憶している Classic キーボードが、キー入力で起きて自分からつないできた
        uint16_t cid = hid_subevent_incoming_connection_get_hid_cid(packet);
        bd_addr_t addr;
        hid_subevent_incoming_connection_get_address(packet, addr);
        bool expected = g_state == State::Waiting && g_has_bond &&
                        g_bond.transport == uint8_t(Transport::Classic) && bd_addr_cmp(addr, g_bond.addr) == 0;
        if (!expected) {
            LOGF("[bt] decline incoming HID connection from %s\n", bd_addr_to_str(addr));
            hid_host_decline_connection(cid);
            break;
        }
        LOGF("[bt] incoming connection from remembered keyboard\n");
        stop_timer();
        memcpy(g_peer_addr, addr, sizeof(g_peer_addr));
        g_peer_transport = Transport::Classic;
        g_peer_addr_type = BD_ADDR_TYPE_ACL;
        g_hid_cid = cid;
        set_state(State::ClassicConnecting);
        hid_host_accept_connection(cid, HID_PROTOCOL_MODE_REPORT);
        break;
    }
    case HID_SUBEVENT_CONNECTION_OPENED: {
        uint8_t status = hid_subevent_connection_opened_get_status(packet);
        if (g_state != State::ClassicConnecting) {
            // 記憶を消した直後などに遅れて開いた接続は閉じる（HID の接続枠は 1 つしかない）
            if (status == ERROR_CODE_SUCCESS) {
                hid_host_disconnect(hid_subevent_connection_opened_get_hid_cid(packet));
            }
            break;
        }
        if (status != ERROR_CODE_SUCCESS) {
            LOGF("[bt] Classic HID connection failed 0x%02x\n", status);
            g_hid_cid = 0;
            on_link_lost(false);
            break;
        }
        g_hid_cid = hid_subevent_connection_opened_get_hid_cid(packet);
        // HID ディスクリプターが届くのを待つ（HID_SUBEVENT_DESCRIPTOR_AVAILABLE）
        break;
    }
    case HID_SUBEVENT_DESCRIPTOR_AVAILABLE:
        if (g_state != State::ClassicConnecting) {
            break;
        }
        if (hid_subevent_descriptor_available_get_status(packet) == ERROR_CODE_SUCCESS) {
            on_connected();
        } else {
            LOGF("[bt] HID descriptor not available\n");
            hid_host_disconnect(g_hid_cid);  // HID_SUBEVENT_CONNECTION_CLOSED で後始末
        }
        break;
    case HID_SUBEVENT_REPORT: {
        if (g_state != State::Connected || hid_subevent_report_get_hid_cid(packet) != g_hid_cid) {
            break;
        }
        const uint8_t *report = hid_subevent_report_get_report(packet);
        uint16_t len = hid_subevent_report_get_report_len(packet);
        // 先頭はトランザクションヘッダー。0xA1 = DATA | Input
        if (len < 1 || report[0] != 0xA1) {
            break;
        }
        handle_input_report(hid_descriptor_storage_get_descriptor_data(g_hid_cid),
                            hid_descriptor_storage_get_descriptor_len(g_hid_cid), report + 1, len - 1);
        break;
    }
    case HID_SUBEVENT_CONNECTION_CLOSED:
        LOGF("[bt] Classic HID connection closed\n");
        g_hid_cid = 0;
        if (g_state == State::Connected) {
            on_link_lost(true);
        } else if (g_state == State::ClassicConnecting) {
            on_link_lost(false);
        }
        break;
    default:
        break;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// 公開 API
// ---------------------------------------------------------------------------

void bt_host_begin(KeyQueue *queue) {
    g_queue = queue;

    BluetoothLock lock;

    l2cap_init();
    sm_init();

#ifdef BRIDGE_PASSKEY_DISPLAY
    // 数字（パスキー）を表示してキーボードで打ってもらう方式。数字はシリアルログに出る
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_DISPLAY_ONLY);
    gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_REQUIRED_GENERAL_BONDING);
    sm_set_io_capabilities(IO_CAPABILITY_DISPLAY_ONLY);
    sm_set_authentication_requirements(SM_AUTHREQ_BONDING | SM_AUTHREQ_MITM_PROTECTION);
#else
    // 数字を使わない方式（Just Works）
    gap_ssp_set_io_capability(SSP_IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    gap_ssp_set_authentication_requirement(SSP_IO_AUTHREQ_MITM_PROTECTION_NOT_REQUIRED_GENERAL_BONDING);
    sm_set_io_capabilities(IO_CAPABILITY_NO_INPUT_NO_OUTPUT);
    sm_set_authentication_requirements(SM_AUTHREQ_BONDING);
#endif
    gap_ssp_set_auto_accept(1);

    // BLE
    gatt_client_init();
    hids_client_init(g_hids_descriptor_storage, sizeof(g_hids_descriptor_storage));
    att_server_init(kAttDb, nullptr, nullptr);

    // Classic
    hid_host_init(g_hid_descriptor_storage, sizeof(g_hid_descriptor_storage));
    hid_host_register_packet_handler(hid_packet_handler);
    gap_set_default_link_policy_settings(LM_LINK_POLICY_ENABLE_SNIFF_MODE | LM_LINK_POLICY_ENABLE_ROLE_SWITCH);
    hci_set_master_slave_policy(HCI_ROLE_MASTER);
    hci_set_inquiry_mode(INQUIRY_MODE_RSSI_AND_EIR);
    gap_set_local_name(BRIDGE_NAME);
    gap_discoverable_control(0);  // こちらから探しに行くので、見つけてもらう必要はない
    gap_connectable_control(1);   // 記憶している Classic キーボードからの再接続は受ける

    g_hci_cb.callback = hci_packet_handler;
    hci_add_event_handler(&g_hci_cb);
    g_sm_cb.callback = sm_packet_handler;
    sm_add_event_handler(&g_sm_cb);

    set_state(State::Off);
    hci_power_control(HCI_POWER_ON);
}

BtStatus bt_host_status() {
    return g_status;
}

void bt_host_forget() {
    BluetoothLock lock;

    LOGF("[bt] forget requested\n");
    if (g_state == State::Off) {
        // まだ起動していない。消すだけにして、起動後はペアリング待ちから始める
        erase_all_bonds();
        return;
    }

    const State prev = g_state;
    stop_timer();
    set_state(State::Forgetting);
    switch (prev) {
    case State::Inquiry:
    case State::InquiryStopping:
        gap_inquiry_stop();
        break;
    case State::LeScan:
        gap_stop_scan();
        break;
    case State::LeConnecting:
        gap_connect_cancel();
        break;
    default:
        break;
    }
    if (g_hid_cid) {
        hid_host_disconnect(g_hid_cid);
    }
    if (g_le_handle != HCI_CON_HANDLE_INVALID) {
        gap_disconnect(g_le_handle);
    }
    release_all_keys();
    erase_all_bonds();
    start_timer(kForgetSettleMs, finish_forget);
}
