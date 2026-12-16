#include "base/node.h"

namespace vision {

INodeConstructor *box_filter_constructor() noexcept;
INodeConstructor *triangle_filter_constructor() noexcept;
INodeConstructor *gaussian_filter_constructor() noexcept;
INodeConstructor *sinc_filter_constructor() noexcept;
INodeConstructor *mitchell_filter_constructor() noexcept;

void register_filter_builtins() noexcept {
    BuiltinNodeRegistry::register_constructor(
        "vision-filter-box", "constructor", &box_filter_constructor);
    BuiltinNodeRegistry::register_constructor(
        "vision-filter-triangle", "constructor", &triangle_filter_constructor);
    BuiltinNodeRegistry::register_constructor(
        "vision-filter-gaussian", "constructor", &gaussian_filter_constructor);
    BuiltinNodeRegistry::register_constructor(
        "vision-filter-sinc", "constructor", &sinc_filter_constructor);
    BuiltinNodeRegistry::register_constructor(
        "vision-filter-mitchell", "constructor", &mitchell_filter_constructor);
}

}// namespace vision

namespace {
struct FilterBuiltinRegistrar {
    FilterBuiltinRegistrar() noexcept {
        vision::register_filter_builtins();
    }
};

const FilterBuiltinRegistrar filter_builtin_registrar;
}// namespace
