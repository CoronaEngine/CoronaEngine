"""Build the standard ReSTIR/ReLAX shader package using a disposable editor runtime.

Run as a standalone post-build step on a machine with a supported Vulkan GPU.
Only the synthetic fixture is imported. Neither user scenes nor existing caches
are inputs. No source or project paths are needed at distribution time.
"""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


# One diffuse surface exercises the fixed material program ABI without
# consulting any user graphs. Use two separate triangles to avoid an empty acceleration
# structure or dependence on the external geometry primitive cache.
SCENE = """<scene version="3.0.0">
  <sensor type="perspective">
    <transform name="to_world"><lookat origin="0,0,-3" target="0,0,0" up="0,1,0"/></transform>
    <float name="fov" value="50"/>
    <film type="hdrfilm"><integer name="width" value="1280"/><integer name="height" value="720"/></film>
  </sensor>
  <bsdf type="twosided" id="plain"><bsdf type="diffuse"><rgb name="reflectance" value="0.5,0.5,0.5"/></bsdf></bsdf>
  <shape type="obj"><string name="filename" value="surface.obj"/><ref id="plain"/></shape>
  <shape type="obj"><string name="filename" value="emitter.obj"/><ref id="plain"/>
    <emitter type="area"><rgb name="radiance" value="4,4,4"/></emitter>
  </shape>
</scene>
"""

# Run on the script host thread, where project_service and scene APIs are valid.
# Hook only this temporary editor, keeping the shipped entry point unchanged.
HOOK = '''
import time as _bake_time
_standard_tick = _EditorSession.update_runtime
_standard_log = None
_standard_imported = False
_standard_next_poll = 0
_standard_ready_deadline = _bake_time.monotonic() + 20
def _bake_tick():
    global _standard_log, _standard_imported, _standard_next_poll
    _standard_tick()
    now = _bake_time.monotonic()
    if now < _standard_next_poll:
        return
    _standard_next_poll = now + 0.25
    try:
        if _standard_log is None:
            _standard_log = next(Path("logs").glob("*corona.log"))
        text = _standard_log.read_text(encoding="utf8", errors="replace")
        if not _standard_imported:
            # Match a normal editor session. Let startup finish generating the
            # skinning program before starting the first Vision pipeline.
            if now < _standard_ready_deadline and " mechanics-skin generated is take " not in text:
                return
            import project_service
            project_service.import_scene(str(Path("standard.xml").resolve()))
            _standard_imported = True
        elif "Display first present layer=0 " in text:
            native.require().engine.exit()
    except Exception:
        Path("bake.failed").touch()
        logging.exception("Standard shader bake failed")
        native.require().engine.exit()
_EditorSession.update_runtime = staticmethod(_bake_tick)
'''


def stage(runtime: Path, work: Path):
    skip = shutil.ignore_patterns('*.pdb', '*.ilk', '*.lib', '*.exp', '*.pyc', '__pycache__', 'node_modules')

    def ignore(directory, names):
        omitted = skip(directory, names)
        if Path(directory) == runtime:
            omitted.update({'logs', '.cache-horizon-edsl', 'cache', 'precompiled',
                            'screenshot.png', 'Crashpad', 'CoronaProjects'})
        return omitted

    shutil.copytree(runtime, work, ignore=ignore)
    (work / 'standard.xml').write_text(SCENE, encoding='utf8')
    (work / 'surface.obj').write_text('v -1 -1 0\nv 0 1 0\nv 1 -1 0\nf 1 2 3\n')
    (work / 'emitter.obj').write_text('v -1 1 -1\nv 1 1 -1\nv 0 1 0\nf 1 2 3\n')
    with (work / 'CabbageEditor/host/bootstrap.py').open('a', encoding='utf8') as f:
        f.write(HOOK)


def publish(work: Path, destination: Path):
    log = next((work / 'logs').glob('*corona.log')).read_text(encoding='utf8', errors='replace')
    for marker in ('Display first present layer=0 ', 'Engine shutdown complete',
                   'Vision material programs: 6 fixed topologies',
                   'This scene contains 6 material types', 'GI + ReSTIR DI + ReLAX active'):
        if marker not in log:
            raise RuntimeError(f'Bake incomplete, missing {marker}')
    if 'Material graph requires specialization:' in log:
        raise RuntimeError('Cannot publish a scene-specific material specialization')
    if '[ERROR]' in log or (work / 'bake.failed').exists():
        raise RuntimeError('Renderer reported an error during shader bake')
    kernels = dict(re.findall(r'task function (kernel__\w+) (.*?) generated start', log))
    cache = work / '.cache-horizon-edsl/slang_cache'
    files = sorted([*cache.glob('kernel__*.spv'), *cache.glob('callable__*.spv')])
    callables = set(re.findall(r'task Slang compile (callable__[0-9a-f]+)\.slang ', log))
    if callables != {p.stem for p in files if p.stem.startswith('callable__')}:
        raise RuntimeError('Missing or unverified callable shader')
    kernels.update({name: 'PT material callable' for name in callables})
    manifest = {}
    for file in files:
        key = re.match(r'(?:kernel|callable)__[0-9a-f]+', file.name)
        data = file.read_bytes()
        if (not key or key.group() not in kernels or len(data) < 20 or len(data) % 4
                or data[:4] != b'\x03\x02\x23\x07'):
            raise RuntimeError(f'Invalid shader artifact {file}')
        manifest[file.name] = kernels[key.group()]
    if 'RELAX-PrepareGuides' not in manifest.values() or 'Corona-Vision-ResolveImage' not in manifest.values():
        raise RuntimeError('Missing standard rendering stages')
    out = destination / 'slang_cache'
    out.mkdir(parents=True, exist_ok=True)
    # Publish only complete files. Older profiles can coexist by content key.
    with tempfile.TemporaryDirectory(dir=destination) as tmp:
        for file in files:
            staged = Path(tmp) / file.name
            shutil.copyfile(file, staged)
            staged.replace(out / file.name)
        index = Path(tmp) / 'standard-v1.json'
        index.write_text(json.dumps(manifest, indent=2), encoding='utf8')
        index.replace(destination / index.name)
    print(f'Published {len(files)} shaders to {destination}', flush=True)


@contextmanager
def editor_job():
    """Contain CEF subprocesses too, including when the Windows editor hangs."""
    if os.name != 'nt':
        yield lambda process: None
        return
    import ctypes
    from ctypes import wintypes
    api = ctypes.WinDLL('kernel32', use_last_error=True)
    api.CreateJobObjectW.restype = wintypes.HANDLE
    api.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD]
    api.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    api.CloseHandle.argtypes = [wintypes.HANDLE]
    job = api.CreateJobObjectW(None, None)
    if not job:
        raise ctypes.WinError(ctypes.get_last_error())
    previous = api.SetErrorMode(0x8003)
    try:
        # JOBOBJECT_EXTENDED_LIMIT_INFORMATION begins with two LARGE_INTEGERs
        # followed by LimitFlags. Our Windows editor target is x64.
        limits = ctypes.create_string_buffer(144)
        wintypes.DWORD.from_buffer(limits, 16).value = 0x2000  # KILL_ON_JOB_CLOSE
        if not api.SetInformationJobObject(job, 9, limits, len(limits)):
            raise ctypes.WinError(ctypes.get_last_error())

        def attach(process):
            if not api.AssignProcessToJobObject(job, int(process._handle)):
                raise ctypes.WinError(ctypes.get_last_error())
        yield attach
    finally:
        api.CloseHandle(job)
        api.SetErrorMode(previous)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('runtime', type=Path, help='Built editor directory containing corona_engine.exe')
    parser.add_argument('--work', type=Path, required=True, help='New directory outside runtime for staged files and logs')
    args = parser.parse_args()
    runtime, work = args.runtime.resolve(), args.work.resolve()
    if work.is_relative_to(runtime) or work.exists():
        parser.error('Select a new work directory outside the editor runtime')
    stage(runtime, work)
    env = dict(os.environ, CORONA_STANDARD_MATERIALS='1', CORONA_DISPLAY_FIRST_FRAME='1',
               OC_DISABLE_PRECOMPILED_SHADERS='1', CORONA_VISION_MOB_FGSR='0',
               VISION_PT_CALLABLE='1', CORONA_BAKE_PT_VARIANTS='1')
    executable = work / ('corona_engine.exe' if os.name == 'nt' else 'corona_engine')
    with editor_job() as attach, (work / 'host.log').open('wb') as log:
        process = subprocess.Popen([executable], cwd=work, env=env, stdin=subprocess.DEVNULL,
                                   stdout=log, stderr=subprocess.STDOUT)
        print(f'Baking with {executable} pid={process.pid} timeout=360s', flush=True)
        try:
            attach(process)
            status = process.wait(timeout=360)
        except BaseException:
            process.kill()
            process.wait(timeout=5)
            raise
        print(f'Editor exited with {status}', flush=True)
    if status != 0:
        raise RuntimeError(f'Editor exited with {status}, see {work}/host.log')
    publish(work, runtime / 'precompiled')


if __name__ == '__main__':
    main()
