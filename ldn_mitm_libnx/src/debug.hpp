#pragma once

#include <switch.h>

#include <cstdarg>
#include <cstddef>

Result SetLogging(u32 enabled);
Result GetLogging(u32 *enabled);

namespace ams::log {
    using LogSink = void (*)(const char *text, size_t size);
    using CloseHook = void (*)();

    void SetSink(LogSink sink, CloseHook close_hook = nullptr);
    void LogFormatImpl(const char *fmt, ...);
    void LogHexImpl(const void *data, int size);
    Result Initialize();
    void Finalize();

#define LogFormat(fmt, ...) ams::log::LogFormatImpl(fmt "\n", ##__VA_ARGS__)
#define LogHex(data, size) ams::log::LogHexImpl(data, size)

}
