// Bluetooth 側（積む）から USB 側（取り出す）へキーレポートを渡すキュー
//
// 排他はしない。ファームでは「積む側は Bluetooth のコールバック（割り込み）、
// 取り出す側は loop() で、取り出すときだけ割り込みを止める」という使い方をする。
//
// 溢れたときは新しいレポートを捨てるが、最新の状態は覚えておき、
// キューが空になったときに 1 回だけ取り出せるようにする。
// 途中の入力は欠けても、最後に「全部離した」状態は必ず届くので、キーが押しっぱなしにならない。
#pragma once

#include <stddef.h>

#include "key_report.h"

namespace bridge {

template <size_t N>
class ReportQueue {
    static_assert(N >= 1, "capacity must be at least 1");

public:
    // 溢れたら false
    bool push(const KeyReport &r) {
        latest_ = r;
        if (count_ == N) {
            overflowed_ = true;
            return false;
        }
        buf_[(head_ + count_) % N] = r;
        count_++;
        return true;
    }

    bool pop(KeyReport *out) {
        if (count_ > 0) {
            *out = buf_[head_];
            head_ = (head_ + 1) % N;
            count_--;
            return true;
        }
        if (overflowed_) {
            overflowed_ = false;
            *out = latest_;
            return true;
        }
        return false;
    }

    void clear() {
        head_ = 0;
        count_ = 0;
        overflowed_ = false;
    }

private:
    KeyReport buf_[N];
    KeyReport latest_;
    size_t head_ = 0;
    size_t count_ = 0;
    bool overflowed_ = false;
};

}  // namespace bridge
