"""Check that Web rejection codes are declared and grouped consistently."""

from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))

import rejection_codes


def test_the_groups_do_not_overlap():
    groups = {
        "infrastructure": rejection_codes.INFRASTRUCTURE,
        "window": rejection_codes.WINDOW,
        "scene": rejection_codes.SCENE,
        "bridge": rejection_codes.BRIDGE,
    }
    seen: dict[str, str] = {}
    for name, codes in groups.items():
        for code in codes:
            assert code not in seen, f"{code} is declared in both {seen[code]} and {name}"
            seen[code] = name


def test_stable_and_detail_codes_partition_declared_codes():
    assert rejection_codes.STABLE, "the stable tier must not be empty"
    assert rejection_codes.STABLE <= rejection_codes.ALL
    assert rejection_codes.STABLE | rejection_codes.DETAIL == rejection_codes.ALL
    assert not rejection_codes.STABLE & rejection_codes.DETAIL


def test_infrastructure_codes_are_the_five_the_binding_owns():
    assert rejection_codes.INFRASTRUCTURE == {
        "PERMISSION_DENIED", "CONTEXT_CHANGED", "INVALID_ARGUMENT",
        "NATIVE_UNAVAILABLE", "NATIVE_FAILURE",
    }
