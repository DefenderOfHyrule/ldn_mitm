#include "debug.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace {
std::atomic<bool> g_logging_enabled{false};
ams::log::LogSink g_sink = nullptr;
ams::log::CloseHook g_close_hook = nullptr;
Mutex g_log_mutex;

void Emit(const char *text, size_t size) {
    if (g_sink != nullptr) {
        g_sink(text, size);
    } else {
        std::fwrite(text, 1, size, stderr);
    }
}

size_t MakePrefix(char *out, size_t capacity) {
    const unsigned long long ms = static_cast<unsigned long long>(svcGetSystemTick() / 19200);
    const int len = std::snprintf(out, capacity, "[ts: %6llums] ", ms);
    return len > 0 ? static_cast<size_t>(len) : 0;
}

}

Result SetLogging(u32 enabled) {
    const bool was_enabled = g_logging_enabled.exchange(enabled != 0);
    if (was_enabled && enabled == 0) {
        ams::log::Finalize();
    }
    return 0;
}

Result GetLogging(u32 *enabled) {
    *enabled = g_logging_enabled ? 1 : 0;
    return 0;
}

namespace ams::log {
    void SetSink(LogSink sink, CloseHook close_hook) {
        mutexLock(&g_log_mutex);
        g_sink = sink;
        g_close_hook = close_hook;
        mutexUnlock(&g_log_mutex);
    }

    void LogFormatImpl(const char *fmt, ...) {
        if (!g_logging_enabled) {
            return;
        }
        char buffer[0x400];
        size_t used = MakePrefix(buffer, sizeof(buffer));
        std::va_list args;
        va_start(args, fmt);
        const int len = std::vsnprintf(buffer + used, sizeof(buffer) - used, fmt, args);
        va_end(args);
        if (len > 0) {
            used += static_cast<size_t>(len) < sizeof(buffer) - used ? static_cast<size_t>(len) : sizeof(buffer) - used - 1;
            mutexLock(&g_log_mutex);
            Emit(buffer, used);
            mutexUnlock(&g_log_mutex);
        }
    }

    void LogHexImpl(const void *data, int size) {
        if (!g_logging_enabled) {
            return;
        }
        LogFormatImpl("Bin Log: %d (%p)", size, data);

        const auto *bytes = static_cast<const u8 *>(data);
        char line[0x40];
        for (int i = 0; i < size; i += 16) {
            const int count = (size - i) < 16 ? (size - i) : 16;
            int offset = 0;
            for (int j = 0; j < count; ++j) {
                offset += std::snprintf(line + offset, sizeof(line) - static_cast<size_t>(offset), "%02x", bytes[i + j]);
            }
            offset += std::snprintf(line + offset, sizeof(line) - static_cast<size_t>(offset), "\n");
            mutexLock(&g_log_mutex);
            Emit(line, static_cast<size_t>(offset));
            mutexUnlock(&g_log_mutex);
        }
    }

    Result Initialize() {
        return 0;
    }

    void Finalize() {
        mutexLock(&g_log_mutex);
        if (g_close_hook != nullptr) {
            g_close_hook();
        }
        mutexUnlock(&g_log_mutex);
    }

}
