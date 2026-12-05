# 场景 SDK

一个进程级的引擎入口 + 若干场景。对外只有四个类（`Engine` / `Scene` / `Actor` / `Camera`），
其余都是值类型。完整的接口参考在仓库的 `docs/sdk-api-reference.md`；这一页只讲怎么开始。

## 最小程序

```cpp
#include <corona/sdk/corona_sdk.h>

using namespace Corona::Sdk;

int main() {
    EngineDesc desc{};
    corona_engine_desc_default(&desc);       // 先默认：helper 只写 size/version，不清字段
    desc.systems   = kSystemsScene;          // Geometry|Mechanics|Optics|Acoustics
    desc.tick_rate = 120;

    Engine& engine = Engine::instance();
    if (engine.initialize(desc) != Status::Ok) return 1;

    auto scene_result = engine.create_scene();
    if (!scene_result) return 1;
    Scene scene = std::move(scene_result).value();

    while (!engine.should_exit()) {
        engine.tick(1.0 / 60.0);
    }

    engine.shutdown();
}
```

## 约定

| 事项 | 规则 |
|---|---|
| 引擎数量 | 一进程一个；多世界用**多场景** |
| 线程 | `initialize` / `shutdown` / `pump_ui` 在同一线程（UI 栈线程亲和）；`tick` 与线程无关，可从任意单线程驱动；写在下一次 tick 落地；读走快照 + 每场景一把锁 |
| 写入落地 | 写入入队，下一次 `tick()` 生效；读立刻返回新值（读己之写） |
| 句柄 | 64 位（index + generation）；对象销毁后旧代理 `operator bool()` 为 false |
| 头文件 | 只依赖 `<ktm/ktm.h>`，不暴露引擎/entt/SDL/CEF 头 |

## 加载模型

```cpp
// 异步：句柄立刻可用，后台解析
auto mr = scene.import_model("assets/wolf.fbx");
if (!mr) return 1;
const ModelId wolf = mr.value();

while (scene.model_state(wolf) != AssetState::Ready) engine.tick(1.0 / 60.0);

ActorDesc d{};
corona_actor_desc_default(&d);
d.geometry = GeometryDesc{};
corona_geometry_desc_default(&*d.geometry);
d.geometry->model_id = wolf.bits;     // 复用同一份资源建立多个实例
scene.create_actor(d);
```

## 链接

- 目标名 `corona::sdk`，只带 `<ktm/ktm.h>` 这一个第三方依赖。
- **共享形态（推荐）**：`corona_sdk.dll` 内含场景运行时（kernel/resource/ECS/Mechanics/
  Geometry/Optics/Acoustics），不含 UI、Script、CEF、Python。安装包提供 `bin/` 下的
  DLL 全套、`lib/corona_sdk.lib` 与 CMake 配置；消费者 `find_package(corona-sdk)` 后把
  `corona-sdk_RUNTIME_DLLS`（以及 `bin/` 里的同级 DLL）复制到可执行文件旁边即可。
- **完整宿主（app、带 UI/Script/Network）**：链接静态目标 `corona::sdk_full`，它与
  `CORONA_SDK_SHARED` 无关、始终装配完整运行时。场景专用 DLL 不提供服务给需要 UI 的宿主。
- **安装组件**：`corona-sdk` 是运行包（约 230MB，不含 PDB、不含 CEF/Python、不含
  Vision 路径追踪插件与 slang-llvm）；`corona-sdk-symbols` 单独发布 `corona_sdk.pdb`。

## 文档

| 文档 | 内容 |
|---|---|
| `docs/sdk-api-reference.md` | 全部接口、语义、错误处理、线程模型、常见任务 |
| `examples/sdk_scene/` | 可直接运行的示例（含模型导入生命周期） |
