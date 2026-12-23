# Optics 生产路径基线

在旧版 CoronaEngine 与 Horizon 9ae453ef 上用外接目标采集。将环境变量 CORONA_NEXT_ROOT 设为迁移工作树根目录。三项联合采集可以使用 tests/horizon_baseline/fixtures.cmake。请用空输出目录，避免把上次成功的记录误当成本次结果。

```powershell
cmake --preset examples-release -DBUILD_TESTING=ON -DCORONA_ENABLE_CEF=ON "-DCMAKE_PROJECT_CoronaEngine_INCLUDE=$env:CORONA_NEXT_ROOT/tests/optics_baseline/attach.cmake"
cmake --build --preset examples-release --target corona_engine corona_optics_baseline --parallel 2
$env:PATH = "$PWD/build/examples/release/src/Release;$env:PATH"
& ./build/examples/release/bin/Release/corona_optics_baseline.exe "$PWD/.workspace/optics-old"
```

测试通过 VisionEngineSceneTest 友元访问生产 OpticsSystem。用 127×73 固定浮点缓冲代替 Vision 桥的输出，运行嵌入式显示拷贝，复用离屏截图目标，显式调用通常只对有窗口视图执行的 compose_surface_ui_overlay。测试通过 ECS 和 GeometrySystem 提供一个相机跟随方片，使用 16 位索引和 2×2 sRGB 四色纹理。保留原有 Helicon 光栅、立体扭曲、合成、截图计算着色器和 PNG 导出流程。范围不含 Vision 渲染、实际窗口、交换链呈现和帧调度。

| 帧名 | 输入与检查 |
| --- | --- |
| no_ui | 空场景，所有像素与背景一致 |
| flat | 一个可见跟随对象，四种纹理色均有足够覆盖 |
| stereo | 同一对象，启用非零视差，检查结果与平面图有差异 |
| moved | 相机 X 平移 0.125，检查输出与初始平面图有差异 |
| disabled | 关闭对象的跟随标记，保持立体模式，检查背景没有残影 |

每帧保存生产截图 PNG 和独立传输读回的 RGBA16F 小端原始文件。可见对象额外保存合成前的 overlay，立体帧还保存 warped。每帧检查首尾像素，右下角使用单独的测试颜色，解码 PNG 后与半精度读回进行全图逐通道比较，允许 1 级量化误差。退出码为 0 时，frames.json 记录参数、绘制数、颜色覆盖、变化像素数及最大 PNG 误差。迁移后的对照应保留上述输入与输出约定，并更新挂钩中的旧版着色器依赖和显示拷贝接入点。
