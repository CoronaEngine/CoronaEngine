# `plugins/python/scripts/config` 边界

`config` 是宿主启动配置的 owner：提供编辑器（部署）根目录与运行时配置值。它不负责插件
注册、活动项目状态、场景事实、密钥或跨层传输。

## 文件职责

| 文件 | 职责 | 状态 |
|---|---|---|
| `paths_config.py` | 路径 owner：只提供宿主持有的一个路径——编辑器（部署）根目录 | active |
| `app_config.py` | `AppConfig` 单例与 `CORONA_*` 环境覆盖（默认值 + 环境变量，不读配置文件） | active |
| `runtime_config.py` | 不可变运行时配置值对象与默认值 | active support |

## 规则

- `paths_config.py` 只解析路径，**不创建目录**：启动期 import 不得产生文件系统写入，装在
  只读目录里也必须能启动（[`tests/embedded_python/test_paths_have_no_write_side_effects.py`](../../../../tests/embedded_python/test_paths_have_no_write_side_effects.py)
  会检查）。
- `PathsConfig` 只保留 `repo_root`，供 `host/bootstrap.py` 扩展 `sys.path`。其余路径都没有
  Python 消费方：项目内的 media/models/screenshots 解析已删除，前端入口由 CEF 在
  `Utils::editor_directory()` 下自己定位，Python 不保存第二份。
- 活动项目状态**不属于本目录**：Python 现在不持有项目会话（旧的
  `runtime/project_context.py` 已删除）。哪个项目打开、写到哪，由调用 `archive` 的代码决定。
- `CoronaEditor.ini` 不再由 Python 读写：启动器设置随 Web 面删除。`config` 不得重新拼这个路径。
- 环境变量只有三个：`CORONA_ENABLE_GPU`、`CORONA_LOG_LEVEL`、`CORONA_DEBUG`，且覆盖顺序是
  "环境变量 > dataclass 默认值"。
- `get_repository_assets_dir()` 只解析仓库随附的只读资源；运行时生成物和项目资源不得写回
  仓库 `assets/`。

## 验证

`pytest tests/embedded_python/test_paths_have_no_write_side_effects.py -q` 覆盖首次启动、只读安装目录、
环境变量覆盖与运行期路径解析。
