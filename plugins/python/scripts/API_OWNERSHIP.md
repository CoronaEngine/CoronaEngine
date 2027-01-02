# 接口注册与使用范围

引擎接口在 [SDK 反射注册处](../../../src/reflection/scene/registration.cpp) 声明。
[Python 绑定](../src/python/reflection_bindings.py) 把 SDK 方法、属性、参数名、默认值和元数据发布到 `CoronaEngine`。
[InterfaceRegistry](shared/interface_registry.py) 读取这些描述，并将各调用方的 Python 扩展合并到同一份视图。同名冲突会报错。

| 调用方 | 生成规则 | Python 扩展 |
|---|---|---|
| 蓝图和代码生成 | 读取标量属性、写入可写属性、调用标量参数的普通无返回值方法 | [blueprint/catalog.py](blueprint/catalog.py) 声明事件、流程、表达式和旧图适配器 |
| MCP | 读取标量属性，调用声明了编辑范围的标量参数无返回值方法 | [mcp_server/tools.py](mcp_server/tools.py) 用 `@_tool` 注册服务，用 `@_tool(member="Actor.visible")` 绑定特定 SDK 适配器 |

## UI 控件与 MCP 编辑

[ui/catalog.py](ui/catalog.py) 是 UI 控件定义的来源。每个控件的 `defaults` 提供必填字段和初始值，`id` 在创建时生成，`optional` 列出可选字段。样式定义描述输入类型、范围、选项和 CSS 单位。编辑器随 `ui.load` 接收目录，MCP 用 `ui_get_schema` 获取相同内容。文档校验和 HTML 生成共用 [ui/codegen.py](ui/codegen.py)。

1. 调用 `ui_get_schema` 和 `ui_load`。编辑前使用 `edit_begin` 申请 `domain="ui"`、`target={"documentId":"ui"}`，随后重新读取 `ui_load`。
2. 给写工具传入当前 `session`、`revision` 和 `lease_ids`。每次成功保存后使用返回的新 `revision`。保留 `transactionId` 和可能返回的私有 `historyKey` 以便撤销。
3. 调用 `ui_create_widget` 时传入 `widget_type` 和可选的 `properties`。首次创建自动生成 HUD，多界面文档必须指定 `screen_id`。返回的 `widget_id` 可用于修改和删除。
4. `ui_update_widget` 的 `changes` 只需包含改动的字段。例如 `{"rect":{"x":80},"style":{"fontSize":28},"bindSlot":null}` 移动文本、调整字号并取消槽位绑定。控件 ID 和类型保持不变。`ui_delete_widget` 根据 ID 删除一个控件。
5. `ui_render` 返回带模拟桥接的预览 HTML，可传入未保存的 `document`，省略时预览当前文档。多项改动需要一起撤销时，用 `ui_save` 提交整份文档，或用 `document_commit` 合并跨文档改动。
6. 遇到版本冲突或 `saved=false` 时停止写入并检查最新文档及页面。结束时调用 `edit_finish` 释放租约。

## 新增引擎命令

例如动画播放在 C++ 注册一次即可。

```cpp
.reflect<&ActorEntry::play_animation>().meta("mcp_scope", "animation")
    .param("clip").param("blend_seconds", 0.2)
```

蓝图保留原有的 `play_animation` 节点 ID。MCP 生成 `actor_play_animation`，接收 `scene`、`actor`、`clip`、`blend_seconds` 和可选的 `lease_id`。蓝图用 GUID 查找对象，MCP 使用当前场景的对象 ID。

- `blueprint` 和 `mcp` 分别控制两个入口的可见性。缺省时沿用 `editor`，未标记的成员默认公开。MCP 排除绑定到特定线程的方法。
- 自动生成的 MCP 写工具需要 `mcp_scope`。Actor 使用属性名（例如 `animation`、`footPlant`），Camera 使用 `camera`，Scene 使用 `audio`、`assets`、`environment` 或 `scene`。选择的范围必须覆盖实际改动。命令经租约检查并记录操作日志，返回 `queued`。需要撤销或跨对象事务时，使用显式适配器。
- 复杂结构体、对象返回值和全局函数由适配器处理。新建 Python 服务时只需在工具函数上加装饰器，FastMCP 根据签名和文档生成 Schema。
- MCP 每次启动时构建工具快照。更改 C++ 后重新构建并启动引擎。可用 `tools/list` 查询当前工具，调用 `blueprint_catalog` 获取当前蓝图节点和端口。蓝图预览和保存按请求读取注册表。
- 注册表只保存接口描述。场景状态以引擎为准，宿主支持函数通过 `host/native.py` 访问。播放器可独立加载蓝图目录，无需导入 FastMCP。

[蓝图节点扩展](../../../docs/blueprint-nodes.md) 说明了端口和代码生成的具体规则。

## 历史

`backend`、`CoronaCore`、`CoronaPlugin`、`utils`、`scripts`、`script_runtime/`、`api/`、
`plugins/`、`runtime/registry.py`、`runtime/editor_host.py` 的 `WebBridgeService` 与
dispatcher，以及 JSON manifest 均已删除，不提供兼容层。
