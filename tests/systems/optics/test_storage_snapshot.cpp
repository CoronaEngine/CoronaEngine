#include <corona/ecs/structural_commands.h>
#include <corona/systems/optics/optics_commands.h>

int main() {
    auto& hub = Corona::SharedDataHub::instance();
    const auto handle = Corona::Ecs::create_optics_entity(Corona::Ecs::CreateOpticsPayload{});
    auto* visibility = Corona::find_visibility(handle);
    visibility->visible = true;
    Corona::publish_optics_snapshot();
    const auto first = Corona::OpticsCommandChannel::instance().snapshots().read();
    if (!first || first->rows.size() != 1 || first->rows.front().handle != handle) return 1;

    visibility->visible = false;
    Corona::publish_optics_snapshot();
    const auto updated = Corona::optics_row(handle);
    Corona::Ecs::destroy(handle);
    Corona::publish_optics_snapshot();
    return first->rows.front().visible && updated && !updated->visible && !Corona::optics_row(handle)
               ? 0 : 1;
}
