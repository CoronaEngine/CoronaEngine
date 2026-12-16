#include "base/node.h"

namespace vision {

INodeConstructor *linear_tone_mapper_constructor() noexcept;
INodeConstructor *aces_tone_mapper_constructor() noexcept;
INodeConstructor *reinhard_tone_mapper_constructor() noexcept;

void register_tonemapper_builtins() noexcept {
    BuiltinNodeRegistry::register_constructor(
        "vision-tonemapper-impl", "linear", &linear_tone_mapper_constructor);
    BuiltinNodeRegistry::register_constructor(
        "vision-tonemapper-impl", "aces", &aces_tone_mapper_constructor);
    BuiltinNodeRegistry::register_constructor(
        "vision-tonemapper-impl", "reinhard", &reinhard_tone_mapper_constructor);
}

}// namespace vision

namespace {
struct ToneMapperBuiltinRegistrar {
    ToneMapperBuiltinRegistrar() noexcept {
        vision::register_tonemapper_builtins();
    }
};

const ToneMapperBuiltinRegistrar tonemapper_builtin_registrar;
}// namespace
