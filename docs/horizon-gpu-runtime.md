# Horizon 升级与 GPU 资源共享

本次迁移从 `4664f5d1` 升到以 [Horizon 7863d864](https://github.com/CoronaEngine/Horizon/tree/7863d864ab64b60728e75b77f730c34d8f49ac6b) 为基础的 `899e195c`，包含 Slang 提前返回和光追管线退出两项源码修复。引擎仓库的子模块指针、Horizon 安装包与所有使用它的插件必须一起更新。升级后需要重启进程，旧版渲染插件的对象布局与新版本不兼容。

## 运行库边界

`build_tools/cmake/corona_gpu_runtime.cmake` 把 Horizon 的硬件实现、EDSL 和生成器集中到共享库 `corona-gpu-runtime`。在 Windows 下，构建会把静态库成员作为 DLL 的对象输入，供 CMake 生成导出表。新增 GPU 模块应链接这个共享目标。若在另一个 DLL 中再次静态链接硬件实现，两个模块可能持有独立设备，不能直接交换 GPU 对象。

### Slang 生成器中的提前返回

Horizon 的 `AstToSlangSource::_emit_statements` 只省略计算内核最外层末尾的无值返回，保留分支末尾和内核中途的 `$return()`。这能让 ReBLUR 跳过无效像素，避免 ReSTIR 将方向光的占位索引当成三角形索引。生成的 Slang 源码参与着色器缓存键计算。

Horizon 的 `ocarina.test-codegen-control-flow` 检查两种提前返回生成的代码。引擎的 `VisionShaderBindingTests`、`VisionReblurTests` 和 `VisionSunDirectionTests` 分别验证早退、无效像素保留和方向光场景。共享库直接使用安装包中的目标文件。若通过 `CORONA_HORIZON_PACKAGE_DIR` 指定外部安装包，须确认该包已从修复后的子模块版本重新构建。

| 位置 | 职责 |
| --- | --- |
| `src/gpu.h` | 使用 HardwareExecutor 提交命令，传递跨队列依赖，等待完成并释放保留的资源 |
| `src/vision/gpu_runtime/commands.*` | 将 Vision 命令批次交给引擎队列，在读回和主机回调前等待对应提交 |
| `src/vision/gpu_runtime/resources.*` | 分配 HardwareBuffer 和 HardwareImage，校验切片，维护视图和上传、读回的暂存对象 |
| `src/vision/gpu_runtime/runtime.*` | 编译 KernelProgram，按变体缓存计算或光追管线，提交编码结果中的所有分段 |
| `src/vision/gpu_runtime/scene_data.h` | 为材质、场景和几何数据提供编码及注册接口 |
| `src/systems/optics/vision/vision_shared_buffer.h` | 检查 Vision 视图是否覆盖整个分配，避免把带偏移量的视图误当作完整缓冲区 |

## 迁移调用点

- 主机分配使用 `GpuBuffer<T>`、`GpuByteBuffer`、`GpuTexture2D`、`GpuTexture3D`。着色器签名和参数字段使用 Horizon 的 `Buffer<T>`、`ByteBuffer`、`Texture2D` 和 `Texture3D`。含 GPU 资源的参数结构使用 `VISION_GPU_PARAMS`。该宏保留上游的反射和成员访问，避免为资源字段生成无效的逐字段赋值。
- 上传时复制主机数据。异步读回的目标内存必须保持有效直到命令批次完成。每次 dispatch 独立编码参数，随后改变参数不能影响已经排队的工作。
- 同一队列按提交顺序执行。跨队列消费前调用 `wait(producer)`，复用缓冲区前也要等待最后一次读取。需要回到 CPU 访问结果时，使用 `Queue::wait_completed` 或 Vision 的 `synchronize()` 加 `commit()`。
- 注册表按槽位更新。移除资源时留空原槽位，避免改变已编译内核引用的其他索引。
- 材质查找表沿用 Vision 的镜像重复采样。法向入射会访问纹理坐标 1，普通重复采样会混入另一端的掠射角数据。切换紧凑存储与全精度存储时，`Managed::clear_all()` 只释放内容，保留逻辑资源名称及热重载布局标记。

## 渲染行为

- ReSTIR DI 在三角形光源记录中保存双面标记，在每个接收点重新判断发光侧。GI 通过面积光源已有的双面发光逻辑计算贡献。导入双面自发光模型时用 `VisionImportedEmissionTests` 校验帧推进和输出。
- `VISION_RESTIR_PRIMARY_JITTER` 的显式取值优先于 ReBLUR 的默认累积策略。未设置时保留按渲染模式选择的默认行为。
- Principled 材质有多个光滑分量时，只有能识别唯一稳定分支才会报告该分支。用 `VisionPrincipledStablePlanes` 校验玻璃、涂层和混合材质的采样。
- 变更分辨率时，`Pipeline::change_resolution` 会按新尺寸重建已存在的输出纹理。只有场景数据的管线仍然延迟分配。ReSTIR GI 的 Build 和 Fill 内核可跨分辨率复用，三个稳定平面的层间距必须按本次调度的宽度乘高度计算。用 `VisionRelaxLifecycle` 检查 16×16、127×73、1×1、16×16 之间的切换。

## 分阶段验证

以下命令适用于已安装项目构建工具的 Windows 开发环境。引擎的开发脚本按锁定的子模块生成 Horizon 安装包。复用其他目录的包时应先核对版本和构建配置。

```powershell
python build_tools/dev.py build --target-family vision-tests --configuration RelWithDebInfo corona_vision_shader_binding_tests
ctest --test-dir build/vision-tests/relwithdebinfo -C RelWithDebInfo -R VisionShaderBindingTests --output-on-failure

python build_tools/dev.py build --target-family vision-tests --configuration RelWithDebInfo corona_vision_engine_scene_tests corona_vision_geometry_gpu_resource_tests corona_vision_skinned_geometry_tests corona_vision_restir_estimator_tests
ctest --test-dir build/vision-tests/relwithdebinfo -C RelWithDebInfo -R 'Vision(EngineScene|GeometryGpuResource|SharedDisplay|SkinnedGeometry|ReSTIRSkinnedMotion|ReSTIREstimator)Tests' --output-on-failure

python build_tools/dev.py build --target-family vision-tests --configuration RelWithDebInfo corona_vision_relax_tests corona_vision_relax_scene_tests corona_vision_reblur_tests corona_vision_reblur_edsl_tests
ctest --test-dir build/vision-tests/relwithdebinfo -C RelWithDebInfo -R 'Vision(Relax|Reblur(Edsl)?Tests)' --output-on-failure

cmake --build build/vision-tests/relwithdebinfo --config RelWithDebInfo --target corona_gpu_submission_batch_tests corona_prepared_compute_lifetime_tests corona_published_image_tests
ctest --test-dir build/vision-tests/relwithdebinfo -C RelWithDebInfo -R '^(GpuSubmissionBatchTests|PreparedComputeLifetimeTests|PublishedImageTests|Vision(ImportedEmissionTests|ReSTIRWinnerTargetTests|PrincipledStablePlanes))$' --output-on-failure
```

第一阶段的回归用例让 Vision 写入带偏移的视图，Helicon 在另一个队列直接读取同一分配并将结果加倍。预期缓冲区为 `[11, 42, 22]`，Helicon 输出为 `84`。后续阶段覆盖场景、显示、几何更新、蒙皮和降噪。若需回退，恢复对应版本的引擎代码与 Horizon 子模块，重新构建安装包、共享库和插件。

## Windows 原生光追管线退出

Horizon `7863d864` 在 Windows DLL 中保留 Vulkan 上下文，避免在加载器锁内等待后台线程。光追管线销毁时，着色器绑定表（SBT）原本还要进入通用缓冲区的延迟回收队列。若进程在后台线程释放 SBT 之前退出，验证层可能在 DLL 卸载阶段清理仍存活的缓冲区。Vulkan SDK 1.4.350.0 的异常栈显示，`ApplicationAtExit` 经 `vvl::Buffer` 析构进入 `StateObject::NotifyInvalidate`，抛出 `std::bad_weak_ptr`，进程以 `0xc0000409` 退出。仅等待设备空闲不能保证后台回收已经完成。

每条 `Trace` 命令通过共享所有权保留管线后端和私有 SBT。`RecordedCommand` 持有命令直到 GPU 时间线完成。Horizon 的 `RayTracePipeline.cpp` 为私有 SBT 显式选择 `BufferRetirement::LastCommand`。最后一个管线后端引用释放时，`ResourceManager` 同步释放 SBT，同时保留设备丢失保护。普通缓冲区、导入缓冲区、加速结构存储和临时工作区仍按队列时间线回收。

升级 Horizon 时，核对 `RayTracePipeline.cpp`、`HardwareExecutorVulkan.cpp` 和 `ResourceManager.cpp` 中的所有权与回收规则。Horizon 的 `horizon.trace_mode.pipeline` 覆盖提交前和提交后等待前销毁公开管线对象的场景。Windows DLL 卸载还需用以下独立进程测试验证。

### 退出回归

在装有 Vulkan 验证层的 Windows 主机上构建 `corona_vision_shader_binding_tests` 后运行以下命令。

```powershell
ctest --test-dir build/vision-tests/relwithdebinfo -C RelWithDebInfo -R '^VisionRayPipelineExitTests$' --repeat until-fail:10 --output-on-failure --no-tests=error
```

该用例在独立进程中要求加载 `VK_LAYER_KHRONOS_validation`，强制原生光追管线，在命令提交前释放着色器，再检查一条射线命中、一条未命中。CTest 会检查整个进程的退出码，输出包含 `Validation Error` 或 `VUID-` 也会判定失败。硬件不支持原生光追管线时以 77 标记跳过。测试中不增加退出延时。
