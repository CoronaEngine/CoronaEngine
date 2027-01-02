# EDU 与多 Agent 单场景 MVP 交接

本轮沿用编辑器的场景事件、协作事务和存档机制。没有新增引擎本体 API。前端改动在 CoronaEditor 子模块，存档服务、MCP 工具和发布脚本在主仓库，交付时需要同时更新两边。

## 从编辑器验收

| 入口 | 操作与预期 |
| --- | --- |
| 教学 | 选择入门任务，查看历史与下一步。停留未完成时检查提示，点击询问助手进入同一对话框。 |
| 场景 | 在左侧「层级」选中物体。Gizmo 默认使用模型包围盒中心，点击「中心」可改用物体原点。若操作轴不在视野中，点击「聚焦」。验证偏心模型旋转、缩放后一次撤销能同时恢复位置。打开助手输入 `位置 X=1`，预览新旧值，确认后再撤销。 |
| UI 和蓝图 | 选中文本控件输入 `修改文本 开始`，打开蓝图输入 `改名 入门蓝图`。建议沿用已有任务预览、版本检查和撤销机制。 |
| 错误提示 | 蓝图有诊断信息时查看建议，有节点 ID 时可定位。连续发生相同错误或 Play 启动失败时可进入助手分析。没有节点信息时不猜测位置。 |
| 对话 | 输入 `谁修改了` 查看当前对象近期操作，`全部操作记录` 查询最近跨对象记录。压缩上下文后仍能搜索原文。 |
| 并发 | 让一个 MCP 客户端用 edit_begin 持有目标，再从编辑器或第二客户端写同一目标。检查冲突提示或工具返回的冲突，释放后重新读取最新值再提交。撤销前也需检查目标是否已被其他人改动。 |
| 打包 | 导出游戏或全部资产，查看进度和结果路径。日志默认不附带，可以勾选或单独导出。缺少 Player Runtime 时查看错误提示。 |

## 内置 Corona.AI

打开存档，点击「助手 → 模型配置」。无需开启 MCP 或运行额外的 Agent 进程。

1. 填入服务地址，可选 OpenAI 或本机 Ollama 预设。支持 `https://example.org/v1` 和以 `/chat/completions` 结尾的完整地址。只填主机时会补上 `/v1/chat/completions`。
2. 填写服务端提供的模型 ID 和可选 API Key。点击「测试连接」会用表单中的配置发送简短请求，可能产生费用，不上传项目数据，也不保存配置。
3. 点击「保存并使用」切换到 **@Corona.AI**。配置立即生效，正在运行的任务继续使用原配置。重新打开助手后仍可从接收方列表切换到 **@Corona.AI**。

配置由本机当前用户的所有项目共用。Windows 使用 `%LOCALAPPDATA%\CoronaEngine\model.json`，密钥经当前用户的 DPAPI 加密并绑定服务地址。其他平台的密钥仅保留到进程退出。更换地址后请重新填写密钥。点击「恢复默认配置」可清除本机配置并重新使用环境变量。

模型需支持 OpenAI 兼容的 Chat Completions 和按提示返回 JSON。默认使用本机 `http://127.0.0.1:11434/v1/chat/completions`。未保存本机配置时，也可在启动编辑器的 PowerShell 中设置以下环境变量，然后从同一个终端启动编辑器。

```powershell
$env:CORONA_MODEL_ENDPOINT = "http://127.0.0.1:11434/v1/chat/completions"
$env:CORONA_MODEL_NAME = "替换为已部署的模型名"
```

远端服务请使用 HTTPS，也可用进程环境变量提供密钥 `CORONA_MODEL_API_KEY`。请勿把密钥写入存档、聊天或提交到仓库。发送前请核对服务主机。模型收到当前问题、该对话的摘要和近期消息，可按需读取发送时的选中项、蓝图诊断、教学任务、近期错误和操作摘要。项目聊天保存在 `logs/assistant.json`，模型密钥和内置任务快照不写入聊天文件。

- 选中场景物体，发送「把它移到 X=2、Y=3，并改名为入口」。点击「预览修改」，核对差异，确认后用撤销验证。也可修改物体可见性、蓝图名称和 UI 控件文本。
- 打开有诊断的蓝图，询问「解释第一个错误，并告诉我怎样验证修复」。模型只能查看提供的快照，不能直接执行脚本、读写文件或提交编辑。
- 每次运行一个任务，可取消。取消会丢弃迟到的结果，已发出的网络请求可能继续到超时。切换存档或重启后不恢复未完成请求。只有最新一次模型任务的建议可在当前会话预览。

## 通过 MCP 接入外部模型

1. 打开存档，点击顶部「助手」旁的「开启 MCP」，等按钮变为「关闭 MCP」。通过 MCP 的 `scene_list` 确认当前场景句柄。默认服务地址为 `http://127.0.0.1:8765/mcp`。
2. 在「助手」中点「＋ Agent」，输入 QA 后获取配对码。留空会重新配对当前助手。给教学助手配对后，问题会发往对应客户端，解除配对后恢复离线规则。
3. 在装有 FastMCP 的开发环境运行下方示例。将场景句柄和模型名换成本机实际值，在终端提示时输入配对码。默认服务需支持 OpenAI 兼容的 Chat Completions 接口。

```powershell
python tests/tools/assistant_agent.py --agent QA --scene 1 --model local-model
```

4. 选择 QA 或输入 `@QA 请检查当前模型`。切换到外部接收方后需确认再发送。客户端通过 `edit_status` 获取存档会话，通过 `assistant_inbox` 取任务，通过 `assistant_reply` 按任务 ID 回复。可用 `--once` 只检查一次。任务取消后不能再回复，已提交的编辑需另行撤销。

默认模型地址为 `http://127.0.0.1:11434/v1/chat/completions`。可用 `--endpoint` 和 `--mcp` 指定服务地址。可选环境变量为 `CORONA_MODEL_API_KEY` 和 `CORONA_AGENT_PAIR_CODE`。示例只回复文字，不执行模型输出。若使用远端模型，请先确认允许共享任务、选中项、诊断、近期操作和该对话的上下文。

配对码只控制对应助手的收发，不能替代 MCP 服务的访问控制。仅向可信客户端开放服务。重开存档或轮换配对码后需重新连接。同名 Agent 重新配对可读该名称下的待办、摘要和近期对话，不导入外部客户端的私人聊天。每个名称建议只运行一个消费端。同一任务仅接受一次回复。

## 集成与排障

PBRT 与 Mitsuba 3 的贴图导入修复需要重新编译引擎。现有反射函数 `texture.import` 返回 uint64，避免高位为 1 的贴图 ID 写入材质时被拒绝。Gizmo 仅读取选中对象的模型空间包围盒，用当前平移、旋转、缩放计算中心。带额外仿射基的偏心模型还需单独验证。

- 前端入口在 `CoronaEditor/editor/Frontend/src/App.vue`。对话、打包和离线规则分别在 `components/AssistantPanel.vue`、`components/ExportPanel.vue` 和 `core/assistant.ts`。对话轮询只负责后台回复和在线状态，场景更新仍走引擎事件。
- 存档服务在 `plugins/python/scripts/editor/chat.py`、`editor/package.py`。通过 `editor.chat`、`editor.package` 访问，依赖启用 Python 的存档服务。对话存放在运行中存档的 `logs/assistant.json`。隐式操作日志在 `logs/operations.jsonl`，未增加日志面板。配对码不写入对话文件。
- 外部写入沿用 `plugins/python/scripts/mcp_server/tools.py`。先读取 `edit_status`，按需使用 `edit_begin`、`edit_renew`、`edit_finish`，场景用 `actor_commit`，蓝图和 UI 用 `document_commit`，模型导入用 `model_import`。配对名称只用于日志展示，不能作为撤销授权。无法唯一映射名称时保留客户端来源。
- 游戏打包沿用 `build_tools/export_game.py`。启动编辑器前将 `CORONA_PLAYER_RUNTIME` 指向已安装的 Player Runtime 目录或 ZIP，默认检查工作目录的 `PlayerRuntime`。Windows Release 构建完成后可执行下面的安装命令。导出位于当前存档的 `exports`，请等待完成再退出编辑器。分享前检查日志中可能包含的对象、用户和文件信息。

```powershell
cmake --install build/examples/release --config Release --component corona-player --prefix "$PWD/PlayerRuntime"
```

## 单人多 Agent 协作约定

一个运行中的存档对应一个编辑会话。MCP 客户端先调用 `edit_status(scene)`，读取返回的 session、active 和 journal。用户和 Agent 归属来自可信的调用上下文，聊天配对名只做展示。普通连接按连接标识隔离，受信任的调用方可保留稳定的用户、Agent 标识。匿名无状态客户端应保存写入结果中的私有 `historyKey`，撤销和重做时用 `history_key` 传回。该凭据只适用于对应事务，不写入操作日志，重开存档后失效。

| 修改内容 | 提交 | 撤销与重做 |
| --- | --- | --- |
| 物体变换或可见性 | actor_set_transform、actor_set_visible | actor_undo |
| 同一场景多个物体属性 | actor_commit | actor_history |
| UI 文档 | ui_save | document_undo |
| UI、蓝图，可同时含物体属性 | document_commit | document_undo |

联合任务用一次 `document_commit` 提交。必填的 edits 包含带 revision 的 ui.save、blueprint.save 或 blueprint.delete。可选的 scene 和 commands 必须一起传入，commands 沿用 actor_commit 的 actor.set 格式，最多 32 项。支持名称、可见性和变换分量。task_id 用于关联日志。若预先申请占用，文档用 lease_ids，物体用 scene_lease_ids，分别覆盖对应范围。未提供占用时服务会检查冲突。重做时传入 `redo=true`。

前端用 `editor.session` 返回的 mixedCommit 判断联合提交能力。旧服务不支持时拒绝整次请求。混合任务只进入文档事务历史，避免对场景部分单独撤销。普通场景编辑沿用原生通路。写入顺序为场景预检查、文档版本核对与写入、再次核对物体并提交 SDK 队列。读写操作受同一进程的存档锁保护。发生同步失败时按反序补偿，保留已被外部修改的值，检查错误详情中的 unrestored 和 unrestoredFiles。请照常保存场景。

租约有效期为 30 秒，按 edit_begin 返回的 ttl 提前续租。结束时调用 edit_finish。断开后未释放的租约到期回收，重新接管前必须读取最新值。取消占用不会撤销已经提交的修改。

日志中的 sessionId 为会话标记，不能用作 session 凭据。重开存档时检查操作日志末尾最多 2 MiB、1000 条记录。若 journal.interrupted 非空，先核对对应任务的场景和文档。journal.persistenceError 表示日志读取或落盘出现错误。恢复逻辑不会执行日志内的命令，也不会自动重放旧事务。

仍有三项边界。引擎异步执行失败和进程强退没有原子回滚保证。资源导入、物体创建与删除不在联合事务内。撤销历史只在当前会话可用。

## 已验证范围与接手顺序

Windows Release 测试存档已验证位置修改预览与确认、对话压缩、真实 MCP 收发、本地模拟模型回复、三类导出。游戏包与资产包通过 ZIP 校验，游戏包独立启动并发起包内 OBJ 导入，正常关闭。CEF 报告缓存目录回退及 GCM 登录失败，未阻断启动。尚未验证真实模型质量、完整游戏流程或多机协作。

1. 使用实际模型验收内置助手，补齐蓝图运行时堆栈到节点的映射和教学样例。当前离线助手按规则回答，压缩采用最近十条摘录。
2. 两个独立 MCP 客户端与编辑器已验证同目标抢占、Gizmo 写入拦截、场景和 UI 联合提交、未授权撤销拦截、冲突后重试、整组撤销与重做、断线超时接管。场景与 UI、蓝图三者联合提交和失败补偿有自动化测试。后续补测大型工程的长时间交叉编辑和资源移动、删除等操作的日志覆盖。当前没有跨场景事务或多人账户权限系统。
3. 长对话改为分页与增量存储。打包增加取消、中断清理和大项目压力测试，复查目标机器上的 CEF 配置。视口 AABB 性能问题由渲染侧独立跟进。
