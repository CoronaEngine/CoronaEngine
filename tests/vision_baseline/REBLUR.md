# ReBLUR migration replay

The P0 archive contains final images. To isolate NRD, record fresh Vulkan inputs on CoronaEngine `cdcb84af` with Horizon `9ae453ef` and replay those same bytes on both builds. The recorder uses the [Vision scene probe](README.md), the original Pack outputs, and the original scheduler settings. It writes only to a dedicated diagnostic build and results directory. Do not use that build for performance tests.

The three replay planes hold **independent runs of layer 0**. Each uses the P0 triangle, sky, 96×64 resolution, seed 0 and a 1/60 s step. Plane 0 uses ReSTIR and plane 1 uses PT. Both keep the camera still for four frames and move it for eight. Plane 2 uses ReSTIR with a stationary camera for all twelve frames. The recorder stops saving on the first frame-index reset. The replay executes planes 2, 1, 0 every frame and checks the two warmup frames as well as the ten subsequent frames. This covers three independent histories. A native multi-plane camera capture and external RTXPT D3D12 data remain separate cases.

## Reproduce on Windows

Start a developer PowerShell with the P0 and candidate dependencies installed. Keep each build's runtime DLLs together and use a fresh output directory. The old checkout uses the probe files from the migration checkout.

```powershell
$base = "C:/ce-hz-base"
$next = "C:/ce-hz-next"
$probe = "$next/tests/vision_baseline"
$out = "$next/.workspace/reblur-check"
$record = "$base/build/reblur-record"
$python = "$next/.venv/Scripts/python.exe"
Push-Location $base
cmake --preset examples-release -B $record -DBUILD_TESTING=ON -DCORONA_ENABLE_CEF=ON "-DCMAKE_PROJECT_CoronaEngine_INCLUDE=$probe/reblur_record.cmake"
cmake --build $record --config Release --target corona_vision_baseline corona_vision_reblur_replay
Pop-Location
Push-Location $next
cmake --build --preset core-release --target corona_vision_reblur_replay
Pop-Location
& $python "$probe/reblur.py" record "$record/bin/Release/corona_vision_baseline.exe" "$out/raw" --source "CoronaEngine cdcb84af / Horizon 9ae453ef P0"
$env:VK_INSTANCE_LAYERS = "VK_LAYER_KHRONOS_validation"
& $python "$probe/reblur.py" replay "$record/bin/Release/corona_vision_reblur_replay.exe" "$out/raw/capture" "$out/old"
& $python "$probe/reblur.py" replay "$next/build/core/release/bin/Release/corona_vision_reblur_replay.exe" "$out/raw/capture" "$out/new"
& $python "$probe/reblur.py" compare "$out/old" "$out/new"
```

The CMake hook instruments only the recorder plugin. It writes the NRD layout and settings beside the texture snapshots. The recorder zeroes the trailing padding after each settings structure's last field to keep the input hash stable. Each replay uses its normal kernels, separate working directory and the same immutable capture. The old replay hardcodes an RTXPT label in its report. For this experiment, `capture_complete.json` records the actual source. The new replay reads that label from the manifest.

## P4 result

The captured input hash was `e9ecdcea50c34fc6`. Both Vulkan replays reported zero nonfinite and zero out-of-tolerance components across the six valid-pixel checks. All 1,620 files in the comparison matched byte for byte.

| Data | Files |
| --- | ---: |
| Packed inputs | 216 |
| Scheduler constants | 288 |
| ClassifyTiles | 36 |
| HitDistReconstruction 5×5 | 72 |
| PrePass | 108 |
| TemporalAccumulation | 252 |
| HistoryFix | 144 |
| Blur | 108 |
| PostBlur | 108 |
| TemporalStabilization | 216 |
| Final diffuse and specular | 72 |

The comparison checks the replay input hashes and binding metadata before comparing bytes. A missing or changed file or a failed oracle makes the command fail. GPU snapshots synchronize readbacks and cannot measure performance.
