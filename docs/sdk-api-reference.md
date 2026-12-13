# 场景 SDK 接口参考

面向使用者的完整清单：每个公开接口的作用 + 用法示例。
对应头文件：`include/corona/sdk/{engine,scene,actor,camera,types,status}.h`。

## 目录

| 章节 | 内容 |
|---|---|
| 0 | 使用前提与四条契约 |
| 1 | `Engine`：初始化、tick、flush、场景管理 |
| 2 | `Scene`：身份、Actor、相机、模型复用、环境、开关、音频、包围盒 |
| 3 | `Actor`：变换、可见性、材质、包围盒、资产状态、动画 |
| 4 | `Camera`：姿态、视口、投影 |
| 5 | 类型与工具：句柄、数学、描述结构、默认值函数、状态码 |
| 6 | 完整示例 |
| 7 | 线程模型 |
| 8 | 错误处理 |
| 9 | 生命周期与失效 |
| 10 | 多场景 |
| 11 | 已知限制 |
| 12 | 常见任务（加载、复用、切换视角、暂停、保存） |
| 13 | 版本与兼容 |

## 0. 使用前提

```cpp
#include <corona/sdk/corona_sdk.h>
using namespace Corona::Sdk;

Engine& engine = Engine::instance();
```

四条契约：

| 契约 | 内容 |
|---|---|
| 单引擎 | 一个进程只有一个 `Engine`；多世界用多场景 |
| 线程 | `tick` / `initialize` / `shutdown` 只在同一线程调用；写可从任意线程、下一次 tick 落地；读走快照，SDK 内部按场景串行化 |
| 写延迟 | 写入入队，下一次 `tick()` 落地；读立刻返回新值（读己之写） |
| 句柄 | 64 位；对象销毁后旧代理 `operator bool()` 为 false，操作返回 `StaleHandle` |

---

## 1. `Engine` —— 引擎入口

### 接口表

| 接口 | 作用 |
|---|---|
| `static Engine& instance()` | 取进程唯一的引擎实例（第一次调用即存在，未初始化时是惰性的） |
| `Status initialize(const EngineDesc& = {})` | 装配运行时；重复调用是幂等的 no-op |
| `void shutdown()` | 拆除运行时；实例保留但惰性 |
| `explicit operator bool()` | 是否处于已初始化状态 |
| `void tick(double dt)` | 推进一帧；`dt` 只是宿主的节奏提示 |
| `Status flush()` | 等待已入队的写入被 DAG 边界消费，**不推进帧**；超时返回 `Internal` |
| `Result<Scene> create_scene(const SceneDesc& = {})` | 新建场景 |
| `Status destroy_scene(Scene)` | 销毁场景 |
| `std::vector<Scene> scenes()` | 枚举当前所有场景 |

### 用法

```cpp
Engine& engine = Engine::instance();

EngineDesc desc{};
corona_engine_desc_default(&desc);      // 先默认（只写 header，不清字段）
desc.systems   = kSystemsScene;         // Geometry|Mechanics|Optics|Acoustics
desc.tick_rate = 120;

if (engine.initialize(desc) != Status::Ok) return 1;

if (!engine) { /* 未初始化 */ }

engine.tick(1.0 / 60.0);                // 推进一帧
engine.flush();                          // 等写入被边界消费（不推进帧）

auto scene_result = engine.create_scene();
if (!scene_result) return 1;
Scene scene = std::move(scene_result).value();

for (Scene s : engine.scenes()) { /* 枚举 */ }

engine.destroy_scene(scene);
engine.shutdown();                       // 退出前显式收尾
```

---


### `flush()` 到底做什么

SDK 的所有写操作都是**入队**：结构创建、场景成员、场景开关、环境参数、相机/变换命令都进各自的队列，
由 DAG 线程在**下一次 tick 边界**统一应用。`tick()` 会推进帧，但宿主有时只想"把我刚才写的东西落地"，
不想推进模拟时间——这就是 `flush()`。

| 项 | 行为 |
|---|---|
| 等待对象 | 结构、场景、力学结构、环境四条队列清空 |
| 相机/变换 | 由 Optics 在同一边界内 drain，队列清空即代表已消费 |
| 上限 | 100ms；超时返回 `Internal`（DAG 停了或卡住，而不是假装成功） |
| 无写入时 | 立即返回 `Ok`（一次空队列检查） |
| 不做什么 | 不推进帧、不改变 tick 计数、不产生新命令 |

```cpp
Engine& engine = Engine::instance();

// 一批写入：全部只是入队
scene.set_enabled(false);
scene.set_simulation_enabled(true);
a.set_transform({{1, 2, 3}, {0, 0, 0}, {1, 1, 1}});
b.set_visible(false);

// 确认"这些真的落地了"，但不推进模拟
const Status st = engine.flush();
if (st == Status::Internal) {
    // DAG 没有在 100ms 内消费队列：引擎被暂停或卡住
    std::fprintf(stderr, "flush timeout: the tick boundary is not advancing\n");
} else if (st == Status::ShuttingDown) {
    // 引擎未初始化或已 shutdown
}

// 此时队列已空、边界已运行过，读到的是引擎侧已提交的状态
assert(!scene.enabled());
assert(scene.simulation_enabled());
```

| 场景 | 用哪个 |
|---|---|
| 每帧主循环 | `tick(dt)` —— 本来就会应用命令 |
| 保存/序列化前，要确保状态已提交 | `flush()` |
| 截图/回读前（渲染线程读快照） | `flush()`，确保快照已按最新命令重建 |
| 想推进模拟 | `tick(dt)`；`flush()` 不推进 |

> `Scene::set_enabled(false)` 只是该场景不参与模拟/渲染，DAG 线程仍在跑，flush 正常返回。

## 2. `Scene` —— 场景

### 2.1 身份

| 接口 | 作用 |
|---|---|
| `explicit operator bool()` | 场景是否仍有效（销毁后为 false） |
| `std::string name()` | 名字（可用 `set_name` 修改） |
| `Status set_name(std::string_view)` | 重命名；纯 SDK 侧元数据，立即生效并 +1 revision |
| `std::uint64_t revision()` | 变更计数，每次写操作 +1，可用于增量刷新 |

```cpp
if (scene) { std::printf("%s rev=%llu\n", scene.name().c_str(), scene.revision()); }
```

### 2.2 Actor

| 接口 | 作用 |
|---|---|
| `Result<Actor> create_actor(const ActorDesc&)` | 创建 actor（可带模型、材质覆盖、力学参数） |
| `Status destroy_actor(Actor)` | 销毁；其子实体（profile/optics/geometry）一并回收 |
| `Actor actor(ActorId)` | 按句柄查；无效或已销毁返回空代理 |
| `Actor actor_by_guid(std::string_view)` | 按稳定 guid 查 |
| `std::vector<Actor> actors()` | 全量枚举存活 actor |
| `std::size_t actor_count()` | 存活数量 |

```cpp
ActorDesc ad{};
corona_actor_desc_default(&ad);
ad.name      = "box";
ad.transform.position = ktm::fvec3{1, 2, 3};

auto r = scene.create_actor(ad);
if (!r) return 1;
Actor box = std::move(r).value();

Actor found = scene.actor(box.id());
Actor same  = scene.actor_by_guid(box.guid());

for (Actor a : scene.actors()) { /* ... */ }
const std::size_t n = scene.actor_count();

scene.destroy_actor(box);
```

带模型的 actor：

```cpp
ActorDesc md{};
corona_actor_desc_default(&md);
md.name = "wolf";
md.geometry = GeometryDesc{};
corona_geometry_desc_default(&*md.geometry);   // 先默认
md.geometry->model = "assets/wolf.fbx";        // 再赋值（helper 只写 header）
auto wr = scene.create_actor(md);
```

### 2.3 相机

| 接口 | 作用 |
|---|---|
| `Result<Camera> create_camera(const CameraDesc&)` | 创建相机 |
| `Status destroy_camera(Camera)` | 销毁 |
| `Camera camera(CameraId)` | 按句柄查 |
| `std::size_t camera_count()` | 数量 |
| `std::vector<Camera> cameras()` | 枚举场景里的全部相机（含未设为 active 的） |
| `Status set_active_camera(Camera)` | 指定该场景用于渲染/查询的相机 |
| `Camera active_camera()` | 当前 active 相机（首个加入的自动选中） |

```cpp
CameraDesc cd{};
corona_camera_desc_default(&cd);
cd.pose.fov   = 60.0f;
cd.view.width = 1280; cd.view.height = 720;

auto cr = scene.create_camera(cd);
Camera cam = std::move(cr).value();

scene.set_active_camera(cam);
Camera active = scene.active_camera();

scene.destroy_camera(cam);
```

### 2.4 模型复用（异步导入）

| 接口 | 作用 |
|---|---|
| `Result<ModelId> import_model(std::string_view path, const GeometryDesc& = {})` | **异步**导入模型；立即返回句柄，后台解析 |
| `AssetState model_state(ModelId)` | 轮询进度：`Queued / Loading / Ready / Failed` |
| `Status release_model(ModelId)` | 释放句柄；最后一个引用归零时解除钉住 |

导入期间资源被 `pin`（不会被 LRU 逐出），所以使用期间 LOD 重建不会静默失败。`GeometryDesc::model_id` 非 0 时，`create_actor` 复用该句柄、**完全跳过导入**，直接从共享资源构建 GPU 网格。

```cpp
// 一次异步导入
auto mr = scene.import_model("assets/wolf.fbx");
if (!mr) return 1;
const ModelId wolf = mr.value();

// 轮询到就绪（不会阻塞主线程做解析）
while (scene.model_state(wolf) != AssetState::Ready &&
       scene.model_state(wolf) != AssetState::Failed) {
    engine.tick(1.0 / 120.0);
}

// 多个 actor 共享同一份模型
ActorDesc d{};
corona_actor_desc_default(&d);
d.geometry = GeometryDesc{};
corona_geometry_desc_default(&*d.geometry);
d.geometry->model_id = wolf.bits;      // 不再传路径

auto a1 = scene.create_actor(d);       // 模型未就绪时返回 Status::NotReady
d.transform.position = ktm::fvec3{-3, 0, 0};
auto a2 = scene.create_actor(d);

scene.release_model(wolf);             // 最后一个引用归零时 unpin
```

省掉的是**磁盘 IO、assimp 解析和 CPU 内存**；GPU 顶点/索引缓冲仍是每个 actor 一份（纹理通过 `SceneGpuTextureCache` 共享）。
### 2.5 环境

| 接口 | 作用 |
|---|---|
| `Status set_environment(const EnvironmentDesc&)` | 设置太阳/天空/重力/地面参数（首次调用时创建环境实体并绑定） |
| `EnvironmentState environment()` | 读回当前值（`EnvironmentState` = `EnvironmentDesc`） |

```cpp
EnvironmentDesc env{};
corona_environment_desc_default(&env);
env.sun_direction = ktm::fvec3{0.3f, -1.0f, 0.2f};
env.sun_intensity = 3.0f;
env.gravity       = ktm::fvec3{0.0f, -9.8f, 0.0f};
scene.set_environment(env);

const EnvironmentState now = scene.environment();
```

### 2.6 场景开关

| 接口 | 作用 |
|---|---|
| `Status set_enabled(bool)` / `bool enabled()` | 整场景启用/暂停（渲染与模拟一起） |
| `Status set_simulation_enabled(bool)` / `bool simulation_enabled()` | 只开关物理模拟，不影响渲染 |

```cpp
scene.set_enabled(false);              // 暂停
bool running = scene.enabled();        // 写后立刻可读

scene.set_simulation_enabled(true);    // 只跑物理
```

### 2.7 其它

| 接口 | 作用 |
|---|---|
| `Aabb bounds()` | 所有 actor 包围盒的并集 |
| `AssetSummary assets()` | 场景内 actor 的资产汇总：`ready` / `loading` / `failed` |
| `Result<SoundId> play_sound(const SoundDesc&)` | 播放音频；`SoundDesc::source` 非 0 时绑定到该 actor 做 3D 空间化 |
| `Status stop_sound(SoundId)` | 停止这一次播放（同资源多实例互不影响） |
| `std::uint32_t sound_count()` | 存活音频数量 |
| `Result<ScreenshotId> request_screenshot(const ScreenshotDesc&)` | 请求一次离屏截图；0 = 场景活动相机，异步完成 |
| `ScreenshotState screenshot_state(ScreenshotId)` | 轮询截图结果（`done/ok/status/path`） |

```cpp
const Aabb box = scene.bounds();

// 等整个场景加载完（loading == 0 且 failed == 0）
while (scene.assets().loading > 0) engine.tick(1.0 / 60.0);
if (scene.assets().failed > 0) { /* 有 actor 导入失败 */ }

SoundDesc sd{};
corona_sound_desc_default(&sd);
sd.path = "assets/bgm.ogg";
sd.loop = true;
auto bgm = scene.play_sound(sd);          // 非空间，全局播放

SoundDesc step{};
corona_sound_desc_default(&step);
step.path = "assets/footstep.wav";
step.source = actor.id();                 // 空间音频：跟随 actor 的位置
step.volume = 0.8f;
auto one = scene.play_sound(step);
// stop 按单次播放精确匹配
if (one) scene.stop_sound(one.value());
if (bgm) scene.stop_sound(bgm.value());
```

---

## 3. `Actor` —— 实体

| 接口 | 作用 |
|---|---|
| `explicit operator bool()` | 代理是否仍指向存活实体 |
| `ActorId id()` | 句柄 |
| `bool has_body()` | 是否拥有 MechanicsDevice；存档用它区分“无刚体”和默认刚体 |
| `std::string name()` | 名字（可用 `set_name` 修改） |
| `Status set_name(std::string_view)` | 重命名；纯 SDK 侧元数据 |
| `std::string guid()` | 稳定身份（未指定时 SDK 自动生成 `sdk-xxxx`） |
| `Transform transform()` | 位置/欧拉角（弧度）/缩放 |
| `Status set_transform(const Transform&)` | 写 TRS（一条命令整体提交） |
| `ktm::fmat4x4 matrix()` | 世界矩阵（含作者给定的线性基） |
| `Status set_matrix(const ktm::fmat4x4&)` | 写入含平移的仿射矩阵。动态接口 `actor.set_matrix(scene, actor, matrix)` 接收列主序的 16 个数，平移位于下标 12 至 14 |
| `bool visible()` / `Status set_visible(bool)` | 可见性 |
| `std::uint32_t material_count()` | 材质覆盖条数 |
| `MaterialState material(std::uint32_t index)` | 第 index 条的"覆盖优先、否则默认"值 |
| `std::vector<MaterialOverride> material_overrides()` | 原始覆盖列表 |
| `Status set_material_overrides(std::span<const MaterialOverride>)` | 写覆盖 |
| `Aabb bounds()` | 模型包围盒（异步导入就绪前为空） |
| `AssetState asset_state()` | `Queued / Loading / Ready / Failed` |
| `MechanicsState mechanics()` | 运行期刚体参数；没有刚体时返回默认值 |
| `Status set_mechanics(const MechanicsState&)` | 运行期改质量/恢复/阻尼/体类型/轴锁；没有刚体返回 `NotFound` |
| `Status move(const MoveInput&)` | 提交一步世界空间移动（需要活动相机、刚体与已加载网格；异步完成） |
| `MoveState move_state()` | 最近一步移动的完成结果（`valid`/`status`/`grounded`/`ceiling`/`collided`/位姿） |
| `Status set_foot_plant(bone, chain_length, damping, weight_decay)` | 为蒙皮模型注册脚踩地 IK 链（需唯一非根叶子骨骼） |
| `Status clear_foot_plant(bone)` | 移除该骨骼的 FootPlant 链 |

```cpp
Actor a = /* ... */;

Transform t = a.transform();
t.position = ktm::fvec3{4, 5, 6};
a.set_transform(t);

const ktm::fmat4x4 m = a.matrix();

a.set_visible(false);
const bool vis = a.visible();

MaterialOverride tint{};
tint.base_color = Color4{0.8f, 0.2f, 0.2f, 1.0f};
tint.roughness  = 0.35f;
MaterialOverride arr[]{tint};
a.set_material_overrides(arr);

for (std::uint32_t i = 0; i < a.material_count(); ++i) {
    const MaterialState ms = a.material(i);
}

const Aabb b = a.bounds();
const AssetState st = a.asset_state();   // 轮询到 Ready 或 Failed
```

### 3.1 动画

模型自身内嵌的骨骼动画片段。`AnimationState` 是只读快照；`play_animation` / `pause_animation`
把请求交给该 actor 的 `AnimationPlayer`，引擎在下一个 Mechanics tick 消费。

| 接口 | 作用 |
|---|---|
| `AnimationState animation_state()` | 片段列表、当前/目标片段、时间、暂停、加载状态 |
| `Status play_animation(std::string_view clip, float blend_seconds = 0.2f)` | 播放/切换；先按 `id` 匹配，再按唯一 `name` |
| `Status pause_animation(bool paused)` | 冻结/恢复时间（不影响物理与变换） |

```cpp
// 轮询到 Ready 后片段才可用；列表为空时 play 返回 NotReady。
const AnimationState st = a.animation_state();
if (!st.clips.empty()) {
    a.play_animation(st.clips[0].id, 0.3f);   // 带 0.3s 混合
}
a.pause_animation(true);                       // 冻结时间
const AnimationState paused = a.animation_state();
const double t = paused.time_seconds;          // 不再增长
```

`load_status` 取值：`none`（没有 player）、`loading`、`ready`、`error`（`load_error` 给出原因，
例如 `ACTOR_HAS_NO_SKELETON`）。未就绪时 `play_animation` 返回 `Status::NotReady`，未知片段返回
`Status::NotFound`。

---

## 4. `Camera` —— 相机

| 接口 | 作用 |
|---|---|
| `explicit operator bool()` | 代理是否仍有效 |
| `CameraId id()` | 句柄 |
| `Pose pose()` | 位置 / 朝向 / up / fov |
| `Status set_pose(const Pose&)` | 写姿态 |
| `View view()` | 视口开合与宽高 |
| `Status set_view(const View&)` | 写视口 |
| `Projection projection()` | 近/远裁剪面、是否镜像 |
| `Status set_projection(const Projection&)` | 写投影 |
| `VisionSettings vision()` | 当前渲染模式/降噪器/降噪开关（快照） |
| `Status set_vision(const VisionSettings&)` | 写渲染模式/降噪器/降噪开关（命令队列，下一 optics tick 生效） |
| `Status set_vision(const VisionSettings&, const std::string& restir_settings, const std::string& reblur_settings)` | 为当前相机传入 ReSTIR 和 REBLUR 的 JSON 对象字符串。空字符串保留原参数，`"{}"` 恢复对应算法的默认参数 |

动态接口 `camera.set_vision` 可在原有参数中选传 `restir_settings` 和 `reblur_settings` 两个对象。省略某一项会保留该项，传入空对象可恢复默认值。复现 CoronaTests 的 GI 配置时，分别传入配方中的 `GI_settings` 和 `reblur`。这两个参数只在运行时生效，`camera.vision` 仍返回渲染模式、降噪器和降噪开关。

```cpp
Pose p = cam.pose();
p.position = ktm::fvec3{0, 1, -5};
p.fov      = 55.0f;
cam.set_pose(p);

View v = cam.view();
v.width = 1920; v.height = 1080;
cam.set_view(v);

Projection pr = cam.projection();
pr.near_plane = 0.05f;
pr.far_plane  = 500.0f;
cam.set_projection(pr);
```

---

## 5. 类型与工具

### 句柄

```cpp
struct ActorId  { std::uint64_t bits; };
struct CameraId { std::uint64_t bits; };
struct SoundId  { std::uint64_t bits; };
struct ModelId  { std::uint64_t bits; };   // Scene::import_model 的句柄

make_handle(index, generation)   // 打包
handle_index(id) / handle_generation(id)
is_valid(id)                     // bits != 0
```

### 数学与数据

```cpp
EulerRadians { pitch, yaw, roll }        // 弧度
Color4       { r, g, b, a }
Transform    { position, rotation, scale }
Aabb         { min, max }
Pose         { position, forward, world_up, fov }
View         { open, width, height }
Projection   { near_plane, far_plane, mirrored }
VisionSettings { render_mode, denoiser, denoise }
```

### 描述结构（每个都以 `CoronaHeader{size, version}` 开头）

```cpp
EngineDesc      { header, systems, tick_rate }
SceneDesc       { header, name }
ActorDesc       { header, name, guid, transform, visible, geometry?, materials, mechanics? }
GeometryDesc    { header, model, import_flags, scale }
MechanicsDesc   { header, body, mass, restitution, damping, lock_linear, lock_angular }
MechanicsState  { body, mass, restitution, damping, lock_linear, lock_angular }
MoveInput       { velocity, dt, jump, turn, facing }
MoveState       { valid, status, position, normal, rotation, grounded, ceiling, collided }
CameraDesc      { header, pose, view, projection }
EnvironmentDesc { header, sun_direction, sun_intensity, sky_intensity,
                  gravity, floor_y, floor_restitution, fixed_dt }
SoundDesc       { header, path, loop, volume, source }
ScreenshotDesc  { header, path, camera, render_frames, warmup_frames, timings_path }
ScreenshotState { done, ok, status, path }
MaterialOverride{ name, index, base_color?, emissive?, metallic?, roughness?, ... }
MaterialState   { 同名字段 + 默认值 }
AssetSummary    { ready, loading, failed }        // Scene::assets()
```

### 默认值函数（8 个）

```cpp
corona_engine_desc_default(&desc);   // 只写 size/version，不清字段
```

### 状态

```cpp
enum class Status {
    Ok, InvalidArgument, WrongThread, StaleHandle, NotFound,
    Unsupported, IoError, OutOfMemory, ShuttingDown, Internal, NotReady
};
const char* to_string(Status);

template <class T> class Result {
    explicit operator bool();   // 是否 Ok
    Status status();
    T& value();
};
```

```cpp
auto r = scene.create_actor(desc);
if (!r) {
    std::fprintf(stderr, "create_actor: %s\n", to_string(r.status()));
    return 1;
}
Actor a = std::move(r).value();
```

---

## 6. 完整示例

`examples/sdk_scene/main.cpp` 是端到端用法：建引擎 → 场景 → actor（含模型导入轮询）→ 相机 → tick → 读回 → 销毁。

```
frame=5 position=(4.0, 5.0, 6.0) asset=ready actors=1 cameras=1
model import: loading
model import frame 19: ready
model bounds min=(-0.12, -0.28, -0.50) max=(0.12, 0.28, 0.50)
camera fov=45.0 near=0.10 far=1000.0
```
---

## 7. 线程模型

| 操作 | 允许的线程 | 阻塞上限 |
|---|---|---|
| `initialize` / `shutdown` | 创建引擎的那一个线程 | 初始化需几秒（GPU 设备、系统）；`shutdown` 与 `tick`/`pump_ui` 串行，不会在帧中途拆除 |
| `tick(dt)` | 任意单线程（并发调用被串行化）；不再泵 UI | 等一次 tick 边界（≤200ms）+ 补足 `dt`；降级装配（`CORONA_SYSTEMS_DAG=0`）没有共享边界，只配速、不等帧 |
| `pump_ui()` | **必须是 `initialize()` 的线程**（SDL/CEF 线程亲和）；无 UI 装配返回 `false` | 不阻塞（一帧 UI 消息循环） |
| `flush()` | 任意线程 | ≤100ms（超时返回 `Internal`） |
| 结构操作（create/destroy actor/camera/scene） | 任意线程 | 结构命令需要等待 DAG 边界结算（一帧左右）；SDK 自身的表由每场景互斥锁串行化 |
| `import_model` | 任意线程 | **不阻塞**（异步解析） |
| 写（set_transform / set_visible / set_pose / set_enabled / ...） | 任意线程 | 不阻塞（入队） |
| 读（transform / pose / asset_state / assets / ...） | 任意线程 | 不阻塞（快照 ⊕ pending；引擎侧不等待 DAG） |

规则：

1. `initialize` / `shutdown` / `pump_ui` 在同一个线程（UI 栈的线程亲和）；`tick` 与线程无关，
   可以从任意单线程驱动，并发的 `tick` 由引擎串行化——UI 泵不在 `tick` 里面；
2. 写可以从任意线程发起，但**落地**发生在下一次 tick 边界；
3. 读永远不会等待 DAG 线程，因此读到的可能是"刚写入但尚未落地"的值（读己之写）；
4. SDK 自己的句柄表（场景/actor/camera 记录）由**每场景一把递归互斥锁**保护：调用可以从任意
   线程并发发起，临界区只包短操作，绝不跨"等待 DAG 边界"的调用；写线程之间、写与读之间不会
   互相踩；
5. 不要跨线程销毁 `Engine`——它是进程级单例，退出前在主线程 `shutdown()`。


---

## 8. 错误处理

### 状态码

| `Status` | 含义 | 典型处置 |
|---|---|---|
| `Ok` | 成功 | —— |
| `InvalidArgument` | 参数非法（空路径、无效投影、空 desc 字段） | 修参数，不要重试 |
| `WrongThread` | 在非创建线程调用 `tick`/`shutdown` | 回到创建线程 |
| `StaleHandle` | 句柄指向的对象已销毁（generation 不匹配） | 丢弃该代理，重新查询 |
| `NotFound` | 按 id/guid 找不到（场景里没有这个对象） | 检查是否已销毁或从未创建 |
| `Unsupported` | 该能力在引擎侧尚未提供 | 降级或跳过 |
| `IoError` | 资源导入失败（文件不存在、格式不支持） | 检查路径与格式 |
| `OutOfMemory` | 分配失败 | 减小负载 |
| `ShuttingDown` | 引擎未初始化或已 `shutdown` | 先 `initialize`，或退出循环 |
| `Internal` | 引擎侧拒绝或未推进（结构命令未结算、flush 超时） | 检查 DAG 是否在跑；重试或报错 |
| `NotReady` | 依赖的异步资源还没就绪（如模型仍在导入） | 轮询 `model_state` / `assets` 后重试 |

### 两种错误风格

```cpp
// 返回 Status 的操作：忽略返回值等于吞掉错误
if (scene.set_active_camera(cam) != Status::Ok) { /* ... */ }

// 返回 Result<T> 的操作：值只在 Ok 时可取
auto r = scene.create_actor(desc);
if (!r) {
    if (r.status() == Status::NotReady) { /* 模型还在加载，稍后重试 */ }
    else std::fprintf(stderr, "create_actor: %s\n", to_string(r.status()));
}
```


### 常见错误的正确写法

```cpp
// 1. 代理失效：不要继续用，重新查询
if (!actor) {
    actor = scene.actor_by_guid(guid);      // 可能已被销毁
    if (!actor) return;                     // 真的没了
}

// 2. 模型未就绪：轮询而不是重试创建
if (r.status() == Status::NotReady) {
    while (scene.model_state(model) != AssetState::Ready) engine.tick(1.0 / 60.0);
    r = scene.create_actor(desc);           // 现在就绪了
}

// 3. flush 超时：说明 DAG 没在推进，不是写入失败
if (engine.flush() == Status::Internal) {
    // 引擎被暂停或卡住：不要假装保存成功
}
```


---

## 9. 生命周期与失效

| 对象 | 何时失效 | 失效后的行为 |
|---|---|---|
| `Engine` | `shutdown()` 后进入惰性状态 | `operator bool()` 为 false；`tick` 无操作；其它返回 `ShuttingDown` |
| `Scene` | `destroy_scene()` 或引擎 shutdown | `operator bool()` 为 false；操作返回 `ShuttingDown`/`NotFound` |
| `Actor` | `destroy_actor()` 或所属场景销毁 | `operator bool()` 为 false；操作返回 `StaleHandle` |
| `Camera` | `destroy_camera()` 或所属场景销毁 | 同上 |
| `SoundId` | `stop_sound()` 后 | 再次 `stop_sound` 返回 `NotFound` |
| `ModelId` | `release_model()` 且引用归零后 | 句柄失效；资源回到 LRU 管理 |

句柄带 generation：槽位被复用时旧句柄**不会**指向新对象，而是返回 `StaleHandle`。

```cpp
ActorId stale = actor.id();
scene.destroy_actor(actor);
Actor again = scene.actor(stale);      // 空代理
CHECK(!again);                          // 必须检查
```


---

## 10. 多场景

一个引擎里可以有任意多个场景，它们共享系统与 GPU 设备，但**数据互相独立**：

| 维度 | 独立？ |
|---|---|
| actor / camera / environment | ✅ 各场景独立 |
| 场景开关（enabled / simulation） | ✅ |
| active camera | ✅ |
| 资产汇总 `assets()` | ✅ |
| 系统集合与 tick 频率 | ❌ 引擎级共享 |

```cpp
auto a = std::move(engine.create_scene(desc_a)).value();
auto b = std::move(engine.create_scene(desc_b)).value();

// 两个世界各自加载、各自推进
a.set_enabled(true);
b.set_enabled(false);        // B 暂停，A 继续

// 切换"当前世界"：换 active camera / 开关，而不是重建引擎
engine.destroy_scene(b);
```

> 不要为第二个世界创建第二个引擎：`initialize` 二次调用不会新建运行时，`Engine::instance()` 永远是同一个。

---

## 11. 已知限制

| 限制 | 说明 |
|---|---|
| 一进程一引擎 | 服务与 GPU 栈都是进程级；多世界用多场景 |
| 二次 initialize 不支持 | `shutdown()` 后再 `initialize()` 会在 GPU 设备重建时崩溃（Vision/Horizon 静态状态） |
| GPU 网格不共享 | 复用 `ModelId` 省的是解析与 CPU 内存；顶点/索引缓冲仍每 actor 一份，纹理共享 |
| 名字是 SDK 元数据 | `set_name` 只改 SDK 记录，不影响引擎（引擎侧没有 name 字段） |
| `revision` 语义 | 计数的是 **SDK 写操作**，不是引擎状态变更 |
| 声音 | 非空间播放，没有音量通道（引擎侧未提供） |
| 场景 enabled | 只影响该场景参与模拟/渲染，不影响 DAG 线程本身 |

---

## 12. 常见任务

### 加载模型并等待就绪

```cpp
auto mr = scene.import_model("assets/wolf.fbx");
if (!mr) return;
const ModelId wolf = mr.value();
while (scene.model_state(wolf) != AssetState::Ready &&
       scene.model_state(wolf) != AssetState::Failed) {
    engine.tick(1.0 / 60.0);
}
```

### 用同一个模型建多个实例

```cpp
ActorDesc d{};
corona_actor_desc_default(&d);
d.geometry = GeometryDesc{};
corona_geometry_desc_default(&*d.geometry);
d.geometry->model_id = wolf.bits;

for (int i = 0; i < 10; ++i) {
    d.transform.position = ktm::fvec3{static_cast<float>(i) * 2.0f, 0, 0};
    scene.create_actor(d);
}
```

### 等整个场景加载完

```cpp
while (scene.assets().loading > 0) engine.tick(1.0 / 60.0);
if (scene.assets().failed > 0) { /* 有 actor 导入失败 */ }
```

### 切换视角

```cpp
scene.set_active_camera(second_camera);
engine.tick(0.0);      // 让命令落地
```

### 暂停 / 恢复

```cpp
scene.set_enabled(false);              // 冻结场景（渲染与模拟）
scene.set_simulation_enabled(false);   // 只停物理
```

### 保存前确认写入已落地

```cpp
a.set_transform(t);
scene.set_environment(env);
if (engine.flush() != Status::Ok) { /* 边界未推进，不要保存 */ }
save(scene);
```

---

## 13. 版本与兼容

- 每个描述结构以 `CoronaHeader{ size, version }` 开头，当前 `kStructVersion = 1`；
- `corona_*_desc_default()` **只写 header**，不清字段：C++ 里先 `Desc d{};` 再调用；C 里必须先 `= {0}`；
- 结构只增不改：新字段追加在尾部，读取方按 `header.size` 判断字段是否存在；
- 句柄宽度固定 64 位（index 32 + generation 32），跨版本稳定；
- 状态码只追加，不复用旧值。