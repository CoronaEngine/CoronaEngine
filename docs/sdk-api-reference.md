# 场景 SDK 接口参考

面向使用者的完整清单：每个公开接口的作用 + 用法示例。
对应头文件：`include/corona/sdk/{engine,scene,actor,camera,types,status}.h`。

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
| 线程 | `tick` / `initialize` / `shutdown` 只在同一线程调用；写可从任意线程；读任意线程不阻塞 |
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
### 2.2b 模型复用（异步导入）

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
while (scene.model_state(wolf) == AssetState::Loading ||
       scene.model_state(wolf) == AssetState::Queued) {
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

| `Result<Camera> create_camera(const CameraDesc&)` | 创建相机 |
| `Status destroy_camera(Camera)` | 销毁 |
| `Camera camera(CameraId)` | 按句柄查 |
| `std::size_t camera_count()` | 数量 |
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

### 2.4 环境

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

### 2.5 场景开关

| 接口 | 作用 |
|---|---|
| `Status set_enabled(bool)` / `bool enabled()` | 整场景启用/暂停（渲染与模拟一起） |
| `Status set_simulation_enabled(bool)` / `bool simulation_enabled()` | 只开关物理模拟，不影响渲染 |

```cpp
scene.set_enabled(false);              // 暂停
bool running = scene.enabled();        // 写后立刻可读

scene.set_simulation_enabled(true);    // 只跑物理
```

### 2.6 其它

| 接口 | 作用 |
|---|---|
| `Aabb bounds()` | 所有 actor 包围盒的并集 |
| `AssetSummary assets()` | 场景内 actor 的资产汇总：`ready` / `loading` / `failed` |
| `Result<SoundId> play_sound(const SoundDesc&)` | 播放一段非空间音频 |
| `Status stop_sound(SoundId)` | 停止 |
| `std::uint32_t sound_count()` | 存活音频数量 |

```cpp
const Aabb box = scene.bounds();

// 等整个场景加载完（loading == 0 且 failed == 0）
while (scene.assets().loading > 0) engine.tick(1.0 / 60.0);
if (scene.assets().failed > 0) { /* 有 actor 导入失败 */ }

SoundDesc sd{};
corona_sound_desc_default(&sd);
sd.path = "assets/bgm.ogg";
sd.loop = true;
auto sr = scene.play_sound(sd);
if (sr) {
    SoundId id = sr.value();
    scene.stop_sound(id);
}
```

---

## 3. `Actor` —— 实体

| 接口 | 作用 |
|---|---|
| `explicit operator bool()` | 代理是否仍指向存活实体 |
| `ActorId id()` | 句柄 |
| `std::string name()` | 名字（可用 `set_name` 修改） |
| `Status set_name(std::string_view)` | 重命名；纯 SDK 侧元数据 |
| `std::string guid()` | 稳定身份（未指定时 SDK 自动生成 `sdk-xxxx`） |
| `Transform transform()` | 位置/欧拉角（弧度）/缩放 |
| `Status set_transform(const Transform&)` | 写 TRS（一条命令整体提交） |
| `ktm::fmat4x4 matrix()` | 世界矩阵（含作者给定的线性基） |
| `Status set_matrix(const ktm::fmat4x4&)` | 直接写矩阵 |
| `bool visible()` / `Status set_visible(bool)` | 可见性 |
| `std::uint32_t material_count()` | 材质覆盖条数 |
| `MaterialState material(std::uint32_t index)` | 第 index 条的"覆盖优先、否则默认"值 |
| `std::vector<MaterialOverride> material_overrides()` | 原始覆盖列表 |
| `Status set_material_overrides(std::span<const MaterialOverride>)` | 写覆盖 |
| `Aabb bounds()` | 模型包围盒（异步导入就绪前为空） |
| `AssetState asset_state()` | `Queued / Loading / Ready / Failed` |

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
```

### 描述结构（每个都以 `CoronaHeader{size, version}` 开头）

```cpp
EngineDesc      { header, systems, tick_rate }
SceneDesc       { header, name }
ActorDesc       { header, name, guid, transform, visible, geometry?, materials, mechanics? }
GeometryDesc    { header, model, import_flags, scale }
MechanicsDesc   { header, body_type, mass, friction, restitution }
CameraDesc      { header, pose, view, projection }
EnvironmentDesc { header, sun_direction, sun_intensity, sky_intensity,
                  gravity, floor_y, floor_restitution, fixed_dt }
SoundDesc       { header, path, loop, volume }
MaterialOverride{ name, index, base_color?, emissive?, metallic?, roughness?, ... }
MaterialState   { 同名字段 + 默认值 }
```

### 默认值函数（8 个）

```cpp
corona_engine_desc_default(&desc);   // 只写 size/version，不清字段
```

### 状态

```cpp
enum class Status {
    Ok, InvalidArgument, WrongThread, StaleHandle, NotFound,
    Unsupported, IoError, OutOfMemory, ShuttingDown, Internal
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