#pragma once

#include "gpu_runtime/runtime.h"
#include "gpu_runtime/registrable.h"

namespace vision::restir {
using namespace ocarina;

// Vision's RegisteredBuffer needs typed subviews for bindless slots and transfers.
// The Field2D owns the allocation (or aliases the original screen storage).
template<class T>
class ScreenField {
    using Stored = typename Field2D<T>::storage_type;
    Field2D<T> field_;

public:
    ScreenField() = default;
    ScreenField(Field2D<T> field) : field_(std::move(field)) {}

    [[nodiscard]] size_t size() const noexcept { return field_.buffer().size(); }
    [[nodiscard]] BufferView<Stored> view(size_t first = 0, size_t count = 0) const {
        return BufferView<Stored>{field_.buffer().view(first, count ? count : std::dynamic_extent)};
    }
    void upload_immediately(const void *data) const { view().upload_immediately(data); }
    void reset() { field_ = {}; }

    // Preserve the original checked and unchecked index expressions. Some
    // callers have already applied a tile, history or plane offset.
    [[nodiscard]] auto read(auto &&index, bool check = true) const {
        return field_.buffer().read(OC_FORWARD(index), check);
    }
    void write(auto &&index, auto &&value, bool check = true) {
        // A new slice gets a distinct capture in Horizon. Copy the descriptor
        // so every read and write uses the field's original MemoryBlock.
        auto buffer = field_.buffer();
        buffer.write(OC_FORWARD(index), OC_FORWARD(value), check);
    }
};

template<class T>
using RegisteredField = RegisteredBuffer<typename Field2D<T>::storage_type, ScreenField<T>>;
} // namespace vision::restir
