#pragma once

#include "rendering.h"

#include <cstddef>
#include <initializer_list>
#include <span>
#include <stdexcept>
#include <utility>

namespace vision::papers::detail {

using Program = ComputePipeline<>;
using Use = HardwareExecutor::Descriptor::Use;
using Buffer = HardwareBuffer;

struct alignas(16) Root {
    uint32_t slots[12]{};
    uint32_t width{}, height{}, flags{}, steps{};
    Vec4 a{}, b{}, c{}, d{};
};
static_assert(sizeof(Root) == 128 && offsetof(Root, a) == 64);

struct Bind {
    uint32_t slot;
    const Buffer& buffer;
    Use usage = Use::Read;
};

inline void require(bool ok, const char* message) {
    if (!ok) throw std::invalid_argument(message);
}

inline Program program(std::span<const uint32_t> code) {
    return Program{Program::RuntimeShader{{code.begin(), code.end()}, "main", sizeof(Root), 0}};
}

inline void append(Commands& list, const Program& prog, const Root& root, ktm::uvec3 groups,
                   std::initializer_list<Bind> bindings) {
    std::vector<Program::Binding> args;
    args.reserve(bindings.size());
    for (const auto& [slot, b, use] : bindings) {
        if (!b) continue;  // Optional bindings are only accessed on the corresponding uniform branch.
        auto desc = use == Use::Write       ? b.storeWriteDescriptor()
                    : use == Use::ReadWrite ? b.storeReadWriteDescriptor()
                                            : b.storeReadDescriptor();
        args.push_back({std::move(desc), Program::Target::Push, slot * 4u, 0, true});
    }
    list.push_back(prog.dispatch(groups, std::as_bytes(std::span{&root, 1}), args));
}

inline ktm::uvec3 groups(Extent size, uint32_t slices = 1) {
    return ktm::uvec3{(size.width + 7) / 8, (size.height + 7) / 8, slices};
}
inline Buffer allocate(uint32_t count, uint32_t stride = 16) {
    return Buffer::deviceLocal(count, stride, Buffer::Usage::StorageBuffer);
}
inline void check(const Buffer& b, uint32_t pixels, uint32_t stride = 16) {
    require(b && b.getElementSize() * b.getElementCount() >= uint64_t(pixels) * stride,
            "Insufficient GPU buffer capacity");
}
inline void checkFrame(const Frame& frame) {
    check(frame.color, frame.size.pixels());
    check(frame.guides, frame.size.pixels());
}

}  // namespace vision::papers::detail
