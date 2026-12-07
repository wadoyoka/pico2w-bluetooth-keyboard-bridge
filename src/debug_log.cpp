#ifdef BRIDGE_DEBUG

#include "debug_log.h"

#include <Arduino.h>
#include <hardware/sync.h>
#include <stdarg.h>
#include <stdio.h>

namespace {

constexpr size_t kRingSize = 4096;  // 2 のべき乗
static_assert((kRingSize & (kRingSize - 1)) == 0, "kRingSize must be a power of two");

char g_ring[kRingSize];
size_t g_head = 0;  // 次に書く位置（単調増加）
size_t g_tail = 0;  // 次に読む位置（単調増加）

}  // namespace

void log_printf(const char *fmt, ...) {
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return;
    }
    if (static_cast<size_t>(n) >= sizeof(buf)) {
        n = sizeof(buf) - 1;
    }

    uint32_t irq = save_and_disable_interrupts();
    for (int i = 0; i < n; i++) {
        if (g_head - g_tail >= kRingSize) {
            break;  // いっぱいなら新しいログを捨てる
        }
        g_ring[g_head++ & (kRingSize - 1)] = buf[i];
    }
    restore_interrupts(irq);
}

void log_flush() {
    if (!Serial) {
        return;  // シリアルモニタが開かれていない
    }
    char chunk[64];
    for (;;) {
        int room = Serial.availableForWrite();
        if (room <= 0) {
            return;
        }
        size_t n = 0;
        uint32_t irq = save_and_disable_interrupts();
        while (n < sizeof(chunk) && n < static_cast<size_t>(room) && g_tail != g_head) {
            chunk[n++] = g_ring[g_tail++ & (kRingSize - 1)];
        }
        restore_interrupts(irq);
        if (n == 0) {
            return;
        }
        Serial.write(reinterpret_cast<const uint8_t *>(chunk), n);
    }
}

#endif  // BRIDGE_DEBUG
