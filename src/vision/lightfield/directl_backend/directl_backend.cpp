#include "directl_backend.h"

#include <Windows.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <utility>

#include "directl/LightFieldCamera.h"
#include "directl/dlmap.h"
#include "io/formats/sog/loader.h"
#include "render/RayTracingPass.h"
#include "scene/SceneCameraPresets.h"

extern "C" IMAGE_DOS_HEADER __ImageBase;
namespace fs = std::filesystem;
namespace dl = directl;
using Microsoft::WRL::ComPtr;

namespace {
// Studio resolves these from its EXE path. An engine can load from any trusted
// build directory. Keep the override scoped to construction on this thread.
thread_local const fs::path* loading_from{};
struct AssetScope {
    const fs::path* previous;
    explicit AssetScope(const fs::path& base) : previous(std::exchange(loading_from, &base)) {}
    ~AssetScope() { loading_from = previous; }
};
}  // namespace

namespace directl {
std::string ExecutableDirectory() {
    if (!loading_from) throw std::logic_error("DirectL path requested outside asset loading");
    return loading_from->string();
}
std::string ResolveDirectLRoot() { return ExecutableDirectory(); }
}  // namespace directl

namespace corona::directl_native {
namespace {
using Clock = std::chrono::steady_clock;
constexpr float deg = 57.29577951308232f;

void check(HRESULT hr, const char* stage) {
    if (FAILED(hr)) throw std::runtime_error(std::string("DirectL ") + stage +
                                             " failed, HRESULT " + std::to_string(hr));
}

void check(const dl::Status& status) {
    if (!status.ok) throw std::runtime_error("DirectL: " + status.message);
}

fs::path runtime_directory(const fs::path& configured) {
    if (!configured.empty()) {
        if (!configured.is_absolute())
            throw std::invalid_argument("CORONA_DIRECTL_BIN requires an absolute directory");
        return fs::canonical(configured);
    }
    std::wstring path(32768, L'\0');
    const auto module = reinterpret_cast<HMODULE>(&__ImageBase);
    const auto count = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!count || count >= path.size()) throw std::runtime_error("Cannot locate the DirectL plugin");
    path.resize(count);
    return fs::path(path).parent_path() / "directl";
}

dl::DisplayProfile profile_for(const Config& cfg, const fs::path& root) {
    dl::DisplayProfile display;
    display.key = "7.9_2k";
    std::ifstream input(root / "configs/display_profiles.json");
    if (!input) throw std::runtime_error("Cannot open DirectL display profiles");
    const auto data = nlohmann::json::parse(input);
    const auto& p = data.at("profiles").at(display.key);
    display.nativeWidth = p.at("native_texture").at("width").get<uint32_t>();
    display.nativeHeight = p.at("native_texture").at("height").get<uint32_t>();
    // The quarter-size preview shares panel geometry but has no reuse maps.
    if (cfg.width == 384 && cfg.height == 512) {
        display.nativeWidth /= 4;
        display.nativeHeight /= 4;
    }
    display.lrQuilt.viewCount = p.at("lr_quilt").at("view_count").get<uint32_t>();
    display.optics.lineCountLx = p.at("optical").at("line_count_lx").get<float>();
    display.optics.tiltAngleDeg = p.at("optical").at("tilt_angle_deg").get<float>();
    display.optics.offsetPx = p.at("optical").at("offset_px").get<float>();
    display.lightFieldGeometry.focalPlaneAspect =
        p.at("light_field_geometry").at("focal_plane_aspect").get<float>();
    if (display.nativeWidth != cfg.width || display.nativeHeight != cfg.height ||
        display.lrQuilt.viewCount < 2 || display.optics.lineCountLx <= 0 ||
        display.lightFieldGeometry.focalPlaneAspect <= 0) {
        throw std::runtime_error("Invalid DirectL display geometry");
    }
    if (cfg.mode != "standard") {
        const auto path = root / "maps/catalog.json";
        dl::dlmap::MappedFile file(path);
        dl::dlmap::Sha256 digest;
        digest.Update(file.data(), file.size());
        display.rorSubpixelReuse.runtimeCatalog = {
            dl::runtime_mapping::kSchemaVersion, path.string(),
            dl::dlmap::Hex(digest.Finish()), display.key};
    }
    return display;
}

ComPtr<ID3D12Device> create_device() {
    ComPtr<IDXGIFactory6> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "DXGI factory");
    for (UINT i = 0; ; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        const auto hr = factory->EnumAdapterByGpuPreference(
            i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        check(hr, "adapter enumeration");
        DXGI_ADAPTER_DESC1 info{};
        check(adapter->GetDesc1(&info), "adapter description");
        if (info.VendorId != 0x10DE || (info.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        ComPtr<ID3D12Device> device;
        if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                       IID_PPV_ARGS(&device)))) return device;
    }
    throw std::runtime_error("DirectL requires a hardware NVIDIA D3D12 adapter");
}

std::array<float, 3> components(dl::Vec3 p) { return {p.x, p.y, p.z}; }
dl::Vec3 vec(const std::array<float, 3>& p) {
    if (!std::all_of(p.begin(), p.end(), [](float x) { return std::isfinite(x); }))
        throw std::invalid_argument("Non-finite DirectL camera vector");
    return {p[0], p[1], p[2]};
}

void apply_camera(const Camera& input, const Camera& preset, dl::CameraController& camera,
                  dl::DisplayProfile& display) {
    if (!(input.fov_y_degrees > 0.1f && input.fov_y_degrees < 170.0f))
        throw std::invalid_argument("DirectL vertical FOV must be in (0.1, 170) degrees");
    auto state = camera.State();
    state.position = vec(input.position);
    // Avoid rebuilding an unchanged basis: subpixel sampling is sensitive to
    // round-off in the camera vectors, especially when replaying a preset.
    if (input.forward != preset.forward || input.up != preset.up) {
        const auto forward = dl::Normalize(vec(input.forward));
        const auto right = dl::Cross(forward, dl::Normalize(vec(input.up)));
        if (!(dl::Length(right) > 1.e-5f)) throw std::invalid_argument("Degenerate DirectL basis");
        state.useExplicitBasis = true;
        state.explicitRight = dl::Normalize(right);
        state.explicitForward = forward;
        state.explicitUp = dl::Normalize(dl::Cross(state.explicitRight, forward));
        state.navigationUp = state.explicitUp;
    }
    if (input.fov_y_degrees != preset.fov_y_degrees) {
        state.fovYRadians = input.fov_y_degrees / deg;
        auto& geometry = display.lightFieldGeometry;
        geometry.horizontalFovDeg = 2 * std::atan(
            geometry.focalPlaneAspect * std::tan(state.fovYRadians * 0.5f)) * deg;
    }
    camera.SetState(state);
}
}  // namespace

struct Renderer::Impl {
    dl::Scene scene;
    dl::DisplayProfile display;
    dl::CameraController camera;
    dl::RorSubpixelSelection selection;
    dl::RayTracingPass pass;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12Resource> staging;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    HANDLE ready = nullptr;
    uint64_t submitted{}, frame{}, gaussian_count{};

    ~Impl() {
        pass.Shutdown();
        if (ready) CloseHandle(ready);
    }

    void init_readback() {
        D3D12_COMMAND_QUEUE_DESC desc{};
        desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check(device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue)), "queue");
        check(device->CreateCommandAllocator(desc.Type, IID_PPV_ARGS(&allocator)), "allocator");
        check(device->CreateCommandList(0, desc.Type, allocator.Get(), nullptr,
                                        IID_PPV_ARGS(&list)), "command list");
        check(list->Close(), "initial close");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "fence");
        ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!ready) throw std::runtime_error("Cannot create DirectL readback event");

        D3D12_RESOURCE_DESC image{};
        image.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        image.Width = display.nativeWidth;
        image.Height = display.nativeHeight;
        image.DepthOrArraySize = image.MipLevels = image.SampleDesc.Count = 1;
        image.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        uint64_t total{};
        device->GetCopyableFootprints(&image, 0, 1, 0, &layout, nullptr, nullptr, &total);
        D3D12_RESOURCE_DESC buffer{};
        buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        buffer.Width = total;
        buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = buffer.SampleDesc.Count = 1;
        buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_READBACK;
        heap.CreationNodeMask = heap.VisibleNodeMask = 1;
        check(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                    D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&staging)), "staging");
    }

    void init(const Config& cfg) {
        if (cfg.scene.empty() || cfg.scene.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") != std::string::npos)
            throw std::invalid_argument("Invalid DirectL scene identifier");
        if (!dl::ParseRorSubpixelMode(cfg.mode, selection.mode) ||
            cfg.mode != dl::RorSubpixelModeId(selection.mode))
            throw std::invalid_argument("DirectL mode must be standard, optical or viewpoint");
        selection.tier = dl::RorSubpixelTier::Performance;
        if (!((cfg.width == 1536 && cfg.height == 2048) ||
              (cfg.width == 384 && cfg.height == 512 && !selection.ReuseRequested())))
            throw std::invalid_argument("Use 1536x2048 or 384x512 (standard mode only)");
        const fs::path bin = runtime_directory(cfg.bin_dir);
        AssetScope lookup(bin);
        const auto asset = bin / "assets/scenes" / cfg.scene / "scene.sog";
        for (const auto& file : {asset, bin / "DirectLRayTracingBackend.dll",
                                bin / "DirectLRayTracing.ptx"})
            if (!fs::is_regular_file(file)) throw std::runtime_error("Missing " + file.string());

        display = profile_for(cfg, bin);
        const auto presets = dl::LoadSceneCameraPresets();
        check(presets.status);
        const auto* preset = presets.value.Match(asset.lexically_relative(bin).generic_string(), "SOG");
        if (!preset || preset->sceneId != cfg.scene)
            throw std::runtime_error("DirectL scene has no matching camera preset");
        camera.SetViewport(cfg.width, cfg.height);
        if (preset->hasExplicitBasis)
            camera.SnapToBasis(preset->position, preset->right, preset->up, preset->forward,
                               preset->fovYRadians);
        else
            camera.SnapToPose(preset->position, preset->forward, preset->fovYRadians);
        auto state = camera.State();
        state.nearPlane = preset->nearPlane;
        state.farPlane = preset->farPlane;
        state.orbitPivot = preset->orbitPivot;
        state.orbitDistance = preset->orbitDistance;
        state.lightfieldFocusDistance = preset->focusDistance;
        state.navigatorMode = dl::NavigatorMode::Orbit;
        camera.SetState(state);
        auto& geometry = display.lightFieldGeometry;
        geometry.arrayAngleDeg = preset->arrayAngleDeg;
        geometry.horizontalFovDeg = dl::ResolveSceneLightFieldHorizontalFovDeg(
            *preset, geometry.focalPlaneAspect);

        device = create_device();
        init_readback();
        check(pass.Initialize(device.Get(), display));
        if (selection.ReuseRequested() && !pass.SubpixelReuseAvailable(selection))
            throw std::runtime_error("DirectL reuse unavailable: " + pass.SubpixelReuseStatus());
        scene.sourcePath = asset.string();
        auto set = dl::io::SogLoader{}.Load(scene.sourcePath, cfg.scene);
        check(set.status);
        gaussian_count = set.value.gaussians.size();
        scene.sceneBounds = set.value.bounds;
        scene.splatSets.emplace_back(std::move(set.value));
        check(pass.BindScene(scene));
        if (!pass.Ready()) throw std::runtime_error(pass.StatusMessage());
    }

    void readback(uint8_t* rgba) {
        // The plugin synchronizes its CUDA end event before returning. Copy
        // that same shared texture without presenting or creating a swapchain.
        auto* texture = pass.PrepareDesktopPreview(list.Get());
        if (!texture) throw std::runtime_error("Missing DirectL output texture");
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = texture;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        list->ResourceBarrier(1, &barrier);
        D3D12_TEXTURE_COPY_LOCATION src{}, dst{};
        src.pResource = texture;
        src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.pResource = staging.Get();
        dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint = layout;
        list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
        list->ResourceBarrier(1, &barrier);
        pass.FinishDesktopPreview(list.Get());
        check(list->Close(), "record readback");
        ID3D12CommandList* commands[] = {list.Get()};
        queue->ExecuteCommandLists(1, commands);
        check(queue->Signal(fence.Get(), ++submitted), "queue signal");
        if (fence->GetCompletedValue() < submitted) {
            check(fence->SetEventOnCompletion(submitted, ready), "readback event");
            if (WaitForSingleObject(ready, 30000) != WAIT_OBJECT_0)
                throw std::runtime_error("DirectL readback timed out");
        }
        check(device->GetDeviceRemovedReason(), "D3D12 device");
        const size_t stride = display.nativeWidth * 4;
        const D3D12_RANGE read{0, size_t(staging->GetDesc().Width)};
        void* mapped = nullptr;
        check(staging->Map(0, &read, &mapped), "map readback");
        for (size_t y = 0; y < display.nativeHeight; ++y)
            std::memcpy(rgba + y * stride, static_cast<const uint8_t*>(mapped) +
                        layout.Offset + y * layout.Footprint.RowPitch, stride);
        const D3D12_RANGE no_writes{};
        staging->Unmap(0, &no_writes);
    }
};

Renderer::Renderer(const Config& cfg) : impl_(std::make_unique<Impl>()) { impl_->init(cfg); }
Renderer::~Renderer() = default;

Camera Renderer::default_camera() const {
    const auto& camera = impl_->camera;
    return {components(camera.State().position), components(camera.Forward()), components(camera.Up()),
            dl::LightFieldVerticalFovRadians(impl_->display, camera.State()) * deg};
}

FrameStats Renderer::render(uint8_t* rgba, size_t bytes, const Camera* input) {
    auto& r = *impl_;
    if (!rgba || bytes < size_t(r.display.nativeWidth) * r.display.nativeHeight * 4)
        throw std::invalid_argument("DirectL RGBA destination too small");
    auto display = r.display;
    auto camera = r.camera;
    if (input) apply_camera(*input, default_camera(), camera, display);
    check(r.allocator->Reset(), "allocator reset");
    check(r.list->Reset(r.allocator.Get(), nullptr), "command list reset");
    dl::RayTracingPass::FrameResult result{};
    const auto deadline = Clock::now() + std::chrono::seconds(120);
    for (;;) {
        // The public pass requires a non-null target even offscreen. With
        // presentPhysical=false the target is never accessed by DirectL.
        check(r.pass.Render(r.list.Get(), camera, display, r.staging.Get(),
                            display.nativeWidth, display.nativeHeight, false, r.selection,
                            1, r.frame++, result));
        if (result.subpixelReuseActive == r.selection.ReuseRequested()) break;
        // Loading a certified ray map is asynchronous. Never report a
        // transitional standard frame as an optical/viewpoint measurement.
        if (r.pass.MappingStatus().error_code || Clock::now() >= deadline)
            throw std::runtime_error("DirectL mapping activation: " + r.pass.SubpixelReuseStatus());
    }
    const uint64_t full = uint64_t(display.nativeWidth) * display.nativeHeight * 3;
    const uint64_t rays = result.subpixelReuseActive ? result.mappingSourceCount : full;
    if (rays == 0 || rays > full || !result.interlacedOutput ||
        result.outputWidth != display.nativeWidth || result.outputHeight != display.nativeHeight ||
        !(result.pluginMetrics.gpu_elapsed_ms > 0))
        throw std::runtime_error("Invalid DirectL output metadata");
    const auto start = Clock::now();
    r.readback(rgba);
    const double readback_ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    return {result.pluginMetrics.gpu_elapsed_ms, readback_ms, rays, r.gaussian_count, result.viewCount};
}
}  // namespace corona::directl_native
