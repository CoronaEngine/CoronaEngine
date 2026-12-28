# 单场景 SDK 变更事件

每个场景有一条按序号递增的事件流。每个读取者独立保存游标，读取不会清空其他读取者的事件。C++ 调用 `Scene::changes_since(sequence)`，Python 调用 `world.changes_since(sequence)`，编辑器通过反射调用同名 Scene 方法。首次读取使用 0。

## 订阅与退订

引擎在 `Engine::tick()` 和 `Engine::poll_host()` 中把新增事件按注册关系分发。每个注册者只接收订阅之后的变更。注册后获取一次完整快照，后续响应事件即可。多个订阅互相独立，退订不会清空其他订阅者的事件。

- C++ 引入 `scene_events.h`，调用 `Corona::Sdk::subscribe_scene(scene, callback)`，保留返回的句柄。最后一个句柄副本释放后停止投递，已开始执行的回调可以完成。
- 编辑器页调用 `const id = coronaNative.__subscribeScene(sceneId, callback)`，用 `coronaNative.__unsubscribeScene(id)` 退订。回调参数为事件批次。只有授予订阅权限的页面才有该接口，页面销毁时宿主清理相关订阅。
- Python 在运行时线程使用下列接口。引擎把批次写入每个订阅独立的收件队列，Python 运行循环在解释器线程调用回调。没有订阅时不读取队列。

```python
from host import scene_events

cancel = scene_events.subscribe(world.id, lambda batch: print(batch.sequence))
# 不再需要监听时调用
cancel()
```

事件按序批量投递。积压超过 1024 条时检查 `reset_required` 并刷新快照。场景关闭后停止使用原句柄。

## 兼容旧宿主的增量读取流程

1. 打开或切换存档、场景时丢弃原游标。先读取当前序号，再获取完整快照，从该序号开始追踪快照读取期间的变化。
2. 后续将上次处理完成的 `sequence` 传入。每次返回 `sequence`、`reset_required` 和 `events`。场景保留最近 1024 条事件。游标过期或超前时，返回空列表并设置 `reset_required`，此时重新读取快照。
3. 按事件顺序处理创建和销毁。同一轮刷新内可以合并同一 GUID、同一属性的重复读取。跨越销毁或重新创建时应丢弃旧缓存。
4. 只有处理成功后才推进游标。收到 `SceneReset` 或反射对象失效时停止读取旧场景，等待重新绑定。

```python
def refresh(world, cursor, reload_scene, invalidate):
    batch = world.changes_since(cursor)
    if batch.reset_required:
        reload_scene(world)
    else:
        for event in batch.events:
            invalidate(event.kind, event.guid, event.property, event.operation_id)
    return batch.sequence
```

## 事件语义

每条事件包含 `sequence`、`revision`、`kind`、`guid`、`property` 和 `operation_id`。场景版本号还会因为其他场景操作改变，增量读取必须使用序号。

| kind | 触发条件 |
| --- | --- |
| ActorCreated | SDK 已创建 Actor 并分配 GUID |
| ActorDestroyed | SDK 已注销 Actor，事件仍保留原 GUID |
| ActorPropertyChanged | SDK 接受对 name、visible、transform、materials、mechanics、footPlant 或 animation 的写入 |
| AssetStateChanged | 读取增量时观察到资源状态变化，跟踪到首次 Ready 或 Failed 为止 |
| SceneReset | 整个场景释放，持有原 Scene 的 C++ 读取者可读取最后一条事件 |

变换矩阵、位置、旋转和缩放写入共用 `transform`。异步命令被接受时即可产生事件，渲染和物理快照可能稍后才可见。事件用于使缓存失效，不能作为渲染完成、事务成功或解锁的凭据。模拟逐帧变化与直接绕过 SDK 的 ECS 写入不在此事件流中。

## 操作关联

Python 编辑器和 MCP 在同步的 `signals.operation_scope` 内自动传递事务 ID。前端优先订阅宿主推送，不启动场景查询定时器。仅在宿主不支持订阅时通过 JS 反射读取当前场景的增量，每次读取结束后等待 50 毫秒再发起下一次读取。连续 10 次没有变化时，间隔增至 200 毫秒，检测到变更后恢复 50 毫秒。临时场景和未启用 MCP 的新版本存档使用本地操作 ID。启用 MCP 的存档继续使用协调服务返回的 `transactionId`。操作标记通过反射调用的 `operationId` 字段传递。原生调用者可用 `exchange_operation_id` 设置当前线程标记，退出时须恢复之前的值。无来源的事件和异步资源状态事件使用空字符串。

操作 ID 仅用于关联日志，不能替代权限检查、占用校验或当前值复核。不得把私有的 leaseId、historyKey 或会话凭证写进事件。


## 编辑器验证

在 Windows Release 宿主中关闭 CORONA_ENABLE_PYTHON，启用 CEF 和编辑器。启动时确认未加载 Python 插件、Python DLL 或 UI RPC 端点。进入临时场景后验证以下行为。

1. 新建空物体，改名并将位置 X 从 0 改到 2.5。撤销、重做后通过原生反射读取的位置应分别为 0 和 2.5。
2. 从独立反射调用连续改名并切换可见性。层级树和检查器应显示最新值。外部删除物体后清空选择，外部关闭场景后返回启动页。
3. 重新创建临时场景，检查新物体正常显示，旧场景的延迟返回应丢弃。

旧版引擎缺少 changes_since 时使用 scene.revision 回退路径。冷启动若出现 create_actor: Internal，需要核查宿主日志中的 DAG_UNRESPONSIVE 和 vision:view_prepare 耗时，确认引擎已恢复推进且原请求未生效后再重试。
