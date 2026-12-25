from build_tools.scripts.summarize_ui_frames import summarize


def frame(t, op, seq=1, generation=1):
    return f"[UiFrame] ts_ns={t} op={op} slot=0 generation={generation} seq={seq} width=64 height=16"


def test_frame_timings_and_unrelated_output():
    lines = ["unrelated log line", "[UiFrame] incomplete"]
    for n in range(100, 0, -1):
        lines.extend([frame(0, "publish", n), frame(n, "release", n)])
    stats = summarize(lines)
    assert stats["malformed"] == 1
    assert stats["ui_frames"]["counts"] == {"publish": 100, "release": 100}
    assert stats["host_ns"]["publish_to_release"] == {
        "count": 100, "total": 5050, "p50": 50, "p95": 95, "p99": 99,
    }


def test_frame_measurements_do_not_mix_generations():
    stats = summarize([
        frame(10, "publish"), frame(16, "publish", generation=2),
        frame(19, "dag_receive", generation=2), frame(20, "release"),
        frame(21, "dag_upload", generation=2), frame(22, "release", generation=2),
        frame(23, "present"), frame(24, "present", generation=2),
    ])
    assert stats["ui_frames"]["peak_live"] == 2
    assert stats["ui_frames"]["live_at_end"] == 0
    assert stats["host_ns"]["publish_to_dag_receive"]["total"] == 3
    assert stats["host_ns"]["publish_to_release"]["total"] == 16
    assert stats["host_ns"]["publish_to_present"]["total"] == 8


def test_first_present_can_follow_release_and_skipped_upload():
    stats = summarize([
        frame(1, "publish", 1), frame(5, "dag_upload", 1), frame(6, "release", 1),
        frame(8, "publish", 2), frame(10, "dag_upload", 2), frame(11, "release", 2),
        frame(13, "present", 1), frame(14, "present", 2), frame(17, "present", 2),
    ])
    assert stats["ui_frames"]["live_at_end"] == 0
    assert stats["ui_frames"]["counts"]["present"] == 3
    assert stats["host_ns"]["publish_to_dag_upload"]["total"] == 6
    assert stats["host_ns"]["dag_upload_to_present"]["total"] == 4
    assert stats["host_ns"]["publish_to_present"]["count"] == 1
    assert stats["host_ns"]["publish_to_present"]["total"] == 6
