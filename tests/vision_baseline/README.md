# Vision render baseline

This opt-in executable uses the engine scene import, camera adapter and Vision plugins from the checkout being measured. It reuses the friend entry point of `tests/integration/test_vision_engine_scene.cpp` in a separate executable. No changes to the measured source tree are required.

From a developer PowerShell in the migrated checkout, use a new result directory for each run. Add any extra DLL directories with repeated `--runtime` arguments. The P0 checkout used `examples-release` and the deployed host. The current probe can use the scene systems directly.

```powershell
$probe = "$PWD/tests/vision_baseline"
cmake --preset core-release -DBUILD_TESTING=ON -DCORONA_ENABLE_CEF=ON "-DCMAKE_PROJECT_CoronaEngine_INCLUDE=$probe/attach.cmake"
cmake --build --preset core-release --target corona_vision_baseline
.venv/Scripts/python.exe "$probe/run.py" build/core/release/bin/Release/corona_vision_baseline.exe .workspace/vision-baseline
```

Use `--mode pt` or `--mode rt` for one integrator. A short functional check can use `--rounds 1 --warmup 3 --samples 8`. Remove the opt-in from the CMake cache with `cmake --preset core-release -U CMAKE_PROJECT_CoronaEngine_INCLUDE` when finished.

## Inputs and interpretation

- Each mode runs in three fresh processes. Its first run starts with an empty Ocarina shader cache inside the result directory. Later runs reuse it. The graphics driver cache is unchanged.
- A fixed triangle and sky are rendered at 96 × 64 through PT or ReSTIR (`rt`), ReBLUR, and the independent sampler. The engine's empty sampler descriptor gives seed 0. The runner clears inherited Vision and Ocarina overrides, including benchmark sample offsets, and allows hardware ray tracing.
- The camera starts at (0, 0, −3), faces +Z with +Y up and has 45° vertical field of view. After 120 warmup and 600 stationary measurement frames, it advances for eight frames with horizontal position and forward increments of 0.04 and 0.008. Pose changes must preserve history. Returning to the initial pose explicitly invalidates the history, then three new frames are rendered. The simulation step is 1/60 s.
- `summary.json` contains first-frame time, median and P95, image hashes, per-frame differences against round 1 and the difference after invalidation. `compiled_trace_kernels` lists shader modes from the Slang sources emitted by the engine. It describes the compiled kernels and does not count individual dispatches.
- Each round preserves `receiver.obj`, `run.log`, and `frames.json` with the frame index, sample index, camera, synchronization, upload and display durations, last submission serial, allocator snapshots and optional driver memory usage. Raw final frames are tightly packed RGBA float32 in host byte order. PPM previews quantize RGB to 8 bits. Compare the raw files.
- Timings are CPU wall time. Display includes a GPU synchronization. Setup, capture and file I/O are excluded from stationary timings. The capture count covers only this probe’s explicit downloads. Submission serials are diagnostic markers. Hardware timestamp queries, internal wait counts and complete renderer readback counts require separate instrumentation.
- After the measured sequence, one extra frame enables `VISION_STAGE_PROFILE`. P0 reports synchronized host timings in `synchronized_stage_ms`. The shared-plane renderer reports device timestamps in `gpu_stage_ms`. The denoise counter also changed time domains. Compare the same timing layer on both versions. ReSTIR's path-tracing time includes DI and GI.

## Cross-version checks

Use the same GPU and driver. Stop parallel builds, validation and other GPU workloads before timing. The following commands use a fresh result directory and the [P0 timestamp layer](../horizon_baseline/timing/README.md). Each directory can contain both modes from one run or separate `vision-pt` and `vision-rt` outputs as in P0.

```powershell
$bin = "$PWD/build/core/release/bin/Release"
$exe = "$bin/corona_vision_baseline.exe"
$probe = "$PWD/tests/vision_baseline"
$output = "$PWD/.workspace/vision-perf"
$env:P0_ROOT = "C:/ce-hz-base/.workspace/p0" # replace with the frozen capture directory
$layer = "$PWD/.workspace/timing-build/layer"
Get-ChildItem Env: | Where-Object { $_.Name -match '^(VISION_|OC_|CORONA_VISION_|REBLUR_|VK_INSTANCE_LAYERS$)' } | Remove-Item
$env:OC_SOFTWARE_TRACE = "0"
.venv/Scripts/python.exe -B "$probe/run.py" $exe $output
foreach ($mode in "pt","rt") {
    .venv/Scripts/python.exe -B tests/horizon_baseline/timing/gpu_time.py --cwd $bin --out "$output/gpu-vision-$mode" --layer-dir $layer -- $exe "{out}/images" $mode 120 600 "$output/$mode/cache"
}
.venv/Scripts/python.exe -B "$probe/compare.py" $env:P0_ROOT $output --gpu
```

The comparison requires matching model bytes, integrator settings, scene inputs, RayQuery, sample indices, camera poses, resets and readback sizes. It rejects incomplete captures, instability between rounds and any image change when the timing layer is enabled. It reports differences between versions per image so changes to lighting or denoising remain visible. The GPU sum covers the entire process including setup and readbacks. Overlap between queues is possible. Use [the fixed-input replay](REBLUR.md) to isolate the eight ReBLUR passes.

`steady_gpu_sum_*` uses one timestamp run per version. For each stationary frame it sums GPU intervals after the previous submission serial through the current serial. This requires one device, at least two warmup frames, contiguous submission records, no intervening readbacks and a constant dispatch pattern. Report these distributions separately from the three uninstrumented host runs.

## P7 long-running scene check

Use the validation layer and a new output directory. The opt-in `soak` mode takes a duration in seconds and a frame count per scene. It runs at least four complete cycles, retaining one device while recreating scene entities, renderer, camera and history. The sequence alternates PT and ReSTIR and uses 96×64 and 95×63 render targets, camera movement, an explicit history reset, and raw frame readbacks. Each of the four paths retains its latest captures. The driver cache is unchanged.

```powershell
$env:VK_INSTANCE_LAYERS = 'VK_LAYER_KHRONOS_validation'
$bin = "$PWD/build/core/release/bin/Release"
& "$bin/corona_vision_baseline.exe" "$PWD/.workspace/p7/soak" soak 1800 120 "$PWD/.workspace/p7/soak-cache"
```

Inspect `soak.jsonl` after each complete cycle for frame counts, a finite first-frame RGB sum and allocation and block bytes after cleanup. Compare like modes and sizes after the first cycle. These counters measure the allocator, not all driver memory. Use the independent CTest hotfix tests and package probes for module replacement and native-window behavior. Exclude the soak from all timing runs.
