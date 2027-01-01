# Engine tests

This directory covers the engine in `src/` and the runtime in `plugins/python/scripts/`.

- `embedded_python/`: blueprints, game sessions, project archives, UI, and Python bindings.
- `kernel/`: kernel lifecycle, system management, and ECS access rules.
- `resource/`: resource import, cache, and animation-pose evaluation owned by `src/resource/`.
- `vision/`: Vision material and shader graph tests, enabled by the `vision-tests-<configuration>` presets.
- `systems/<module>/`: tests owned by one engine system, mirroring `src/systems/<module>/`.
- `integration/`: collaboration, UI/display lifecycle, and embedded Vision workflows spanning systems.
- [`tools/`](tools/README.md) contains scene download, frontend inspection, and experiment cleanup scripts.

Keep a test's private helper headers beside that test. Introduce `support/` when
multiple test suites need the same helper; do not move production headers into it.
The editor keeps its own test directory.

Each C++ test directory defines its targets in a local `CMakeLists.txt`. The root
build adds `tests/` after the production modules when `BUILD_CORONA_TESTING` or
`BUILD_TESTING` is enabled, including Vision-dependent engine tests. Configuration
also checks that the required Vision targets and Optics linkage are present.

Configure and build with the existing `tests-<configuration>` or
`vision-tests-<configuration>` presets, then run CTest directly. CMake adds the
Slang, TBB, Python, CEF, and renderer runtime directories to each test's `PATH`
on Windows. CLion's **All CTest** uses the same settings; no manual runtime
activation is needed. Reload CMake after changing this configuration.

```powershell
ctest --test-dir build/tests/relwithdebinfo -C RelWithDebInfo --output-on-failure
ctest --test-dir build/vision-tests/relwithdebinfo -C RelWithDebInfo --output-on-failure
```

Set `CORONA_RUN_GPU_SMOKE=1` to opt into the UI GPU smoke test on a machine with a
usable GPU and desktop session.

Run the Python tests from the repository root with pytest. Deployment and
submodule checks live with the other build tests in `build_tools/tests/`.

```powershell
python -m pytest tests/embedded_python -q
python -m pytest plugins/python/scripts/tests -q
python -m pytest tests/kernel tests/systems -q
python -m pytest build_tools/tests -q
```

Tests that need private engine headers add the owning production directory as a
`PRIVATE` include directory. Resource-dependent tests specify their working
directory explicitly; preserve those settings when moving a test.

## Engine profiling settings

`EngineStartupConfigTests` checks the default and file-based settings for
`profiling.switch_profile` in `CoronaEngine.json`. The `CORONA_SWITCH_PROFILE`
environment variable overrides the file setting. Set it to `1` to emit
`CORONA_PROFILE` timing events on standard output.
