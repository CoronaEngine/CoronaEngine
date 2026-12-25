//
// Created by Zero on 2023/8/6.
//

#include "registries.h"
#include "pipeline.h"
#include "base/import/project_desc.h"

namespace vision {

template<typename T>
void TRegistry<T>::push_back(SP<element_ty> element) noexcept {
    elements_.push_back(ocarina::move(element));
}

template<typename T>
void TRegistry<T>::upload_device_data() noexcept {
    if (has_changed()) {
        elements_.upload_immediately();
    }
}

template<typename T>
void TRegistry<T>::prepare(GpuBindlessArray &bindless_array, Device &device) noexcept {
    elements_.for_each_instance([&](const SP<element_ty> &element) noexcept {
        element->prepare();
    });
    elements_.prepare(bindless_array, device);
}

template<typename T>
void TRegistry<T>::tidy_up() noexcept {
    elements_.for_each_instance([&](SP<element_ty> element, uint i) {
        element->set_index(i);
    });
}

template<typename T>
void TRegistry<T>::remove_unused_elements() noexcept {
    for (auto iter = elements_.begin(); iter != elements_.end();) {
        if (iter->use_count() == 1) {
            iter = elements_.erase(iter);
        } else {
            ++iter;
        }
    }
    tidy_up();
}

template<typename T>
SP<T> TRegistry<T>::register_(SP<T> material) noexcept {
    uint64_t hash = material->hash();
    auto iter = std::find_if(elements_.begin(), elements_.end(), [&](SP<T> mat) {
        return mat->hash() == hash;
    });
    if (iter == elements_.cend()) {
        elements_.push_back(material);
        return material;
    }
    return *iter;
}

template<typename T>
SP<T> TRegistry<T>::get_element(uint64_t hash) noexcept {
    auto iter = std::find_if(elements_.begin(), elements_.end(), [&](SP<T> mat) {
        return mat->hash() == hash;
    });
    if (iter == elements_.cend()) {
        return nullptr;
    }
    return *iter;
}

template class TRegistry<Material>;
template class TRegistry<Medium>;

///#region material registry

OC_MAKE_INSTANCE_FUNC_DEF(MaterialRegistry, s_material_registry)

bool MaterialRegistry::has_dispersive() const noexcept {
    return std::any_of(elements_.begin(), elements_.end(),
                       [&](const SP<Material> &mat) {
                           return mat->is_dispersive();
                       });
}

vector<PrecomputedLobeTable> MaterialRegistry::precompute_albedo() {
    vector<PrecomputedLobeTable> tables;
    elements().for_each_instance([&](const SP<Material> &material) {
        for (auto &table : material->precompute()) {
            tables.push_back(std::move(table));
        }
    });
    return tables;
}
///#endregion

OC_MAKE_INSTANCE_FUNC_DEF(MediumRegistry, s_medium_registry)

bool MediumRegistry::process_mediums() const noexcept {
    return process_mediums_ && !elements_.empty();
}

void MediumRegistry::load_mediums(const MediumsDesc &md) noexcept {
    global_medium_.name = md.global;
    for (uint i = 0; i < md.mediums.size(); ++i) {
        const MediumDesc &desc = md.mediums[i];
        auto medium = Node::create_shared<Medium>(desc);
        medium->set_index(i);
        push_back(medium);
    }
    uint index = elements_.get_index([&](const SP<Medium> &medium) {
        return medium->name() == global_medium_.name;
    });
    if (index != InvalidUI32) {
        global_medium_.init(elements_[index]);
    }
}

}// namespace vision
