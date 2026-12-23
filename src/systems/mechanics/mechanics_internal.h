#pragma once

#include <concurrency/thread_pool.h>
#include <resource/resource_manager.h>
#include <systems/geometry/geometry_system.h>
#include <systems/mechanics/mechanics_system.h>
#include <resource/types/scene.h>
#include <core/shared_data_hub.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <future>
#include <limits>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <tuple>
#include <thread>
#include <horizon/core/logging.h>

#include "gpu_skinning.h"
#include "gpu_collision.h"
#include "gpu_broadphase.h"
#include "gpu_rigid_integration.h"
#include "gpu_contact_solver.h"
#include "gpu_floor_sleep.h"

#include <ktm/ktm.h>

namespace Corona::Systems::MechanicsInternal {

// Preparation owns its pipelines and private warmup buffers. Workers never
// touch scene data or the slot; the future transfers ownership after all
// warmup submissions complete and before the first scene dispatch.
template <class T>
class PreparedGpuPipeline {
public:
    std::packaged_task<void()> prepare(std::string name, void (*warmup)(T&) = nullptr) {
        if (value_ || pending_.valid() || failure_) return {};
        std::packaged_task<std::unique_ptr<T>()> task([name = std::move(name), warmup] {
            const auto start = std::chrono::steady_clock::now();
            auto value = std::make_unique<T>();
            if (warmup) warmup(*value);
            const auto elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            CFW_LOG_INFO("Mechanics GPU pipeline '{}' prepared in {:.1f} ms", name, elapsed);
            return value;
        });
        pending_ = task.get_future();
        return std::packaged_task<void()>([task = std::move(task)]() mutable { task(); });
    }
    T& ensure() {
        if (failure_) std::rethrow_exception(failure_);
        if (!value_) {
            GpuPerformance::Scope timing{"pipeline.acquire"};
            try {
                value_ = pending_.valid() ? pending_.get() : std::make_unique<T>();
            } catch (...) {
                failure_ = std::current_exception();
                throw;
            }
        }
        return *value_;
    }
    bool ready() const {
        return value_ || (pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
    }
    explicit operator bool() const noexcept { return bool(value_); }
    T* operator->() { return &ensure(); }
    void reset() {
        pending_ = {};
        value_.reset();
        failure_ = {};
    }
private:
    std::unique_ptr<T> value_;
    std::future<std::unique_ptr<T>> pending_;
    std::exception_ptr failure_;
};

// 按分量构造 fvec3（result：输出向量）
constexpr ktm::fvec3 make_fvec3(float x, float y, float z) {
    ktm::fvec3 result;  // 返回值缓冲
    result.x = x;       // X
    result.y = y;       // Y
    result.z = z;       // Z
    return result;      // 按值传出
}

// 封装构造四元数
constexpr ktm::fvec4 make_fvec4(float x, float y, float z, float w) {
    ktm::fvec4 result2;  // 返回值缓冲
    result2.x = x;       // X
    result2.y = y;       // Y
    result2.z = z;       // Z
    result2.w = w;
    return result2;  // 按值传出
}

inline ktm::fmat4x4 make_fmat4x4_colmajor(const std::array<float, 16>& src) {
    ktm::fmat4x4 result = ktm::fmat4x4::from_eye();
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            result[col][row] = src[static_cast<std::size_t>(col * 4 + row)];
        }
    }
    return result;
}

inline GpuCollisionPipeline::Matrix gpu_matrix(const ktm::fmat4x4& matrix) {
    GpuCollisionPipeline::Matrix result;
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 4; ++row) result[col * 4 + row] = matrix[col][row];
    return result;
}

inline ktm::fvec3 vec3_add(const ktm::fvec3& a, const ktm::fvec3& b) {
    return make_fvec3(a.x + b.x, a.y + b.y, a.z + b.z);  // 逐分量加
}
inline ktm::fvec3 vec3_sub(const ktm::fvec3& a, const ktm::fvec3& b) {
    return make_fvec3(a.x - b.x, a.y - b.y, a.z - b.z);  // 逐分量减
}
inline ktm::fvec3 vec3_mul(const ktm::fvec3& v, float s) {
    return make_fvec3(v.x * s, v.y * s, v.z * s);  // 标量乘向量
}

// 检测两个 AABB 是否重叠（世界/局部复用）
inline bool aabb_overlap(const ktm::fvec3& a_min, const ktm::fvec3& a_max,
                         const ktm::fvec3& b_min, const ktm::fvec3& b_max) {
    return (a_min.x <= b_max.x && a_max.x >= b_min.x) &&
           (a_min.y <= b_max.y && a_max.y >= b_min.y) &&
           (a_min.z <= b_max.z && a_max.z >= b_min.z);
}

// local：局部点；返回：同一几何点在世界的坐标
inline ktm::fvec3 transform_local_point_to_world(const Corona::ModelTransform& t, const ktm::fvec3& local) {
    ktm::fmat4x4 M = t.compute_matrix();  // 4×4 TRS
    ktm::fvec4 local_h = make_fvec4(local.x, local.y, local.z, 1.0f);
    // w=1 表示点而非方向
    ktm::fvec4 world_h = M * local_h;                    // 齐次乘法
    return make_fvec3(world_h.x, world_h.y, world_h.z);  // 透视下 w 应为 1，取 xyz 即可
}

// lmin,lmax：局部轴对齐盒；out_*：世界 AABB 及中心
inline void world_aabb_from_local_bounds(const Corona::ModelTransform& t,
                                         const ktm::fvec3& lmin, const ktm::fvec3& lmax,
                                         ktm::fvec3& out_min, ktm::fvec3& out_max, ktm::fvec3& out_center) {
    // 局部 AABB 的 8 个角点：min/max 各分量组合 → 世界空间 → 取包络
    const ktm::fvec3 corners[8] = {
        {lmin.x, lmin.y, lmin.z}, {lmax.x, lmin.y, lmin.z},
        {lmin.x, lmax.y, lmin.z}, {lmax.x, lmax.y, lmin.z},
        {lmin.x, lmin.y, lmax.z}, {lmax.x, lmin.y, lmax.z},
        {lmin.x, lmax.y, lmax.z}, {lmax.x, lmax.y, lmax.z},
    };
    ktm::fvec3 wp0 = transform_local_point_to_world(t, corners[0]);
    out_min = wp0;
    out_max = wp0;
    for (int i = 1; i < 8; ++i) {
        const ktm::fvec3 wp = transform_local_point_to_world(t, corners[i]);
        out_min.x = std::min(out_min.x, wp.x);
        out_min.y = std::min(out_min.y, wp.y);
        out_min.z = std::min(out_min.z, wp.z);
        out_max.x = std::max(out_max.x, wp.x);
        out_max.y = std::max(out_max.y, wp.y);
        out_max.z = std::max(out_max.z, wp.z);
    }
    out_center = make_fvec3(
        (out_min.x + out_max.x) * 0.5f,  // 形心 X
        (out_min.y + out_max.y) * 0.5f,
        (out_min.z + out_max.z) * 0.5f);
}

// 返回世界包络盒在 Y 轴上的最小值（贴地）
inline float world_aabb_min_y(const Corona::ModelTransform& t,
                              const ktm::fvec3& lmin, const ktm::fvec3& lmax) {
    ktm::fvec3 out_min{}, out_max{}, out_center{};  // out_max/center 此处不用
    world_aabb_from_local_bounds(t, lmin, lmax, out_min, out_max, out_center);
    return out_min.y;  // 最低点高度
}

// euler：弧度，顺序 XYZ；返回与 TRS 矩阵一致的单位四元数
inline ktm::fquat quat_from_model_euler(const ktm::fvec3& euler) {
    const ktm::fquat qx = ktm::fquat::from_angle_x(euler.x);  // 绕 X
    const ktm::fquat qy = ktm::fquat::from_angle_y(euler.y);  // 绕 Y
    const ktm::fquat qz = ktm::fquat::from_angle_z(euler.z);  // 绕 Z
    return qz * qy * qx;                                      // 组合旋转
}

// R：旋转矩阵；euler：输出的 XYZ 欧拉（弧度）
// KTM 使用列主序存储 R[col][row]，对 Rz·Ry·Rx 有 R[0][2] = -sin(y)
inline void euler_xyz_from_rot_mat(const ktm::fmat3x3& R, ktm::fvec3& euler) {
    const float sy = std::clamp(-R[0][2], -1.0f, 1.0f);  // sin(y)，clamp 防 NaN

    const float pi = 3.1415926535f;  // π

    if (sy > 0.9999f) {                          // 俯仰近 +90°，万向节锁
        euler.x = 0;                             // 俯仰锁定下 x 置 0
        euler.y = pi * 0.5f;                     // y = +π/2
        euler.z = std::atan2(R[1][0], R[1][1]);  // 用 atan2 定 z
    } else if (sy < -0.9999f) {                  // 俯仰近 -90°
        euler.x = 0;
        euler.y = -pi * 0.5f;
        euler.z = std::atan2(R[1][0], R[1][1]);
    } else {
        euler.y = std::asin(sy);  // 一般情形：求中间角
        euler.x = std::atan2(R[1][2], R[2][2]);
        euler.z = std::atan2(R[0][1], R[0][0]);
    }
}
// q：四元数缓存；euler：写回 Transform 的欧拉角
inline void sync_euler_from_orientation_quat(ktm::fquat& q, ktm::fvec3& euler) {
    if (q.r < 0.0f) {  // 实为同一旋转的另一表示
        q.i = -q.i;    // i 分量取反
        q.j = -q.j;    // j
        q.k = -q.k;    // k
        q.r = -q.r;    // r
    }
    euler_xyz_from_rot_mat(q.matrix3x3(), euler);  // 由旋转矩阵反解欧拉
}

// AABB 在方向 dir 上的极值点（近似接触用）
inline ktm::fvec3 aabb_support_world(const ktm::fvec3& center, const ktm::fvec3& half,
                                     const ktm::fvec3& dir) {
    return make_fvec3(
        center.x + (dir.x >= 0.0f ? half.x : -half.x),  // dir 指向 +X 时取右侧面
        center.y + (dir.y >= 0.0f ? half.y : -half.y),
        center.z + (dir.z >= 0.0f ? half.z : -half.z));
}

// 刚体上一点的世界系线速度 = 质心平动 + 转动项 ω×r
inline ktm::fvec3 velocity_at_point_world(const ktm::fvec3& v_com, const ktm::fvec3& omega_world,
                                          const ktm::fvec3& r_com_to_point) {
    const ktm::fvec3 wxr = ktm::cross(omega_world, r_com_to_point);        // 叉乘
    return make_fvec3(v_com.x + wxr.x, v_com.y + wxr.y, v_com.z + wxr.z);  // 矢量加
}

// 世界系向量左乘 I^{-1}（对角惯量模型 + 当前姿态 R）
inline ktm::fvec3 world_inertia_inv_apply(const ktm::fmat3x3& R_body_to_world,
                                          const ktm::fvec3& inertia_inv_body,
                                          const ktm::fvec3& w_world) {
    const ktm::fmat3x3 RT = ktm::transpose(R_body_to_world);  // 逆旋转（正交阵）
    ktm::fvec3 b = RT * w_world;                              // 世界→体
    b.x *= inertia_inv_body.x;                                // 体坐标乘以 1/Ix
    b.y *= inertia_inv_body.y;
    b.z *= inertia_inv_body.z;
    return R_body_to_world * b;  // 体→世界
}

// 本帧单个 mechanics 物体的碰撞/渲染用几何缓存
struct MechanicsWorldAABB {
    EntityId handle;               // mechanics 设备句柄键
    EntityId geom_handle = 0;      // geometry actor 句柄（skinned_collision_cache 的键）
    EntityId transform_handle;     // 几何上的 ModelTransform 句柄
    ktm::fvec3 min_world;                // 世界 AABB 最小角
    ktm::fvec3 max_world;                // 世界 AABB 最大角
    ktm::fvec3 center_world;             // AABB 中心（亦作 AABB 窄相参考点）
    ktm::fvec3 half_extents;             // 世界 AABB 半尺寸
    ktm::fvec3 local_min;                // mechanics 局部 min_xyz
    ktm::fvec3 local_max;                // mechanics 局部 max_xyz
    ktm::fmat3x3 rot_body_to_world{};    // 由预测四元数得到的旋转矩阵
    ktm::fvec3 inertia_inv_body{};       // 体坐标 (1/Ix,1/Iy,1/Iz)
    std::uint64_t model_id = 0;          // 对应的模型资源ID（用于碰撞网格查找）
    bool is_skinned = false;             // 蒙皮物体：碰撞网格由 skinned_collision_cache 提供（仅拓扑元数据，顶点驻留 GPU）
};

// 碰撞对哈希（用于 unordered_set 去重）
struct PairHash {
    std::size_t operator()(const std::pair<std::uintptr_t, std::uintptr_t>& p) const noexcept {
        // Fibonacci hashing 混合
        std::size_t h1 = std::hash<std::uintptr_t>{}(p.first);
        std::size_t h2 = std::hash<std::uintptr_t>{}(p.second);
        h1 ^= h2 + 0x9e3779b97f4a7c15ULL + (h1 << 6) + (h1 >> 2);
        return h1;
    }
};

// 移动回调最小间隔时间（秒）
constexpr float kMoveCallbackMinInterval = 0.1f;
// 移动回调最小位移阈值（单位：米/坐标单位）
constexpr float kMoveCallbackMinDistance = 0.1f;

// 轴锁定位掩码常量
constexpr uint8_t kLockAxisX = 0b001;
constexpr uint8_t kLockAxisY = 0b010;
constexpr uint8_t kLockAxisZ = 0b100;

// ========== 延迟回调队列（同步执行，避免跨线程竞争） ==========
struct DeferredCollisionCallback {
	std::function<void(std::uintptr_t, bool, const std::array<float, 3>&, const std::array<float, 3>&)> callback;
	std::uintptr_t other_actor;
	bool is_start;
	std::array<float, 3> normal;
	std::array<float, 3> point;
};

/// Phase 3 — 碰撞→IK target 延迟更新（帧末锁外执行，避免物理循环持锁写 GeometryDevice）。
/// 三角窄相末轮命中蒙皮物体时入队；帧末统一写入匹配的 contact_driven IK 链的 target/weight。
struct DeferredIkTargetUpdate {
    EntityId geom_handle;       // GeometryDevice（含 ik_chains）
    EntityId transform_handle;  // 用于 world→model 坐标变换
    int node_idx;                     // 接触骨骼的 SkeletonData::nodes 下标
    ktm::fvec3 contact_world;         // 世界空间接触点（从 tri_result.contact_point 拷贝）
    ktm::fvec3 normal{0.0f, 1.0f, 0.0f};
    std::uint64_t configuration_revision = 0;
};

// 注意：八叉树实现已迁移到 src/systems/geometry/octree.h，由 GeometrySystem 持有并维护。
// MechanicsSystem 仅作为消费者使用（宽相候选对生成仍可复用该通用实现）。

inline bool same_transform(const ModelTransform& a, const ModelTransform& b) {
    for (int axis = 0; axis < 3; ++axis) {
        if (a.position[axis] != b.position[axis] ||
            a.euler_rotation[axis] != b.euler_rotation[axis] || a.scale[axis] != b.scale[axis]) return false;
    }
    return true;
}

struct BodyRuntimeState {
    ktm::fquat orientation_quat{};
    bool orientation_initialized = false;
    // Last accepted input or physics write, never a fresh end-of-step read.
    // This detects edits through every Transform writer, including scripts/UI.
    ModelTransform last_transform;
    EntityId last_transform_handle = 0;
    // Velocities and sleep timers are authoritative on GPU across fixed steps.
    // CPU retains only routing state and explicit timer-reset commands.
    bool sleeping = false;
    bool reset_sleep_timer = false;
    BodyType body_type = BodyType::Dynamic;
    uint8_t linear_lock = 0;
    uint8_t angular_lock = 0;
    float last_move_callback_time = -kMoveCallbackMinInterval;
    ktm::fvec3 last_move_callback_pos = make_fvec3(1e9f, 1e9f, 1e9f);

    bool observe_transform(EntityId handle, const ModelTransform& transform) {
        const bool changed = !orientation_initialized || last_transform_handle != handle ||
                             !same_transform(last_transform, transform);
        if (!changed) return false;
        if (!orientation_initialized || last_transform_handle != handle ||
            last_transform.euler_rotation.x != transform.euler_rotation.x ||
            last_transform.euler_rotation.y != transform.euler_rotation.y ||
            last_transform.euler_rotation.z != transform.euler_rotation.z) {
            orientation_quat = quat_from_model_euler(transform.euler_rotation);
            orientation_initialized = true;
        }
        last_transform = transform;
        last_transform_handle = handle;
        sleeping = false;
        reset_sleep_timer = true;
        return true;
    }
};

struct BodyFrameParams {
    float mass = 1.0f;
    float damping = 0.99f;
    float restitution = 0.8f;
    BodyType body_type = BodyType::Dynamic;
    std::uintptr_t actor = 0;
};

struct CachedContactImpulse {
    ktm::fvec3 normal{}, point{};
    float normal_impulse{};
    int triangle_a{-1}, triangle_b{-1};
};

// ============================================================================
// 碰撞网格（基于 LOD0 的三角形碰撞检测）
// ============================================================================

/// 每个子网格的分段描述（索引在段内局部，顶点基址用 uint32 避免回绕）
struct CollisionSubmesh {
    std::uint32_t vertex_base    = 0;  // 该段首顶点在扁平顶点数组中的下标
    std::uint32_t vertex_count   = 0;  // ≤ 65536，导入期保证
    std::uint32_t triangle_base  = 0;  // 该段首三角形在 triangles 中的下标
    std::uint32_t triangle_count = 0;
    // Source mesh identity survives skipped/duplicated mesh instances.
    std::uint32_t source_mesh_index = 0;
    std::array<float, 16> source_transform{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    ktm::fvec3 bind_min{}, bind_max{};
};

/// 碰撞网格：存储局部空间顶点和三角形索引
struct CollisionMesh {
    std::vector<ktm::fvec3> vertices;                     // 绑定局部顶点（GPU 持有运行期变形坐标）
    std::vector<std::array<std::uint16_t, 3>> triangles;  // 段内局部 uint16 索引（不跨子网格）
    float min_local_y = 0.0f;                             // 最低点Y（精确地板碰撞）

    // 每个三角形的主导骨骼 node_idx（SkeletonData::nodes 下标）。
    // 导入期一次性计算：取三个顶点 BoneWeights 中权重最大的 bone_id，
    // 再经 bone_id → node_idx 反查表映射。非蒙皮网格此数组为空。
    // Phase 3（碰撞→IK）靠此字段确定接触三角形归属哪条 IK 链。
    std::vector<int> vertex_bone_ids; // first incident triangle bone, immutable topology lookup
    std::vector<int> triangle_bone_ids;  // 下标对齐 triangles，-1=无归属骨骼

    std::vector<CollisionSubmesh> submeshes;  // 每个有效 mesh instance 一段，保留 source_mesh_index
    std::uint32_t total_vertex_count = 0;     // 校验用：等于所有段 vertex_count 之和
    bool requires_skinning = false; // bind geometry alone cannot represent an animated pose
};

/// 将三角形下标 + 角下标解析为扁平顶点数组下标（uint32，不回绕）
/// Debug 下断言段内越界；Release 下越界时安全降级为直接返回 uint16 值。
inline std::uint32_t resolve_vertex(const CollisionMesh& mesh,
                                    std::uint32_t tri_idx, int corner) {
    if (mesh.submeshes.empty()) {
        return mesh.triangles[tri_idx][corner];  // 无子网格信息：兼容旧路径
    }
    // Import appends segments in triangle order. This lookup is used for every
    // corner at every octree level; a linear mesh-instance scan dominated large
    // scenery initialization.
    auto segment = std::upper_bound(mesh.submeshes.begin(), mesh.submeshes.end(), tri_idx,
        [](std::uint32_t triangle, const CollisionSubmesh& sm) { return triangle < sm.triangle_base; });
    if (segment != mesh.submeshes.begin()) {
        const auto& sm = *std::prev(segment);
        if (tri_idx - sm.triangle_base < sm.triangle_count) {
            const std::uint16_t local = mesh.triangles[tri_idx][corner];
            assert(static_cast<std::uint32_t>(local) < sm.vertex_count);  // 65536 vertices is a valid uint16-indexed segment
            return sm.vertex_base + local;
        }
    }
    return mesh.triangles[tri_idx][corner];  // 安全降级（不应到达）
}

/// 三角形碰撞检测结果
struct TriangleContactResult {
    bool has_contact = false;
    ktm::fvec3 normal;         // 碰撞法线（从 A 指向 B）
    float penetration = 0.0f;  // 穿透深度
    ktm::fvec3 contact_point;  // 接触点

    // Phase 3：记录穿透最深的三角形在各自 CollisionMesh::triangles 中的下标（-1=未记录）。
    // 供碰撞→IK 反馈通路查 triangle_bone_ids，确定接触归属哪条 IK 链。
    int best_tri_a = -1;  // 对应 mesh_a 的三角形下标
    int best_tri_b = -1;  // 对应 mesh_b 的三角形下标
};

// ============================================================================
// 碰撞网格加载
// ============================================================================

/// 从 Resource 层加载 LOD0 绑定碰撞几何和分段拓扑。
/// 返回 true 表示成功加载（或已在缓存中）。
/// 同时把三角索引和骨骼映射写入 static_triangle_index_cache / static_triangle_bone_cache
/// （供静态及蒙皮 GPU 碰撞实例复用，避免重复解析 Scene）。
///
/// 此重载**不加任何 ResourceManager 锁**，调用方必须已持有该 model_id 的 Scene 读锁并传入 *handle。
/// 已持锁的调用方（如 update_skinned_geometry 的 scene_read）必须用此重载：对同一 ResourceEntry 的
/// std::shared_mutex 再加一次 shared 锁是递归加锁（UB），在写者优先的 SRWLOCK 上会与等待中的
/// acquire_write<Scene> 互等挂死。未持锁的调用方用下方自行加锁的重载。
inline bool ensure_collision_mesh(
    std::uint64_t model_id,
    const Corona::Resource::Scene& scene_ref,
    std::unordered_map<std::uint64_t, CollisionMesh>& collision_mesh_cache,
    std::unordered_map<std::uint64_t, std::vector<std::array<std::uint16_t, 3>>>* static_tri_cache = nullptr,
    std::unordered_map<std::uint64_t, std::vector<int>>* static_bone_cache = nullptr) {
    if (model_id == 0) return false;
    if (collision_mesh_cache.count(model_id)) return true;

    const Corona::Resource::Scene* scene = &scene_ref;

    // bone_id → node_idx 反查表（蒙皮场景需要）
    std::unordered_map<int, int> bone_id_to_node_idx;
    if (scene->data.skeleton.has_value()) {
        const auto& skel = *scene->data.skeleton;
        for (std::size_t ni = 0; ni < skel.nodes.size(); ++ni) {
            const auto& node = skel.nodes[ni];
            auto it = skel.bone_map.find(node.name);
            if (it != skel.bone_map.end() && it->second.id >= 0)
                bone_id_to_node_idx[it->second.id] = static_cast<int>(ni);
        }
    }

    CollisionMesh mesh;
    mesh.requires_skinning = scene->data.skeleton.has_value();
    std::vector<std::array<std::uint16_t, 3>> static_tris;
    std::vector<int> static_bone_ids;

    struct CollisionDrawItem {
        std::uint32_t mesh_index = 0;
        ktm::fmat4x4 transform{ktm::fmat4x4::from_eye()};
    };
    std::vector<CollisionDrawItem> draw_items;
    if (!scene->data.mesh_instances.empty()) {
        draw_items.reserve(scene->data.mesh_instances.size());
        for (const auto& instance : scene->data.mesh_instances) {
            if (instance.mesh_index >= scene->data.meshes.size()) continue;
            draw_items.push_back({instance.mesh_index,
                                  make_fmat4x4_colmajor(instance.transform)});
        }
    } else {
        draw_items.reserve(scene->data.meshes.size());
        for (std::uint32_t mi = 0; mi < static_cast<std::uint32_t>(scene->data.meshes.size()); ++mi) {
            draw_items.push_back({mi, ktm::fmat4x4::from_eye()});
        }
    }

    for (const auto& draw_item : draw_items) {
        const std::uint32_t mi = draw_item.mesh_index;
        // 始终取 LOD0（get_mesh_vertices/get_mesh_indices），不用 get_mesh_lod
        // 注意：get_mesh_lod(mi, 0) 返回的是 LOD1，scene.h:327 注释有误；LOD0 只通过此接口取得。
        const std::vector<Corona::Resource::Vertex>&   src_verts   = scene->get_mesh_vertices(mi);
        const std::vector<std::uint16_t>&              src_indices = scene->get_mesh_indices(mi);
        const std::vector<Corona::Resource::BoneWeights>* src_bw   = nullptr;
        {
            const auto& bw_vec = scene->data.meshes[mi].bone_weights;
            if (!bw_vec.empty()) src_bw = &bw_vec;
        }

        if (src_verts.empty() || src_indices.empty()) continue;

        // 记录分段元数据（段内局部 uint16 索引 + uint32 基址）
        CollisionSubmesh sm;
        sm.source_mesh_index = mi;
        for (int col = 0; col < 4; ++col)
            for (int row = 0; row < 4; ++row)
                sm.source_transform[col * 4 + row] = draw_item.transform[col][row];
        sm.vertex_base    = static_cast<std::uint32_t>(mesh.vertices.size());
        sm.vertex_count   = static_cast<std::uint32_t>(src_verts.size());
        sm.triangle_base  = static_cast<std::uint32_t>(mesh.triangles.size());
        sm.triangle_count = static_cast<std::uint32_t>(src_indices.size() / 3);

        // 复制绑定姿态顶点；运行期变形坐标仅覆盖 GPU buffer。
        for (const auto& v : src_verts) {
            const ktm::fvec4 local{
                v.position[0], v.position[1], v.position[2], 1.0f};
            const ktm::fvec4 transformed = draw_item.transform * local;
            ktm::fvec3 pos;
            pos[0] = transformed[0];
            pos[1] = transformed[1];
            pos[2] = transformed[2];
            mesh.vertices.push_back(pos);
        }

        // 复制三角形：段内局部 uint16，不加 vertex_base（通过 resolve_vertex 在运行时解析）
        for (std::size_t i = 0; i + 2 < src_indices.size(); i += 3) {
            const auto tri = std::array<std::uint16_t, 3>{
                src_indices[i], src_indices[i + 1], src_indices[i + 2]};
            mesh.triangles.push_back(tri);
            static_tris.push_back(tri);

            // 主导骨骼：三顶点中权重最大的 bone_id → node_idx
            int dominant_node = -1;
            if (src_bw && !bone_id_to_node_idx.empty()) {
                float best_w = 0.0f;
                for (int vi = 0; vi < 3; ++vi) {
                    std::uint16_t vidx = src_indices[i + static_cast<std::size_t>(vi)];
                    if (vidx >= src_bw->size()) continue;
                    const auto& bw = (*src_bw)[vidx];
                    for (int bi = 0; bi < Corona::Resource::MAX_BONE_INFLUENCE; ++bi) {
                        if (bw.ids[bi] >= 0 && bw.weights[bi] > best_w) {
                            auto nit = bone_id_to_node_idx.find(bw.ids[bi]);
                            if (nit != bone_id_to_node_idx.end()) {
                                best_w = bw.weights[bi];
                                dominant_node = nit->second;
                            }
                        }
                    }
                }
            }
            mesh.triangle_bone_ids.push_back(dominant_node);
            static_bone_ids.push_back(dominant_node);
        }

        sm.bind_min = sm.bind_max = mesh.vertices[sm.vertex_base];
        for (std::uint32_t vi = 0; vi < sm.vertex_count; ++vi) {
            const auto& v = mesh.vertices[sm.vertex_base + vi];
            for (int axis = 0; axis < 3; ++axis) {
                sm.bind_min[axis] = std::min(sm.bind_min[axis], v[axis]);
                sm.bind_max[axis] = std::max(sm.bind_max[axis], v[axis]);
            }
        }
        mesh.submeshes.push_back(sm);
    }

    if (mesh.vertices.empty() || mesh.triangles.empty()) return false;

    mesh.total_vertex_count = static_cast<std::uint32_t>(mesh.vertices.size());

    mesh.vertex_bone_ids.assign(mesh.vertices.size(), -1);
    for (const auto& sm : mesh.submeshes) {
        for (std::uint32_t ti = sm.triangle_base; ti < sm.triangle_base + sm.triangle_count; ++ti) {
            for (int corner = 0; corner < 3; ++corner) {
                const auto vi = sm.vertex_base + mesh.triangles[ti][corner];
                if (vi < mesh.vertex_bone_ids.size() && mesh.vertex_bone_ids[vi] < 0)
                    mesh.vertex_bone_ids[vi] = mesh.triangle_bone_ids[ti];
            }
        }
    }

    // 预计算最低点 Y
    mesh.min_local_y = mesh.vertices[0].y;
    for (const auto& v : mesh.vertices)
        mesh.min_local_y = std::min(mesh.min_local_y, v.y);

    if (static_tri_cache)  (*static_tri_cache)[model_id]  = std::move(static_tris);
    if (static_bone_cache) (*static_bone_cache)[model_id] = std::move(static_bone_ids);

    collision_mesh_cache[model_id] = std::move(mesh);
    return true;
}

/// 自行获取 Scene 读锁的重载，供**未持有**该 model_id Scene 锁的调用方使用
/// （如 update_physics 的预加载）。已持锁的调用方必须改用上方的 const Scene& 重载。
inline bool ensure_collision_mesh(
    std::uint64_t model_id,
    std::unordered_map<std::uint64_t, CollisionMesh>& collision_mesh_cache,
    std::unordered_map<std::uint64_t, std::vector<std::array<std::uint16_t, 3>>>* static_tri_cache = nullptr,
    std::unordered_map<std::uint64_t, std::vector<int>>* static_bone_cache = nullptr) {
    if (model_id == 0) return false;
    if (collision_mesh_cache.count(model_id)) return true;

    auto scene = Corona::Resource::ResourceManager::get_instance()
                     .acquire_read<Corona::Resource::Scene>(model_id);
    if (!scene) return false;
    return ensure_collision_mesh(model_id, *scene, collision_mesh_cache, static_tri_cache, static_bone_cache);
}

/// 获取 mechanics handle 对应的 model_id
inline std::uint64_t get_model_id_for_mechanics(EntityId mech_handle) {
    auto geometry_storage = Corona::Ecs::all_components<Corona::GeometryDevice>();

    auto m_acc = Corona::find_mechanics(mech_handle);
    if (!m_acc) return 0;
    auto geom_acc = Corona::find_geometry(m_acc->geometry_handle);
    if (!geom_acc) return 0;
    auto res_acc = Corona::find_model_resource(geom_acc->model_resource_handle);
    if (!res_acc) return 0;
    return res_acc->model_id;
}

// ============================================================================
// 三角形工具函数
// ============================================================================

inline ktm::fvec3 cross(const ktm::fvec3& a, const ktm::fvec3& b) {
    return make_fvec3(
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x);
}

inline float dot(const ktm::fvec3& a, const ktm::fvec3& b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline ktm::fvec3 sub(const ktm::fvec3& a, const ktm::fvec3& b) {
    return make_fvec3(a.x - b.x, a.y - b.y, a.z - b.z);
}

inline float vec_length(const ktm::fvec3& v) {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}

inline ktm::fvec3 normalize_safe(const ktm::fvec3& v) {
    float len = vec_length(v);
    if (len < 1e-8f) return make_fvec3(0.0f, 1.0f, 0.0f);
    return make_fvec3(v.x / len, v.y / len, v.z / len);
}

// 判断点 p 的平面投影是否落在三角形 (v0,v1,v2) 内。
// n 必须是 normalize_safe(cross(v1-v0, v2-v0)) 得到的面法线，保证绕序一致。
// pit_eps 给少量浮点噪声留容差，避免边界点被误判为在外部。
inline bool point_in_triangle_projected(
    const ktm::fvec3& p,
    const ktm::fvec3& v0, const ktm::fvec3& v1, const ktm::fvec3& v2,
    const ktm::fvec3& n) {
    constexpr float pit_eps = -1e-4f;
    return dot(cross(sub(v1, v0), sub(p, v0)), n) >= pit_eps &&
           dot(cross(sub(v2, v1), sub(p, v1)), n) >= pit_eps &&
           dot(cross(sub(v0, v2), sub(p, v2)), n) >= pit_eps;
}

/// 将局部空间碰撞网格顶点变换到世界空间
inline void transform_vertices_to_world(
    const std::vector<ktm::fvec3>& local_verts,
    const Corona::ModelTransform& tx,
    std::vector<ktm::fvec3>& world_verts) {
    world_verts.resize(local_verts.size());

    bool has_rotation = (std::abs(tx.euler_rotation.x) > 1e-6f ||
                         std::abs(tx.euler_rotation.y) > 1e-6f ||
                         std::abs(tx.euler_rotation.z) > 1e-6f);

    if (has_rotation) {
        ktm::fmat4x4 mat = tx.compute_matrix();
        for (std::size_t i = 0; i < local_verts.size(); ++i) {
            const auto& v = local_verts[i];
            world_verts[i] = make_fvec3(
                mat[0][0] * v.x + mat[1][0] * v.y + mat[2][0] * v.z + mat[3][0],
                mat[0][1] * v.x + mat[1][1] * v.y + mat[2][1] * v.z + mat[3][1],
                mat[0][2] * v.x + mat[1][2] * v.y + mat[2][2] * v.z + mat[3][2]);
        }
    } else {
        for (std::size_t i = 0; i < local_verts.size(); ++i) {
            const auto& v = local_verts[i];
            world_verts[i] = make_fvec3(
                v.x * tx.scale.x + tx.position.x,
                v.y * tx.scale.y + tx.position.y,
                v.z * tx.scale.z + tx.position.z);
        }
    }
}

/// 将局部空间碰撞网格顶点变换到世界空间（矩阵版，用于 B2 上一帧顶点重建）
inline void transform_vertices_to_world_matrix(
    const std::vector<ktm::fvec3>& local_verts,
    const ktm::fmat4x4& mat,
    std::vector<ktm::fvec3>& world_verts) {
    world_verts.resize(local_verts.size());
    for (std::size_t i = 0; i < local_verts.size(); ++i) {
        const auto& v = local_verts[i];
        world_verts[i] = make_fvec3(
            mat[0][0] * v.x + mat[1][0] * v.y + mat[2][0] * v.z + mat[3][0],
            mat[0][1] * v.x + mat[1][1] * v.y + mat[2][1] * v.z + mat[3][1],
            mat[0][2] * v.x + mat[1][2] * v.y + mat[2][2] * v.z + mat[3][2]);
    }
}

// ============================================================================
// Möller 三角形-三角形相交测试
// 基于分离轴定理 (SAT) 的实现
// ============================================================================

/// 将三角形的三个顶点投影到轴上，返回 [min, max]
inline void project_triangle(const ktm::fvec3& axis,
                             const ktm::fvec3& v0, const ktm::fvec3& v1, const ktm::fvec3& v2,
                             float& out_min, float& out_max) {
    float d0 = dot(axis, v0);
    float d1 = dot(axis, v1);
    float d2 = dot(axis, v2);
    out_min = std::min({d0, d1, d2});
    out_max = std::max({d0, d1, d2});
}

/// 测试两个三角形在给定轴上的投影是否分离
/// 若不分离，返回重叠量
inline bool test_axis(const ktm::fvec3& axis,
                      const ktm::fvec3 a[3], const ktm::fvec3 b[3],
                      float& overlap) {
    float axis_len_sq = dot(axis, axis);
    if (axis_len_sq < 1e-12f) {
        // 退化轴（平行边），不作为分离轴
        overlap = std::numeric_limits<float>::max();
        return false;  // 不分离
    }

    float a_min, a_max, b_min, b_max;
    project_triangle(axis, a[0], a[1], a[2], a_min, a_max);
    project_triangle(axis, b[0], b[1], b[2], b_min, b_max);

    constexpr float sep_eps = 1e-5f;  // 浮点容差，避免擦边接触被误判为分离
    if (a_max < b_min - sep_eps || b_max < a_min - sep_eps) {
        return true;  // 分离
    }

    // 计算重叠深度
    float inv_len = 1.0f / std::sqrt(axis_len_sq);
    overlap = (std::min(a_max, b_max) - std::max(a_min, b_min)) * inv_len;
    return false;  // 不分离
}

/// SAT 三角形-三角形相交测试
/// 返回是否相交，并输出穿透法线和深度
inline bool triangle_triangle_sat(const ktm::fvec3 tri_a[3], const ktm::fvec3 tri_b[3],
                                  ktm::fvec3& out_normal, float& out_depth) {
    // 计算三角形边向量
    ktm::fvec3 edge_a[3] = {
        sub(tri_a[1], tri_a[0]),
        sub(tri_a[2], tri_a[1]),
        sub(tri_a[0], tri_a[2])};
    ktm::fvec3 edge_b[3] = {
        sub(tri_b[1], tri_b[0]),
        sub(tri_b[2], tri_b[1]),
        sub(tri_b[0], tri_b[2])};

    // 面法线
    ktm::fvec3 normal_a = cross(edge_a[0], edge_a[1]);
    ktm::fvec3 normal_b = cross(edge_b[0], edge_b[1]);

    float min_overlap = std::numeric_limits<float>::max();
    ktm::fvec3 min_axis = make_fvec3(0.0f, 1.0f, 0.0f);

    // 测试轴：面法线A
    float overlap;
    if (test_axis(normal_a, tri_a, tri_b, overlap)) return false;
    if (overlap < min_overlap) {
        min_overlap = overlap;
        min_axis = normal_a;
    }

    // 测试轴：面法线B
    if (test_axis(normal_b, tri_a, tri_b, overlap)) return false;
    if (overlap < min_overlap) {
        min_overlap = overlap;
        min_axis = normal_b;
    }

    // 测试轴：9 个边叉积
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            ktm::fvec3 axis = cross(edge_a[i], edge_b[j]);
            if (test_axis(axis, tri_a, tri_b, overlap)) return false;
            if (overlap < min_overlap) {
                min_overlap = overlap;
                min_axis = axis;
            }
        }
    }

    // 所有轴均未分离 → 相交
    out_normal = normalize_safe(min_axis);
    out_depth = min_overlap;
    return true;
}

/// 执行两个碰撞网格之间的三角形精确碰撞检测
/// world_verts_a/b: 已变换到世界空间的顶点
/// mesh_a/b: 碰撞网格（提供三角形索引）
/// result: 输出接触信息
inline void triangle_narrowphase(
    const std::vector<ktm::fvec3>& world_verts_a,
    const CollisionMesh& mesh_a,
    const std::vector<ktm::fvec3>& world_verts_b,
    const CollisionMesh& mesh_b,
    const ktm::fvec3& center_a,
    const ktm::fvec3& center_b,
    TriangleContactResult& result,
    float contact_threshold = 0.02f) {
    result.has_contact = false;
    float best_depth = 0.0f;
    ktm::fvec3 best_normal = make_fvec3(0.0f, 1.0f, 0.0f);
    ktm::fvec3 best_point = make_fvec3(0.0f, 0.0f, 0.0f);
    int contact_count = 0;
    ktm::fvec3 contact_sum = make_fvec3(0.0f, 0.0f, 0.0f);
    int best_tri_a_idx = -1;  // 穿透最深那对三角形在 mesh_a 中的下标
    int best_tri_b_idx = -1;  // 同上，mesh_b

    int cur_tri_a = -1;
    for (const auto& tri_a_idx : mesh_a.triangles) {
        ++cur_tri_a;
        // 三角形 A 的世界空间顶点
        const ktm::fvec3& a0 = world_verts_a[tri_a_idx[0]];
        const ktm::fvec3& a1 = world_verts_a[tri_a_idx[1]];
        const ktm::fvec3& a2 = world_verts_a[tri_a_idx[2]];

        // 三角形 A 的 mini-AABB
        ktm::fvec3 a_min = make_fvec3(
            std::min({a0.x, a1.x, a2.x}), std::min({a0.y, a1.y, a2.y}), std::min({a0.z, a1.z, a2.z}));
        ktm::fvec3 a_max = make_fvec3(
            std::max({a0.x, a1.x, a2.x}), std::max({a0.y, a1.y, a2.y}), std::max({a0.z, a1.z, a2.z}));

        int cur_tri_b = -1;
        for (const auto& tri_b_idx : mesh_b.triangles) {
            ++cur_tri_b;
            // 三角形 B 的世界空间顶点
            const ktm::fvec3& b0 = world_verts_b[tri_b_idx[0]];
            const ktm::fvec3& b1 = world_verts_b[tri_b_idx[1]];
            const ktm::fvec3& b2 = world_verts_b[tri_b_idx[2]];

            // Mini-AABB 预筛选
            ktm::fvec3 b_min = make_fvec3(
                std::min({b0.x, b1.x, b2.x}), std::min({b0.y, b1.y, b2.y}), std::min({b0.z, b1.z, b2.z}));
            ktm::fvec3 b_max = make_fvec3(
                std::max({b0.x, b1.x, b2.x}), std::max({b0.y, b1.y, b2.y}), std::max({b0.z, b1.z, b2.z}));

            if (!aabb_overlap(a_min, a_max, b_min, b_max)) continue;

            // SAT 精确测试
            ktm::fvec3 tri_a_verts[3] = {a0, a1, a2};
            ktm::fvec3 tri_b_verts[3] = {b0, b1, b2};

            ktm::fvec3 normal;
            float depth;
            if (!triangle_triangle_sat(tri_a_verts, tri_b_verts, normal, depth)) continue;

            // 累积接触点（两三角形中心的平均）
            ktm::fvec3 tri_center = make_fvec3(
                (a0.x + a1.x + a2.x + b0.x + b1.x + b2.x) / 6.0f,
                (a0.y + a1.y + a2.y + b0.y + b1.y + b2.y) / 6.0f,
                (a0.z + a1.z + a2.z + b0.z + b1.z + b2.z) / 6.0f);
            contact_sum.x += tri_center.x;
            contact_sum.y += tri_center.y;
            contact_sum.z += tri_center.z;
            ++contact_count;

            // 取穿透最深的法线和深度，同时记录对应三角形下标（Phase 3 IK 反馈用）
            if (depth > best_depth) {
                best_depth = depth;
                best_normal = normal;
                best_point = tri_center;
                best_tri_a_idx = cur_tri_a;
                best_tri_b_idx = cur_tri_b;
            }
        }
    }

    // 顶点-面近接检测：捕获三角形面对面贴合（无体积穿透）时的接触
    // B 的顶点 对 A 的三角形面
    for (int cur_ta = 0; cur_ta < (int)mesh_a.triangles.size(); ++cur_ta) {
        const auto& ta_idx = mesh_a.triangles[cur_ta];
        const ktm::fvec3& a0 = world_verts_a[ta_idx[0]];
        const ktm::fvec3& a1 = world_verts_a[ta_idx[1]];
        const ktm::fvec3& a2 = world_verts_a[ta_idx[2]];
        ktm::fvec3 raw_n = cross(sub(a1, a0), sub(a2, a0));
        float n_len = std::sqrt(dot(raw_n, raw_n));
        if (n_len < 1e-10f) continue;
        ktm::fvec3 fn = make_fvec3(raw_n.x / n_len, raw_n.y / n_len, raw_n.z / n_len);
        float pd = dot(fn, a0);

        for (size_t vi = 0; vi < world_verts_b.size(); ++vi) {
            const ktm::fvec3& vb = world_verts_b[vi];
            float sd = dot(fn, vb) - pd;  // >0: vb 在三角形正面侧
            if (sd < 0.0f || sd > contact_threshold) continue;
            if (!point_in_triangle_projected(vb, a0, a1, a2, fn)) continue;

            float depth = contact_threshold - sd;
            ktm::fvec3 cp = make_fvec3(vb.x - fn.x * sd, vb.y - fn.y * sd, vb.z - fn.z * sd);
            contact_sum.x += cp.x; contact_sum.y += cp.y; contact_sum.z += cp.z;
            ++contact_count;
            if (depth > best_depth) {
                best_depth = depth;
                best_normal = fn;
                best_point = cp;
                best_tri_a_idx = cur_ta;
            }
        }
    }

    // A 的顶点 对 B 的三角形面
    for (int cur_tb = 0; cur_tb < (int)mesh_b.triangles.size(); ++cur_tb) {
        const auto& tb_idx = mesh_b.triangles[cur_tb];
        const ktm::fvec3& b0 = world_verts_b[tb_idx[0]];
        const ktm::fvec3& b1 = world_verts_b[tb_idx[1]];
        const ktm::fvec3& b2 = world_verts_b[tb_idx[2]];
        ktm::fvec3 raw_n = cross(sub(b1, b0), sub(b2, b0));
        float n_len = std::sqrt(dot(raw_n, raw_n));
        if (n_len < 1e-10f) continue;
        ktm::fvec3 fn = make_fvec3(raw_n.x / n_len, raw_n.y / n_len, raw_n.z / n_len);
        float pd = dot(fn, b0);

        for (size_t vi = 0; vi < world_verts_a.size(); ++vi) {
            const ktm::fvec3& va = world_verts_a[vi];
            float sd = dot(fn, va) - pd;
            if (sd < 0.0f || sd > contact_threshold) continue;
            if (!point_in_triangle_projected(va, b0, b1, b2, fn)) continue;

            float depth = contact_threshold - sd;
            ktm::fvec3 cp = make_fvec3(va.x - fn.x * sd, va.y - fn.y * sd, va.z - fn.z * sd);
            contact_sum.x += cp.x; contact_sum.y += cp.y; contact_sum.z += cp.z;
            ++contact_count;
            if (depth > best_depth) {
                best_depth = depth;
                best_normal = fn;
                best_point = cp;
                best_tri_b_idx = cur_tb;
            }
        }
    }

    if (contact_count == 0) return;

    result.has_contact = true;
    result.penetration = best_depth;
    result.best_tri_a = best_tri_a_idx;
    result.best_tri_b = best_tri_b_idx;
    result.contact_point = make_fvec3(
        contact_sum.x / static_cast<float>(contact_count),
        contact_sum.y / static_cast<float>(contact_count),
        contact_sum.z / static_cast<float>(contact_count));

    // 确保法线方向从 A 指向 B
    ktm::fvec3 a_to_b = sub(center_b, center_a);
    if (dot(best_normal, a_to_b) < 0.0f) {
        best_normal = make_fvec3(-best_normal.x, -best_normal.y, -best_normal.z);
    }
    result.normal = best_normal;
}


}  // namespace Corona::Systems::MechanicsInternal

// 阶段 2 精确窄相 + TriangleOctree（在 Corona::Systems::MechanicsInternal 内定义）
// 必须在 Corona::Systems::MechanicsSystem::Impl 之前 include，
// 否则 Impl 里的 triangle_octree_cache 字段无法看到 TriangleOctree 类型。
#include "mechanics_narrowphase2.h"

namespace Corona::Systems::MechanicsInternal {
// Only fully published, unskinned instances may enter this list. Model IDs
// alone cannot distinguish two actors that share one mesh.
struct StaticCollisionBinding {
    EntityId geometry;
    EntityId resource;
    std::uint64_t model;
    bool operator==(const StaticCollisionBinding&) const = default;
};

inline bool same_static_collisions(const std::vector<StaticCollisionBinding>& previous,
                                   const std::vector<StaticCollisionBinding>& current,
                                   std::size_t geometry_count) {
    return !current.empty() && current.size() == geometry_count && current == previous;
}

struct FootGroundInstance {
    std::uintptr_t scene = 0;
    std::uintptr_t actor = 0;
    std::uint64_t model_id = 0;
    bool uses_skin = false;
    ktm::fmat4x4 model_to_world{};
    ktm::fmat4x4 world_to_model{};
    CollisionMesh mesh;
    TriangleOctree octree;
};
} // namespace Corona::Systems::MechanicsInternal

namespace Corona::Systems {

struct MechanicsSystem::Impl {
    Kernel::ISystemContext* ctx = nullptr;
    GeometrySystem* geometry_sys = nullptr;

    double time_accumulator = 0.0;
    bool simulation_was_active = false;
    std::chrono::steady_clock::time_point last_update_time{};
    bool first_update = true;

    /// 骨骼动画上一次蒙皮的时间戳（诊断用；dt 已由 update() 测量并传入，不再用于计算）。
    std::optional<std::chrono::steady_clock::time_point> last_skin_update_time;

    // Shader compilation and native GPU warmup start at initialization; the
    // mechanics thread acquires each completed pipeline only when needed.
    std::unique_ptr<GpuSubmissionBatch> gpu_submission_batch;
    MechanicsInternal::PreparedGpuPipeline<GpuSkinningPipeline> gpu_skinning;
    MechanicsInternal::PreparedGpuPipeline<GpuCollisionPipeline> gpu_collision;
    MechanicsInternal::PreparedGpuPipeline<GpuBroadphasePipeline> gpu_broadphase;
    MechanicsInternal::PreparedGpuPipeline<GpuRigidIntegrationPipeline> gpu_rigid_integration;
    MechanicsInternal::PreparedGpuPipeline<GpuContactSolverPipeline> gpu_contact_solver;
    MechanicsInternal::PreparedGpuPipeline<GpuFloorSleepPipeline> gpu_floor_sleep;
    // Declared after slots so the task group waits before those slots are destroyed.
    Corona::Concurrency::TaskGroup gpu_preparation_tasks;
    bool gpu_preparation_started{false};
    void start_gpu_preparation();
    std::size_t collision_preparation_cursor{};
    std::vector<MechanicsInternal::StaticCollisionBinding> static_collisions;
    using GpuMeshIdentity = std::tuple<std::uintptr_t, std::uint64_t, std::size_t, std::size_t>;
    std::map<GpuMeshIdentity, std::uint64_t> gpu_skinning_keys;
    std::uint64_t next_gpu_skinning_key = 1;

    std::atomic<bool> shutdown_requested{false};
    float global_simulation_time = 0.0f;

    std::unordered_map<std::uintptr_t, MechanicsInternal::BodyRuntimeState> bodies;
    std::unordered_map<std::uint64_t, MechanicsInternal::CollisionMesh> collision_mesh_cache;

    // Per-instance immutable bind geometry/topology; deformed positions remain on GPU.
    std::unordered_map<std::uintptr_t, MechanicsInternal::CollisionMesh> skinned_collision_cache;
    std::unordered_map<std::uintptr_t, std::uint64_t> skinned_collision_model_ids;


    // 阶段 2：TriangleOctree 缓存（键：model_id，绑定姿态建一次）
    std::unordered_map<std::uint64_t, MechanicsInternal::TriangleOctree> triangle_octree_cache;

    // Instance-space ground queries are refreshed independently of simulation_enabled.
    std::unordered_map<std::uintptr_t, MechanicsInternal::FootGroundInstance> foot_ground_cache;
    std::unordered_map<std::uintptr_t, std::uintptr_t> ik_geometry_scenes;
    std::unordered_map<std::uintptr_t, std::uintptr_t> ik_geometry_actors;
    std::unordered_map<std::uintptr_t, float> ik_scene_floors;

    // 阶段 4：蒙皮物体 TriangleOctree（键：geom_handle，拓扑固定，GPU 每子步 refit）
    std::unordered_map<std::uintptr_t, MechanicsInternal::TriangleOctree> skinned_octree_cache;


    // Reuse an impulse only while the contact feature/normal/point still match.
    // std::map 用 std::pair 的默认 operator< 排序，无需自定义 hasher，避免跨命名空间的模板参数解析问题
    std::map<std::pair<std::uintptr_t, std::uintptr_t>,
             MechanicsInternal::CachedContactImpulse> warm_start_cache;


    // 按 model_id 缓存的静态三角索引和骨骼映射（同一模型所有实例共享，只在首次导入时算一次）
    std::unordered_map<std::uint64_t, std::vector<std::array<std::uint16_t, 3>>> static_triangle_index_cache;
    std::unordered_map<std::uint64_t, std::vector<int>>                          static_triangle_bone_cache;

    // Latest complete fixed-step contact sample. Animation reads without consuming;
    // update_physics clears it before each new step, including an empty/paused step.
    std::vector<MechanicsInternal::DeferredIkTargetUpdate> deferred_ik_target_updates;

    std::unordered_set<std::pair<std::uintptr_t, std::uintptr_t>, MechanicsInternal::PairHash> prev_active_collisions;
    std::vector<std::function<void()>> deferred_move_callbacks;
    std::vector<MechanicsInternal::DeferredCollisionCallback> deferred_collision_callbacks;
    MechanicsInternal::BodyRuntimeState& body(EntityId handle) {
        return bodies.try_emplace(handle).first->second;
    }

    void clear_runtime_state() {
        // 预热任务可能仍在池中运行并访问下面的 pipeline，必须先等它们结束，
        // 等价于原先 jthread 向量的 request_stop + 析构 join。
        gpu_preparation_tasks.wait();
        collision_preparation_cursor = 0;
        static_collisions.clear();
        gpu_submission_batch.reset();
        gpu_floor_sleep.reset();
        gpu_contact_solver.reset();
        gpu_rigid_integration.reset();
        gpu_broadphase.reset();
        gpu_collision.reset();
        gpu_skinning.reset();
        gpu_skinning_keys.clear();
        next_gpu_skinning_key = 1;
        deferred_move_callbacks.clear();
        deferred_collision_callbacks.clear();
        deferred_ik_target_updates.clear();
        prev_active_collisions.clear();
        bodies.clear();
        collision_mesh_cache.clear();
        skinned_collision_cache.clear();
        skinned_collision_model_ids.clear();
        triangle_octree_cache.clear();
        foot_ground_cache.clear();
        ik_geometry_scenes.clear();
        ik_geometry_actors.clear();
        ik_scene_floors.clear();
        skinned_octree_cache.clear();
        warm_start_cache.clear();          // E2 跨子步 warm start
        global_simulation_time = 0.0f;
        time_accumulator = 0.0f;
        simulation_was_active = false;
        first_update = true;
        geometry_sys = nullptr;
    }
};

}  // namespace Corona::Systems

// 阶段 2 精确窄相 + TriangleOctree（在 Corona::Systems::MechanicsInternal 内定义）
#include "mechanics_narrowphase2.h"
