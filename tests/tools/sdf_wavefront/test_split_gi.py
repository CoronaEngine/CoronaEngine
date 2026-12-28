"""Exercise the offline splitter with a minimal Horizon-style loop, without a GPU."""

import tempfile
import unittest
from pathlib import Path

from split_gi import generate, split


# This fixture covers emitted control flow. It is not a standalone Slang kernel.
SOURCE = """#define OC_SOFTWARE_TRACE 1
#define OC_SOFTWARE_CLIPMAP 1
#define OC_WORKGROUP_X 32
#define OC_WORKGROUP_Y 1
#define OC_WORKGROUP_Z 1
/* ReSTIR GI shared PT initial candidates */
[shader("compute")]
void main(uint3 oc_dispatch_thread_id : SV_DispatchThreadID) {
    uint v0 = {};
    uint v1 = {};
    Ray v2 = {};
    float v3 = {};
    v0 = 0;
    v1 = 16;
    v2 = camera;
    v3 = 1;
    for (;(v0 < v1); v0 += int(1)){
        bool v4 = {};
        Ray v5 = {};
        v4 = false;
        if (v0) {
            TriangleHit v6 = {};
            v6 = oc_trace_closest(acc1,v2);
        };
        if (done) {
            /* break: integrator.cpp,1 */;
            break;
        };
        if (empty) {
            /* break: integrator.cpp,2 */;
            continue;
        };
        if (lit) {
            bool v7 = {};
            v7 = oc_trace_occlusion(acc1,v5);
            v4 = v7;
        };
        /* sample bsdf */;
        if (v4) {
            /* break: integrator.cpp,3 */;
            break;
        };
        v3 = v3 * weight;
        if (stop) {
            /* break: integrator.cpp,4 */;
            break;
        };
    };
    store(v3);
}
"""


class SplitTests(unittest.TestCase):
    def test_compact_round(self):
        stages, size = split(SOURCE)
        self.assertEqual(len(stages), 6)
        self.assertEqual(size % 16, 0)
        init, front, shadow, back, closest, finish = stages
        self.assertEqual(sum(stage.count("oc_trace_") for stage in stages), 2)
        self.assertIn("error139[8]=0u;error139[9]=0u", init)
        self.assertIn("if(issued139)", front)
        self.assertIn("if(part139==4u)", back)
        self.assertIn("oc_trace_occlusion(acc1,pending139)", shadow)
        self.assertIn("oc_trace_closest(acc1,pending139)", closest)
        for query, counter in ((shadow, 9), (closest, 8)):
            self.assertIn(f"pixel>=error139[{counter}]", query)
            self.assertLess(query.index("pixel=((uint*)"), query.index("oc_trace_"))
        self.assertIn("InterlockedAdd(error139[0]", finish)
        self.assertIn("store(v3);", finish)

    def test_uncompacted_control(self):
        stages, _ = split(SOURCE, compact=False)
        self.assertNotIn("WaveActiveBallot", "".join(stages))
        self.assertIn("oc_trace_closest(acc1,v2)", stages[4])

    def test_unsupported_programs(self):
        for key, replacement in [
            ("OC_SOFTWARE_TRACE 1", "OC_SOFTWARE_TRACE 0"),
            ("OC_WORKGROUP_X 32", "OC_WORKGROUP_X 64"),
            ("sample bsdf", "unknown"),
            ("integrator.cpp,2", "other.cpp,2"),
            ("v3 = 1;", "GroupMemoryBarrierWithGroupSync();"),
            ("oc_trace_closest(acc1", "oc_trace_closest(acc2"),
        ]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                split(SOURCE.replace(key, replacement))

    def test_generation_never_replaces_a_previous_capture(self):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "input.slang"
            output = Path(tmp) / "generated"
            src.write_bytes(SOURCE.replace("\n", "\r\n").encode())
            generate(src, output)
            self.assertEqual((output / "expected.slang").read_bytes(), SOURCE.encode())
            self.assertEqual(len(list(output.glob("stage*.slang"))), 6)
            with self.assertRaises(FileExistsError):
                generate(src, output)


if __name__ == "__main__":
    unittest.main()
