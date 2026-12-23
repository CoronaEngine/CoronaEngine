# 跨层调用的稳定错误码

[错误码清单](../tests/tools/rejection_codes.py) 中的 `STABLE` 集合定义调用方可以据此处理的错误码。详细诊断可写入日志。其余错误统一走失败处理，避免客户端把内部实现细节固化成协议。新增错误码时一并更新清单、本文和[契约测试](../tests/tools/test_rejection_vocabulary.py)。

| 错误码 | 调用方处理 |
|---|---|
| `PERMISSION_DENIED` | 当前调用方无权操作，禁用入口 |
| `CONTEXT_CHANGED` | 页面上下文已更换，在新上下文中核对状态 |
| `INVALID_ARGUMENT` | 修改请求参数 |
| `NATIVE_UNAVAILABLE` | 宿主暂时不能接收请求，稍后重试 |
| `WINDOW_CLOSED` | 停止向已关闭的窗口发送请求 |
| `CREATE_FAILED` | 报告原生窗口创建失败 |
| `PROJECT_CONTEXT_CHANGED` | 重新读取当前项目和场景 |
| `READ_ONLY`、`READ_ONLY_PROJECT` | 禁用相应写操作 |
| `CONFLICT`、`ACTOR_VERSION_CONFLICT`、`DOCUMENT_CONFLICT` | 重新加载最新版本，核对本地改动后重新提交 |
| `CAMERA_NOT_FOUND`、`ACTOR_NOT_FOUND` | 更新可选相机或对象列表 |
| `RESOURCE_NOT_FOUND`、`FILE_NOT_FOUND` | 检查资源引用与文件路径 |
| `EDITOR_API_TIMEOUT` | 先核对操作是否已生效，避免重复写入 |
| `SERVICE_BUSY`、`SERVICE_UNAVAILABLE` | 等待服务可用再发起请求 |
| `SERVICE_FAILED` | 报告服务错误并保留诊断信息 |
