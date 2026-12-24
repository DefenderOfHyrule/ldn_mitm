#pragma once

namespace net_log {
    void Write(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
}

#define NetLog(fmt, ...) ::net_log::Write(fmt "\n", ##__VA_ARGS__)
