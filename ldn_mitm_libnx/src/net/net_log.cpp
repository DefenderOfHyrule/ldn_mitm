#include "net_log.hpp"
#include "../debug.hpp"

#include <cstdio>

namespace net_log {
    void Write(const char *fmt, ...) {
        char buffer[0x300];
        va_list args;
        va_start(args, fmt);
        const int len = std::vsnprintf(buffer, sizeof(buffer), fmt, args);
        va_end(args);
        if (len > 0) {
            ams::log::LogFormatImpl("%s", buffer);
        }
    }

}
