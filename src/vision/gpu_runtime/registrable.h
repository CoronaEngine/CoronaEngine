// Adapted from CoronaEngine/Horizon 4664f5d, src/dsl/data/registrable.h.
// Copyright (c) 2025 CoronaEngine. MIT license, see LICENSE.
// Created by zhu on 2023/4/27.

#pragma once

#include "encodable.h"
#include "managed.h"
#include "dsl/arguments/counted_buffer.h"
#include <cstring>

namespace ocarina {

class Registrable : public Encodable {
protected:
    EncodedData<uint> index_{InvalidUI32};
    EncodedData<uint> length_{InvalidUI32};
    GpuBindlessArray *bindless_array_{};
    std::shared_ptr<GpuBindlessArray::BufferSlot> buffer_slot_;

    [[nodiscard]] GpuBindlessArray &table() const noexcept {
        OC_ASSERT(bindless_array_);
        return *bindless_array_;
    }

    template<typename T>
    void bind_buffer(const T &view, uint length) {
        if (has_registered()) table().set_buffer(index_.hv(), view);
        else index_ = static_cast<uint>(table().emplace(view));
        length_ = length;
    }

public:
    Registrable() = default;
    explicit Registrable(GpuBindlessArray &table) : bindless_array_(&table) {}
    OC_ENCODABLE_FUNC(Encodable, index_, length_)

    void set_bindless_array(GpuBindlessArray &array) noexcept {
        if (bindless_array_ != &array) {
            // A compiled kernel may still own the original table and index.
            buffer_slot_.reset();
            index_ = EncodedData<uint>{InvalidUI32};
            bindless_array_ = &array;
        }
    }
    [[nodiscard]] GpuBindlessArray *bindless_array() const noexcept { return bindless_array_; }
    [[nodiscard]] bool has_registered() const noexcept { return index_.hv() != InvalidUI32; }
    [[nodiscard]] const EncodedData<uint> &index() const noexcept { return index_; }
    [[nodiscard]] Uint index_var() const noexcept { return index_.as_parameter(); }
    [[nodiscard]] const EncodedData<uint> &length() const noexcept { return length_; }
};

// The same registration protocol is used for GPU-only and host-backed arrays.
// Replace slot contents in place so cached kernels retain their original layout.
template<typename T, typename Storage>
class RegisteredBuffer : public Storage, public Registrable {
public:
    using Super = Storage;
    RegisteredBuffer() = default;
    explicit RegisteredBuffer(GpuBindlessArray &table) : Registrable(table) {}
    [[nodiscard]] Super &super() noexcept { return *this; }
    [[nodiscard]] const Super &super() const noexcept { return *this; }

    void register_self(size_t offset = 0, size_t size = 0) {
        const auto view = super().view(offset, size);
        bind_buffer(view, static_cast<uint>(view.size()));
    }

    // Multi-view buffers still append contiguous ranges via register_self.
    void register_single() {
        if (!buffer_slot_ || buffer_slot_->owner.expired()) {
            buffer_slot_ = table().acquire_buffer_slot();
            index_ = buffer_slot_->index;
        }
        register_self();
    }

    uint register_view(size_t offset, size_t size = 0) {
        return static_cast<uint>(table().emplace(super().view(offset, size)));
    }

    uint register_view_index(uint index, size_t offset, size_t size = 0) {
        index += index_.hv();
        table().set_buffer(index, super().view(offset, size));
        return index;
    }

    void update_buffer(Super buffer) {
        super() = std::move(buffer);
        register_self();
    }

    template<typename Index>
    requires concepts::integral<expr_value_t<Index>>
    [[nodiscard]] Var<T> read(Index &&index) const noexcept {
        if (!has_registered()) return Super::read(OC_FORWARD(index));
        return table().template buffer_var<T>(index_var()).read(Uint{OC_FORWARD(index)});
    }

    template<typename Index, typename Val>
    requires concepts::integral<expr_value_t<Index>> && ocarina::is_same_v<T, expr_value_t<Val>>
    void write(Index &&index, Val &&value) {
        if (!has_registered()) Super::write(OC_FORWARD(index), OC_FORWARD(value));
        else table().template buffer_var<T>(index_var()).write(OC_FORWARD(index), OC_FORWARD(value));
    }
};

template<typename T>
class RegistrableBuffer : public RegisteredBuffer<T, GpuBuffer<T>> {
public:
    using RegisteredBuffer<T, GpuBuffer<T>>::RegisteredBuffer;
};

template<typename T>
class RegistrableManaged : public RegisteredBuffer<T, Managed<T>> {
public:
    using RegisteredBuffer<T, Managed<T>>::RegisteredBuffer;

    template<typename Target, typename Offset>
    requires is_integral_expr_v<Offset>
    [[nodiscard]] auto byte_read(Offset &&offset) const noexcept {
        OC_ASSERT(this->has_registered());
        Var<expr_value_t<Offset>> byte_offset = OC_FORWARD(offset);
        return this->table().byte_buffer_var(this->index_var()).template load_as<Target>(byte_offset);
    }

    template<typename Elm, typename Offset>
    requires is_integral_expr_v<Offset>
    [[nodiscard]] DynamicArray<Elm> load_dynamic_array(uint size, Offset &&offset) const noexcept {
        OC_ASSERT(this->has_registered());
        return this->table().byte_buffer_var(this->index_var()).template load_dynamic_array<Elm>(size, OC_FORWARD(offset));
    }
};

class RegistrableTexture3D : public ManagedTexture3D, public Registrable {
public:
    RegistrableTexture3D() = default;
    explicit RegistrableTexture3D(GpuBindlessArray &table) : Registrable(table) {}
    void register_self() {
        if (has_registered()) table().set_texture3d(index_.hv(), device_tex());
        else index_ = static_cast<uint>(table().emplace(device_tex()));
        length_ = 0u;
    }

    void unregister() {
        if (!has_registered()) return;
        table().remove_texture3d(index_.hv());
        index_ = InvalidUI32;
    }

    template<typename... Args>
    [[nodiscard]] auto sample(uint channel_num, Args &&...args) const noexcept {
        if (has_registered())
            return table().tex3d_var(index_var()).sample(channel_num, OC_FORWARD(args)...);
        return Texture3D::sample(channel_num, OC_FORWARD(args)...);
    }
};

// The visualizer appends through a bindless byte view. Horizon's CountedBuffer
// reserves the final word for its bounded atomic counter.
template<typename T>
class RegistrableCountedBuffer : public Registrable {
    static_assert(sizeof(T) % sizeof(uint) == 0);
    static constexpr size_t words_per_item = sizeof(T) / sizeof(uint);
    GpuBuffer<uint> storage_;

public:
    void allocate(Device &device, GpuBindlessArray &array, uint capacity, const string &name) {
        if (capacity > (UINT32_MAX - sizeof(uint)) / sizeof(T))
            throw std::length_error("Visualizer list exceeds Horizon's byte range");
        set_bindless_array(array);
        storage_ = device.create_buffer<uint>(capacity * words_per_item + 1u, name);
        bind_buffer(storage_, capacity);
    }

    void clear_immediately() {
        if (!storage_.size()) return;
        const uint zero = 0u;
        storage_.view(storage_.size() - 1u, 1u).upload_immediately(&zero);
    }

    template<typename Arg>
    void push_back(const Arg &arg) {
        CountedBuffer<T, AOS, BindlessArrayByteBuffer> list{table().byte_buffer_var(index_var())};
        (void)list.push_back(arg);
    }

    [[nodiscard]] vector<T> readback(Stream &stream) const {
        if (!storage_.size()) return {};
        vector<uint> words(storage_.size());
        stream << storage_.download(words.data()) << synchronize() << commit();
        const uint count = words.back();
        if (count > (words.size() - 1u) / words_per_item)
            throw std::out_of_range("Visualizer counter exceeds payload capacity");
        vector<T> result(count);
        if (count) std::memcpy(result.data(), words.data(), count * sizeof(T));
        return result;
    }
};

}// namespace ocarina
