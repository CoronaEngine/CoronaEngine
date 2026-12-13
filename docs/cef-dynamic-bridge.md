# CEF 动态接口注入

把 C++ 能力暴露给页面，不需要为每个函数手写 V8 绑定：在运行时描述"函数名 + 参数规则 + 回调"，
CEF 层在页面上下文创建时把它们挂成 `window.coronaNative.<name>`，也可以在页面运行期间增删。

## 架构

```
宿主 / 插件                       任意线程
   │ register_dynamic_function(DynamicFuncDesc)
   ▼
DynamicFunctionRegistry           全局注册表（互斥锁）
   │
   ▼                                    renderer 线程
DynamicV8Handler                 按 ParamSpec 运行时校验 + 补默认值 + 调回调
   │
   ▼
window.coronaNative.<name>        页面可见
```

CEF 侧只有一个通用 handler（`src/systems/ui/cef/dynamic_bridge.cpp`），不随接口数量增长。

## 注册函数

```cpp
#include <systems/ui/cef/dynamic_bridge.h>

using namespace Corona::Systems::UI;

DynamicFuncDesc desc;
desc.name = "log";
desc.params = {
    param<std::string>("message"),          // 必填
    param<int>("level", 1),                 // 可选，默认 1
};
desc.callback = [](const DynamicArgs& args) -> DynamicValue {
    // args 已按 params 校验并补齐默认值
    return true;
};
register_dynamic_function(std::move(desc));
```

`param<T>()` 把"C++ 类型 → 运行时描述"收敛到一处：

| `T` | `ValType` |
|---|---|
| `bool` | `Bool` |
| 整型（`int` / `int64_t` / `uint32_t` …） | `Int` |
| 浮点（`float` / `double`） | `Double` |
| 字符串（`std::string` / `const char*` / `string_view`） | `String` |
| `JsonText`、结构体、容器 | `Json` |

将来接反射时，改的是 `value_type_of<T>()` 的实现，注册点不用动。

页面里：

```js
window.coronaNative.log("hello");          // level 缺省为 1
window.coronaNative.log("hello", 3);
window.coronaNative.__functions();          // "log,ping" —— 当前注入列表
```

## 运行时控制注入

- **数量**：注册表有多少条，页面上就有多少个函数；注册/注销随时进行。
- **参数规则**：`ParamSpec` 在运行时决定（类型、可选、默认值、是否变长），不涉及模板。
- **热注入**：页面已加载后修改注册表，调用 `refresh_dynamic_functions()` 同步到所有上下文；
  新增函数挂上、注销函数摘掉。内部投递到 renderer 线程执行，任意线程可调用。

## 值映射

| `DynamicValue` | JS |
|---|---|
| `std::monostate` | `undefined` |
| `bool` | `boolean` |
| `std::int64_t` | `number`（超出 int32 用 double） |
| `double` | `number` |
| `std::string` | `string` |
| `JsonText` | `object` / `array`（经 `JSON.parse` / `JSON.stringify` 互转） |

`Json` 参数只接受对象/数组；传字符串会报类型错误。返回值里的 `JsonText` 会被解析成真正的对象。

## SDK 类型的 JSON 约定

结构化参数用下表约定（字段名与 SDK 结构体一致；`header` 字段**不出现**，SDK 的
`corona_*_desc_default()` 负责填）。

| 类型 | JSON |
|---|---|
| `ktm::fvec3` | `[x, y, z]` |
| `Color4` | `[r, g, b, a]` |
| `EulerRadians` | `{"pitch":0,"yaw":0,"roll":0}`（弧度） |
| `Transform` | `{"position":[…],"rotation":{…},"scale":[…]}` |
| `GeometryDesc` | `{"model":"a.fbx","model_id":0,"import_flags":0,"scale":1}`，都可省略 |
| `MechanicsDesc` | `{"body":"dynamic\|static\|phantom","mass":1,"restitution":0.8,"damping":0.99,"lock_linear":[false,false,false],"lock_angular":[false,false,false]}` |
| `MaterialOverride` | `{"name":"*","index":0,"base_color":[…],"emissive":[…],"metallic":0.0,"roughness":0.5,…}`，缺省字段 = 继承模型 |
| `ActorDesc` | `{"name":"box","guid":"","transform":{…},"visible":true,"geometry":{…}?,"mechanics":{…}?,"materials":[…]}` |
| `Pose` | `{"position":[…],"forward":[…],"world_up":[…],"fov":45}` |
| `View` | `{"open":false,"width":960,"height":540}` |
| `Projection` | `{"near_plane":0.1,"far_plane":1000,"mirrored":false}` |
| `EnvironmentDesc` | `{"sun_direction":[…],"sun_intensity":10,"sky_intensity":20,"gravity":[…],"floor_y":0,"floor_restitution":0.6,"fixed_dt":0.0167}` |

约定要点：

1. **可省略的字段保持默认值**：适配层用 `from_json` 只覆盖出现的键；
2. **嵌套可选**（`geometry`、`mechanics`）用 `null` 或省略表示"没有该组件"；
3. **句柄**（`model_id`、`sceneId`、`actorId`）在 JSON 里一律用数字；
4. **单位**：角度是弧度，长度与位置是米（与 SDK 一致）。

## 线程模型

本工程的 CEF 是**单进程 + 主线程消息循环**（`cef_app.cpp` 的 `single-process` 开关 +
`multi_threaded_message_loop = false`），消息循环由 `UiSystem::update()` 驱动，因此：

- `OnContextCreated` 与函数回调都跑在**引擎主线程**；
- 回调里可以直接调引擎/SDK（写接口入队，读接口不阻塞）；
- 不要从回调里做长阻塞操作（会拖住整帧）。

如果将来改成多进程 CEF，这一层需要换成消息路由（`CefMessageRouter`），但注册表与
`ParamSpec` 校验逻辑可以原样复用。

## 自测

`DynamicValueTests` 覆盖参数校验、默认值补全、类型不匹配、变长参数、`Any`、`Json` 与
`param<T>()` 的映射和注册表语义（不依赖 CEF）。`CefAppTests` 断言 app 会安装
render-process handler。

## 场景 SDK 接口（`Corona::Sdk::Bridge::install()`）

宿主在 `engine.initialize()` 之前调用一次即可，页面加载时全部注入到 `window.coronaNative`。

```js
const scene = await coronaNative["scene.create"]("main");
await coronaNative["actor.create"](scene, {
  name: "box",
  transform: { position: [0, 1, 0] },
  geometry: { model: "assets/cube.fbx" },
});
```

| 分组 | 方法 | 参数 → 返回 |
|---|---|---|
| engine | `engine.info` | `()` → `{version, initialized, should_exit}` |
| | `engine.exit` | `()` → `undefined` |
| | `engine.flush` | `()` → `undefined`；等未结算的写入落地（保存前必须） |
| editor | `editor.signal` | `(name, payloadJson)` → `id`；0 表示信箱满 |
| | `editor.results` | `()` → `[{id, ok, json}]`；取走已结算的结果 |
| scene | `scene.list` | `()` → `[{id,name,enabled,simulation}]` |
| | `scene.create` | `(name?)` → `id` |
| | `scene.destroy` | `(scene)` → `undefined` |
| | `scene.info` | `(scene)` → `{id,name,enabled,simulation,assets,bounds,actors,cameras,active_camera}` |
| | `scene.set_name` | `(scene, name)` |
| | `scene.set_enabled` | `(scene, bool)` |
| | `scene.set_simulation_enabled` | `(scene, bool)` |
| | `scene.assets` | `(scene)` → `{ready,loading,failed}` |
| | `scene.set_environment` | `(scene, env)` |
| | `scene.environment` | `(scene)` → `env` |
| | `scene.play_sound` | `(scene, {path, volume?, loop?, source?})` → sound id；`source` 是 actor id（空间音频） |
| | `scene.stop_sound` | `(scene, sound)` |
| | `scene.sound_count` | `(scene)` → `n` |
| | `scene.request_screenshot` | `(scene, {path, camera?, render_frames?, warmup_frames?, timings_path?})` → screenshot id |
| | `scene.screenshot_state` | `(scene, screenshot)` → `{done, ok, status, path}` |
| actor | `actor.list` | `(scene)` → `[{id,guid,name,visible,asset,transform}]` |
| | `actor.create` | `(scene, desc)` → `id` |
| | `actor.destroy` | `(scene, actor)` |
| | `actor.info` | `(scene, actor)` → `{…,bounds,materials,has_body}` |
| | `actor.set_transform` / `actor.transform` | `(scene, actor[, transform])` |
| | `actor.set_visible` / `actor.set_name` | `(scene, actor, value)` |
| | `actor.set_materials` | `(scene, actor, [material…])` |
| | `actor.bounds` / `actor.asset_state` | `(scene, actor)` |
| | `actor.mechanics` | `(scene, actor)` → `{body,mass,restitution,damping,lock_linear,lock_angular}` |
| | `actor.set_mechanics` | `(scene, actor, state)` |
| | `actor.move` | `(scene, actor, {velocity:[x,y,z], dt?, jump?, turn?, facing?})` |
| | `actor.move_state` | `(scene, actor)` → `{valid,status,grounded,ceiling,collided,position,normal,rotation}` |
| | `actor.set_foot_plant` | `(scene, actor, bone, chain_length?, damping?, weight_decay?)` |
| | `actor.clear_foot_plant` | `(scene, actor, bone)` |
| | `actor.animation_state` | `(scene, actor)` → `{clips,current_clip,target_clip,time_seconds,transition_weight,paused,load_status,load_error}` |
| | `actor.play_animation` | `(scene, actor, clip[, blend_seconds=0.2])` |
| | `actor.pause_animation` | `(scene, actor, paused)` |
| camera | `camera.list` | `(scene)` → `[{id,active,pose,view,projection}]`，返回场景里的**全部**相机 |
| | `camera.create` | `(scene, desc?)` → `id` |
| | `camera.destroy` / `camera.info` | `(scene, camera)` |
| | `camera.set_pose` / `set_view` / `set_projection` | `(scene, camera, value)` |
| | `camera.vision` | `(scene, camera)` → `{render_mode,denoiser,denoise}` |
| | `camera.set_vision` | `(scene, camera, {render_mode?,denoiser?,denoise?})` |
| | `camera.set_active` | `(scene, camera)` |
| model | `model.import` | `(scene, path, desc?)` → `id` |
| | `model.state` | `(scene, model)` → `"queued"｜"loading"｜"ready"｜"failed"` |
| | `model.release` | `(scene, model)` |

约定：

- 句柄都是 `number`；返回的对象直接可用（V8 侧已 `JSON.parse`）；
- 失败抛异常，异常文本是 `SDK 调用: 状态名`（例如 `create_actor: NotReady`）；
- `model.import` 异步，用 `model.state` 轮询，`ready` 之后才能 `actor.create({geometry:{model_id}})`；
- `actor.create` 的 `desc` 字段见上一节的 JSON 约定表。
## Python（nanobind）

同一份注册表（`src/dynamic_binding/dynamic_binding.h`）也服务嵌入的 Python。`CoronaEngine` 是
`PyImport_AppendInittab` 注册的内建模块，模块初始化时生成三种入口：

| Python 面 | 作用 |
|---|---|
| `CoronaEngine.<group>.<method>(...)` | 注册名按 `.` 拆出的命名空间（`scene` / `actor` / `camera` / `model` / `engine`），编辑器脚本直接用 |
| `CoronaEngine.dynamic_call(name, *args)` | 按名字调用任意已注册函数（含带点的名字） |
| `CoronaEngine.dynamic_functions()` | 当前注册的全部名字 |

```python
import CoronaEngine as ce

ce.dynamic_functions()                        # ['engine.info', 'scene.create', ...]
scene = ce.scene.create("main")               # 注册表生成的命名空间
ce.actor.create(scene, {"name": "box"})
info = ce.dynamic_call("engine.info")         # 原始入口：按注册名调用
```

命名空间是 `types.SimpleNamespace` 对象，只能属性访问（`from CoronaEngine import scene` 可以，
`import CoronaEngine.scene` 不行）；没有点的名字（如 `ping`）直接挂成模块属性。命名空间在首次
`import CoronaEngine` 时按当时的注册表生成；`refresh_dynamic_bindings()` 可以重跑并删除已消失
的组，但 C++ 侧目前只在模块初始化时调用一次。

约定与 CEF 侧一致：

- 参数校验、默认值、变长规则由同一套 `ParamSpec` 执行；
- `None` 视为缺省；`dict`/`list` 以 JSON 承载；其它不支持的类型报错；
- 直接调用命名空间得到原生异常：参数/名字不合法是 `ValueError`，SDK 状态失败是
  `RuntimeError`。需要带错误码的 `BridgeError` 时走 `embedded_python/bridge.py` 的
  `call(name, *args)`（MCP 工具就是这样），它把其它异常包成
  `BridgeError("SERVICE_FAILED", ...)`，模块缺失时抛 `BridgeError("NATIVE_UNAVAILABLE")`。

分层：核心（`corona_dynamic_binding`）不依赖 CEF 也不依赖 Python；CEF 与 Python 各自只有一层
注入代码。

## 端到端冒烟

`tests/examples/bridge_smoke` 同时启动引擎与 CEF：页面脚本通过 `coronaNative` 建场景、建 actor、
读回信息，结果从控制台回传。

```
build/.../tests/examples/bridge_smoke/RelWithDebInfo/bridge_smoke.exe
```

输出：

```
--- page console ---
INFO:box|1,2,3
SCENES:1
ASSETS:{"failed":0,"loading":0,"ready":1}
bridge smoke: all checks passed
```

不进 ctest：它要启动 CEF 和引擎，耗时以秒计，适合手动或发布前跑。

注意：经桥接层创建对象后，**第一次读资产状态前至少要 tick 一帧**——结构命令需要 DAG 结算。
`bridge_smoke` 的查询跑了若干帧才拿到位姿与资产汇总。
## 模型句柄

`model.import` 返回的是**桥接层的句柄**（小整数），不是引擎的 64 位 `ModelId`。
`actor.create` 里的 `geometry.model_id` 必须传这个句柄——桥接层会在内部把它回译成引擎句柄。

```js
const model = coronaNative['model.import'](scene, 'assets/wolf/fbx/Wolf.fbx');
// …等 model.state === 'ready'
coronaNative['actor.create'](scene, { name: 'wolf', geometry: { model_id: model } });
```

传错的句柄会抛 `unknown model N in scene M`，不再影响进程。

## 错误传播

桥接回调抛出的 C++ 异常会转换成 **JS 异常**（`throw`），前端 `try/catch` 可以捕获。
这一点是必须的：异常若逃出 V8 handler，Chromium 会以 fail-fast 结束整个进程（表现为无日志闪退）。
