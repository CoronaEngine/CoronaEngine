#pragma once

// Keep window interfaces independent of the compute and graphics backends.
namespace ocarina {
template<class T> class Buffer;
template<class T, class Argument> class BufferStorageView;
template<class T> using GpuBuffer = BufferStorageView<T, Buffer<T>>;
} // namespace ocarina
