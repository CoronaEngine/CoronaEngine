"""Keep ECS registry access on the systems DAG thread (ratchet).

`src/ecs/world.h` has no synchronization at all: `entt::registry` must be
touched by a single thread. Every create/destroy/iterate/fetch from another thread
(CEF editor UI, scripts, network) is a data race with the DAG.

**Status of the migration (be precise, do not overclaim):**
- structural creates and destroys: every production call site goes through
  `src/ecs/structural_commands.h` (`request_create_*` / `request_destroy_*` ->
  settle at the tick boundary, Tasks 1a + 1b). `SharedDataHub::create_*` / `destroy_*`
  are owner-side primitives for the tick-boundary appliers, the DAG systems and
  single-threaded test fixtures only;
- network reads/writes: zero direct touches **in network translation units** since
  Task 2. `sync_engine.cpp` requests a serialized frame from the tick boundary
  (`sync_boundary.h::request_sync_frame`) and hands incoming remote state to the same
  boundary (`submit_remote_state`); the component reads/writes live in
  `src/systems/network/sync_boundary.cpp`, which is an owner-thread file (registered on
  the structural channel's tick boundary). Network identity registration also uses an
  owner identity request in that boundary; the network thread only publishes or updates
  the resulting registry entry;
- no non-owner exception remains: `EXCEPTIONS` is empty, and the one entry it had
  (`engine_runtime_api.cpp`) went away with that file. The structural-primitive scan
  was removed too: after the scene SDK landed it could not tell `Scene::create_camera`
  (a public SDK method) from a hub primitive, so it reported the SDK layer as an
  offender. What remains below is the registry-access ratchet itself.

So this guard does NOT prove "exactly one thread touches the registry" today. It
proves the set of direct touches is *exactly the documented set below and nothing
new*: a new direct touch fails, and every documented one must still exist (a stale
entry fails too, so the allowlist can only shrink).

Registry access is matched per line with the whole accessor family:

    Ecs::World::instance()  Ecs::emplace  Ecs::destroy  Ecs::view<  Ecs::get<
    Ecs::all_components<  Ecs::try_get  Ecs::try_get_const  Ecs::alive

Network translation units are also matched against the owner-side convenience accessors
(`Corona::find_*` / `try_*`): a *.cpp* in `src/systems/network/` must not reintroduce
those reads. The network identity builder is now in the owner file, and the specific
header guard below prevents it from moving back into `network_identity.h`.
The accessor family is not enforced engine-wide yet: many pre-existing
non-owner call sites read components through it (Tasks 5/6 territory), and adding them to
the global list here would only pile up new allowances.

Lines, not counts: swapping `view<T>` for `all_components<T>` keeps a count equal
but changes the line, so it fails here instead of silently staying a violation.

Documented exceptions are counted **per occurrence**, not per unique line: a second
byte-identical copy of an allowed line is still a new direct registry access, and
one line of allowance must not cover it.
"""

import re
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "src"

FORBIDDEN = {
    "Ecs::World::instance()": re.compile(r"\bEcs::World::instance\(\)"),
    "Ecs::emplace": re.compile(r"\bEcs::emplace\b"),
    "Ecs::destroy": re.compile(r"\bEcs::destroy\b"),
    "Ecs::view<": re.compile(r"\bEcs::view<"),
    "Ecs::get<": re.compile(r"\bEcs::get<"),
    "Ecs::all_components<": re.compile(r"\bEcs::all_components<"),
    "Ecs::try_get": re.compile(r"\bEcs::try_get\b"),
    "Ecs::try_get_const": re.compile(r"\bEcs::try_get_const\b"),
    "Ecs::alive": re.compile(r"\bEcs::alive\b"),
}

# Whole-file allowlist: these files either ARE the owner thread (the systems that
# run inside SystemsThread) or hold the owner-side primitives.
OWNER_FILES = {
    "src/shared_data_hub.cpp":
        "storage facade: the owner-side accessors (`try_get` / `view` / `all_components`) "
        "and the destroy primitives (`Ecs::destroy`, `Ecs::destroy_image_entity`). Its "
        "`create_*` / `destroy_*` wrappers are default-valued shims for single-threaded "
        "test fixtures and engine assembly only; the authoritative creation primitives "
        "are `Ecs::create_*_entity()` in src/ecs/structural_commands.h, called by the "
        "tick-boundary applier, and every production call site uses the structural "
        "command channel instead of these wrappers",
    "src/systems/geometry/geometry_system.cpp":
        "GeometrySystem runs inside the systems DAG, i.e. on the registry owner thread",
    "src/systems/geometry/geometry_queries.cpp":
        "geometry query helpers called from GeometrySystem::update() on the owner thread",
    "src/systems/acoustics/acoustics_system.cpp":
        "AcousticsSystem runs inside the systems DAG (owner thread)",
    "src/systems/mechanics/mechanics_system.cpp":
        "MechanicsSystem runs inside the systems DAG (owner thread)",
    "src/systems/optics/optics_system.cpp":
        "OpticsSystem runs inside the systems DAG (owner thread)",
    "src/systems/network/sync_boundary.cpp":
        "network sync boundary applier: NOT the network thread. It is registered as a "
        "tick-boundary task on the structural command channel (Task 2), so it runs on the "
        "registry owner thread - the DAG boundary hook, or the calling thread in "
        "single-threaded fixtures before assembly. `sync_engine.cpp` (the network thread) has "
        "no registry access and no allowance",
}

# Per-line exceptions for non-owner translation units. `lines` maps the stripped
# source line to the number of occurrences that are allowed: a duplicate line is a
# new direct registry access and fails, and so does a stale entry.
# Empty today: the one engine_runtime_api.cpp allowance went away with that file.
EXCEPTIONS = {}

# The owner-side convenience accessors (`Corona::find_actor`, `hub.try_optics`, ...).
# They are registry reads with no synchronization; the header-only network-identity read
# escaped the `Ecs::` token list through them. Enforced for network *.cpp* units (where
# Task 2 closed the registry access); NOT engine-wide yet because many pre-existing
# non-owner call sites use them (Tasks 5/6 territory) and adding them to the global list
# would only pile up new allowances.
ACCESSOR_FAMILY = re.compile(
    r"\b(?:find_(?:actor|profiles|profile|transform|optics|visibility|geometry"
    r"|model_resource|mechanics|bounds|scene|camera|model_source|streaming|model_path"
    r"|follow_camera|environment|acoustics|image)"
    r"|try_(?:actor|profiles|profile|transform|optics|visibility|geometry"
    r"|model_resource|mechanics|bounds|scene|camera|model_source|streaming|model_path"
    r"|follow_camera|environment|acoustics|image))\s*\(")

# Known header-only violations the .cpp scanner cannot see. Each entry is a named
# follow-up, not an allowance: the test asserts the file still exists so this note
# cannot go stale silently. Empty since the identity builder moved to the owner file.
KNOWN_HEADER_VIOLATIONS = {}


def relative(path: Path) -> str:
    return path.relative_to(ROOT).as_posix()


def read(path: Path) -> str:
    return path.read_text(encoding="utf-8-sig")


SDK = ROOT / "src" / "sdk"

# The scene SDK is called from CEF / Python / consumer threads; the registry belongs to the DAG
# thread. It may enqueue structural commands and read published snapshots - nothing else.
SDK_FORBIDDEN_ACCESS = (
    "Ecs::try_get",
    "Ecs::try_get_const",
    "Ecs::get<",
    "Ecs::emplace",
    "Ecs::view<",
    "Ecs::all_components",
    "Ecs::World::instance",
    "find_actor(",
    "find_profiles(",
    "find_geometry(",
    "find_model_resource(",
    "find_streaming(",
    "find_model_path(",
    "find_optics(",
    "find_visibility(",
    "find_transform(",
)


def test_the_scene_sdk_never_touches_the_registry_directly():
    offenders = {}
    for path in sorted(SDK.glob("*.cpp")):
        text = read(path)
        hit = sorted({name for name in SDK_FORBIDDEN_ACCESS if name in text})
        if hit:
            offenders[path.name] = hit
    assert not offenders, (
        "the scene SDK reads or writes the registry from its caller's thread; carry the value "
        "in the structural payload, enqueue a command, or read the published snapshot "
        f"instead: {offenders}")


def registry_touches(path: Path):
    """[(line number, [token, ...], stripped line)] for every direct registry touch."""
    touches = []
    for number, line in enumerate(read(path).splitlines(), start=1):
        hits = [token for token, pattern in FORBIDDEN.items() if pattern.search(line)]
        if hits:
            touches.append((number, hits, line.strip()))
    return touches


def test_documented_exceptions_are_exactly_what_the_source_contains():
    problems = []
    for name, spec in EXCEPTIONS.items():
        path = ROOT / name
        if not path.is_file():
            problems.append(f"stale allowlist entry: {name} does not exist")
            continue
        allowed = spec["lines"]
        found = Counter(text for _, _, text in registry_touches(path))
        for text, count in sorted(found.items()):
            if text not in allowed:
                problems.append(
                    f"{name}: undocumented registry access ({count} occurrence(s)) :: {text}")
            elif count > allowed[text]:
                problems.append(
                    f"{name}: {count} occurrences but only {allowed[text]} documented :: {text} "
                    "(a duplicated allowlisted line is still a new direct registry access)")
        for text, count in sorted(allowed.items()):
            if found.get(text, 0) < count:
                problems.append(
                    f"{name}: stale exception, line no longer present :: {text}")
    assert not problems, "\n".join(problems) + (
        "\nMigrating a site is good: delete its exception line. A new direct touch in "
        "an excepted file is not covered by the existing exception.")


def test_the_owner_files_still_exist():
    for name, reason in OWNER_FILES.items():
        assert (ROOT / name).is_file(), f"stale allowlist entry: {name} ({reason})"


def test_structural_commands_are_applied_before_scene_commands_in_the_tick_boundary():
    # Scene membership commands must see the entities created in the same tick.
    pipeline = read(ROOT / "src" / "runtime_support.cpp")
    phases = [
        "apply_pending_structural_commands",
        "apply_pending_scene_commands",
        "apply_pending_mechanics_structural_commands",
        "apply_pending_environment_updates",
    ]
    positions = [pipeline.find(name) for name in phases]
    missing = [name for name, position in zip(phases, positions) if position == -1]
    assert not missing, f"the tick boundary no longer applies these phases: {missing}"
    assert positions == sorted(positions), (
        "the tick boundary must apply structural, scene, mechanics, then environment "
        "phases in that order")
    engine = read(ROOT / "src" / "engine.cpp")
    assert "run_tick_boundary_work()" in engine, (
        "engine.cpp must delegate its tick boundary hook to the shared pipeline")


def test_camera_snapshot_is_seeded_by_the_owner_side_creation():
    sdk = read(ROOT / "src" / "sdk" / "camera.cpp")
    structural = read(ROOT / "src" / "ecs" / "structural_commands.h")
    assert "seed_camera_snapshot" not in sdk, (
        "SDK camera creation must not publish the camera snapshot from the caller thread")
    assert "seed_camera_snapshot" in structural, (
        "structural camera creation must seed the snapshot on the owner thread")


def test_both_runtimes_register_the_command_boundary_before_the_pipeline():
    # The channel and pipeline resolve lifecycle state through CommandBoundary. If a runtime
    # forgets to own it, a stale process-global boundary state leaks across runtimes.
    for name in ("src/engine.cpp", "src/scene_runtime.cpp"):
        text = read(ROOT / name)
        boundary = text.find("context_->add<Kernel::CommandBoundary>()")
        pipeline = text.find("context_->add<SceneCommandPipeline>()")
        assert boundary != -1, f"{name} must register the shared command boundary"
        assert pipeline != -1, f"{name} must register the scene command pipeline"
        assert boundary < pipeline, (
            f"{name} must register CommandBoundary before SceneCommandPipeline")


def test_network_identity_builder_runs_on_the_owner_side():
    header = read(ROOT / "src" / "systems" / "network" / "network_identity.h")
    owner = read(ROOT / "src" / "systems" / "network" / "sync_boundary.cpp")
    assert not ACCESSOR_FAMILY.search(header), (
        "network_identity.h must not read components; move builder reads to the owner file")
    assert "Ecs::" not in header, (
        "network_identity.h must not contain direct ECS registry access")
    assert "build_actor_identity" in owner, (
        "the owner-side sync boundary must implement the identity builder")


def test_both_runtimes_register_all_runtime_owned_command_channels():
    channels = (
        "Corona::Ecs::StructuralCommandChannel",
        "GeometryCommandChannel",
        "SceneCommandChannel",
        "MechanicsCommandChannel",
        "MechanicsStructuralChannel",
        "OpticsCommandChannel",
        "EnvironmentCommandChannel",
        "AcousticsCommandChannel",
    )
    for name in ("src/engine.cpp", "src/scene_runtime.cpp"):
        text = read(ROOT / name)
        for channel in channels:
            assert f"context_->add<{channel}>()" in text, (
                f"{name} must register the runtime-owned channel {channel}")


def test_static_command_channels_are_owned_by_the_runtimes():
    headers = {
        "src/systems/display/display_frame_commands.h": (
            "OpticsFrameCommandChannel",
            "UIFrameCommandChannel",
        ),
        "src/systems/display/display_surface_commands.h": ("DisplaySurfaceCommandChannel",),
        "src/systems/ui/ui_commands.h": ("UiCommandChannel",),
        "src/systems/network/network_commands.h": ("NetworkCommandChannel",),
        "src/systems/optics/optics_commands.h": ("OpticsScreenshotCommandChannel",),
    }
    for path, channels in headers.items():
        text = read(ROOT / path)
        for channel in channels:
            assert f"RuntimeContext::find<{channel}>()" in text, (
                f"{path} must resolve {channel} from the active RuntimeContext")

    engine = read(ROOT / "src" / "engine.cpp")
    for channel in (
        "Corona::OpticsScreenshotCommandChannel",
        "Corona::Network::NetworkCommandChannel",
        "Corona::OpticsFrameCommandChannel",
        "Corona::UIFrameCommandChannel",
        "Corona::DisplaySurfaceCommandChannel",
        "Corona::UiCommandChannel",
    ):
        assert f"context_->add<{channel}>()" in engine, (
            f"EngineRuntime must own {channel}")

    scene = read(ROOT / "src" / "scene_runtime.cpp")
    assert "context_->add<Corona::OpticsScreenshotCommandChannel>()" in scene, (
        "SceneRuntime must own the screenshot channel because it owns OpticsSystem")
    for channel in (
        "Corona::Network::NetworkCommandChannel",
        "Corona::OpticsFrameCommandChannel",
        "Corona::UIFrameCommandChannel",
        "Corona::DisplaySurfaceCommandChannel",
        "Corona::UiCommandChannel",
    ):
        assert f"context_->add<{channel}>()" not in scene, (
            f"SceneRuntime has no consumer for {channel}")


def test_network_state_and_reply_queue_are_owned_by_engine_runtime():
    network = read(ROOT / "src" / "systems" / "network" / "network_commands.h")
    assert "RuntimeContext::find<NetworkStateChannel>()" in network, (
        "NetworkStateChannel must resolve the active RuntimeContext")
    assert "RuntimeContext::find<NetworkReplyQueue>()" in network, (
        "NetworkReplyQueue must resolve the active RuntimeContext")

    engine = read(ROOT / "src" / "engine.cpp")
    for channel in ("Corona::Network::NetworkStateChannel",
                    "Corona::Network::NetworkReplyQueue"):
        assert f"context_->add<{channel}>()" in engine, (
            f"EngineRuntime must own {channel}")

    scene = read(ROOT / "src" / "scene_runtime.cpp")
    for channel in ("Corona::Network::NetworkStateChannel",
                    "Corona::Network::NetworkReplyQueue"):
        assert f"context_->add<{channel}>()" not in scene, (
            f"SceneRuntime has no network consumer for {channel}")


def test_editor_signal_mailbox_is_owned_by_engine_runtime():
    mailbox = read(ROOT / "src" / "systems" / "common" / "editor_signal.h")
    assert "RuntimeContext::find<SignalMailbox>()" in mailbox, (
        "SignalMailbox must resolve the active RuntimeContext")

    engine = read(ROOT / "src" / "engine.cpp")
    assert "context_->add<Corona::Editor::SignalMailbox>()" in engine, (
        "EngineRuntime must own the editor signal mailbox")

    scene = read(ROOT / "src" / "scene_runtime.cpp")
    assert "context_->add<Corona::Editor::SignalMailbox>()" not in scene, (
        "SceneRuntime has no editor bridge and must not own the signal mailbox")


def test_script_input_queue_is_owned_by_engine_runtime():
    header = read(ROOT / "src" / "systems" / "script" / "script_input.h")
    assert "install_script_input_queue(" in header, (
        "script_input.h must expose the runtime installation hook")
    implementation = read(ROOT / "src" / "systems" / "script" / "input_queue.cpp")
    assert "RuntimeContext::find<InputEventQueue>()" in implementation, (
        "the input queue must resolve the active RuntimeContext")

    engine = read(ROOT / "src" / "engine.cpp")
    assert "install_script_input_queue(*context_)" in engine, (
        "EngineRuntime must install the input queue in its RuntimeContext")

    scene = read(ROOT / "src" / "scene_runtime.cpp")
    assert "install_script_input_queue(" not in scene, (
        "SceneRuntime has no script input consumer")


def test_thread_pool_is_owned_by_both_runtimes():
    pool = read(ROOT / "src" / "concurrency" / "thread_pool.h")
    assert "RuntimeContext::find<ThreadPool>()" in pool, (
        "ThreadPool must resolve the active RuntimeContext")

    for runtime in ("src/engine.cpp", "src/scene_runtime.cpp"):
        text = read(ROOT / runtime)
        assert "context_->add<Corona::Concurrency::ThreadPool>()" in text, (
            f"{runtime} must own the utility thread pool")


def test_sync_boundary_is_owned_by_engine_runtime():
    header = read(ROOT / "src" / "systems" / "network" / "sync_boundary.h")
    assert "install_sync_boundary_channel(" in header, (
        "sync_boundary.h must expose the runtime installation hook")
    implementation = read(ROOT / "src" / "systems" / "network" / "sync_boundary.cpp")
    assert "RuntimeContext::find<SyncBoundaryChannel>()" in implementation, (
        "SyncBoundaryChannel must resolve the active RuntimeContext")

    engine = read(ROOT / "src" / "engine.cpp")
    assert "install_sync_boundary_channel(*context_)" in engine, (
        "EngineRuntime must install the sync boundary in its RuntimeContext")

    scene = read(ROOT / "src" / "scene_runtime.cpp")
    assert "install_sync_boundary_channel(" not in scene, (
        "SceneRuntime has no network system")


def test_geometry_leaves_entity_and_scene_membership_to_the_tick_boundary():
    # Entity and scene membership must only change at the DAG tick boundary. GeometrySystem
    # runs inside the DAG now, so it must not drain either command queue from its update.
    engine = read(ROOT / "src" / "engine.cpp")
    assert "notify_tick_boundary_installed()" in engine, (
        "engine.cpp must mark the tick boundary as installed for host tick() and the SDK")
    geometry = read(ROOT / "src" / "systems" / "geometry" / "geometry_system.cpp")
    assert "apply_pending_structural_commands(" not in geometry, (
        "GeometrySystem must not drain structural commands; the tick boundary owns them")
    assert "apply_pending_scene_commands(" not in geometry, (
        "GeometrySystem must not drain scene membership commands; the tick boundary owns them")


def test_the_legacy_per_system_thread_assembly_is_gone():
    engine = read(ROOT / "src" / "engine.cpp")
    assert 'getenv("CORONA_SYSTEMS_DAG")' not in engine, (
        "the legacy DAG on/off switch must not be read; scene systems are DAG-only")
    assert "falling back to per-system threads" not in engine, (
        "a DAG assembly failure must fail initialization, not start per-system threads")
    channel = read(ROOT / "src" / "ecs" / "structural_commands.h")
    assert "apply_pending_structural_commands_legacy_fallback" not in channel, (
        "the legacy geometry fallback drain must be removed, not merely disabled")


def test_the_create_wait_is_liveness_based_not_wall_clock():
    # Task 1c: waiting must be judged by "is the DAG advancing", not by a fixed budget.
    # The two-frame value survives only as a diagnostic threshold, and the assembly still
    # has to tell the channel the real frame period (it now only decides when a slow wait
    # logs a warning). Failures are bounded by the no-progress budget (default 10 s).
    engine = read(ROOT / "src" / "engine.cpp")
    assert "set_tick_period(" in engine, (
        "engine.cpp must tell the structural command channel the real frame period")
    channel = read(ROOT / "src" / "ecs" / "structural_commands.h")
    assert "two_frame_diagnostic_ms" in channel, (
        "the old two-frame value must be demoted to a diagnostic threshold")
    assert "two_frame_timeout_ms" not in channel, (
        "the two-frame value must not be used as a wait limit again")
    assert "publish_tick_boundary" in channel, (
        "the tick boundary must publish a heartbeat for the liveness wait")
    assert "no_progress_budget" in channel, (
        "structural waits must be bounded by a no-progress budget, not a wall-clock timeout")
    assert "kDefaultNoProgressBudgetMs = 10'000" in channel, (
        "the shared wait-policy block must keep the default no-progress budget at 10s")
    # Running boundary appliers publish heartbeat before draining, so a slow tick keeps it
    # alive and a stuck DAG eventually trips the no-progress budget. A stopped boundary now
    # returns before publishing; only check ordering inside the apply path.
    apply_start = channel.find("bool apply_pending()")
    assert apply_start != -1
    apply_body = channel[apply_start:]
    published = apply_body.find("publish_tick_boundary()")
    drained = apply_body.find("auto incoming = commands_.drain()")
    assert published != -1, "apply_pending() must publish the heartbeat for running boundaries"
    assert drained != -1
    assert published < drained, (
        "apply_pending() must publish the heartbeat before draining its incoming commands")

    # Assembly must tell the channel that an owner is coming; before that, structural
    # requests apply on the calling thread (no second writer exists yet).
    assert "notify_owner_expected()" in engine, (
        "engine.cpp must announce that a structural owner thread is coming, otherwise "
        "runtime structural requests keep applying on the calling thread")


def test_a_stuck_dag_does_not_multiply_the_wait_per_entity():
    # Task 1c review: once a no-progress timeout proves the DAG is not advancing, later
    # requests must fail immediately (the latch), and destroys must never wait - otherwise
    # a failed load's rollback costs N entities x budget on the CEF/main thread.
    channel = read(ROOT / "src" / "ecs" / "structural_commands.h")
    assert "unresponsive_beat_" in channel, (
        "the latch must be stamped with the heartbeat, not a plain bool: a completed "
        "boundary has to invalidate it without a clear that can race")
    assert "kUnresponsiveReason" in channel and "DAG_UNRESPONSIVE" in channel
    assert "if (channel.unresponsive())" in channel, (
        "submit_structural_command must reject fast once the DAG is unresponsive")
    assert "submit_structural_command_without_waiting" in channel
    destroy = channel.split("submit_structural_command_without_waiting")[1].split(
        "request_destroy_entity(EntityId handle")[0]
    assert "enqueue_deferred_destroy(" in destroy


def test_the_deferred_destroy_queue_is_not_the_capacity_capped_fifo():
    # Task 1c review item 1: a fire-and-forget teardown of a large scene (~8 destroys per
    # actor) must not hit CommandBuffer's 4096 cap - rejected destroys would orphan live
    # entities (and their GPU resources) on a perfectly healthy DAG.
    channel = read(ROOT / "src" / "ecs" / "structural_commands.h")
    assert "std::deque<DeferredDestroy>" in channel
    assert "destroy_queue_.push_back(" in channel
    assert "enqueue_deferred_destroy" in channel
    assert "pending_destroy_count" in channel
    destroy = channel.split("submit_structural_command_without_waiting")[1].split(
        "request_destroy_entity(EntityId handle")[0]
    assert "commands().push(" not in destroy, (
        "deferred destroys must not go through the capacity-capped shared Fifo")
    assert "destroy_queue_.size() >=" not in channel, (
        "the deferred destroy queue must not reject because of a fixed capacity")


def test_the_network_thread_has_no_registry_allowance_at_all():
    # Task 2: the per-line network allowance is GONE, not reduced. Any direct touch left in
    # a network translation unit must fail the first test instead of being covered here.
    assert not any(name.startswith("src/systems/network/") for name in EXCEPTIONS), (
        "network translation units must have no per-line registry allowance")
    assert "src/systems/network/sync_engine.cpp" not in OWNER_FILES, (
        "sync_engine.cpp runs on the network thread; it is not an owner file")

    engine = read(ROOT / "src" / "systems" / "network" / "sync_engine.cpp")
    assert "request_sync_frame(" in engine, (
        "the network thread must ask the tick boundary for its outbound frame")
    assert "submit_remote_state(" in engine, (
        "incoming remote state must be handed to the tick boundary")
    for token in ("Ecs::view<", "Ecs::get<", "Ecs::try_get", "Ecs::all_components<",
                  "Ecs::emplace", "Ecs::destroy", "Ecs::World::instance()"):
        assert token not in engine, f"network thread must not use {token}"


def test_network_serialisation_runs_on_the_owner_side_of_the_tick_boundary():
    # The serialiser is a task on the SAME DAG boundary as structural commands, so the
    # installed tick hook always executes it on the registry owner thread.
    channel = read(ROOT / "src" / "ecs" / "structural_commands.h")
    assert "using TickBoundaryTask = void (*)();" in channel
    assert "add_tick_boundary_task" in channel
    assert "run_boundary_tasks();" in channel, (
        "apply_pending() must execute the registered boundary tasks")

    network = read(ROOT / "src" / "systems" / "network" / "network_system.cpp")
    assert "Corona::Ecs::add_tick_boundary_task(" in network, (
        "NetworkSystem::initialize must register the sync boundary on the ECS tick boundary")
    assert "&Corona::Network::apply_pending_sync_boundary" in network, (
        "the registered boundary task must be the owner-side sync applier")
    assert "add_tick_boundary_stop_task" in channel
    assert "&Corona::Network::reset_sync_boundary_state" in network, (
        "the DAG stop hook must clear queued remote writes (no writes across a restart)")

    owner = read(ROOT / "src" / "systems" / "network" / "sync_boundary.cpp")
    assert "Ecs::view<" in owner, (
        "the owner-side frame serialiser reads the registry (on the owner thread)")
    assert "apply_pending()" in owner and "apply_remote_state(" in owner

    # Round-3 hardenings that must not silently regress:
    #  - the write queue is bounded and coalesces with true write-recency (list + move to
    #    the back), so "drop oldest" cannot evict a just-refreshed key;
    #  - the full-sync target list is deduped/capped (one request cannot amplify).
    assert "kMaxQueuedRemoteWrites = 4096" in owner
    assert "std::list<RemoteStateWrite>" in owner
    assert "writes_.erase(existing->second)" in owner and "std::prev(writes_.end())" in owner
    assert "kMaxPendingFullSyncs" in network and "queue_full_sync(" in network
    assert "std::erase(pending_full_syncs, peer_id)" in network

    # The wire codec is shared by both threads and must stay pure values: no registry.
    codec = read(ROOT / "src" / "systems" / "network" / "sync_codec.h")
    assert "Ecs::" not in codec, "sync_codec.h must be pure values (no registry access)"
    assert "static_assert(sizeof(OpticsPacked) == 84" in codec, (
        "the optics wire layout is the protocol; pin it")

    # The network-facing header must stay declaration-only (the registry touches are all in
    # the owner-side .cpp, listed in OWNER_FILES).
    boundary = read(ROOT / "src" / "systems" / "network" / "sync_boundary.h")
    assert "Ecs::view<" not in boundary and "Ecs::get<" not in boundary


def test_network_translation_units_do_not_use_registry_accessors():
    # The `Ecs::` token list above cannot see the owner-side convenience accessors
    # (`Corona::find_*` / `try_*`), which is exactly how the header-only network-identity
    # read escapes it. Enforce the family for network .cpp units: a new direct accessor
    # read on the network thread must fail instead of hiding behind the `Ecs::` spelling.
    offenders = []
    network_src = SRC / "systems" / "network"
    for path in sorted(network_src.rglob("*.cpp")):
        name = relative(path)
        if name in OWNER_FILES:
            # The owner-side applier is allowed to read components; it runs on the owner.
            continue
        for number, line in enumerate(read(path).splitlines(), start=1):
            if ACCESSOR_FAMILY.search(line):
                offenders.append(f"{name}:{number}: {line.strip()}")
    assert not offenders, (
        "network translation units must not read components through the owner-side "
        "accessors (that is a registry read on the network thread):\n  " +
        "\n  ".join(offenders))


def test_known_header_only_violations_are_named_and_still_exist():
    for name, reason in KNOWN_HEADER_VIOLATIONS.items():
        assert (ROOT / name).is_file(), (
            f"stale known header violation: {name} no longer exists; remove the entry")
        assert reason.strip(), f"{name} needs a reason / follow-up reference"
