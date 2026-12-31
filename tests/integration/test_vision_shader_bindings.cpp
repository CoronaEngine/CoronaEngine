#include "dsl/dsl.h"
#include <core/gpu_kernel.h>
#include "gpu_runtime/printer_counter.h"
#include "gpu_runtime/scene_data.h"
#ifdef _WIN32
#include "math/ktm_bridge.h"
#include <windows.h>
#endif

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

void check_shader_comment_identity();

namespace binding_test {
struct Record {
    unsigned id, tag;
};
struct WriteParams {
    ocarina::Buffer<unsigned> data;
    unsigned increment;
};
}
OC_STRUCT(binding_test, Record, id, tag) {};
VISION_GPU_PARAMS(binding_test, WriteParams, data, increment) {};

namespace {
using namespace ocarina;

void expect(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

constexpr uint2 field_size = make_uint2(1920u, 1080u);
constexpr auto mixed_layout = [](auto &r) { texture(r.id); buffer(r.tag); };

void check_field2d_allocations(Device &device) {
    auto &stats = MemoryStats::instance();
    const auto before = stats.snapshot().size();
    constexpr size_t pixels = field_size.x * field_size.y;
    {
        auto field = device.create_field2d<binding_test::Record>(field_size, mixed_layout, "field", pixels + 1);
        const auto live = stats.snapshot();
        expect(live.size() == before + 2 && live[before].kind != live[before + 1].kind,
               "Vision must track one Field2D buffer and one texture");
        for (size_t i = before; i < live.size(); ++i) {
            const auto words = live[i].kind == GpuAllocation::Kind::Buffer ? pixels + 1 : pixels;
            expect(live[i].name == "field" && live[i].size == words * sizeof(uint), "Field2D name or capacity");
        }
    }
    expect(stats.snapshot().size() == before, "Field2D resources must expire with their owner");
    std::cout << "PASS: Vision tracks Field2D allocations and lifetime\n";
}

void check_field2d_cache(Device &device, Stream &stream) {
    using namespace binding_test;
    auto first = device.create_field2d<Record>(field_size, mixed_layout);
    auto second = device.create_field2d<Record>(field_size, Storage::Buffer);
    auto third = device.create_field2d<Record>(field_size, mixed_layout);
    auto output = device.create_buffer<uint2>(1);
    auto prepare = [&](const Field2D<Record> &field, uint id) {
        Kernel store = [&](Uint value) {
            RecordVar r;
            r.id = value;
            r.tag = value + 1u;
            field.write(dispatch_idx().xy(), r);
        };
        stream << device.compile(store, "field2d_init")(id).dispatch(field_size);
        Kernel load = [&] {
            auto r = field.read(make_uint2(field_size.x - 1u, field_size.y - 1u));
            output.write(0u, make_uint2(r.id, r.tag));
        };
        return device.compile(load, "field2d_cache", {.reuse_static_program = true});
    };
    auto a = prepare(first, 11u), b = prepare(second, 22u), c = prepare(third, 33u);
    auto check = [&](auto &shader, uint id) {
        uint2 result{};
        stream << shader().dispatch(1u) << output.download(&result) << synchronize() << commit();
        expect(result.x == id && result.y == id + 1u, "cached Field2D shader used stale bindings");
    };
    check(a, 11u);
    check(b, 22u);
    check(c, 33u);
    check(a, 11u);
    std::cout << "PASS: Field2D layout switching preserves cached shader bindings\n";
}

#ifdef _WIN32
// Run in a fresh process. The failure occurs during DLL detach, after the hit
// has already been read back, so the process exit code is part of the test.
int check_ray_pipeline_exit() {
    Device device;
    if (!trace_capabilities(device.capabilities()).ray_tracing_pipeline) {
        std::cout << "SKIP: native ray tracing pipeline unavailable\n";
        return 77;
    }
    expect(GetModuleHandleW(L"VkLayer_khronos_validation.dll") != nullptr,
           "ray pipeline exit regression requires VK_LAYER_KHRONOS_validation");
    using Pipeline = ::RayTracePipeline<>;
    using AS = Pipeline::AccelerationStructure;
    constexpr auto storage = HardwareBuffer::Usage::StorageBuffer;
    const std::vector<float3> vertices{make_float3(-1.f, -1.f, 0.f), make_float3(1.f, -1.f, 0.f),
                                       make_float3(0.f, 1.f, 0.f)};
    const std::vector<uint> indices{0u, 1u, 2u};
    AS::TriangleRange range{};
    range.vertexStride = sizeof(float3);
    range.vertexCount = 3;
    range.indexCount = 3;
    range.triangleStride = 3 * sizeof(uint);
    AS mesh, tlas;
    auto stream = device.create_stream();
    stream << mesh.build(HardwareBuffer(vertices, storage), HardwareBuffer(indices, storage), range);
    const std::vector<Pipeline::Instance> instances{{mesh, bridge::as_ktm(make_float4x4(1.f))}};
    stream << tlas.build(instances, true) << synchronize() << commit();
    Accel scene{tlas};
    auto hits = device.create_buffer<TriangleHit>(2);
    Kernel kernel = [&](BufferVar<TriangleHit> out) {
        Uint i = dispatch_id();
        auto ray = make_ray(make_float3(cast<float>(i) * 4.f, 0.f, 1.f), make_float3(0.f, 0.f, -1.f));
        out.write(i, scene.trace_closest(ray));
    };
    {
        ShaderCompileOptions options;
        options.trace_mode = TraceMode::RayTracingPipeline;
        auto shader = device.compile(kernel, "ray-pipeline-exit", options);
        stream << shader(hits).dispatch(2u);
        // Drop the shader before submitting. The queued trace must keep the
        // pipeline and its binding table alive until GPU completion.
    }
    TriangleHit hit[2]{};
    stream << hits.download(hit) << synchronize() << commit();
    expect(hit[0].inst_id == 0u && hit[1].inst_id == InvalidUI32,
           "native ray pipeline must report one hit and one miss");
    std::cout << "PASS: validated RayTracingPipeline dispatch and readback" << std::endl;
    return 0;
}
#endif

void check_profiled_dispatch(Device &device, Stream &stream, const auto &shader) {
    struct StageProfiling {
        const char *key = "VISION_STAGE_PROFILE";
        std::optional<std::string> previous;
        void set(const char *value) const {
#ifdef _WIN32
            _putenv_s(key, value ? value : "");
#else
            if (value) setenv(key, value, 1); else unsetenv(key);
#endif
        }
        StageProfiling() {
            if (const char *value = std::getenv(key)) previous = value;
            set("1");
        }
        ~StageProfiling() { set(previous ? previous->c_str() : nullptr); }
    } profiling;

    auto output = device.create_buffer<uint>(6, "profiled output");
    auto owner = std::make_shared<int>(1);
    std::weak_ptr<int> lifetime = owner;
    uint actual[6]{};
    uint callbacks = 0, passes = 0;
    CommandBatch batch;
    batch << [&] {
        expect(!lifetime.expired(), "a later dispatch must still own its resources");
        ++callbacks;
    } << output.upload(actual) << retain_until_complete(std::move(owner))
      << shader(output).dispatch(make_uint2(3u, 2u)) << output.download(actual) << [&] {
        expect(callbacks == 1 && lifetime.expired(), "readback must follow dispatch completion");
        expect(actual[0] == 17u && actual[5] == 42u, "the callback must see both rows of GPU output");
        ++callbacks;
    };
    std::move(batch).for_each_pass([&](CommandBatch part, std::string_view name, uint width, uint height) {
        if (name.empty()) {
            expect(!width && !height, "only dispatches have an extent");
        } else {
            expect(name == "vision_compute_early_return" && width == 3u && height == 2u,
                   "profiling must retain the shader name and logical dispatch extent");
            ++passes;
        }
        stream << std::move(part);
    });
    stream << commit();
    expect(passes == 1 && callbacks == 2, "profiling must preserve one dispatch and both callbacks");
    std::cout << "PASS: dispatch profiling preserves metadata and command order\n";
}

void check_compute_early_return(Device &device, Stream &stream) {
    Kernel kernel = [](BufferVar<uint> output) {
        Uint i = dispatch_id();
        $if(i == 0u) {
            output.write(i, 17u);
            $return();
        };
        output.write(i, 42u);
    };
    auto shader = device.compile(kernel, "vision_compute_early_return");
    auto output = device.create_buffer<uint>(2, "compute early return");
    uint actual[2]{};
    stream << shader(output).dispatch(2u) << output.download(actual) << synchronize() << commit();
    expect(actual[0] == 17u && actual[1] == 42u,
           "a bare compute return must exit only the matching invocation");
    std::cout << "PASS: compute early return exits only the matching invocation\n";
    check_profiled_dispatch(device, stream, shader);
}

void check_shared_submission(Device &device) {
    auto vision = device.create_stream();
    auto buffer = device.create_buffer<uint>(3, "shared dispatch slice");
    auto middle = buffer.view(1, 1);
    Kernel kernel = [](binding_test::WriteParamsVar p) {
        p.data.write(0u, p.data.read(0u) + p.increment);
    };
    auto shader = device.compile(kernel, "vision_shared_dispatch");
    auto checked = device.create_buffer<uint>(1, "engine dispatch result");
    Kernel verify = [](BufferVar<uint> input, BufferVar<uint> output) {
        output.write(0u, input.read(1u) * 2u);
    };
    Corona::Gpu::KernelRecorder recorder{compile_kernel(verify, device.capabilities(), "engine_shared_dispatch")};
    uint initial[] = {11u, 41u, 22u};
    auto upload = buffer.upload(initial);
    initial[1] = 0;
    auto owner = std::make_shared<int>(1);
    std::weak_ptr<int> lifetime = owner;
    vision << std::move(upload) << shader({middle.descriptor(), 1u}).dispatch(1u)
           << retain_until_complete(std::move(owner)) << commit();
    const auto produced = vision.last_submission();
    expect(produced.data && !lifetime.expired(), "submission must hold resources until completion");
    auto extra = std::make_shared<int>(2);
    std::weak_ptr<int> extraLifetime = extra;
    vision << retain_until_complete(std::move(extra)) << commit();
    expect(vision.last_submission().data == produced.data && !extraLifetime.expired(),
           "a host-only flush must extend the previous GPU submission");

    // Vision writes a slice. The engine reads the same allocation through its full descriptor.
    Corona::Gpu::Queue engine;
    engine.wait(produced);
    auto stream = engine.stream();
    expect(recorder.record(stream, 1u, buffer.descriptor(), checked.descriptor()) == 1,
           "the engine queue must record one verification dispatch");
    const auto done = stream << Corona::Gpu::commit();
    expect(done.data && !lifetime.expired(), "the engine must depend on the live Vision submission");
    vision.wait(done);
    uint result[3]{}, doubled{};
    vision << checked.download(&doubled) << buffer.download(result) << synchronize() << commit();
    Corona::Gpu::Queue::wait_completed(done);
    Corona::Gpu::Queue::wait_completed(produced);
    expect(doubled == 84u, "the engine must wait for the Vision write to the shared buffer");
    expect(result[0] == 11u && result[1] == 42u && result[2] == 22u,
           "queued upload and structured buffer arguments must preserve slice offsets");
    expect(lifetime.expired() && extraLifetime.expired(), "completion must release retained owners");
    std::cout << "PASS: Vision and engine exchange one GPU allocation across queues\n";
}

void check_printer_counter(Device &device) {
    gpu::initialize_diagnostics();
    auto stream = device.create_stream();
    const GpuBuffer<uint> words{Env::printer().buffer()};
    const auto last = words.view(words.size() - 1u, 1u);
    gpu::PrinterCounter first, second;
    auto submit = [&](gpu::PrinterCounter &counter, uint count) {
        stream << last.upload(&count);
        expect(counter.enqueue(stream), "enabled printer must queue its counter");
        // A following write must not change the snapshot. Like the final
        // display pass, it should run before the only host wait in this batch.
        stream << last.clear() << synchronize() << commit();
        return stream.last_submission().serial;
    };
    const auto serial = submit(first, 7u);
    expect(submit(second, 13u) == serial + 1u, "printer polling must not split the submission");
    expect(first.read_after_sync() == 7u && second.read_after_sync() == 13u,
           "pipeline counters must retain independent snapshots of the last word");
    submit(first, 0u);
    expect(first.read_after_sync() == 0u, "an empty frame must clear the previous counter");

    Env::set_printer_enabled(false);
    expect(!first.enqueue(stream), "disabled printer must skip counter polling");
    Env::set_printer_enabled(true);
    Env::set_valid_check(true);
    expect(!first.enqueue(stream), "full validation readback must skip counter polling");
    Env::set_valid_check(false);
    std::cout << "PASS: printer counter sampled at the frame fence\n";
}

void check_registered_views(Device &device, Stream &stream) {
    auto table = device.create_bindless_array();
    RegistrableManaged<uint> input{table};
    input.reset_all(device, 4u, "registered frames");
    input.host_buffer() = {21u, 22u, 31u, 32u};
    input.upload_immediately();
    input.register_self(2u, 2u);
    auto output = device.create_buffer<uint>(2u, "selected frame");
    Kernel kernel = [&](BufferVar<uint> result) {
        Uint i = dispatch_id();
        result.write(i, input.read(i));
    };
    auto shader = device.compile(kernel, "registered_frame_view");
    uint actual[2]{};
    stream << shader(output).dispatch(2u) << output.download(actual) << synchronize() << commit();
    expect(actual[0] == 31u && actual[1] == 32u, "registered frame must include its element offset");

    const uint slot = input.index().hv();
    input.register_self(0u, 2u);
    stream << shader(output).dispatch(2u) << output.download(actual) << synchronize() << commit();
    expect(input.index().hv() == slot && actual[0] == 21u && actual[1] == 22u,
           "rebinding the first frame must reuse the slot and the compiled shader");

    ByteBufferView bytes{ByteBuffer{input.view(2u, 2u).descriptor()}};
    expect(bytes.size() == sizeof(actual), "the byte view must stay bounded to one frame");
    bytes.download_immediately(actual);
    expect(actual[0] == 31u && actual[1] == 32u, "the byte view must apply its offset exactly once");
    input.clear_all();
    expect(input.empty() && !input.device_buffer().valid() && input.name() == "registered frames",
           "clearing managed storage must preserve the logical resource name");
    std::cout << "PASS: registered and byte views preserve frame slices\n";
}

void check_counted_buffer(Device &device, Stream &stream) {
    auto table = device.create_bindless_array();
    RegistrableCountedBuffer<uint> list;
    list.allocate(device, table, 3u, "bounded list");
    list.clear_immediately();
    Kernel append = [&] {
        $for(Uint i = 0u; i < 5u; ++i) {
            list.push_back(i + 11u);
        };
    };
    auto shader = device.compile(append, "bounded_list_append");
    stream << shader().dispatch(1u);
    const auto values = list.readback(stream);
    expect(values.size() == 3u && values[0] == 11u && values[1] == 12u && values[2] == 13u,
           "overflow must preserve the counted buffer payload and its capacity");
    list.clear_immediately();
    expect(list.readback(stream).empty(), "clearing the counted buffer must reset its counter");

    // Store the position and the three shading axes in four columns.
    RegistrableCountedBuffer<float3x4> frames;
    frames.allocate(device, table, 1u, "shading frames");
    frames.clear_immediately();
    Kernel record = [&] {
        Float3x4 frame = make_float3x4(make_float3(1.f, 2.f, 3.f), make_float3(4.f, 5.f, 6.f),
                                       make_float3(7.f, 8.f, 9.f), make_float3(10.f, 11.f, 12.f));
        frames.push_back(frame);
    };
    auto record_shader = device.compile(record, "shading_frame_append");
    stream << record_shader().dispatch(1u);
    const auto readback = frames.readback(stream);
    expect(readback.size() == 1u && readback[0][0].x == 1.f && readback[0][2].y == 8.f &&
               readback[0][3].z == 12.f, "shading frame columns must retain their native layout");
    std::cout << "PASS: append and clear preserve counted buffer bounds\n";
}

void check_lut_boundaries(Device &device, Stream &stream) {
    // Material tables address the full [0, 1] interval, including normal
    // incidence. Repeat would blend opposite rows at both endpoints.
    auto table = device.create_bindless_array();
    RegistrableTexture3D lut{table};
    lut.device_tex() = device.create_texture3d(make_uint3(2u), PixelStorage::FLOAT2, "sampler LUT");
    float2 values[8]{};
    for (unsigned i = 0; i < 8; ++i) values[i] = make_float2(i & 2u ? 6.f : 2.f);
    lut.device_tex().upload_immediately(values);
    lut.register_self();
    auto output = device.create_buffer<float>(3u);
    Kernel kernel = [&](BufferVar<float> result) {
        Uint i = dispatch_id();
        Float3 uvw = make_float3(0.25f, cast<float>(i) * 0.5f, 0.25f);
        Float2 sample = table.tex3d_var(lut.index_var()).sample(2, uvw).as_vec2();
        result.write(i, sample.x);
    };
    auto shader = device.compile(kernel, "material_lut_boundaries");
    float actual[3]{};
    stream << shader(output).dispatch(3u) << output.download(actual) << synchronize() << commit();
    expect(actual[0] == 2.f && actual[1] == 4.f && actual[2] == 6.f,
           "3D LUTs must interpolate internally and mirror at both boundaries");
    std::cout << "PASS: material LUT endpoints and linear filtering\n";
}

void check_retired_buffer_slots(Device &device, Stream &stream) {
    auto table = device.create_bindless_array();
    auto make_input = [&](uint value) {
        RegistrableBuffer<uint> input{table};
        input.super() = device.create_buffer<uint>(1, "recycled input");
        input.upload_immediately(&value);
        input.register_single();
        return input;
    };
    auto first = make_input(13u);
    auto neighbor = make_input(37u);
    const uint index = first.index().hv();
    Kernel kernel = [&](BufferVar<uint> result) {
        result.write(0u, first.read(0u));
        result.write(1u, neighbor.read(0u));
    };
    auto shader = device.compile(kernel, "retired_buffer_slots");
    auto output = device.create_buffer<uint>(2u);
    auto pending = shader(output).dispatch(1u);
    first = {};
    expect(table.byte_buffer_view(index).size_in_byte() == 0, "retired buffer still occupies its slot");
    auto replacement = make_input(71u);
    expect(replacement.index().hv() == index && table.buffer_num() == 2u, "replacement must reuse the empty slot");
    uint actual[2]{};
    stream << std::move(pending) << output.download(actual) << synchronize() << commit();
    expect(actual[0] == 13u && actual[1] == 37u, "recorded commands must retain their original buffers");
    stream << shader(output).dispatch(1u) << output.download(actual) << synchronize() << commit();
    expect(actual[0] == 71u && actual[1] == 37u, "the next dispatch must see only the changed slot");
    std::cout << "PASS: recycled buffers preserve recorded commands and adjacent bindings\n";
}

void check_retired_texture_slots(Device &device, Stream &stream) {
    auto table = device.create_bindless_array();
    auto image = device.create_texture2d(make_uint2(1u), PixelStorage::FLOAT4, "live image");
    RegistrableTexture3D lut{table};
    lut.device_tex() = device.create_texture3d(make_uint3(1u), PixelStorage::FLOAT4, "live LUT");
    const float4 color = make_float4(1.f, 2.f, 3.f, 4.f);
    image.upload_immediately(&color);
    lut.device_tex().upload_immediately(&color);
    table.emplace(image);
    table.emplace(image);
    lut.register_self();
    table.emplace(lut.device_tex());

    Kernel kernel = [&](BufferVar<float4> result) {
        Uint i = dispatch_id();
        result.write(i, table.tex2d_var(i).sample(4u, make_float2(0.5f)).as_vec4());
        result.write(i + 2u, table.tex3d_var(i).sample(4u, make_float3(0.5f)).as_vec4());
    };
    auto shader = device.compile(kernel, "retired_texture_slots");
    auto output = device.create_buffer<float4>(4u);
    auto check = [&](float4 first) {
        float4 actual[4]{};
        stream << shader(output).dispatch(2u) << output.download(actual) << synchronize() << commit();
        for (uint c = 0; c < 4u; ++c) {
            expect(actual[0][c] == first[c] && actual[2][c] == first[c], "incorrect retired texture sample");
            expect(actual[1][c] == color[c] && actual[3][c] == color[c], "neighbor texture slot shifted");
        }
    };
    check(color);
    table.remove_texture2d(0u);
    lut.unregister();
    check(make_float4(0.f));
    table.set_texture2d(0u, image);
    table.set_texture3d(0u, lut.device_tex());
    check(color);
    std::cout << "PASS: retired 2D and 3D texture slots keep their indices and can be rebound\n";
}

void check_texture_stats(Device &device) {
    auto &stats = MemoryStats::instance();
    const size_t buffers = stats.buffer_size();
    const size_t count = stats.snapshot().size();
    {
        auto texture = device.create_texture2d(make_uint2(4u, 2u), PixelStorage::FLOAT4, "stats image");
        const auto live = stats.snapshot();
        expect(live.size() == count + 1 && live.back().name == "stats image" &&
                   live.back().kind == GpuAllocation::Kind::Texture && live.back().size == 8u * sizeof(float4),
               "the live texture must report its name and pixel storage size");
        expect(stats.buffer_size() == buffers, "buffer statistics must exclude texture memory");
        const auto memory = stats.device_memory();
        expect(memory.heapBytes && memory.heapBytes == ComputePipeline<>::capabilities().deviceLocalMemoryBytes,
               "Vision must report the capacity of the main Horizon device");
        expect(memory.unusedBytes() + memory.allocationBytes == memory.blockBytes,
               "device-local block space must account for allocations and unused space");
        expect(stats.snapshot().size() == live.size() && stats.buffer_size() == buffers,
               "sampling GPU memory must not add logical Vision resources");
        std::cout << "Device memory: " << memory.blockBytes << " bytes in " << memory.blockCount
                  << " blocks, " << memory.allocationBytes << " bytes in " << memory.allocationCount
                  << " allocations, " << memory.unusedBytes() << " bytes unused";
        if (memory.driver)
            std::cout << ", driver usage/budget " << memory.driver->usageBytes << "/" << memory.driver->budgetBytes;
        std::cout << '\n';
    }
    expect(stats.snapshot().size() == count, "texture statistics must expire with the last owner");
    std::cout << "PASS: texture statistics track resource lifetime independently of buffers\n";
}

void check_uniform_capture(Device &device, Stream &stream) {
    EncodedData<uint> binding{17u};
    auto output = device.create_buffer<uint>(1, "binding parameter result");
    Kernel kernel = [&](BufferVar<uint> result) {
        result.write(0u, binding.as_parameter());
    };
    auto shader = device.compile(kernel, "binding_parameter_capture");
    uint actual{};
    stream << shader(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 17u, "captured uniform must reach the kernel parameter block");
    binding = 29u;
    stream << shader(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 29u, "dispatch must read the current binding, not a compile-time snapshot");
    auto other_output = device.create_buffer<uint>(1, "queued binding result");
    binding = 31u;
    auto first_dispatch = shader(output).dispatch(1u);
    binding = 47u;
    auto second_dispatch = shader(other_output).dispatch(1u);
    binding = 99u;
    uint other_actual{};
    stream << first_dispatch << second_dispatch << output.download(&actual)
           << other_output.download(&other_actual) << synchronize() << commit();
    expect(actual == 31u && other_actual == 47u,
           "queued dispatches must retain their own parameter snapshots");
    EncodedData<uint> moved{std::move(binding)};
    binding = 103u;
    moved = 61u;
    stream << shader(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 61u, "moving a parameter owner must preserve existing shader bindings");
    auto copied = moved;
    copied = 73u;
    expect(moved.hv() == 61u, "copying a parameter must keep values independent");
    EncodedData<uint> restored;
    restored = std::move(moved);
    moved = 79u;
    restored.hv() = 83u;
    stream << shader(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 83u, "restore-style move assignment and host reference writes must reach the shader");
    EncodedData<uint> replacement{97u};
    restored = replacement;
    replacement = 101u;
    stream << shader(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 97u, "copy assignment must update an existing captured owner without rebinding it");
    const std::function<uint()> getter = [] { return 123u; };
    bool rejected = false;
    try { restored = getter; } catch (const std::logic_error &) { rejected = true; }
    expect(rejected, "captured parameters must reject getter replacement in release builds too");
    EncodedData<uint> computed;
    computed = getter;
    rejected = false;
    try { restored = computed; } catch (const std::logic_error &) { rejected = true; }
    expect(rejected, "copy assignment must not convert a captured parameter into a getter");
    stream << shader(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 97u, "rejected getter replacement must preserve the live captured value");
    std::cout << "PASS: captured uniform refreshes at dispatch\n";
}

void check_compute_cache() {
    // Lookup only. No synthetic bytecode is submitted to the driver.
    auto device = gpu::make_compute_cache();
    KernelVariant variant;
    variant.compute.spirv = {1u, 2u};
    auto lookup = [&] { return gpu::make_cache("rebind", device.get(), &variant); };
    auto original = lookup();
    variant.compute.spirv.back() = 3u;
    expect(lookup() != original, "a changed compute module must miss even under the same pass name");
    variant.compute.spirv.back() = 2u;
    expect(lookup() == original, "restoring the original topology must find its compute pipeline");
    variant.compute.pushBytes = 4u;
    expect(lookup() != original, "push layout is part of the compute pipeline");
    variant.compute.pushBytes = 0u;
    variant.compute.uniformBytes = 16u;
    expect(lookup() != original, "uniform layout is part of the compute pipeline");
    variant.compute.uniformBytes = 0u;
    variant.compute.entryPoint = "alternate";
    expect(lookup() != original, "compute entry points cannot share a pipeline");
    variant.compute.entryPoint = "main";
    auto other = gpu::make_compute_cache();
    expect(gpu::make_cache("rebind", other.get(), &variant) != original, "devices cannot share a pipeline");
    expect(gpu::make_cache("rebind", device.get(), nullptr) != gpu::make_cache("rebind", device.get(), nullptr),
           "runtime branch selection must keep separate program caches");
    for (uint i = 0; i < 128u; ++i) {
        variant.compute.spirv.back() = i + 4u;
        (void)lookup();
    }
    variant.compute.spirv.back() = 2u;
    expect(lookup() != original, "the device must evict old compute pipelines");
    std::cout << "PASS: compute pipeline identity, device isolation and eviction\n";
}

void check_registered_buffer_identity(Device &device, Stream &stream) {
    auto table = device.create_bindless_array();
    RegistrableBuffer<uint> first{table};
    RegistrableBuffer<uint> second{table};
    first.super() = device.create_buffer<uint>(1, "binding first");
    second.super() = device.create_buffer<uint>(1, "binding second");
    first.register_self();
    // This unused registration deliberately changes allocation history.
    auto padding = device.create_buffer<uint>(1, "binding padding");
    (void)table.emplace(padding);
    second.register_self();
    expect(first.index().hv() != second.index().hv(), "fixture must use different bindless indices");
    uint first_value = 13u, second_value = 71u;
    first.upload_immediately(&first_value);
    second.upload_immediately(&second_value);
    auto make_kernel = [](const RegistrableBuffer<uint> &input) {
        return Kernel{[&](BufferVar<uint> result) { result.write(0u, input.read(0u)); }};
    };
    auto a = make_kernel(first);
    auto b = make_kernel(second);
    expect(a.function()->hash() == b.function()->hash(),
           "same shader must have the same identity when bindless allocation history changes");
    const ShaderCompileOptions options{.reuse_static_program = true};
    auto shader_a = device.compile(a, "registered_binding_cache", options);
    shader_a.prewarm_compute();
    auto shader_b = device.compile(b, "registered_binding_cache", options);
    shader_b.prewarm_compute();
    auto output = device.create_buffer<uint>(1, "registered binding result");
    uint actual{};
    stream << shader_a(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 13u, "first cached shader must use its own binding");
    stream << shader_b(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 71u, "cache reuse must bind the second buffer rather than the first one");
    stream << shader_a(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 13u, "rebinding a shared program must leave earlier captures intact");
    Kernel changed = [&](BufferVar<uint> result) { result.write(0u, second.read(0u) + 1u); };
    auto specialized = device.compile(changed, "registered_binding_cache", options);
    stream << specialized(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 72u, "a changed expression must invalidate the static program");
    bool use_first = true;
    Kernel dynamic = [&](BufferVar<uint> result) {
        $if(use_first) { result.write(0u, first.read(0u)); }
        $else { result.write(0u, second.read(0u)); };
    };
    auto selected = device.compile(dynamic, "registered_binding_cache", options);
    stream << selected(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 13u, "host-selected shader must use its current branch");
    use_first = false;
    stream << selected(output).dispatch(1u) << output.download(&actual) << synchronize() << commit();
    expect(actual == 71u, "static program reuse must not freeze a host branch");
    std::cout << "PASS: registered buffers share shader identity and retain independent bindings\n";
}
}

int main(int argc, char **argv) {
    try {
#ifdef _WIN32
        if (argc == 2 && std::string_view{argv[1]} == "--ray-pipeline-exit") return check_ray_pipeline_exit();
#endif
        Env::set_valid_check(false);
        if (argc != 2 || std::string_view{argv[1]} != "--bindings-only") check_shader_comment_identity();
        if (argc == 2 && std::string_view{argv[1]} == "--comments-only") return 0;
        auto device = Device{};
        auto stream = device.create_stream();
        check_field2d_allocations(device);
        check_field2d_cache(device, stream);
        check_compute_early_return(device, stream);
        check_shared_submission(device);
        check_printer_counter(device);
        check_uniform_capture(device, stream);
        check_compute_cache();
        check_registered_buffer_identity(device, stream);
        check_registered_views(device, stream);
        check_counted_buffer(device, stream);
        check_lut_boundaries(device, stream);
        check_retired_buffer_slots(device, stream);
        check_retired_texture_slots(device, stream);
        check_texture_stats(device);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
