# 宿主插件

编辑器和 Player 在引擎初始化前读取 `CoronaEngine.json`，执行一次插件装配。修改 `enabled` 后重启。普通启动和 `--game` 默认读取工作目录的配置。无窗口、Python 命令行、MCP 和 `--project` 从可执行文件目录读取。启动日志中的 `[Startup] Configuration` 会显示实际路径。

下面的配置假设已经部署了两个示例动态库。仅使用 Python 插件的项目可继续使用原配置。

```json
{
  "plugins": [
    {
      "name": "telemetry",
      "path": "plugins/telemetry/telemetry",
      "enabled": true,
      "required": false,
      "dependencies": ["clock"],
      "options": {}
    },
    {
      "name": "clock",
      "path": "plugins/clock/clock",
      "enabled": true,
      "required": false
    }
  ]
}
```

- 路径相对于可执行文件目录。宿主会尝试添加当前平台的动态库后缀。模块导出的名称必须与配置一致。
- 名称在同一批配置内唯一。缺省启用。禁用项不加载动态库，也不解析其依赖关系。启用项的依赖必须已配置且启用。
- 宿主先校验依赖图，再按依赖顺序初始化。多个插件都可启动时，配置靠前者优先。示例中 clock 先于 telemetry 初始化。关闭时顺序相反。
- 插件注册的系统也遵守依赖顺序，包括经过纯服务插件的传递依赖。系统管理器在前置系统已完成初始化的候选项中，优先选择优先级高的系统，同优先级按注册顺序。关闭时逆序执行。该规则不增加逐帧 DAG 同步。
- 普通无窗口模式不加载插件。无窗口脚本命令只保留指定的脚本插件及其传递依赖。依赖要能在该模式下工作，UI 和 HTML 系统不会启动。
- 插件只加载可信的本地机器码。插件与宿主共享进程和权限。

## 必需插件与可选插件

`enabled` 控制是否加载。只有启用的插件参与依赖图。`required` 是可选的布尔字段，决定该插件不可用时的处理方式。

| 配置 | 启动期间 | 运行期间 |
|---|---|---|
| 省略 `required` | 沿用严格启动规则，失败时回滚 | 沿用启动模式的故障策略 |
| `required: true` | 失败时回滚 | 本插件或任一依赖失效，宿主请求退出并返回失败码 |
| `required: false` | 隔离失败分支，继续装配独立插件 | 停止受影响的系统，保留其他插件 |

示例中 clock 缺失时，telemetry 会被跳过。若把 telemetry 改为必需插件，它依赖的 clock 也必须成功启动。依赖缺失、禁用、加载失败或依赖成环都会阻止受影响的分支启动。插件名称重复、重复依赖和配置类型错误属于配置错误，会拒绝整份配置。

启动模式本身的要求仍然有效。脚本命令、MCP、打开工程、`--game` 和打包游戏都需要可用的脚本提供者。没有插件注册脚本系统时，游戏在引擎初始化前返回失败码。已运行的游戏失去脚本循环时仍会退出。普通图形编辑器可以保留原生窗口。可选策略涵盖动态库加载、模块初始化、系统初始化和呈现客户端准备。进程内的原生崩溃或线程卡死无法由此隔离。

## 插件构建与发布

CMake 从 `CORONA_PLUGIN_ROOT`（默认 `plugins/`）的直接子目录读取 `plugin.json`。这里只应放置可信的源码，构建会执行启用插件的 `CMakeLists.txt`。运行时仍按 `CoronaEngine.json` 加载，无需扫描文件夹。

以 `plugins/clock/plugin.json` 为例，`name` 必须与目录名相同，`target` 指向同目录 CMake 文件中创建的 `MODULE` 库。

```json
{
  "name": "clock",
  "target": "clock_module",
  "startup": { "required": false, "options": { "interval": 10 } }
}
```

```cmake
add_library(clock_module MODULE plugin_entry.cpp)
target_include_directories(clock_module PRIVATE "${PROJECT_SOURCE_DIR}/include")
```

- 构建开关自动生成，默认为开。传入 `-DCORONA_ENABLE_CLOCK=OFF` 可跳过该模块。将 `-DCORONA_PLUGIN_ROOT` 指向空目录可以构建无插件宿主。
- 模块直接输出到可执行文件旁的 `plugins/clock/`。插件可以在自己的 `POST_BUILD` 步骤中将依赖文件部署到 `$<TARGET_FILE_DIR:clock_module>`。Editor 和 Player 打包只收集本次构建启用的插件目录。切换组合时请使用新的安装目录，避免上次安装的文件残留。
- `startup` 可省略，可填写 `enabled`、`required`、`dependencies` 和 `options`。首次生成配置时，构建按实际模块文件名写入省略平台后缀的加载路径。已有配置缺少 `plugins` 时会补入默认列表。空数组和自定义列表保持不变。
- 插件可用顶层字段 `migrate_from_defaults` 声明旧版本默认启用的插件名列表。仅当本次构建在该列表基础上只新增此插件，且输出目录原有列表与旧默认项逐项完全一致时，构建才会自动补入该插件。运行时不会改写配置。
- [Python 插件](../plugins/python/CMakeLists.txt) 将模块、运行库和 `python-runtime/` 部署到 `plugins/python/`。脚本源码位于 [plugins/python/scripts](../plugins/python/scripts/README.md)。安装时编辑器和 Player 仍从 `CabbageEditor/` 加载脚本，Player 只打包 [清单](../plugins/python/player-files.txt) 指定的文件。关闭插件后，构建工具仍使用 Python 解释器。

### 独立插件开发包

在已配置的构建目录执行 `cmake --install build/examples/release --config Release --component corona-plugin-sdk --prefix build/plugin-install`。安装包提供 C ABI、可选反射服务声明和 CMake 目标 `Corona::Plugin`。

依赖可混用名称和版本条件，例如 `"dependencies": ["clock", {"name": "numbers", "version": ">=1.0"}]`。版本使用一至三段无符号十进制整数，缺省段补零。支持单个 `>=`、`>`、`<=`、`<`、`=` 或 `==` 条件，省略运算符表示相等。构建和导出检查配置，宿主启动时再与提供者的 `plugin_desc.version` 比较。版本不满足时按依赖不可用处理。

### 二进制 SDK

需要预编译库的插件可在 `plugin.json` 声明 `binary_sdk`，参考 [CEF 清单](../plugins/cef/plugin.json)。`version` 标识缓存版本，`url` 是包含 `{asset}` 的 HTTPS 地址，`assets` 按操作系统和 CPU 架构提供文件标识与 SHA-256。更换归档时应一起更新缓存版本和校验值。构建工具在解压前验证归档，插件的 CMake 文件用 `corona_plugin_sdk_root(变量名)` 获取本机 SDK 目录。

通过 CMake 启动依赖准备时，构建会传递插件根目录和已关闭的开关。单独运行 `dev.py install` 时默认检查源码目录下的全部插件。可设置环境变量 `CORONA_PLUGIN_ROOT` 指定源码目录，`CORONA_DISABLED_PLUGINS` 以逗号分隔要跳过准备的插件名。运行时的 `enabled` 只影响加载。

### Editor 与 Player 安装

安装时会在每个已启用插件的源码目录查找可选的 `package.cmake`。该脚本和插件的 `CMakeLists.txt` 具有相同的信任要求。安装器不会执行发布目录或游戏项目中的脚本。插件目录中的普通运行资源会自动随模块发布。

- `CORONA_PACKAGE_PRODUCT` 取值为 `editor` 或 `player`。使用 `corona_package_file("目标相对路径" "源文件绝对路径")` 增加同名文件，安装器会把实际安装的字节数和散列写入清单。
- 有额外宿主资源时，可向 `CORONA_PACKAGE_DIRS` 和 `CORONA_PACKAGE_ROOT_FILES` 追加构建输出中的目录和文件模式。通过 `CORONA_PACKAGE_SKIP_FILES` 指定跳过的路径，或通过 `CORONA_PACKAGE_EXCLUDE` 增加正则表达式。平台处理参考 [CEF 安装脚本](../plugins/cef/package.cmake)。
- 模块目标属性 `CORONA_PACKAGE_OPTIONS` 列出要传给安装脚本的布尔开关。`CORONA_EDITOR_SOURCES` 列出编辑器开发构建需要合并的源码目录。发行版需要的脚本和资源由插件另行选择，参考 [Python 安装脚本](../plugins/python/package.cmake)。

### 游戏导出

Player 的 `runtime-manifest.json` 会记录已构建插件的名称、实际模块文件路径，以及插件清单中的可选 `player` 对象。支持当前游戏工程格式的插件应声明 `"project": "corona.project/1"` 和相对于运行时目录的 `required_files` 数组。游戏导出会验证模块、必需文件和工程格式。缺少工程提供者时仍可安装通用宿主，但导出工具会拒绝生成无法启动的游戏。

导出还会读取运行时的 `CoronaEngine.json`，校验启用项、模块路径和依赖。所有必需插件和至少一个匹配工程格式的提供者必须可用。独立的可选分支失败不影响其他分支。导出工具只静态检查文件和配置，实际加载和脚本系统注册由宿主在启动时验证。

在源码目录运行导出工具时，工具按插件清单路径排序，从支持当前工程格式的本地插件中选择首个声明 `export_scripts` 的插件。这个字段指向插件目录内的脚本子目录。已安装编辑器从 `player_export.py` 所在目录加载校验器和 UI 生成器。导出工具不会从待打包的 Player 加载脚本。

没有 `plugins` 字段的旧版 Player 使用本地 `legacy_player` 声明进行兼容校验。仅此旧格式允许缺少启动配置。显式的空数组表示没有插件，不能回退到旧格式。

## 脚本插件与命令行

在构建清单中设置 `"script_cli": true`，编辑器会为该插件注册 `--<插件名> FILE` 和 `--<插件名>-expr CODE`。例如 [Python 清单](../plugins/python/plugin.json) 会启用 `--python` 和 `--python-expr`。选项名由构建时的清单生成，单独复制动态库不会增加新的命令行选项。运行时仍需在 `CoronaEngine.json` 中启用对应插件。

脚本命令会启动无窗口会话。指定的插件必须自行注册 `SYSTEM_SCRIPT`，依赖插件提供的同名系统不能替代它。命令不能与 `--frames`、`--smoke-test` 或其他脚本命令混用。

宿主和仓库内脚本插件共享 [script.h](../src/abi/services/script.h) 定义的内部服务协议。两项服务都通过 `get_service` 查询版本 1，借用指针只在当前会话有效。

- `corona.script_command` 只在运行脚本命令时提供。插件核对 `provider` 后读取 UTF-8 路径 `file` 或代码 `expression`，两者只有一个非空。执行成功后调用 `succeeded(user)`。未报告成功或随后发生运行错误时，宿主以失败码退出。
- `corona.ui_rpc` 只在图形会话提供。脚本插件启动本地 RPC 服务后发布端口和令牌，停止前传入空字符串撤销。宿主同步复制数据，页面插件通过原有 `corona.application` 接口读取当前值。命令、返回状态和页面连接令牌都不经进程环境传递。

宿主通过反射注册 `input.*` 和 `log.*`。Python 插件自动生成对应接口，原有 `input_take`、`send_log` 等名称通过 `legacy_alias` 指向同一函数。光标的 `rgba` 参数由 `bytes_parameter` 标记，Python 传入 `bytes`，底层按长度传递，保留零字节。

脚本插件可以复用 [script_context.h](../src/abi/bindings/script_context.h) 访问命令行和 UI 服务。Python 插件将这些服务和本地生命周期回调合并为私有的 `CoronaEngine._context`，仅供宿主脚本调用。原先从模块顶层调用的 `script_command`、`script_succeeded`、`publish_ui_rpc_endpoint`、`python_runtime_phase`、`should_stop` 都已移入该对象。

升级时需一起更新宿主、Python 插件和嵌入脚本。只有 Python 插件及其路径测试会收到 CPython 版本和路径编译宏。未启用插件时，构建工具只查找解释器。

## CEF 浏览器插件

启用 `CORONA_ENABLE_CEF` 的构建会生成 `plugins/cef/corona_cef_plugin`。新建配置默认启用 CEF。同时构建 CEF 和 Python 时，输出目录中仅含旧版默认 Python 项的列表会自动补入 CEF。若希望只运行 Python，请保留 CEF 项并设置 `"enabled": false`。使用独立工作目录或自定义插件列表时，可在实际加载的配置中手动增加下面这一项，保留 Python 和其他插件。

```json
{
  "name": "cef",
  "path": "plugins/cef/corona_cef_plugin",
  "enabled": true,
  "options": {}
}
```

把 enabled 改为 false 并重启，就能关闭浏览器。引擎宿主仍可使用原生窗口、场景和 Python。编辑器网页、游戏 HTML 界面与页面通信需要浏览器插件。没有 CEF 时准备一个脚本或原生入口来控制游戏退出。普通无窗口运行会跳过插件。

[CEF 插件入口](../plugins/cef/plugin_entry.cpp) 通过服务查询获取窗口事件、图层提交、应用入口和可选的编辑器服务。浏览器实例、消息循环、网页路由和输入转换都在插件内。宿主不会查询浏览器类型，也不会通过 DLL 接口传递 C++ 对象。Windows 上 CEF 运行库、资源与语言包随模块一起部署到 `plugins/cef/`，应保留整个目录。Linux 和 macOS 继续使用平台各自的宿主部署规则。

用 `-DCORONA_ENABLE_CEF=OFF` 可以省略插件和 CEF SDK。缺少 `plugins/cef/plugin.json` 时也会跳过它。原生窗口选项 `CORONA_ENABLE_UI` 独立默认开启。纯无界面构建请同时指定 `-DCORONA_ENABLE_UI=OFF`。切换构建组合时建议使用单独的输出目录。旧配置中仍然启用的缺失插件会按加载失败处理。若要允许缺少浏览器时继续启动，可以在该项设置 `"required": false`。

在 Windows 上可以从仓库根目录运行开关回归测试。该测试分别启动两个临时项目副本，检查 DLL 加载状态，并用本地回环地址验证页面脚本执行。

```powershell
python tests/tools/cef_plugin_smoke.py build/examples/release/src/Release/corona_engine.exe
```

[CEF SDK 配置](../plugins/cef/sdk.cmake) 和 [部署脚本](../plugins/cef/corona_deploy_cef.cmake) 跟随插件。只有构建该插件时才会配置 CEF 封装库。原生宿主和 CEF 分别编译 [输入与图像值类型](../src/shared/presentation/)，跨动态库传递的数据仍使用 C 服务表。插件通过释放回调交还像素缓冲区，窗口系统和显示层的图像绑定由宿主处理。

编辑器提供的 `post_background` 将页面脚本任务提交到宿主后台线程池。插件自行串行执行队列中的调用。关闭页面会丢弃未启动的任务和过期结果，正在执行的任务由宿主在退出时收尾。独立测试使用 [测试适配器](../tests/systems/ui/adapter/) 提供相同调度能力。修改内部服务表后应一起更新宿主和 CEF 插件。

## 窗口、图像和主线程

SDK 只安装 [CoronaEngineC.h](../include/CoronaEngineC.h)。以下两份 C 服务协议由宿主和仓库内的插件共享，位于 `src/abi/services/`，不随 SDK 发布。

[presentation.h](../src/abi/services/presentation.h) 定义 `corona.presentation` v1。通过 `plugin_host_api.get_service` 查询服务，传入服务名、版本和 `sizeof(corona_presentation_api)`。插件初始化时调用 `subscribe`。宿主复制回调表，插件持有自己的 user 数据。

1. 宿主在原生窗口创建前按订阅顺序执行 prepare。所有系统就绪后调用 activate。初始化失败时按反序停止已经准备成功的订阅者，失败方自行清理未交付的状态。
2. 窗口标识包含 ID 和代次。窗口、输入、反馈、提交和关闭确认都在窗口所属线程执行，事件中的字符串仅在回调期间有效。拒绝输入会触发宿主的输入复位流程。
3. 多个插件可以监听同一窗口。当前合成器有场景层和一个覆盖层，bind 对覆盖层实施独占绑定。提交完整的预乘 BGRA8 图像，序号从 1 起递增。有效的 release 回调即使在提交失败时也会执行一次。像素可直接沿用至 GPU 上传，释放前禁止修改。回调可在任意线程执行，且可能晚于窗口关闭，必须独立持有缓冲区。
4. 插件把待处理工作留在自己的队列中。prepare_wait 返回可等待的毫秒数，工作线程调用 wake 唤醒主线程。宿主在 pump 中交还执行权。停止时插件必须结束所有可能调用 wake 的线程。
5. 关闭窗口时宿主自动解除绑定。需要异步释放原生窗口的插件在 closing 返回 0，随后在 pump 中调用 closed。宿主收到所有确认后销毁父窗口。

[application.h](../src/abi/services/application.h) 定义宿主提供的应用服务。普通窗口会话提供 `corona.application`，只有编辑器会话提供 `corona.editor`。编辑器操作按文档创建会话，使用 UTF-8 JSON 消息传递低频调用和场景通知。取消订阅后仍在处理的通知结束时，由宿主调用插件的 release 回收回调上下文。无窗口模式不发布上述服务。

## 实现接口

使用 [CoronaEngineC.h](../include/CoronaEngineC.h) 中的 C ABI。模块导出 `plugin_entry`，检查版本和目标缓冲区大小，填写 `plugin_desc`。可参考 [Python 入口](../plugins/python/src/plugin_entry.cpp) 和 [测试插件](../tests/plugin_host/fixture_plugin.cpp)。

注册操作仅在插件的 `initialize` 回调内、宿主生命周期线程上执行。通过 `plugin_token` 标识注册者。不要跨 C ABI 抛出异常。插件初始化失败时自行释放未交给宿主管理的资源，宿主会撤销该插件的系统和服务，再逆序关闭此前成功初始化的插件。

### 服务

服务可由外部宿主在 `PluginHost::load` 前通过 `provide_service` 提供，也可由插件初始化时通过 `register_service` 发布。宿主表应至少与宿主同寿命。插件表在发布者关闭前有效。表由提供者持有，建议提供使用 `ABI_CALL` 的只读 C 函数表，并明确函数的线程要求。

```c
typedef struct clock_api {
    uint64_t (ABI_CALL *now_ns)(void);
} clock_api;

/* clock 的 initialize 中。table 是静态存储期的 clock_api。 */
if (host->header.size < sizeof(plugin_host_api)) return ABI_UNSUPPORTED;
return host->register_service(token, "example.clock", 1, &table, sizeof(table));
```

```c
/* telemetry 的 initialize 中 */
if (host->header.size < sizeof(plugin_host_api)) return ABI_UNSUPPORTED;
const clock_api* clock = (const clock_api*)host->get_service(
    token, "example.clock", 1, sizeof(clock_api));
if (!clock) return ABI_NOT_FOUND;
```

同名同版本的服务不能覆盖。查询要求版本完全匹配、表大小达到调用方所需的字节数。插件只能借用宿主服务及其**直接声明**的依赖所发布的服务。服务指针不能跨插件关闭保存。先停止访问服务的线程，再从插件的 shutdown 返回。

服务与版本查询追加在 ABI v7 的宿主表尾部。旧字段偏移保持不变。只使用前缀的插件可用 `offsetof` 加最后使用字段的大小来检查最小表长度。

### 输入、异步任务与反射

插件首次调用 `input_drain` 时获得脚本队列中仍待处理的事件，此后有独立的有界队列和统计。需要持续接收输入的插件应在初始化时首次读取。其他插件和脚本先读不会消耗本插件后续收到的事件。退出时宿主删除该队列。鼠标模式和窗口仍为全局状态。

编辑器扩展使用带插件令牌的 `subscribe_owned` 和 `post_owned`。会话失效后，宿主拒绝新任务，跳过尚未执行的回调，等待已进入的回调结束，再撤销资源。订阅方仍需对每个成功返回的句柄调用一次 `unsubscribe_owned`，允许在宿主取消订阅后释放。旧接口和插件自行创建的线程仍由插件负责清理。

插件可在初始化期间通过 `corona.plugin_reflection` 注册全局函数。宿主复制签名，回调和用户数据必须保持有效直到宿主撤销注册。支持布尔值、有符号和无符号 64 位整数、双精度浮点数、字符串及空返回。非空返回必须在回调内同步提交一次。Python 使用插件命名空间，蓝图按 `blueprint` 标志发现函数。

### JSON 反射绑定的访问范围

可信脚本宿主调用 `JsonBinding::bind_reflection(api)`，自动发现当前 Reflection ABI 快照中公开的函数、对象、结构体与枚举，包括已注册的插件接口。注册内容变化后需要创建新会话。只应将此入口交给可信代码。

受限宿主调用 `JsonBinding::bind_reflection(api, policy)`。空策略不授予任何能力。宿主通过 `policy.exposure` 指定元数据键，全局函数和对象类型需显式标记为 true，成员继承所属类型的设置，可单独标记为 false。描述和调用使用同一份授权结果。宿主还可以明确指定函数或对象成员，显式成员列表优先。

编辑器页面使用 `editor` 标志，保留选择对象的解析规则和写入校验。插件默认不会获得编辑器页面访问权限。`--api-schema` 输出编辑器可见范围。

可信宿主可以通过 `binding("describe", {{"includeMetadata", true}})` 获取详细描述。默认调用仍返回精简描述。受限会话会忽略此选项，避免通过元数据泄露工厂名称或其他未授权声明。

- 函数和方法附带 `metadata`、`variadic`、`isConst` 和 `threadBound`。必填参数没有 `default` 键，显式空默认值保留为 JSON `null`。可变参数标志描述 ABI 签名，JSON 调用仍只接受已声明类型的参数。
- 对象属性在原描述中附带 `metadata`。`typeInfo` 按类型名索引，包含 ABI 类型种类 `kind`、元数据、适用的底层类型名、字段可写性及字段元数据。`values` 使用原始枚举名和无符号 64 位位模式，超出安全整数范围时按 `{"$int":"..."}` 编码。

### 反射兼容性与性能验证

同一 ABI 版本的反射表必须提供从表头到 `release` 的完整前缀。`read_consistent` 只有在表长覆盖整个指针且指针非空时可用。不同 ABI 版本需要重新协商。运行 `ReflectionApiTests` 验证表布局和边界，运行 `SdkProjectServiceTests` 验证 SDK 注册、Python 和 JSON 的一致性。

在配置好 examples-release 的 Windows 开发环境中运行独立基准：

```powershell
cmake --build --preset examples-release --target corona_reflection_benchmark
./build/examples/release/tests/services/Release/corona_reflection_benchmark.exe
```

基准对 40、512、2048 个无参全局函数分别取七轮中位数，以纳秒输出快照创建与释放、线性查找、索引查找、已知描述符调用和按名调用的单次耗时。名称索引随快照创建和释放。查找只测命中，不含 JSON 编解码、Python 调用和游戏逻辑。建议同一次运行横向比较两种查找方式，避免将机器相关的绝对耗时作为 CI 阈值。

### 插件对象

通过 `get_service` 按 `sizeof(corona_plugin_reflection)` 查询服务，确认宿主支持新增的 `register_type`。在插件初始化期间提交 `corona_plugin_type`，将类型、构造函数、属性和方法一起注册。类型、成员建议使用 ASCII 标识符。宿主复制描述符中的名称与签名，插件负责保证回调代码、构造函数的 user 指针一直有效。注册流程见[测试插件](../tests/plugin_host/fixture_plugin.cpp)。

- 类型名由插件名和本地类型名组成。注册 `calculator.Counter` 同时生成 `calculator.create_Counter`，Python 可直接调用 `ce.calculator.Counter(10.0)`。通用 JSON 绑定自动发现工厂和类型。
- 构造成功返回唯一、非空的实例指针。构造失败时插件自行回收临时资源。宿主只向脚本传递已有反射 ABI 的对象句柄。不同类型即使布局相同，也不能互用成员。
- 成员回调第一参数为实例指针。属性 getter 无参数并返回属性值，setter 接受一个同类型值并返回 void，省略 setter 即为只读。属性支持基础类型、同一插件的对象、枚举和结构体。对象属性的 getter 使用 `emit_object`，setter 使用 `borrow_object`。
- 最后一个持有者释放，或插件先行退出时，宿主调用一次 destroy。会话停止接收新调用后会等待已进入的回调结束，再撤销类型并销毁存活实例。旧句柄释放不会再次销毁对象。回调可能来自不同脚本线程，插件负责保护并发访问的状态。
- 启用 blueprint 后生成构造、属性读取、属性写入及方法节点。构造与方法在执行链上调用一次，输出只能由后续节点使用。对象端口通过 objectType 校验完整类型名。对象引用只在本次事件执行期间使用，不能序列化进工程。

### 同一插件内的对象传递

1. 先注册被引用的类型。初始化期间用 `api->object_type(token, "Counter")` 查询本地类型码，返回零表示未找到。类型码只用于本次装配中的签名声明。类型引用自身时使用 `CORONA_PLUGIN_SELF`。宿主将声明解析为反射类型 ID，在进入回调前校验所有对象参数。
2. 在回调内用 `api->borrow_object(&args[i])` 读取实例指针。仅当前回调原始参数数组中的对象参数有效。不要复制参数后借用，也不要跨线程、跨回调保存或释放借来的指针。
3. 对象结果通过 `api->emit_object(sink, ptr)` 同步返回一次。传入当前实例或借来的同类型实例会共享所有权。传入新实例时，成功后由宿主接管，失败时插件负责释放新实例。禁止返回临时变量、空指针或把其他类型的实例重新标记为结果类型。构造函数仍须返回全新的实例。
4. JSON 绑定的对象实参只接受当前会话的有效远程引用。蓝图仅为允许蓝图访问的类型生成对象端口，含对象输入或返回值的全局函数使用执行端口，避免重复创建对象。

[插件宿主测试](../tests/plugin_host/test_plugin_host.cpp) 验证了创建实例、通过 `alias` 返回已有引用以及释放引用的行为。

### 枚举与结构体

安装包中的 `corona/plugin_reflection.h` 在服务表末尾提供 `register_enum` 和 `register_struct`。在初始化期间先注册被引用类型。成功时通过 `out_type` 获得本次装配的本地类型码，可用于声明参数、返回值、属性和后续结构体字段。注册失败时类型码置零。

- 枚举使用有符号 64 位常量，首项为默认值。同一枚举内数值不能重复，名称转小写后也必须唯一。Python 使用具名枚举成员，JS 使用小写名称。插件回调中的 `VALUE_ENUM` 将整数位模式放在 `scalar.unsigned_integer`，返回值必须是已声明的常量。
- 结构体由基础类型及已注册的枚举、结构体组成，最多嵌套 64 层。字段默认使用零、空字符串或所引用类型的默认值。结构体按值复制，修改副本不影响原值。结构体不持有对象引用。
- 插件回调接收的 `VALUE_STRUCT` 通过 `items` 和 `count` 提供按声明顺序排列的字段。新建返回值时把 `handle` 和 `type_id` 初始化为零，填入全部字段后同步调用 `emit`。宿主在返回前完成校验和复制。脚本绑定继续使用反射 ABI 的结构体句柄。
- 开启蓝图支持后，枚举生成下拉选择节点，结构体生成构造和字段读取节点。字段和参数端口按完整类型名检查连线。更改已保存蓝图引用的枚举项后，需要重新选择有效选项。

### 系统

| 标志 | 注册规则 |
| --- | --- |
| SYSTEM_EXTENSION | 可注册多个具名系统，建议使用插件名作为前缀。按注册顺序创建，交给现有 SystemManager 管理。 |
| SYSTEM_SCRIPT、SYSTEM_PRESENTATION | 每个槽位限一个提供者。 |
| SYSTEM_UI | 每个进程限一个提供者。必须提供 pump_update 和 pump_is_running，由主线程驱动。 |
| 几何、物理、显示等内置系统 | 插件不能覆盖。 |

宿主已注册 UI 或通用呈现系统时，插件不能抢占对应槽位。扩展系统使用常规系统线程，不会自动加入场景 DAG。插件依赖决定插件装配、故障传播和释放顺序。系统的执行频率和优先级由 `system_provider` 控制。自定义宿主需要在完整引擎的系统掩码中包含 `SYSTEM_EXTENSION`。场景专用 SDK 不启动这些系统。

### 状态与关闭

宿主在生命周期线程调用 `PluginHost::plugins()` 获取按配置顺序排列的独立快照，包含名称、版本、状态、必需性、依赖列表、已注册系统位、服务名称及其版本和大小、首条错误。快照可以跨关闭保留。`find_plugin(name)` 用于单项查询。`has_system(mask)` 检查是否有可用插件提供所需的全部系统位。使用 `get_service` 按名称、版本和表大小查询当前可用的服务。消费报告和正常关闭不会清除原始错误。重新装配时创建新的状态记录。未配置返回空指针。Disabled 表示已禁用，Pending 表示尚未初始化，Active 表示已初始化，Failed 表示启动失败或宿主已收到运行故障，Blocked 表示依赖不可用，Stopped 表示已关闭或已回滚。插件可调用 `host->plugin_version(token, name)` 查询已初始化插件的版本。需要保存时立即复制字符串。

当插件已经无法继续提供功能时，任意工作线程可以通过 ABI v7 的可选尾字段上报故障。初始化失败仍由初始化回调返回错误。运行故障只上报一次，宿主会复制消息，插件应在关闭回调返回前停止所有使用 token 的线程。

```c
if (host->header.size >= offsetof(plugin_host_api, report_failure) + sizeof(host->report_failure)
    && host->report_failure) {
    host->report_failure(token, "worker stopped unexpectedly");
}
```

宿主生命周期线程用 `PluginHost::take_failures()` 接收每个插件的首条故障，记录插件名称、原因和该插件注册的系统位，并将直接故障标为 Failed。一次轮询会沿依赖链将受影响的插件标为 Blocked，撤销这些插件的服务查询，按逆依赖顺序停止仍在运行的系统。故障记录中的 `required` 表示配置显式要求该插件在运行期可用。模块和服务表的存储保留到正常关闭。已经借出的指针无法自动撤回，插件仍需在停止时结束自己的工作线程。自定义宿主应同时检查主循环和引擎关闭后的报告，避免丢失清理阶段的错误。

Python 启动前会验证 `main.run` 和 `main.loop` 都可调用。主循环抛出异常或在未收到停止请求时返回，将上报脚本故障。命令行、独立 Player 和 `--game` 会有序关机并返回失败码。普通图形编辑器在没有显式必需插件受影响时记录错误并保留原生窗口。普通脚本执行异常仍由命令行入口处理。脚本循环退出后，脚本线程等待停止信号，不再反复调度空更新。

### 停止与启动回滚

宿主对系统停止、关闭和销毁、消息泵停止、呈现客户端关闭窗口和停止、插件关闭分别设置 10 秒上限，包括旧版提供者和 CEF 呈现客户端。超时会向标准错误输出插件或系统名和卡住的阶段，再以失败码终止进程。回调仍在原线程执行。超时后继续清理可能导致工作线程访问已经释放的资源。

`system_provider` 在 ABI v7 的原有末尾追加了可选的 `on_stop_timeout`。宿主按 `header.size` 识别提供者是否支持更短的工作线程等待期限。

- Python 插件的 `stop` 只发出停止信号。宿主适配器使用 `stop_for` 等待它管理的工作线程，期限为 3 秒。提供者自行创建的线程仍由提供者负责。
- 超时后，宿主在生命周期线程调用 `on_stop_timeout` 记录诊断。回调必须立即返回，不能等工作线程或获取 Python GIL。进程内仍有线程访问引擎，宿主会终止进程，即使当前是图形编辑器。此时不会继续销毁系统或卸载插件。
- 初始化失败时，失败的系统自行释放部分初始化的资源，宿主按逆序执行已成功初始化的系统的 `shutdown`。尚未初始化的系统跳过。脚本入口的引用在持有 GIL 时释放，包括尚未进入首次更新就停止的情况。解释器本身仍由进程持有。

Windows 编辑器构建可通过 CTest 验证真实插件的异常和退出行为。只构建测试目标且缺少编辑器程序时，`PythonFailureSmoke` 会标为跳过。

```powershell
ctest --test-dir build/examples/release -C Release -R "^PythonFailureSmoke$" --output-on-failure
```

先关闭引擎，再检查 `PluginHost::shutdown(required_systems)` 的返回值。关闭回调返回错误或在关闭期间报告故障时，宿主继续清理其余插件并保留首条错误。默认必需、显式必需、启动模式要求的系统提供者及其传递依赖关闭失败时返回 `false`，命令行进程返回失败码。其余可选插件的关闭错误只记录诊断。进程运行期间不支持单独替换、卸载或重载 DLL。关闭会释放上下文并撤销注册，动态库代码保留在进程内。
