// Pico 2 W Bluetooth キーボードブリッジ
//
// Bluetooth キーボード（Classic / BLE）の入力を受け取り、USB キーボードとしてホストへ中継する。
//
// LED:
//   速い点滅     新しいキーボードを探している（キーボードをペアリングモードにする）
//   ゆっくり点滅 記憶しているキーボードを待っている（キーを押すと起きてつながる）
//   点灯         接続中
// BOOTSEL ボタンを 3 秒長押し: 記憶しているキーボードを消して、ペアリング待ちに戻る
#include <Arduino.h>
#include <hardware/sync.h>

#include "bt_host.h"
#include "debug_log.h"
#include "usb_keyboard.h"

using bridge::KeyReport;

namespace {

constexpr uint32_t kForgetHoldMs = 3000;
constexpr uint32_t kBootselPollMs = 50;
constexpr uint32_t kWakeupIntervalMs = 1000;

KeyQueue g_queue;

// Bluetooth 側（割り込み）が積んだレポートを取り出す。取り出す間だけ割り込みを止める
bool pop_report(KeyReport *out) {
    uint32_t irq = save_and_disable_interrupts();
    bool ok = g_queue.pop(out);
    restore_interrupts(irq);
    return ok;
}

// ---- USB へ送る ----

KeyReport g_pending;
bool g_has_pending = false;
uint32_t g_last_wakeup_ms = 0;

void pump_usb() {
    if (!usb_keyboard_mounted()) {
        // ホストにつながっていない間の入力は捨てる（つないだ瞬間に古い入力が流れないように）
        KeyReport discard;
        while (pop_report(&discard)) {
        }
        g_has_pending = false;
        return;
    }
    if (!g_has_pending) {
        g_has_pending = pop_report(&g_pending);
    }
    if (!g_has_pending) {
        return;
    }
    if (usb_keyboard_suspended()) {
        // ホストがスリープ中: キーが押されたら起こす
        if (g_pending.any_pressed() && millis() - g_last_wakeup_ms >= kWakeupIntervalMs) {
            g_last_wakeup_ms = millis();
            usb_keyboard_remote_wakeup();
        }
        return;
    }
    if (usb_keyboard_ready() && usb_keyboard_send(g_pending)) {
        g_has_pending = false;
    }
}

// ---- BOOTSEL 長押しで記憶を消す ----

void poll_bootsel() {
    static uint32_t last_poll = 0;
    static bool pressed = false;
    static uint32_t pressed_since = 0;
    static bool fired = false;

    uint32_t now = millis();
    if (now - last_poll < kBootselPollMs) {
        return;
    }
    last_poll = now;

    // BOOTSEL を読む間はフラッシュへのアクセスが止まる。Bluetooth の起動中は
    // CYW43 へのファームウェア転送でフラッシュを読んでいるので、起動が終わるまで読まない
    if (bt_host_status() == BtStatus::Starting) {
        return;
    }

    if (BOOTSEL) {
        if (!pressed) {
            pressed = true;
            pressed_since = now;
        } else if (!fired && now - pressed_since >= kForgetHoldMs) {
            fired = true;
            LOGF("[main] BOOTSEL long press: forget keyboard\n");
            bt_host_forget();
        }
    } else {
        pressed = false;
        fired = false;
    }
}

// ---- LED ----

void update_led() {
    static int led = -1;
    uint32_t now = millis();
    bool on = false;
    switch (bt_host_status()) {
    case BtStatus::Starting:
        on = false;
        break;
    case BtStatus::Pairing:
        on = (now / 125) % 2;  // 速い点滅（4 Hz）
        break;
    case BtStatus::Reconnecting:
        on = (now / 1000) % 2;  // ゆっくり点滅（0.5 Hz）
        break;
    case BtStatus::Connected:
        on = true;
        break;
    }
    if (int(on) != led) {
        led = on;
        digitalWrite(LED_BUILTIN, on ? HIGH : LOW);
    }
}

#ifdef BRIDGE_DEBUG
void log_status_changes() {
    static int last = -1;
    int now = int(bt_host_status());
    if (now != last) {
        static const char *const names[] = {"Starting", "Pairing", "Reconnecting", "Connected"};
        LOGF("[main] status: %s\n", names[now]);
        last = now;
    }
}
#endif

}  // namespace

void setup() {
    // USB を先に整えてから Bluetooth を起動する（Adafruit_TinyUSB_Arduino issue #400）
#ifdef BRIDGE_DEBUG
    usb_keyboard_begin(true);
    Serial.begin(115200);
#else
    usb_keyboard_begin(false);
#endif

    pinMode(LED_BUILTIN, OUTPUT);
    digitalWrite(LED_BUILTIN, LOW);

    LOGF("\n=== Pico 2 W Bluetooth Keyboard Bridge ===\n");
#ifdef BRIDGE_PASSKEY_DISPLAY
    LOGF("[main] pairing mode: passkey shown in this log\n");
#else
    LOGF("[main] pairing mode: no passkey (Just Works)\n");
#endif

    bt_host_begin(&g_queue);
}

void loop() {
    pump_usb();
    poll_bootsel();
    update_led();
#ifdef BRIDGE_DEBUG
    log_status_changes();
#endif
    log_flush();
}
