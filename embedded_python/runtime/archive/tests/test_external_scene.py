"""Both format packages remain reachable through the public archive entry point."""
from pathlib import Path

import pytest

from runtime.archive import geometry_cache
from runtime.archive.parser import parse_archive


@pytest.mark.parametrize(("suffix", "source", "archive_type"), [
    (".xml", '<scene version="3.0.0"><shape type="sphere"/></scene>', "mitsuba3"),
    (".pbrt", 'WorldBegin\nShape "sphere"\n', "pbrt4"),
])
def test_public_entry_loads_geometry(tmp_path, monkeypatch, suffix, source, archive_type):
    monkeypatch.setattr(geometry_cache, "cache_root", lambda: tmp_path / "geometry")
    path = tmp_path / ("scene" + suffix)
    path.write_text(source, encoding="utf-8")

    result = parse_archive(str(path))

    assert result["archive_type"] == archive_type
    assert result["read_only"] is True
    assert "floor_grid_enabled" not in result["scene"]["environment"]
    assert result["geometry_counts"] == {"sphere": 1}
    assert len(result["scene"]["actors"]) == 1
    assert Path(result["scene"]["actors"][0]["asset_path"]).is_file()
