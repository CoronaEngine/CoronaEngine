#pragma once

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <stdexcept>
#endif

// Invoke once after measurement and readbacks, while the test owns the device.
// No link dependency or extra GPU work when the timing layer is absent.
inline void flush_gpu_timestamps() {
#ifdef _WIN32
    if (!GetEnvironmentVariableW(L"CE_P0_GPU_OUTPUT", nullptr, 0)) return;
    const auto layer = GetModuleHandleW(L"p0_timestamp.dll");
    if (!layer) return; // A device already destroyed will have been recorded.
    using Flush = int(__stdcall*)();
    const auto flush = reinterpret_cast<Flush>(GetProcAddress(layer, "ceP0FlushGpuTimestamps"));
    if (!flush || !flush()) throw std::runtime_error("GPU timestamp export failed");
#endif
}
