# Corona Engine — Embedded Python runtime

`embedded_python` 是嵌入引擎进程的 Python 运行时。它只做三件事：

1. **宿主**：给 C++ 两个入口（`main.run` / `main.loop`），跑生命周期与看门狗；
2. **场景读写**：把进程级动态函数表（`scene.*` / `actor.*` / `camera.*` / `model.*`）包成
   Python 函数，供脚本与测试调用；
3. **存档库**：`scene.ini` 项目与外部场景（Mitsuba / PBRT）的解析、校验、原子写盘。

它**不再**是编辑器后端：没有 Web 服务、没有 JSON 信封、没有服务注册表。

## 入口

```python
import main

main.run()    # 初始化运行时，立即返回
main.loop()   # 在自己的线程上进入帧循环，直到宿主请求停止
```

C++ 只按名字解析这两个入口，别处不再有 C++ → Python 的调用（见
[python_api.cpp](../src/systems/script/python/python_api.cpp)）。

## 目录

| 路径 | 职责 |
|---|---|
| `main.py`、`host/bootstrap.py` | 两个入口与一次性初始化 |
| `host/lifecycle.py`、`host/loop.py` | 状态机、看门狗、帧循环 |
| `host/native.py` | 唯一的 C++ 边界：模块加载、`dynamic_call`、`should_stop` |
| `host/logging.py` | 把 Python 日志写进引擎日志（`send_log`） |
| `sdk/` | `dynamic_call` 的 1:1 薄封装，无状态、不缓存 |
| `archive/` | 纯数据层：解析、校验、写盘、外部场景导入 |
| `tests/` | 59 个用例（archive + sdk + host），其中 2 个需要外部资产、默认 skip |

## 边界

- **Python 不推进帧**：`tick()` / `pump_ui()` 都由宿主线程调用；Python 的写入入队，由 DAG 边界
  落地，Python 只读已发布快照。
- **只有一份 schema**：`sdk/` 只按名字调已注册的动态函数，不复制参数形状；桥那一侧
  （`src/sdk_bridge`）是唯一 owner。
- **端到端验证**：`sdk/` 与 C++ 动态函数表除了静态名字守卫，还有
  [tests/sdk/test_python_sdk_smoke.cpp](../tests/sdk/test_python_sdk_smoke.cpp) 跑真实引擎 +
  嵌入式 CPython，用 `sdk.*` 建场景/建 Actor 并回读。
- **archive 不依赖原生模块**：`archive/` 不 import `host/` 或 `sdk/`，可单独测试。

## 文档

- [ARCHITECTURE.md](ARCHITECTURE.md)：层次、依赖方向、生命周期。
- [API_OWNERSHIP.md](API_OWNERSHIP.md)：两个 Python 面的 owner 与规则。
- [config/BOUNDARY.md](config/BOUNDARY.md)：路径与运行时配置边界。
- [host/BOUNDARY.md](host/BOUNDARY.md)：宿主机制与原生边界。
- [../docs/interface-contract.md](../docs/interface-contract.md)：跨层契约快照。

## 历史

`api/`、`backend/`、`CoronaCore`、`CoronaPlugin`、`utils/`、`scripts/`、`script_runtime/`、
`plugins/` 与 `runtime/` 已删除；Web → Python 的桥（dispatcher、服务队列、`WebBridgeService`）
随 Web 面一起删除，不提供兼容层。新增代码不得重新引入这些路径或名字。
