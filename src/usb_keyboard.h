// USB 側: Adafruit TinyUSB でブートプロトコル対応のキーボードとして振る舞う
//
// BTstack と TinyUSB はどちらも HID 関連の型（hid_report_type_t など）を定義していて衝突するので、
// TinyUSB のヘッダーは usb_keyboard.cpp の中だけで読み込む。
#pragma once

#include "key_report.h"

// with_serial = false なら USB シリアルを外し、キーボード単体のデバイスにする（通常版）
void usb_keyboard_begin(bool with_serial);

bool usb_keyboard_mounted();
bool usb_keyboard_suspended();
bool usb_keyboard_ready();
bool usb_keyboard_send(const bridge::KeyReport &report);
void usb_keyboard_remote_wakeup();
