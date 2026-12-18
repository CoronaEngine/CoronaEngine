Corona Engine 编辑器 — 运行说明
================================================================

一、免安装使用（zip）
  1. 把整个目录解压到任意位置，路径里不要有中文以外的特殊符号；
  2. 双击 corona_engine.exe，或双击「启动 Corona Engine.cmd」；
  3. 首次启动会在目录下生成 logs/ 与 CEF 的用户数据目录，属正常现象。

二、安装使用（Setup.exe）
  双击安装器，选择目录（默认 我的文档/CoronaEngine），装完可直接启动。

三、注意
  - 必须把 corona_engine.exe 与同目录的 DLL、CabbageEditor/、python-runtime/、
    assets/、slang/、locales/ 放在一起，不能只拷 exe。
  - 不要在 Program Files 下直接免安装运行：那里默认只读，引擎需要写 logs/ 与
    浏览器缓存。
  - 需要支持 Vulkan 的显卡驱动（渲染器走 Vulkan）。

四、用 Python 直接调用引擎
  包根目录的 corona_python_bridge.dll 导出的是 C 接口（ce_* 前缀），任何能加载
  DLL 的语言都能直接调，不需要编辑器、不需要 MCP、不需要编译：

    import ctypes, os
    os.add_dll_directory(包目录)
    lib = ctypes.CDLL(os.path.join(包目录, "corona_python_bridge.dll"))
    lib.ce_initialize.argtypes = [ctypes.c_uint32, ctypes.c_uint32]
    lib.ce_initialize(0, 60)              # 0 = 只装 Geometry+Mechanics，无需窗口/GPU
    scene = lib.ce_scene_create(b"my-scene")
    actor = lib.ce_actor_create(scene, b"cube", None, None, None)

  返回 0 表示失败，用 ce_last_error() 取原因；字符串在下一次调用前有效。

五、排查
  - 启动失败先看 logs/ 下最新的 *_corona.log；
  - 缺少 DLL 时通常是拷贝不完整，重新解压整个目录。
