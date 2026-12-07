// デバッグログ（debug 環境のときだけ有効）
//
// Bluetooth のコールバックは割り込みの中で呼ばれるので、そこから USB シリアルへ直接書かない。
// いったんリングバッファに貯め、loop() の log_flush() でシリアルへ流す。
#pragma once

#ifdef BRIDGE_DEBUG

void log_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void log_flush();

#define LOGF(...) log_printf(__VA_ARGS__)

#else

inline void log_flush() {}

#define LOGF(...) \
    do {          \
    } while (0)

#endif
