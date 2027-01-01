# 蓝图节点与代码生成

编辑器打开蓝图时先请求 `blueprint.catalog`，收到完整目录后才读取图。目录返回 `start` 和 `nodes`。节点的 `source` 标明来源，`engine` 节点还带有反射成员名 `member`。图文件只保存节点类型、字段、位置和连线。预览与保存都由 Python 从当前目录解析类型并生成代码，图中附带的调用信息不会生效。

## 加入引擎能力

`plugins/python/scripts/blueprint/catalog.py` 的 `build_catalog` 遍历 `Actor`、`Camera` 和 `Scene` 的反射成员。标为 `editor=false` 的成员以及销毁当前场景的操作不进入目录。

- 标量属性生成读取节点，可写属性还生成设置节点。只读属性没有设置端口。
- 只接收数值、文本或布尔值且返回 `void` 的普通方法自动生成动作。例如 `Actor.set_foot_plant` 对应 `sdk.Actor.set_foot_plant`，参数名决定 `arg_` 前缀的输入端口，参数默认值来自反射签名。
- 对象与结构体参数需要显式适配。参考 `SDK_ADAPTERS`、`_COMPOUND` 和 `blueprint/codegen.py` 中的 `create_actor`。已有节点保留旧图的类型和端口 ID。更改反射签名时同时检查旧图兼容性。

## 加入 Python 节点

在 `PYTHON_NODES` 中声明类型、分类、字段与端口。纯数据节点在 `_Generator.output_expr` 中生成表达式，动作在 `emit_action` 中生成语句。使用 `read` 读取输入，以便同时支持连线和默认值。新增事件还需要运行时在对应时机分发事件。

前端只负责目录校验、展示和图编辑。没有宿主的浏览器预览使用 Vite 启动时由 Python 导出的非引擎节点。前端测试用 `tests/embedded_python/blueprint_sdk.py` 提供反射替身，真实 SDK 兼容性由 `SdkProjectServiceTests` 检查。
