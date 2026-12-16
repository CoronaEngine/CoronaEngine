//
// Created by Zero on 16/01/2023.
//

#include "mgr/pipeline.h"
#include "node.h"
#include "mgr/global.h"
#include "window/GUI/widgets.h"

#include <algorithm>
#include <map>
#include <utility>

namespace vision {
namespace {
using BuiltinKey = std::pair<string, string>;

std::map<BuiltinKey, BuiltinNodeRegistry::Factory *> &builtin_constructors() noexcept {
    static std::map<BuiltinKey, BuiltinNodeRegistry::Factory *> registry;
    return registry;
}
}// namespace

void BuiltinNodeRegistry::register_constructor(string_view plugin_name,
                                               string_view construct_name,
                                               Factory *factory) noexcept {
    builtin_constructors().insert_or_assign(
        BuiltinKey{string(plugin_name), string(construct_name)}, factory);
}

INodeConstructor *BuiltinNodeRegistry::find_constructor(string_view plugin_name,
                                                         string_view construct_name) noexcept {
    auto factory = builtin_constructors().find(
        BuiltinKey{string(plugin_name), string(construct_name)});
    if (factory == builtin_constructors().end()) {
        return nullptr;
    }
    return factory->second();
}

vector<string> BuiltinNodeRegistry::plugin_names() {
    vector<string> ret;
    ret.reserve(builtin_constructors().size());
    for (const auto &entry : builtin_constructors()) {
        ret.push_back(entry.first.first);
    }
    std::sort(ret.begin(), ret.end());
    ret.erase(std::unique(ret.begin(), ret.end()), ret.end());
    return ret;
}

vector<BuiltinNodeRegistry::Entry> BuiltinNodeRegistry::entries() {
    vector<Entry> ret;
    ret.reserve(builtin_constructors().size());
    for (const auto &entry : builtin_constructors()) {
        ret.push_back(Entry{entry.first.first, entry.first.second});
    }
    return ret;
}

vector<string> BuiltinNodeRegistry::construct_names(string_view plugin_name) {
    vector<string> ret;
    for (const auto &entry : builtin_constructors()) {
        if (entry.first.first == plugin_name) {
            ret.push_back(entry.first.second);
        }
    }
    return ret;
}

Pipeline *Node::pipeline() noexcept {
    return Global::instance().pipeline();
}

Scene &Node::scene() noexcept {
    return pipeline()->scene();
}

Renderer &Node::renderer() noexcept {
    return pipeline()->renderer();
}

fs::path Node::scene_path() noexcept {
    return Global::instance().scene_path();
}

TSpectrum &Node::spectrum() noexcept {
    return renderer().spectrum();
}

FrameBuffer &Node::frame_buffer() noexcept {
    return *pipeline()->frame_buffer();
}

Device &Node::device() noexcept {
    return pipeline()->device();
}

}// namespace vision
