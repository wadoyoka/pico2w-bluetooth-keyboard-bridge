#include "usb_keyboard.h"

#include <Adafruit_TinyUSB.h>

namespace {

const uint8_t kHidReportDescriptor[] = {TUD_HID_REPORT_DESC_KEYBOARD()};

Adafruit_USBD_HID g_hid;

}  // namespace

void usb_keyboard_begin(bool with_serial) {
    if (!TinyUSBDevice.isInitialized()) {
        TinyUSBDevice.begin(0);
    }

    // 構成を書き換える間はホストから切り離しておき、最後につなぎ直して読み直させる。
    // （Bluetooth を先に起動すると、追加した HID がホストから見えなくなる問題の対策も兼ねる。
    //   Adafruit_TinyUSB_Arduino issue #400）
    TinyUSBDevice.detach();

    if (!with_serial) {
        // USB シリアル（CDC）を含む既定の構成を消して、キーボード単体にする
        TinyUSBDevice.clearConfiguration();
    }
    TinyUSBDevice.setManufacturerDescriptor("Pico KB Bridge");
    TinyUSBDevice.setProductDescriptor("Bluetooth Keyboard Bridge");

    g_hid.setBootProtocol(HID_ITF_PROTOCOL_KEYBOARD);
    g_hid.setPollInterval(2);
    g_hid.setReportDescriptor(kHidReportDescriptor, sizeof(kHidReportDescriptor));
    g_hid.setStringDescriptor("Keyboard");
    g_hid.begin();

    delay(10);
    TinyUSBDevice.attach();
}

bool usb_keyboard_mounted() {
    return TinyUSBDevice.mounted();
}

bool usb_keyboard_suspended() {
    return TinyUSBDevice.suspended();
}

bool usb_keyboard_ready() {
    return g_hid.ready();
}

bool usb_keyboard_send(const bridge::KeyReport &report) {
    uint8_t keys[6];
    memcpy(keys, report.keys, sizeof(keys));
    return g_hid.keyboardReport(0, report.modifiers, keys);
}

void usb_keyboard_remote_wakeup() {
    TinyUSBDevice.remoteWakeup();
}
