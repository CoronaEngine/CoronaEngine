// ============================================================================
// AnimationPlayer：播放控制回归（无引擎 / 无 GPU / 无磁盘）
//
// 覆盖 SDK 新公开面的底层行为：
//   1. evaluate 首次调用完成绑定，自动播放 clips[0]
//   2. 时间推进与自动循环
//   3. request_switch（瞬时切换 / 带混合切换）
//   4. set_paused 冻结时间，恢复后继续
//   5. snapshot 字段（clips / current / target / time / paused / status）
//   6. 非法输入（未就绪、找不到片段）
// ============================================================================
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "resource/types/animation_player.h"

using namespace Corona::Resource;

namespace {

int g_passed = 0;
int g_failed = 0;

constexpr std::array<float, 16> kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};

void check(bool cond, const char* name) {
    if (cond) {
        ++g_passed;
        std::printf("[PASS] %s\n", name);
    } else {
        ++g_failed;
        std::printf("[FAIL] %s\n", name);
    }
}

bool near_eq(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

/// 两根节点（root -> child）的骨架；child 带一条平移通道。
SkeletonData make_skeleton() {
    SkeletonData skeleton;
    skeleton.nodes.resize(2);
    skeleton.nodes[0].name = "root";
    skeleton.nodes[0].local = kIdentity;
    skeleton.nodes[0].parent = -1;
    skeleton.nodes[0].children = {1};
    skeleton.nodes[1].name = "child";
    skeleton.nodes[1].local = kIdentity;
    skeleton.nodes[1].parent = 0;
    skeleton.root = 0;
    skeleton.bone_map.emplace("child", BoneInfo{0, kIdentity});
    skeleton.bone_count = 1;
    skeleton.global_inverse = kIdentity;
    return skeleton;
}

AnimationClip make_clip(std::string name, float duration, std::array<float, 3> end_translation) {
    AnimationClip clip;
    clip.name = std::move(name);
    clip.duration = duration;
    clip.ticks_per_second = 1.0f;  // 1 tick == 1 second keeps the assertions readable
    AnimChannel channel;
    channel.bone_name = "child";
    // Two keyframes make interpolation observable; time 0 starts at the origin.
    channel.positions = {{0.0f, {0.0f, 0.0f, 0.0f}}, {duration, end_translation}};
    clip.channels.push_back(std::move(channel));
    return clip;
}

/// Column-major translation x of a local matrix.
float local_x(const std::vector<std::array<float, 16>>& locals) {
    return locals.size() > 1 ? locals[1][12] : 0.0f;
}

void test_repeated_embedded_clips() {
    auto skeleton = make_skeleton();
    std::vector<AnimationClip> clips{make_clip("walk", 1.f, {2.f, 0.f, 0.f})};
    std::vector<std::array<float, 16>> locals;
    AnimationPlayer a, b, reloaded, invalid, rebound;
    a.evaluate(300, skeleton, clips, "first", .25, locals);
    a.set_paused(true);
    b.evaluate(300, skeleton, clips, "second", .5, locals);
    check(near_eq(local_x(locals), 1.f) && !b.snapshot().paused, "repeated rig: private animation clock");
    a.evaluate(300, skeleton, clips, "first", .5, locals);
    check(near_eq(local_x(locals), .5f), "repeated rig: another player cannot advance a paused actor");

    clips.front().channels.front().positions.back().second[0] = 4.f;
    reloaded.evaluate(300, skeleton, clips, "new", .5, locals);
    check(near_eq(local_x(locals), 2.f), "repeated rig: reload with equal ID and key count changes pose");
    b.evaluate(300, skeleton, clips, "second", 0., locals);
    check(near_eq(local_x(locals), 1.f), "repeated rig: active players retain the original keys");
    skeleton.nodes[1].name = "renamed";
    bool rejected = false;
    try {
        rebound.evaluate(300, skeleton, clips, "new", 0., locals);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    check(rejected, "repeated rig: matching clips must still validate the target skeleton");
    skeleton = make_skeleton();
    clips.front().channels.front().positions.back().first = 0.f;
    rejected = false;
    try {
        invalid.evaluate(300, skeleton, clips, "new", 0., locals);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    check(rejected, "repeated rig: invalid replacement keys cannot reuse validated data");
}

void test_auto_play_and_advance() {
    const auto skeleton = make_skeleton();
    const std::vector<AnimationClip> clips{make_clip("walk", 1.0f, {1.0f, 0.0f, 0.0f}),
                                           make_clip("run", 2.0f, {2.0f, 0.0f, 0.0f})};
    AnimationPlayer player;

    std::vector<std::array<float, 16>> locals;
    player.evaluate(42, skeleton, clips, "test", 0.0, locals);
    check(locals.size() == skeleton.nodes.size(), "evaluate: locals cover every node");
    check(near_eq(local_x(locals), 0.0f), "evaluate: clip starts at its first keyframe");

    auto snapshot = player.snapshot();
    check(snapshot.clips.size() == 2, "initialize: both embedded clips are bound");
    check(snapshot.current == snapshot.clips[0].id, "initialize: clips[0] auto-plays");
    check(snapshot.load_status == "ready", "initialize: status is ready");
    check(snapshot.paused == false, "initialize: not paused");

    player.evaluate(42, skeleton, clips, "test", 0.25, locals);
    check(near_eq(local_x(locals), 0.25f), "evaluate: time advances into the clip");

    // Reaching exactly one clip duration wraps to the start, so playback loops.
    player.evaluate(42, skeleton, clips, "test", 0.75, locals);
    check(near_eq(local_x(locals), 0.0f), "evaluate: loop wraps back to the start");
    check(near_eq(static_cast<float>(player.snapshot().time_seconds), 0.0f),
          "evaluate: wrapped time is reported by the snapshot");
}

void test_switch_and_pause() {
    const auto skeleton = make_skeleton();
    const std::vector<AnimationClip> clips{make_clip("walk", 1.0f, {1.0f, 0.0f, 0.0f}),
                                           make_clip("run", 2.0f, {2.0f, 0.0f, 0.0f})};
    AnimationPlayer player;
    std::vector<std::array<float, 16>> locals;

    player.evaluate(7, skeleton, clips, "test", 0.0, locals);
    const std::string walk_id = player.snapshot().clips[0].id;
    const std::string run_id = player.snapshot().clips[1].id;

    // Instant switch: the very next sample uses the new clip.
    player.request_switch(run_id, 0.0f);
    player.evaluate(7, skeleton, clips, "test", 0.0, locals);
    auto snapshot = player.snapshot();
    check(snapshot.current == run_id, "request_switch: instant switch lands");
    check(snapshot.target.empty(), "request_switch: instant switch has no target");
    check(near_eq(static_cast<float>(snapshot.time_seconds), 0.0f),
          "request_switch: instant switch restarts time");

    // Blended switch: target is reported while the transition is in flight.
    player.request_switch(walk_id, 0.4f);
    player.evaluate(7, skeleton, clips, "test", 0.0, locals);
    snapshot = player.snapshot();
    check(snapshot.target == walk_id, "request_switch: blended switch exposes target");
    check(snapshot.current == run_id, "request_switch: current stays until the blend completes");
    player.evaluate(7, skeleton, clips, "test", 0.2, locals);
    const auto mid = player.snapshot();
    check(mid.transition_weight > 0.0f && mid.transition_weight < 1.0f,
          "request_switch: blend weight advances");
    player.evaluate(7, skeleton, clips, "test", 0.3, locals);
    snapshot = player.snapshot();
    check(snapshot.current == walk_id && snapshot.target.empty(),
          "request_switch: blend completes onto the target");

    // Pause freezes time; resume continues from the frozen point.
    player.set_paused(true);
    const float frozen = static_cast<float>(player.snapshot().time_seconds);
    player.evaluate(7, skeleton, clips, "test", 0.5, locals);
    check(near_eq(static_cast<float>(player.snapshot().time_seconds), frozen),
          "set_paused: time is frozen");
    check(player.snapshot().paused, "set_paused: snapshot reports paused");

    player.set_paused(false);
    player.evaluate(7, skeleton, clips, "test", 0.25, locals);
    check(static_cast<float>(player.snapshot().time_seconds) > frozen,
          "set_paused(false): time resumes");
}

void test_rejects() {
    AnimationPlayer fresh;
    bool not_ready = false;
    try {
        fresh.set_paused(true);
    } catch (const std::invalid_argument&) {
        not_ready = true;
    }
    check(not_ready, "set_paused: rejects a player that has no animation yet");

    const auto skeleton = make_skeleton();
    const std::vector<AnimationClip> clips{make_clip("walk", 1.0f, {1.0f, 0.0f, 0.0f})};
    AnimationPlayer player;
    std::vector<std::array<float, 16>> locals;
    player.evaluate(9, skeleton, clips, "test", 0.0, locals);

    bool missing = false;
    try {
        player.request_switch("does-not-exist", 0.0f);
    } catch (const std::invalid_argument&) {
        missing = true;
    }
    check(missing, "request_switch: unknown clip is rejected");

    bool negative_blend = false;
    try {
        player.request_switch(player.snapshot().clips[0].id, -0.1f);
    } catch (const std::invalid_argument&) {
        negative_blend = true;
    }
    check(negative_blend, "request_switch: negative blend is rejected");
}

}  // namespace

int main() {
    test_auto_play_and_advance();
    test_repeated_embedded_clips();
    test_switch_and_pause();
    test_rejects();

    std::printf("AnimationPlayerTests: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
