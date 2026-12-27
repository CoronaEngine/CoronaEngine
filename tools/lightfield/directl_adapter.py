"""Apply a bounded working set to the pinned DirectLStudio build copy only."""
from __future__ import annotations

import hashlib
from pathlib import Path

BACKEND = Path("src/renderers/raytrace/src/RayTracingBackend.cpp")
PRISTINE = "61d84f739d5280b8dd4035419064e457f2fc3ad83e909b125480ae765d5772f9"


def bounded_backend(original: str) -> str:
    """Reuse upstream stripe/offset logic. No change to sampling or compositing."""
    if hashlib.sha256(original.encode()).hexdigest() != PRISTINE:
        raise ValueError("Unexpected RayTracingBackend.cpp. Use the pinned source archive.")
    # Upper bound ~366 MiB for the four hit arrays, versus 4578 MiB upstream.
    out = original.replace("ppll_forward_size = 300000000;", "ppll_forward_size = 24000000;")
    start = out.index("constexpr int kFullFrameRorPixelLimit")
    end = out.index("struct RayTracingConfig", start)
    out = out[:start] + "constexpr int kRayBudget = 65536;\n\n" + out[end:]
    start = out.index("    const int native_pixels =", out.index("int directl_ror_render_height("))
    end = out.index("\n}", start)
    out = out[:start] + (
        "    // A stripe contains three independently traced channels per native pixel.\n"
        "    return std::clamp(kRayBudget / (3 * native_width), 1, native_height);"
    ) + out[end:]
    # Standard mode already retries a shorter stripe when its hit buffer fills.
    # In reuse mode a failed chunk must be retraced at the SAME source offset.
    out = out.replace("const uint32_t chunk_capacity =", "uint32_t chunk_capacity =")
    out = out.replace("source_offset < total_sources; source_offset += chunk_capacity)",
                      "source_offset < total_sources; )")
    old = 'throw std::runtime_error("PPLL overflow in ROR reuse chunk; reduce the source chunk size");'
    out = out.replace(old, """events.write_stop.record(stream);
                    if (chunk_count <= 1u) {
                        throw std::runtime_error("PPLL overflow at a single ROR source");
                    }
                    chunk_capacity = chunk_count / 2u;
                    continue;""")
    end = out.index("                events.write_stop.record(stream);",
                    out.index("cudaError_t scatter_error ="))
    out = out[:end] + "                source_offset += chunk_count;\n" + out[end:]
    # Static TLAS: OptiX consumes instance descriptors and scratch storage only
    # while building. Wait for the build stream before reclaiming either one.
    # Retain both traversal outputs and the Gaussian attribute buffers.
    finish = "tlas_buffer_sizes.outputSizeInBytes, &tlas_handle, nullptr, 0));"
    if out.count(finish) != 1:
        raise ValueError("Unexpected TLAS construction site")
    out = out.replace(finish, finish + """
        CUDA_CHECK(cudaStreamSynchronize(nullptr));
        CUDA_CHECK(cudaFree(reinterpret_cast<void*>(device_temp_tlas_buffer)));
        device_temp_tlas_buffer = 0;
        CUDA_CHECK(cudaFree(reinterpret_cast<void*>(device_instances)));
        device_instances = 0;
        tlas_input.instanceArray.instances = 0;""")
    return out


def configure_backend(source: Path, original: str, bounded: bool) -> None:
    destination = source / BACKEND
    limited = bounded_backend(original)
    selected = limited if bounded else original
    current = destination.read_text(encoding="utf-8")
    if current not in (original, limited):
        raise ValueError(f"Refusing to overwrite local edits in {destination}")
    if selected != current:
        destination.write_text(selected, encoding="utf-8", newline="\n")
