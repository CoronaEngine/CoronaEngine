// Adapted from CoronaEngine/Horizon 4664f5d, src/rhi/resources/managed.h.
// Copyright (c) 2025 CoronaEngine. MIT license, see LICENSE.
//
// Created by Zero on 24/10/2022.
//

#pragma once

#include "runtime.h"
#include "core/image/image.h"

namespace ocarina {

template<typename T>
class DynamicArray;

template<typename T>
class Managed : public GpuBuffer<T>, public ocarina::vector<T> {
public:
    using host_ty = ocarina::vector<T>;
    using device_ty = GpuBuffer<T>;
    using element_ty = T;

public:
    using host_ty::at;
    using host_ty::clear;
    using host_ty::empty;
    using host_ty::size;
    Managed() = default;
    explicit Managed(size_t size) { host_ty::reserve(size); }
    Managed(Managed &&) noexcept = default;
    Managed &operator=(Managed &&) noexcept = default;

    [[nodiscard]] device_ty &device_buffer() noexcept { return *this; }
    [[nodiscard]] const device_ty &device_buffer() const noexcept { return *this; }
    [[nodiscard]] host_ty &host_buffer() noexcept { return *this; }
    [[nodiscard]] const host_ty &host_buffer() const noexcept { return *this; }
    void set_host(host_ty val) noexcept { host_buffer() = std::move(val); }
    [[nodiscard]] const T *operator->() const { return host_ty::data(); }
    [[nodiscard]] T *operator->() { return host_ty::data(); }

    template<typename Index>
    requires concepts::integral<Index>
    [[nodiscard]] decltype(auto) operator[](Index &&i) { return host_ty::operator[](OC_FORWARD(i)); }

    template<typename Index>
    requires concepts::integral<Index>
    [[nodiscard]] decltype(auto) operator[](Index &&i) const { return host_ty::operator[](OC_FORWARD(i)); }

    template<typename V>
    requires concepts::iterable<V>
    void append(V &&v) {
        host_ty::insert(host_ty::cend(), v.cbegin(), v.cend());
    }

    void reset_device_buffer_immediately(Device &d, const string &desc = "", size_t num = 0) {
        num = num == 0 ? host_ty::size() : num;
        if (num == 0) {
            device_buffer() = {};
            return;
        }
        device_buffer() = d.template create_buffer<T>(num, desc);
    }

    /**
     * reset host and device memory
     * @param d device
     * @param num number of element
     */
    void reset_all(Device &d, size_t num, const string &desc = "") {
        reset_device_buffer_immediately(d, desc, num);
        host_buffer().resize(num);
    }

    void clear_all() {
        host_ty::clear();
        // A screen buffer keeps its registry key and hot-reload layout tag
        // while switching between compact and full precision allocations.
        auto name = std::move(this->name_);
        device_buffer().reset();
        this->name_ = std::move(name);
    }

    [[nodiscard]] CommandBatch upload(bool async = true) const noexcept {
        return device_ty::upload(host_ty::data(), async);
    }

    [[nodiscard]] CommandBatch download(size_t offset = 0, size_t size = 0) noexcept {
        return device_buffer().view(offset, size).download(host_ty::data() + offset);
    }

    void upload_immediately() const noexcept {
        device_ty::upload_immediately(host_ty::data());
    }

    void download_immediately() noexcept {
        device_ty::download_immediately(host_ty::data());
    }

    [[nodiscard]] CommandBatch upload_sync() const noexcept {
        return upload(false);
    }

    [[nodiscard]] CommandBatch download_sync() noexcept {
        return device_ty::download(host_ty::data(), false);
    }
};

class ManagedTexture3D : public GpuTexture3D, public Image {
public:
    using host_ty = ocarina::Image;
    using device_ty = ocarina::GpuTexture3D;

public:
    ManagedTexture3D() = default;

    [[nodiscard]] device_ty &device_tex() noexcept { return *this; }
    [[nodiscard]] const device_ty &device_tex() const noexcept { return *this; }
    [[nodiscard]] host_ty &host_tex() noexcept { return *this; }
    [[nodiscard]] const host_ty &host_tex() const noexcept { return *this; }

    void allocate_on_device(Device &device, const string &name = "") noexcept {
        device_tex() = device.create_texture3d(Image::resolution(),
                                               Image::pixel_storage(),
                                               name);
    }

    void upload_immediately() const noexcept {
        device_ty::upload_immediately(pixel_ptr());
    }

    [[nodiscard]] CommandBatch upload(bool async = true) const noexcept {
        return device_ty::upload(pixel_ptr(), async);
    }
};

}// namespace ocarina
