// スキャンで見つけた機器が「ペアリングモードのキーボード」かどうかを判定する
#pragma once

#include <stdint.h>

namespace bridge {

// Bluetooth Classic: 問い合わせ（inquiry）結果の Class of Device がキーボードか
//   Major Device Class = Peripheral (0x05) かつ Minor の keyboard ビット (0x40) が立っている
bool cod_is_keyboard(uint32_t class_of_device);

// BLE: 広告データから読み取った情報
struct LeAdvInfo {
    bool discoverable = false;   // Flags に LE Limited / General Discoverable が立っている（ペアリングモード）
    bool has_hid_uuid = false;   // サービス UUID 一覧に HID (0x1812) がある
    bool has_appearance = false;
    uint16_t appearance = 0;     // 0x03C1 = Keyboard, 0x03C2 = Mouse, ...
    char name[32] = {0};         // ログ表示用
};

// 広告データ（AD 構造の並び）を読む。merge = true ならスキャン応答として info に足し込む
void le_adv_parse(const uint8_t *data, uint8_t len, LeAdvInfo *info, bool merge = false);

// ペアリングモードのキーボードらしいか
bool le_adv_is_keyboard(const LeAdvInfo &info);

}  // namespace bridge
