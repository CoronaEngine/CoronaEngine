#pragma once

#include "base/mgr/pipeline.h"
#include "../radiance_storage.h"
#include "../screen_field.h"

namespace vision {

class DIRadiance final : private Toolkit {
private:
    SP<ScreenBuffer> radiance_{make_shared<ScreenBuffer>("DI radiance")};
    mutable restir::RegisteredField<uint2> raw_radiance_{pipeline()->bindless_array()};
    bool compact_{};
    bool prepared_{};
    bool retain_raw_{true};

    void allocate_compact() {
        // Keep the captured bindless slot valid while this output is disabled.
        const uint count = retain_raw_ ? pipeline()->pixel_num() : 1u;
        raw_radiance_.super() = device().create_field2d<uint2>(retain_raw_ ? pipeline()->resolution() : make_uint2(1u),
            Storage::Buffer, radiance_->name() + " rgb21");
        raw_radiance_.register_self();
        vector<uint2> zero(count, make_uint2(0u));
        raw_radiance_.upload_immediately(zero.data());
    }

public:
    OC_MAKE_MEMBER_GETTER(radiance, &)
    [[nodiscard]] bool compact_radiance() const noexcept { return compact_; }
    OC_MAKE_MEMBER_GETTER(raw_radiance, &)

    void prepare(bool compact = false, bool retain_raw = true) noexcept {
        set_compact_radiance(compact, retain_raw);
    }

    void set_compact_radiance(bool compact, bool retain_raw = true) noexcept {
        if (prepared_ && compact == compact_ && retain_raw == retain_raw_) return;
        retain_raw_ = retain_raw;
        if (prepared_) {
            // Keep descriptor indices stable for the kernels that captured them.
            ByteBufferView empty{};
            if (compact_) {
                pipeline()->bindless_array().set_buffer(raw_radiance_.index().hv(), empty);
                raw_radiance_.super().reset();
            } else {
                frame_buffer().unregister(radiance_);
                pipeline()->bindless_array().set_buffer(radiance_->index().hv(), empty);
                radiance_->clear_all();
            }
        }
        compact_ = compact;
        if (compact_) {
            allocate_compact();
        } else {
            frame_buffer().prepare_screen_buffer(radiance_);
            vector<float4> zero(pipeline()->pixel_num(), make_float4(0.f));
            radiance_->device_buffer().upload_immediately(zero.data());
        }
        prepared_ = true;
    }

    void update_resolution(uint2) noexcept {
        // The framebuffer resizes its registered full-precision screen buffers.
        if (compact_) allocate_compact();
    }

    [[nodiscard]] Float4 read_radiance(const Uint &index) const noexcept {
        if (!retain_raw_) return make_float4(0.f);
        return compact_ ? unpack_restir_radiance(raw_radiance_.read(index)) : radiance_->read(index);
    }

    void write_radiance(const Uint &index, const Float4 &value) const noexcept {
        if (!retain_raw_) return;
        if (compact_) raw_radiance_.write(index, pack_restir_radiance(value));
        else radiance_->write(index, value);
    }

    [[nodiscard]] vector<float4> download_radiance() const noexcept {
        OC_ASSERT(retain_raw_);
        vector<float4> result(pipeline()->pixel_num());
        if (compact_) {
            vector<uint2> stored(result.size());
            stream() << raw_radiance_.view().download(stored.data()) << synchronize() << ocarina::commit();
            for (size_t i = 0u; i < result.size(); ++i) result[i] = unpack_restir_radiance_host(stored[i]);
        } else {
            stream() << radiance_->view().download(result.data()) << synchronize() << ocarina::commit();
        }
        return result;
    }
};

}// namespace vision
