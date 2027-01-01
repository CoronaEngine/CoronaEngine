import json

import pytest

from build_tools.scripts.precompile_standard_shaders import publish, stage


def test_stage_does_not_import_cached_programs_or_modify_editor(tmp_path):
    runtime = tmp_path / 'runtime'
    entry = runtime / 'CabbageEditor/host/bootstrap.py'
    entry.parent.mkdir(parents=True)
    entry.write_text('# original')
    for name in ['logs', '.cache-horizon-edsl', 'precompiled']:
        (runtime / name).mkdir()
        (runtime / name / 'stale').touch()
    work = tmp_path / 'work'
    stage(runtime, work)
    assert entry.read_text() == '# original'
    assert '_bake_tick' in (work / entry.relative_to(runtime)).read_text()
    assert (work / 'standard.xml').exists()
    assert not any((work / name).exists() for name in ['logs', '.cache-horizon-edsl', 'precompiled'])


@pytest.fixture
def bake(tmp_path):
    work = tmp_path / 'stage'
    shaders = work / '.cache-horizon-edsl/slang_cache'
    shaders.mkdir(parents=True)
    (work / 'logs').mkdir()
    (work / 'logs/corona.log').write_text(
        'Vision material programs: 6 fixed topologies\n'
        'This scene contains 6 material types\n'
        'ReSTIR GI + ReSTIR DI + ReLAX active\n'
        'task function kernel__aa RELAX-PrepareGuides generated start !\n'
        'task function kernel__bb Corona-Vision-ResolveImage generated start !\n'
        'Display first present layer=0 revision=1\nEngine shutdown complete\n')
    for key in ['aa', 'bb']:
        (shaders / f'kernel__{key}_compute.spv').write_bytes(b'\x03\x02\x23\x07' + bytes(16))
    return work, shaders, tmp_path / 'precompiled'


def test_manifest_identifies_verified_programs(bake):
    work, shaders, out = bake
    publish(work, out)
    assert json.loads((out / 'standard-v1.json').read_text()) == {
        'kernel__aa_compute.spv': 'RELAX-PrepareGuides',
        'kernel__bb_compute.spv': 'Corona-Vision-ResolveImage',
    }
    for file in shaders.iterdir():
        assert (out / 'slang_cache' / file.name).read_bytes() == file.read_bytes()


def test_publish_separate_callable(bake):
    work, shaders, out = bake
    log = work / 'logs/corona.log'
    log.write_text(log.read_text() + 'task Slang compile callable__abc.slang is take 1 ms\n')
    with pytest.raises(RuntimeError, match="callable"):
        publish(work, out)
    (shaders / 'callable__abc.spv').write_bytes(b'\x03\x02\x23\x07' + bytes(16))
    publish(work, out)
    assert json.loads((out / 'standard-v1.json').read_text())['callable__abc.spv'] == 'PT material callable'


@pytest.mark.parametrize('fault', ['fallback', 'incomplete', 'specialized', 'missing', 'bad_magic', 'failed'])
def test_reject_invalid_bakes_before_publishing(bake, fault):
    work, shaders, out = bake
    log = work / 'logs/corona.log'
    file = shaders / 'kernel__bb_compute.spv'
    if fault == 'fallback':
        log.write_text(log.read_text().replace('6 fixed topologies', '1 topology'))
    elif fault == 'incomplete':
        log.write_text(log.read_text().replace('6 material types', '5 material types'))
    elif fault == 'specialized':
        log.write_text(log.read_text() + 'Material graph requires specialization: unsupported input\n')
    elif fault == 'missing':
        file.unlink()
    elif fault == 'bad_magic':
        file.write_bytes(bytes(20))
    else:
        (work / 'bake.failed').touch()
    with pytest.raises(RuntimeError):
        publish(work, out)
    assert not out.exists()
