from build_tools.scripts.summarize_gpu_audit import summarize


def test_gpu_audit_timing_and_ownership():
    def line(op, ns, dag=1, result=0):
        return (
            f"[GpuAudit] ts_ns=5678 tid={dag + 17} dag={dag} system=Test phase=run "
            f"op={op} queue=9 result={result} host_ns={ns} bytes=8"
        )

    stats = summarize([
        "unrelated log line", "[GpuAudit] incomplete",
        *(line("tick", n) for n in range(100, 0, -1)),
        line("wait", 3), line("wait", 7), line("acquire", 22),
        line("commit", 0, 0), line("ui_upload", 0, 0),
        line("submit", 2, 0), line("submit", 2), line("present", 4, result=-4),
    ])
    assert stats["malformed"] == 1
    assert stats["host_ns"]["tick"] == {"count": 100, "total": 5050, "p50": 50, "p95": 95, "p99": 99}
    assert stats["host_ns"]["wait"] == {"count": 2, "total": 10, "p50": 3, "p95": 7, "p99": 7}
    assert stats["host_ns"]["acquire"]["p95"] == 22
    assert stats["off_dag"] == {"submit": 1}
    assert stats["counts"]["submit"] == 2
    assert stats["nonzero_results"] == {"present/-4": 1}
    assert stats["ui_upload_bytes"] == 8
    assert stats["sources"][0]["tid"] == 17 and not stats["sources"][0]["dag"]
    assert stats["sources"][1]["counts"]["wait_ns"] == 10


def test_frame_measurements_do_not_mix_generations_or_require_ordered_readers():
    def frame(t, op, generation):
        return f"[UiFrame] ts_ns={t} op={op} slot=0 generation={generation} seq=1 width=64 height=16"

    stats = summarize([
        frame(10, "publish", 1), frame(16, "publish", 2),
        frame(17, "legacy_upload", 2), frame(19, "dag_receive", 2),
        frame(20, "release", 1), frame(21, "release", 2),
    ])
    assert stats["ui_frames"]["peak_live"] == 2
    assert stats["ui_frames"]["live_at_end"] == 0
    assert stats["host_ns"]["publish_to_dag_receive"]["total"] == 3
    assert stats["host_ns"]["publish_to_legacy_upload"]["total"] == 1
    assert stats["host_ns"]["publish_to_release"]["total"] == 15


def test_first_present_can_follow_release_and_skipped_upload():
    def frame(t, op, seq):
        return f"[UiFrame] ts_ns={t} op={op} slot=0 generation=2 seq={seq} width=64 height=16"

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
