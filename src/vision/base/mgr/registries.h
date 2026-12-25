//
// Created by Zero on 2023/8/6.
//

#pragma once

#include "base/scattering/material.h"
#include "base/scattering/medium.h"
#include "base/sensor/sensor.h"
#include "base/using.h"

namespace vision {

template<typename T>
class TRegistry : public DirtyTrackable {
public:
    using element_ty = T;

protected:
    TrackedPolymorphic<SP<T>> elements_;

public:
    VS_TRACK_CHANGES(DirtyTrackable, elements_)
    void push_back(SP<T> element) noexcept;
    void upload_device_data() noexcept;
    void prepare(GpuBindlessArray &bindless_array, Device &device) noexcept;
    [[nodiscard]] SP<element_ty> register_(SP<element_ty> elm) noexcept;
    [[nodiscard]] SP<element_ty> get_element(uint64_t hash) noexcept;
    void remove_unused_elements() noexcept;
    void tidy_up() noexcept;
    OC_MAKE_MEMBER_GETTER(elements, &)
};

class MaterialRegistry : public TRegistry<Material> {
private:
    static MaterialRegistry *s_material_registry;
    bool flatten_lobes_{true};
    bool individual_ns_{true};

public:
    MaterialRegistry() = default;
    MaterialRegistry(const MaterialRegistry &) = delete;
    MaterialRegistry(MaterialRegistry &&) = delete;
    MaterialRegistry &operator=(const MaterialRegistry &) = delete;
    MaterialRegistry &operator=(MaterialRegistry &&) = delete;
    OC_MAKE_INSTANCE_FUNC_DECL(MaterialRegistry)
    OC_MAKE_MEMBER_GETTER(flatten_lobes, &)
    OC_MAKE_MEMBER_GETTER(individual_ns, &)
    [[nodiscard]] vector<PrecomputedLobeTable> precompute_albedo();
    [[nodiscard]] bool has_dispersive() const noexcept;
};

struct MediumsDesc;
class MediumRegistry : public TRegistry<Medium> {
private:
    static MediumRegistry *s_medium_registry;
    bool process_mediums_{true};
    TObject<Medium> global_medium_{};

public:
    MediumRegistry() = default;
    MediumRegistry(const MediumRegistry &) = delete;
    MediumRegistry(MediumRegistry &&) = delete;
    MediumRegistry &operator=(const MediumRegistry &) = delete;
    MediumRegistry &operator=(MediumRegistry &&) = delete;
    OC_MAKE_INSTANCE_FUNC_DECL(MediumRegistry)
    [[nodiscard]] bool process_mediums() const noexcept;
    void set_process_mediums(bool b) noexcept { process_mediums_ = b; }
    OC_MAKE_MEMBER_GETTER(global_medium, &)
    void load_mediums(const MediumsDesc &md) noexcept;
};

}// namespace vision
