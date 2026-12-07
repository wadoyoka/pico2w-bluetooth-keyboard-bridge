// Bluetooth 側: Classic と BLE の両方に対応した HID ホスト（BTstack を直接使う）
//
// 動き:
//   - 記憶しているキーボードがない: Classic の問い合わせと BLE のスキャンを交互に行い、
//     ペアリングモードのキーボードを最初に見つけたらペアリングして記憶する
//   - 記憶しているキーボードがある: そのキーボードにだけ再接続する（ほかは無視）
//   - bt_host_forget(): 記憶を消して、ペアリング待ちに戻る
//
// キー入力は 8 バイトのレポートにしてキューへ積む（Bluetooth の割り込みの中で積む）。
#pragma once

#include <stdint.h>

#include "report_queue.h"

enum class BtStatus : uint8_t {
    Starting,      // Bluetooth 起動中
    Pairing,       // 新しいキーボードを探している
    Reconnecting,  // 記憶しているキーボードを待っている
    Connected,     // 接続中
};

using KeyQueue = bridge::ReportQueue<64>;

void bt_host_begin(KeyQueue *queue);
BtStatus bt_host_status();

// loop() から呼ぶ（中で Bluetooth のロックを取る）
void bt_host_forget();
