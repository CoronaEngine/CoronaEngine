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
  DLL 的语言都能直接调，不需要编辑器、不需要 MCP、不需要编译。完整声明见源码仓库的
  include/CoronaEngineC.h；描述符先用对应的 ce_*_default() 初始化：

    import ctypes, os
    dll_dir = os.add_dll_directory(包目录)  # 保留返回句柄，避免目录句柄被立即释放
    lib = ctypes.CDLL(os.path.join(包目录, "corona_python_bridge.dll"))
    lib.ce_last_error.restype = ctypes.c_char_p

    class CeHeader(ctypes.Structure):
        _fields_ = [("size", ctypes.c_uint32), ("version", ctypes.c_uint32)]

    class CeEngineDesc(ctypes.Structure):
        _fields_ = [("header", CeHeader), ("systems", ctypes.c_uint32),
                    ("tick_rate", ctypes.c_uint32)]

    class CeSceneDesc(ctypes.Structure):
        _fields_ = [("header", CeHeader), ("name", ctypes.c_char_p)]

    class CeScene(ctypes.Structure):
        _fields_ = [("bits", ctypes.c_uint64)]

    lib.ce_engine_desc_default.argtypes = [ctypes.POINTER(CeEngineDesc), ctypes.c_size_t]
    lib.ce_scene_desc_default.argtypes = [ctypes.POINTER(CeSceneDesc), ctypes.c_size_t]
    lib.ce_initialize.argtypes = [ctypes.POINTER(CeEngineDesc)]
    lib.ce_initialize.restype = ctypes.c_uint32
    lib.ce_scene_create.argtypes = [ctypes.POINTER(CeSceneDesc), ctypes.POINTER(CeScene)]
    lib.ce_scene_create.restype = ctypes.c_uint32

    engine = CeEngineDesc()
    lib.ce_engine_desc_default(ctypes.byref(engine), ctypes.sizeof(engine))
    engine.systems = 3                    # Geometry | Mechanics，无窗口装配
    assert lib.ce_initialize(ctypes.byref(engine)) == 0, lib.ce_last_error()

    scene_desc = CeSceneDesc()
    lib.ce_scene_desc_default(ctypes.byref(scene_desc), ctypes.sizeof(scene_desc))
    scene_desc.name = b"my-scene"
    scene = CeScene()
    assert lib.ce_scene_create(ctypes.byref(scene_desc), ctypes.byref(scene)) == 0

  返回 0 表示成功；非 0 时用 ce_last_error() 取当前线程的诊断文本。
  接口不会返回需要调用方 free 的引擎内存；文本输出由调用方提供缓冲区。

五、排查
  - 启动失败先看 logs/ 下最新的 *_corona.log；
  - 缺少 DLL 时通常是拷贝不完整，重新解压整个目录。
