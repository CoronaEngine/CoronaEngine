// Extra M2 cases run separately from the frozen P0 report. Included after the
// common baseline helpers so both engine revisions run exactly these checks.
void rigid_cases(Json& out) {
    Rigid rigid;
    Floor floor;
    GpuSubmissionBatch batch;
    constexpr float step = 0.125f;

    // A zero step must preserve momentum even with zero damping. Then take two
    // semi-implicit Euler steps, feeding each result into the next step.
    std::array<Rigid::VelocityInput, 1> motion{};
    motion[0].velocity = {1, 0, 0};
    motion[0].damping = 0;
    auto initial = rigid.update_velocities(motion, {});
    near(initial.at(0).velocity, motion[0].velocity, "zero-step damping");
    motion[0].damping = 1;
    std::array<Rigid::PoseInput, 1> poses{};
    Rigid::VelocityParams force;
    force.dt = step;
    force.gravity = {0, -8, 0};
    for (int frame = 1; frame <= 2; ++frame) {
        motion[0].velocity = rigid.update_velocities(motion, force).at(0).velocity;
        poses[0].velocity = motion[0].velocity;
        poses[0].position = rigid.integrate_poses(poses, step).at(0).position;
        near(motion[0].velocity, {1, -float(frame), 0}, "free-fall velocity");
        near(poses[0].position, {frame * step, -step * (frame * (frame + 1) / 2), 0}, "free-fall pose");
        out["fall"].push_back(poses[0].position);
    }

    // The first body stays at rest. The other lands exactly on the strict
    // speed threshold after two dependent device-only updates in one batch.
    constexpr Floor::SleepParams sleep{step, 0.5f, 0.25f};
    using Ids = std::array<std::uint64_t, 2>;
    const Ids ids{901, 902};
    floor.begin_resident(ids, &batch);
    std::array<Rigid::VelocityInput, 2> metadata{};
    metadata[0].dynamic = false;
    force.gravity[1] = -2;
    auto first = rigid.update_velocities_device(metadata, floor.initial_velocities(), force, &batch);
    auto second = rigid.update_velocities_device(metadata, first, force, &batch);
    check(first.buffer != second.buffer, "resident velocity double buffering");
    floor.set_velocities(second, &batch);
    std::array<Floor::ResidentSleepInput, 2> flags{};
    auto finish = [&](unsigned frame) {
        check(batch.submission_count() == frame - 1, "early resident flush");
        auto status = floor.finish_sleep_resident(flags, sleep, &batch);
        check(batch.submission_count() == frame && batch.wait_count() == frame && !batch.flush(),
              "one resident flush per step");
        auto state = floor.readback_resident_state();
        check(state.size() == flags.size() && status.size() == flags.size(), "resident result size");
        for (std::size_t i = 0; i < state.size(); ++i) {
            check(state[i].sleeping == status[i].sleeping && state[i].was_awake == status[i].was_awake,
                  "resident state and published status disagree");
            out["history"].push_back({{"frame", frame}, {"slot", i}, {"velocity", state[i].velocity},
                                       {"timer", state[i].sleep_timer}, {"sleeping", state[i].sleeping},
                                       {"was_awake", state[i].was_awake}});
        }
        return state;
    };
    auto state = finish(1);
    near(state[0].sleep_timer, step, "resting below sleep time");
    near(state[1].velocity, {0, -0.5f, 0}, "speed threshold");
    near(state[1].sleep_timer, 0, "strict speed threshold");
    check(!state[0].sleeping && !state[1].sleeping, "early sleep");

    floor.begin_resident(Ids{902, 901}, &batch);
    state = finish(2);
    near(state[0].velocity, {0, -0.5f, 0}, "velocity follows reordered identity");
    near(state[1].sleep_timer, sleep.time_threshold, "timer follows reordered identity");
    check(!state[0].sleeping && state[1].sleeping && state[1].was_awake, "sleep at exact threshold");

    // Drop the moving body, create a replacement and keep the survivor asleep.
    floor.begin_resident(Ids{901, 903}, &batch);
    flags[0].sleeping = true;
    state = finish(3);
    check(state[0].sleeping && !state[0].was_awake, "sleep persisted across frames");
    near(state[0].sleep_timer, sleep.time_threshold, "sleep timer retained");
    near(state[1].velocity, {}, "replacement starts at rest");
    near(state[1].sleep_timer, step, "replacement starts with a fresh timer");

    // Wake 901 explicitly. Reusing 902's old ID after a missing frame must
    // never resurrect its velocity or reuse another body's sleep timer.
    floor.begin_resident(Ids{902, 901}, &batch);
    flags[0].sleeping = false;
    flags[1].reset_timer = true;
    state = finish(4);
    near(state[0].velocity, {}, "recreated body lost old momentum");
    near(state[1].sleep_timer, step, "wakeup reset before accumulation");
    check(!state[1].sleeping && state[1].was_awake, "explicit wakeup");
    floor.begin_resident({}, &batch);
    check(!floor.initial_velocities().count && !batch.flush(), "empty frame discarded resident state");
    flags[1].reset_timer = false;
    floor.begin_resident(ids, &batch);
    state = finish(5);
    for (const auto& body : state) {
        near(body.sleep_timer, step, "fresh timer after empty frame");
        check(!body.sleeping, "stale sleep after empty frame");
    }
    out["batch_submissions"] = batch.submission_count();
    out["submissions"] = rigid.submission_count() + floor.submission_count() + batch.submission_count();
    out["batch_waits"] = batch.wait_count();

    // Destroying a pending producer invalidates its view. The failed flush
    // must release ownership and must never execute the abandoned commands.
    GpuSubmissionBatch pending;
    GpuRigidVelocityView orphan;
    {
        Floor temporary;
        temporary.begin_resident(ids, &pending);
        orphan = temporary.initial_velocities();
        check(orphan.readiness && orphan.readiness->owner == &pending, "missing pending view");
    }
    bool failed = false;
    try { (void)pending.flush(); }
    catch (const std::runtime_error&) { failed = true; }
    check(failed && orphan.readiness->poisoned && !orphan.readiness->owner &&
              !pending.submission_count() && !pending.wait_count(),
          "destroyed producer was submitted or its view stayed usable");
    out["destroyed_pending_rejected"] = failed;
}
