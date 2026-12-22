#pragma once

#include "hotfix/hotfix.h"

namespace shader_fixture {
class Probe : public vision::RuntimeObject {
public:
    [[nodiscard]] const char *class_name() const noexcept override {
        return vision::type_string<Probe>();
    }
    [[nodiscard]] virtual float evaluate(float input) const;
};
} // namespace shader_fixture
