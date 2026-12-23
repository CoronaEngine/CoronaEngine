// Instrument only primary ONE_TIME_SUBMIT buffers from Horizon's vkQueueSubmit2 path.
// The layer never changes the application's enabled features, waits, or submit infos.
#define VK_NO_PROTOTYPES
extern "C" {
#include <vulkan/vk_layer.h>
}
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Ns = std::chrono::nanoseconds;
constexpr uint32_t capacity = 16384;  // Non-recycled timestamp slots, two per recording.
constexpr uint32_t missing = UINT32_MAX;

template<typename Handle>
void* key(Handle h) { return *reinterpret_cast<void* const*>(h); }

struct Instance {
    VkInstance handle;
    PFN_vkGetInstanceProcAddr next;
    PFN_GetPhysicalDeviceProcAddr nextPhysical;
};

struct Recording {
    uint32_t family = missing;
    uint32_t slot = missing;
    uint32_t dispatches = 0;
    uint32_t draws = 0;
    const char* status = "unknown_command_buffer";
};

struct Submit {
    uint64_t sequence, cpuNs;
    uint32_t waitCount, signalCount;
    Recording recording;
};

struct Device {
    VkDevice handle{};
    PFN_vkGetDeviceProcAddr next{};
    VkPhysicalDeviceProperties properties{};
    std::vector<VkQueueFamilyProperties> families;
    VkQueryPool pool{};
    uint32_t cursor{};
    bool hostReset{};
    bool exported{};
    std::unordered_map<VkCommandPool, uint32_t> poolFamilies;
    std::unordered_map<VkCommandBuffer, Recording> commands;
    std::vector<Submit> submissions;
    std::vector<std::pair<uint64_t, VkResult>> waits;
    uint32_t ordinal{};
#ifdef CE_PROFILE_PIPELINE_CREATION
    struct Module { size_t bytes{}; uint64_t fingerprint{}; };
    struct PipelineCall { Module module; uint32_t count; int64_t elapsed; VkResult status; };
    std::unordered_map<VkShaderModule, Module> modules;
    std::vector<PipelineCall> pipelines;
#endif

#define DECLARE(name) PFN_vk##name name{}
    DECLARE(CreateCommandPool);
#ifdef CE_PROFILE_PIPELINE_CREATION
    DECLARE(CreateShaderModule);
    DECLARE(DestroyShaderModule);
    DECLARE(CreateComputePipelines);
#endif
    DECLARE(AllocateCommandBuffers);
    DECLARE(BeginCommandBuffer);
    DECLARE(EndCommandBuffer);
    DECLARE(CmdResetQueryPool);
    DECLARE(CmdWriteTimestamp);
    DECLARE(CmdDispatch);
    DECLARE(CmdDraw);
    DECLARE(CmdDrawIndexed);
    DECLARE(QueueSubmit2);
    DECLARE(WaitSemaphores);
    DECLARE(GetQueryPoolResults);
    DECLARE(DeviceWaitIdle);
    DECLARE(DestroyQueryPool);
    DECLARE(DestroyDevice);
#undef DECLARE
};

struct State {
    std::mutex mutex;
    uint32_t devicesCreated{};
    uint64_t submissions{};
    std::unordered_map<void*, Instance> instances;
    std::unordered_map<void*, std::unique_ptr<Device>> devices;
};

State& state() {
    static auto* s = new State;
    return *s;
}

template<class Handle>
Device& device(Handle handle) {
    std::lock_guard lock(state().mutex);
    return *state().devices.at(key(handle));
}

template<class Handle>
Instance instance(Handle handle) {
    std::lock_guard lock(state().mutex);
    return state().instances.at(key(handle));
}

template<class Info>
Info* getLink(const void* p, VkStructureType type) {
    for (auto node = static_cast<const VkBaseInStructure*>(p); node; node = node->pNext) {
        if (node->sType != type) continue;
        auto* info = reinterpret_cast<const Info*>(node);
        if (info->function == VK_LAYER_LINK_INFO) return const_cast<Info*>(info);
    }
    return nullptr;
}

bool hasHostReset(const void* p) {
    for (auto node = static_cast<const VkBaseInStructure*>(p); node; node = node->pNext) {
        if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES)
            return reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(node)->hostQueryReset;
        if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES)
            return reinterpret_cast<const VkPhysicalDeviceHostQueryResetFeatures*>(node)->hostQueryReset;
    }
    return false;
}

VKAPI_ATTR VkResult VKAPI_CALL createInstance(const VkInstanceCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkInstance* out) {
    auto* chain = getLink<VkLayerInstanceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
    auto* link = chain->u.pLayerInfo;
    Instance s{VK_NULL_HANDLE, link->pfnNextGetInstanceProcAddr, link->pfnNextGetPhysicalDeviceProcAddr};
    chain->u.pLayerInfo = link->pNext;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(s.next(nullptr, "vkCreateInstance"));
    if (!create) return VK_ERROR_INITIALIZATION_FAILED;
    VkResult r = create(info, allocator, out);
    if (r == VK_SUCCESS) {
        std::lock_guard lock(state().mutex);
        s.handle = *out;
        state().instances[key(*out)] = s;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL destroyInstance(VkInstance handle, const VkAllocationCallbacks* allocator) {
    auto s = instance(handle);
    auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(s.next(handle, "vkDestroyInstance"));
    auto k = key(handle);
    destroy(handle, allocator);
    std::lock_guard lock(state().mutex);
    state().instances.erase(k);
}

VKAPI_ATTR VkResult VKAPI_CALL createDevice(VkPhysicalDevice physical, const VkDeviceCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkDevice* out) {
    auto* chain = getLink<VkLayerDeviceCreateInfo>(info->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo) return VK_ERROR_INITIALIZATION_FAILED;
    auto* link = chain->u.pLayerInfo;
    auto next = link->pfnNextGetDeviceProcAddr;
    auto s = instance(physical);
    auto create = reinterpret_cast<PFN_vkCreateDevice>(link->pfnNextGetInstanceProcAddr(s.handle, "vkCreateDevice"));
    chain->u.pLayerInfo = link->pNext;
    if (!create) return VK_ERROR_INITIALIZATION_FAILED;
    auto d = std::make_unique<Device>();
    d->hostReset = hasHostReset(info->pNext);
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(s.next(s.handle, "vkGetPhysicalDeviceProperties"));
    auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        s.next(s.handle, "vkGetPhysicalDeviceQueueFamilyProperties"));
    properties(physical, &d->properties);
    uint32_t count = 0;
    families(physical, &count, nullptr);
    d->families.resize(count);
    families(physical, &count, d->families.data());
    VkResult r = create(physical, info, allocator, out);
    if (r != VK_SUCCESS) return r;
    d->handle = *out;
    d->next = next;
#define LOAD(name) d->name = reinterpret_cast<PFN_vk##name>(next(*out, "vk" #name))
    LOAD(CreateCommandPool);
#ifdef CE_PROFILE_PIPELINE_CREATION
    LOAD(CreateShaderModule);
    LOAD(DestroyShaderModule);
    LOAD(CreateComputePipelines);
#endif
    LOAD(AllocateCommandBuffers);
    LOAD(BeginCommandBuffer);
    LOAD(EndCommandBuffer);
    LOAD(CmdResetQueryPool);
    LOAD(CmdWriteTimestamp);
    LOAD(CmdDispatch);
    LOAD(CmdDraw);
    LOAD(CmdDrawIndexed);
    LOAD(QueueSubmit2);
    LOAD(WaitSemaphores);
    LOAD(GetQueryPoolResults);
    LOAD(DeviceWaitIdle);
    LOAD(DestroyQueryPool);
    LOAD(DestroyDevice);
#undef LOAD
    auto createPool = reinterpret_cast<PFN_vkCreateQueryPool>(next(*out, "vkCreateQueryPool"));
    VkQueryPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    poolInfo.queryCount = capacity;
    poolInfo.queryType = VK_QUERY_TYPE_TIMESTAMP;
    if (createPool(*out, &poolInfo, nullptr, &d->pool) != VK_SUCCESS) d->pool = VK_NULL_HANDLE;
    if (d->pool && d->hostReset) {
        auto reset = reinterpret_cast<PFN_vkResetQueryPool>(next(*out, "vkResetQueryPool"));
        if (reset) reset(*out, d->pool, 0, capacity);
        else d->hostReset = false;
    }
    std::lock_guard lock(state().mutex);
    d->ordinal = ++state().devicesCreated;
    state().devices[key(*out)] = std::move(d);
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL createCommandPool(VkDevice h, const VkCommandPoolCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkCommandPool* out) {
    auto& d = device(h);
    VkResult r = d.CreateCommandPool(h, info, allocator, out);
    if (r == VK_SUCCESS) {
        std::lock_guard lock(state().mutex);
        d.poolFamilies[*out] = info->queueFamilyIndex;
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL allocateCommandBuffers(VkDevice h, const VkCommandBufferAllocateInfo* info,
        VkCommandBuffer* out) {
    auto& d = device(h);
    VkResult r = d.AllocateCommandBuffers(h, info, out);
    if (r == VK_SUCCESS) {
        std::lock_guard lock(state().mutex);
        auto p = d.poolFamilies.find(info->commandPool);
        for (uint32_t i = 0; i < info->commandBufferCount; ++i) {
            auto& record = d.commands[out[i]];
            record = {};
            if (p != d.poolFamilies.end() && info->level == VK_COMMAND_BUFFER_LEVEL_PRIMARY)
                record.family = p->second;
        }
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL beginCommandBuffer(VkCommandBuffer h, const VkCommandBufferBeginInfo* info) {
    auto& d = device(h);
    VkResult r = d.BeginCommandBuffer(h, info);
    if (r != VK_SUCCESS) return r;
    uint32_t slot{};
    {
        std::lock_guard lock(state().mutex);
        auto& rec = d.commands[h];
        rec = Recording{rec.family};
        if (rec.family >= d.families.size()) return r;
        auto family = d.families[rec.family];
        if (!d.pool) rec.status = "query_pool_unavailable";
        else if (!(info->flags & VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)) rec.status = "reusable_buffer";
        else if (!family.timestampValidBits) rec.status = "timestamps_unsupported";
        // Transfer-only queues allow timestamps, but not vkCmdResetQueryPool.
        else if (!d.hostReset && !(family.queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
            rec.status = "reset_unsupported";
        else if (d.cursor + 2 > capacity) rec.status = "capacity_exhausted";
        else {
            rec.status = "pending";
            rec.slot = d.cursor;
            d.cursor += 2;
        }
        slot = rec.slot;
    }
    if (slot != missing) {
        if (!d.hostReset) d.CmdResetQueryPool(h, d.pool, slot, 2);
        d.CmdWriteTimestamp(h, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, d.pool, slot);
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL endCommandBuffer(VkCommandBuffer h) {
    auto& d = device(h);
    uint32_t slot;
    {
        std::lock_guard lock(state().mutex);
        slot = d.commands[h].slot;
    }
    if (slot != missing) d.CmdWriteTimestamp(h, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, d.pool, slot + 1);
    return d.EndCommandBuffer(h);
}

VKAPI_ATTR void VKAPI_CALL cmdDispatch(VkCommandBuffer h, uint32_t x, uint32_t y, uint32_t z) {
    auto& d = device(h);
    { std::lock_guard lock(state().mutex); ++d.commands[h].dispatches; }
    d.CmdDispatch(h, x, y, z);
}

VKAPI_ATTR void VKAPI_CALL cmdDraw(VkCommandBuffer h, uint32_t vertices, uint32_t count,
        uint32_t firstVertex, uint32_t firstInstance) {
    auto& d = device(h);
    { std::lock_guard lock(state().mutex); ++d.commands[h].draws; }
    d.CmdDraw(h, vertices, count, firstVertex, firstInstance);
}

VKAPI_ATTR void VKAPI_CALL cmdDrawIndexed(VkCommandBuffer h, uint32_t indices, uint32_t count,
        uint32_t firstIndex, int32_t vertexOffset, uint32_t firstInstance) {
    auto& d = device(h);
    { std::lock_guard lock(state().mutex); ++d.commands[h].draws; }
    d.CmdDrawIndexed(h, indices, count, firstIndex, vertexOffset, firstInstance);
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* infos, VkFence fence) {
    auto& d = device(queue);
    const auto start = Clock::now();
    VkResult r = d.QueueSubmit2(queue, count, infos, fence);
    auto ns = uint64_t(std::chrono::duration_cast<Ns>(Clock::now() - start).count());
    if (r == VK_SUCCESS) {
        std::lock_guard lock(state().mutex);
        Submit record{++state().submissions, ns, 0, 0, {}};
        if (count == 1 && infos[0].commandBufferInfoCount == 1) {
            record.waitCount = infos[0].waitSemaphoreInfoCount;
            record.signalCount = infos[0].signalSemaphoreInfoCount;
            record.recording = d.commands[infos[0].pCommandBufferInfos[0].commandBuffer];
        } else {
            record.recording.status = "not_one_command_buffer";
        }
        d.submissions.push_back(record);
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL waitSemaphores(VkDevice h, const VkSemaphoreWaitInfo* info, uint64_t timeout) {
    auto& d = device(h);
    const auto start = Clock::now();
    VkResult r = d.WaitSemaphores(h, info, timeout);
    auto ns = uint64_t(std::chrono::duration_cast<Ns>(Clock::now() - start).count());
    std::lock_guard lock(state().mutex);
    d.waits.emplace_back(ns, r);
    return r;
}

#ifdef CE_PROFILE_PIPELINE_CREATION
// Identify the exact cached SPIR-V even when several kernels have the same
// length. Do not hold the layer lock during the driver's compilation.
VKAPI_ATTR VkResult VKAPI_CALL createShaderModule(VkDevice h, const VkShaderModuleCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkShaderModule* out) {
    auto& d = device(h);
    auto result = d.CreateShaderModule(h, info, allocator, out);
    if (result == VK_SUCCESS) {
        uint64_t hash = 14695981039346656037ull;
        auto bytes = reinterpret_cast<const uint8_t*>(info->pCode);
        for (size_t i = 0; i < info->codeSize; ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
        std::lock_guard lock(state().mutex);
        d.modules[*out] = {info->codeSize, hash};
    }
    return result;
}

VKAPI_ATTR void VKAPI_CALL destroyShaderModule(VkDevice h, VkShaderModule module,
        const VkAllocationCallbacks* allocator) {
    auto& d = device(h);
    {
        std::lock_guard lock(state().mutex);
        d.modules.erase(module);
    }
    d.DestroyShaderModule(h, module, allocator);
}

VKAPI_ATTR VkResult VKAPI_CALL createComputePipelines(VkDevice h, VkPipelineCache cache,
        uint32_t count, const VkComputePipelineCreateInfo* infos, const VkAllocationCallbacks* allocator,
        VkPipeline* out) {
    auto& d = device(h);
    const auto start = Clock::now();
    auto result = d.CreateComputePipelines(h, cache, count, infos, allocator, out);
    const auto elapsed = std::chrono::duration_cast<Ns>(Clock::now() - start).count();
    std::lock_guard lock(state().mutex);
    // A multi-pipeline call has only one wall duration. Leave it unattributed.
    Device::Module module{};
    if (count == 1) {
        auto it = d.modules.find(infos->stage.module);
        if (it != d.modules.end()) module = it->second;
    }
    d.pipelines.push_back({module, count, elapsed, result});
    return result;
}
#endif

bool dump(Device& d) {
    if (d.exported || d.submissions.empty()) return true;
    auto* dir = _wgetenv(L"CE_P0_GPU_OUTPUT");
    if (!dir) return false;
    // Only drain after the test has stopped submitting, never inside a measured wait.
    auto idle = d.DeviceWaitIdle(d.handle);
    auto root = std::filesystem::path(dir);
    auto filename = std::string("device-") + std::to_string(d.ordinal);
#ifdef CE_PROFILE_PIPELINE_CREATION
    std::ofstream pipelines(root / (filename + "-pipelines.csv"));
    pipelines << "count,spv_bytes,fnv64,host_create_ns,result\n";
    for (auto& p : d.pipelines)
        pipelines << p.count << ',' << p.module.bytes << ',' << p.module.fingerprint << ','
                  << p.elapsed << ',' << int(p.status) << '\n';
    pipelines.close();
    if (!pipelines.good()) return false;
#endif
    std::ofstream waits(root / (filename + "-waits.csv"));
    waits << "device,host_wait_ns,result\n";
    for (auto [ns, status] : d.waits) waits << d.ordinal << ',' << ns << ',' << int(status) << '\n';
    std::ofstream out(root / (filename + "-submissions.csv"));
    out << "submit,device,gpu,vendor_id,driver_version,family,queue_flags,valid_bits,period_ns,host_reset,"
           "draws,dispatches,wait_semaphores,signal_semaphores,host_submit_ns,start_tick,end_tick,gpu_ns,status\n";
    out << std::setprecision(16);
    for (auto& call : d.submissions) {
        auto& rec = call.recording;
        auto family = rec.family < d.families.size() ? d.families[rec.family] : VkQueueFamilyProperties{};
        auto bits = family.timestampValidBits;
        double period = d.properties.limits.timestampPeriod;
        out << call.sequence << ',' << d.ordinal << ',' << std::quoted(d.properties.deviceName) << ','
            << d.properties.vendorID << ',' << d.properties.driverVersion << ',' << rec.family << ','
            << family.queueFlags << ',' << bits << ',' << period << ',' << int(d.hostReset) << ','
            << rec.draws << ',' << rec.dispatches << ',' << call.waitCount << ',' << call.signalCount
            << ',' << call.cpuNs << ',';
        if (rec.slot != missing && idle == VK_SUCCESS) {
            uint64_t values[2]{};
            auto result = d.GetQueryPoolResults(d.handle, d.pool, rec.slot, 2, sizeof(values), values,
                                                sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
            if (result == VK_SUCCESS) {
                const auto mask = bits == 64 ? ~uint64_t(0) : (uint64_t(1) << bits) - 1;
                auto ticks = (values[1] - values[0]) & mask;
                out << (values[0] & mask) << ',' << (values[1] & mask) << ',' << double(ticks) * period
                    << ",ok\n";
                continue;
            }
            rec.status = "query_unavailable";
        }
        if (idle != VK_SUCCESS) rec.status = "device_idle_failed";
        out << ",,," << rec.status << '\n';
    }
    waits.close();
    out.close();
    d.exported = waits.good() && out.good();
    return d.exported;
}

VKAPI_ATTR void VKAPI_CALL destroyDevice(VkDevice h, const VkAllocationCallbacks* allocator) {
    auto& d = device(h);
    const auto k = key(h);
    dump(d);
    if (d.pool) d.DestroyQueryPool(h, d.pool, nullptr);
    d.DestroyDevice(h, allocator);
    std::lock_guard lock(state().mutex);
    state().devices.erase(k);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance, const char*);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice, const char*);
#define INTERCEPT(symbol, function) if (std::strcmp(name, "vk" #symbol) == 0) \
    return reinterpret_cast<PFN_vkVoidFunction>(function)

PFN_vkVoidFunction deviceHook(const char* name) {
    INTERCEPT(GetDeviceProcAddr, gdpa);
    INTERCEPT(DestroyDevice, destroyDevice);
    INTERCEPT(CreateCommandPool, createCommandPool);
#ifdef CE_PROFILE_PIPELINE_CREATION
    INTERCEPT(CreateShaderModule, createShaderModule);
    INTERCEPT(DestroyShaderModule, destroyShaderModule);
    INTERCEPT(CreateComputePipelines, createComputePipelines);
#endif
    INTERCEPT(AllocateCommandBuffers, allocateCommandBuffers);
    INTERCEPT(BeginCommandBuffer, beginCommandBuffer);
    INTERCEPT(EndCommandBuffer, endCommandBuffer);
    INTERCEPT(CmdDispatch, cmdDispatch);
    INTERCEPT(CmdDraw, cmdDraw);
    INTERCEPT(CmdDrawIndexed, cmdDrawIndexed);
    INTERCEPT(QueueSubmit2, queueSubmit2);
    INTERCEPT(WaitSemaphores, waitSemaphores);
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice h, const char* name) {
    if (auto p = deviceHook(name)) return p;
    return h ? device(h).next(h, name) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance h, const char* name) {
    INTERCEPT(GetInstanceProcAddr, gipa);
    INTERCEPT(CreateInstance, createInstance);
    INTERCEPT(DestroyInstance, destroyInstance);
    INTERCEPT(CreateDevice, createDevice);
    if (auto p = deviceHook(name)) return p;
    return h ? instance(h).next(h, name) : nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL physProc(VkInstance h, const char* name) {
    if (!h) return nullptr;
    auto next = instance(h).nextPhysical;
    return next ? next(h, name) : nullptr;
}
} // namespace

// Some test executables leave the shared device alive through process exit.
// They explicitly finalize once all producers are stopped, outside loader teardown.
extern "C" __declspec(dllexport) int __stdcall ceP0FlushGpuTimestamps() noexcept {
    try {
        std::lock_guard lock(state().mutex);
        for (auto& entry : state().devices)
            if (!dump(*entry.second)) return 0;
        return 1;
    } catch (...) {
        return 0;
    }
}

#if defined(_MSC_VER)
#pragma comment(linker, "/EXPORT:vkNegotiateLoaderLayerInterfaceVersion")
#endif
extern "C" VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* version) {
    if (!version || version->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    version->loaderLayerInterfaceVersion = 2;
    version->pfnGetInstanceProcAddr = gipa;
    version->pfnGetDeviceProcAddr = gdpa;
    version->pfnGetPhysicalDeviceProcAddr = physProc;
    return VK_SUCCESS;
}
