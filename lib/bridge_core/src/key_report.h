// USB ブートキーボード形式の 8 バイトレポートと、その組み立て
//
// Bluetooth キーボードから届いた入力レポートを BTstack の HID パーサーで
// (usage page, usage, value) の列に分解し、それを KeyReportBuilder に流し込むと
// USB に送る 8 バイト（修飾キー 1 + 予約 1 + キー 6）ができる。
// キーコードは変換せずにそのまま通すので、JIS 固有キー（¥、ろ、変換、無変換など）も落ちない。
#pragma once

#include <stdint.h>
#include <string.h>

namespace bridge {

struct KeyReport {
    uint8_t modifiers = 0;
    uint8_t keys[6] = {0, 0, 0, 0, 0, 0};

    bool any_pressed() const {
        if (modifiers) {
            return true;
        }
        for (uint8_t k : keys) {
            if (k) {
                return true;
            }
        }
        return false;
    }

    bool operator==(const KeyReport &o) const {
        return modifiers == o.modifiers && memcmp(keys, o.keys, sizeof(keys)) == 0;
    }
    bool operator!=(const KeyReport &o) const {
        return !(*this == o);
    }
};

class KeyReportBuilder {
public:
    // 新しい入力レポートを組み立て始める前に呼ぶ
    void reset();

    // HID パーサーが返したフィールドを 1 つ追加する
    void add(uint16_t usage_page, uint16_t usage, int32_t value);

    // キーボードのフィールドが 1 つもなければ false（音量キーだけのレポートなど）
    bool finish(KeyReport *out) const;

private:
    static constexpr uint16_t kPageKeyboard = 0x07;
    static constexpr uint8_t kErrorRollOver = 0x01;

    bool saw_keyboard_ = false;
    bool rollover_ = false;
    uint8_t modifiers_ = 0;
    uint8_t keys_[6] = {0, 0, 0, 0, 0, 0};
    uint8_t count_ = 0;
};

}  // namespace bridge
