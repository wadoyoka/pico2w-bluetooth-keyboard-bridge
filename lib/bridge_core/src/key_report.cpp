#include "key_report.h"

namespace bridge {

void KeyReportBuilder::reset() {
    *this = KeyReportBuilder();
}

void KeyReportBuilder::add(uint16_t usage_page, uint16_t usage, int32_t value) {
    if (usage_page != kPageKeyboard) {
        return;
    }
    saw_keyboard_ = true;

    if (usage >= 0xE0 && usage <= 0xE7) {
        // 修飾キー（左 Ctrl/Shift/Alt/GUI、右 Ctrl/Shift/Alt/GUI）
        if (value) {
            modifiers_ |= static_cast<uint8_t>(1u << (usage - 0xE0));
        }
        return;
    }
    if (!value) {
        return;
    }
    if (usage == kErrorRollOver) {
        // キーボード自身が「同時押しが多すぎる」と言っている
        rollover_ = true;
        return;
    }
    // 0x00: なし, 0x02: POSTFail, 0x03: 未定義, 0xE8 以上: 予約
    if (usage < 0x04 || usage > 0xDF) {
        return;
    }
    for (uint8_t i = 0; i < count_; i++) {
        if (keys_[i] == usage) {
            return;
        }
    }
    if (count_ < sizeof(keys_)) {
        keys_[count_++] = static_cast<uint8_t>(usage);
    } else {
        // ブートキーボードは 6 キーまで。超えたらブートプロトコルの決まりどおり ErrorRollOver を返す
        rollover_ = true;
    }
}

bool KeyReportBuilder::finish(KeyReport *out) const {
    if (!saw_keyboard_) {
        return false;
    }
    out->modifiers = modifiers_;
    for (uint8_t i = 0; i < sizeof(out->keys); i++) {
        if (rollover_) {
            out->keys[i] = kErrorRollOver;
        } else {
            out->keys[i] = (i < count_) ? keys_[i] : 0;
        }
    }
    return true;
}

}  // namespace bridge
