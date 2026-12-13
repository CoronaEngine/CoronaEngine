#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "corona/resource/resource.h"
#include "corona/resource/types/image.h"

namespace Corona::Resource {

constexpr std::uint32_t InvalidIndex = UINT32_MAX;
constexpr std::uint64_t InvalidTextureId = UINT64_MAX;

struct Transform {
    std::array<float, 3> position{0.0f, 0.0f, 0.0f};
    std::array<float, 3> rotation{0.0f, 0.0f, 0.0f};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
};

struct AABB {
    std::array<float, 3> min{};
    std::array<float, 3> max{};
};

#pragma pack(push, 1)
struct Vertex {
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 2> tex_coords{};
};
#pragma pack(pop)

/// 每顶点骨骼影响上限（与着色/教程一致）
constexpr int MAX_BONE_INFLUENCE = 4;

/// 单顶点的骨骼权重，与 MeshData::vertices 等长并行存储。
/// GPU 蒙皮将其打包为骨骼索引和权重缓冲，输入缓存失效时重新上传。
/// 蒙皮输出仍是标准 32 字节 Vertex，渲染顶点布局不变。
struct BoneWeights {
    std::array<std::int32_t, MAX_BONE_INFLUENCE> ids{-1, -1, -1, -1};
    std::array<float, MAX_BONE_INFLUENCE> weights{0.0f, 0.0f, 0.0f, 0.0f};

    // Scale before accumulation to avoid overflow. Both GPU paths then
    // normalize only the slots whose bone indices are valid for the pose.
    [[nodiscard]] std::array<float, MAX_BONE_INFLUENCE> scaled_weights() const noexcept {
        float largest = 0.f;
        for (float weight : weights)
            if (std::isfinite(weight)) largest = std::max(largest, weight);
        auto scaled = weights;
        for (float& weight : scaled)
            weight = std::isfinite(weight) && weight > 0.f ? weight / largest : 0.f;
        return scaled;
    }

    /// 填入首个空槽（ids[i] < 0）。返回 false 表示 4 个槽已满（权重被丢弃）。
    bool add_influence(std::int32_t bone_id, float weight) {
        if (weight <= 0.0f) return true;  // 0 权重无意义，视为成功忽略
        for (int i = 0; i < MAX_BONE_INFLUENCE; ++i) {
            if (ids[i] < 0) {
                ids[i] = bone_id;
                weights[i] = weight;
                return true;
            }
        }
        return false;
    }
};

/// LOD 级别数据（独立顶点+索引，可直接用于渲染或物理碰撞）
struct LODLevel {
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    float error = 0.0f;             // meshopt 归一化几何误差（normalized deviation，原始返回值）
    float screen_threshold = 0.0f;  // [legacy] 建议屏幕占比切换阈值（旧三角形比启发式，已被 geometric_error 取代，保留作回退）
    // 物体空间几何误差（world/object-space）：= meshopt error × simplifyScale，单位为
    // 归一化模型空间长度。这是 LOD 选级的物理量——运行时乘 actor 缩放得世界误差，
    // 再除以相机到 mesh 的距离得"角误差"，与相机角预算比较即选级。
    // README 标准用法：lod_ok = d·(2·tan(fov/2)/H_px) ≥ geometric_error。
    // LOD0 恒为 0（无简化）。0 表示未计算 → 选级端回退到 screen_threshold。
    float geometric_error = 0.0f;

    // 骨骼权重（仅蒙皮网格非空，与本级 vertices 等长并行）。
    // 蒙皮网格的 LOD 也需蒙皮（渲染选级 / 最简 LOD 碰撞），故随顶点同步 remap。
    std::vector<BoneWeights> bone_weights;
};

struct MeshData {
    std::vector<Vertex> vertices;
    std::vector<std::uint16_t> indices;
    std::uint32_t material_index = InvalidIndex;
    std::array<float, 3> aabb_min{};
    std::array<float, 3> aabb_max{};

    // LOD 级别（LOD 1..N，LOD 0 即为 vertices/indices）
    std::vector<LODLevel> lod_levels;

    // 骨骼权重（仅蒙皮网格非空，与 vertices 等长并行）。
    // 经 meshopt remap / 拆分 / LOD 时必须与 vertices 用同一 remap 表同步重排。
    std::vector<BoneWeights> bone_weights;

    // 原始变换信息（用于恢复原始尺寸）
    std::array<float, 3> original_center{0.0f, 0.0f, 0.0f};
    float original_scale_factor{1.0f};  // 归一化时使用的缩放因子
    bool is_normalized{false};

    /// 是否为蒙皮网格（携带骨骼权重）
    [[nodiscard]] bool is_skinned() const { return !bone_weights.empty(); }
};

/// 共享网格实例：mesh_index 指向 SceneData::meshes 中的唯一网格资产，
/// transform 为该资产本地空间到场景空间的列主序矩阵（col*4 + row）。
///
/// 同一个 MeshData 可以被多个 MeshInstanceData 引用；节点只拥有实例变换，
/// 不再为每个引用复制顶点/索引数据。
struct MeshInstanceData {
    std::uint32_t mesh_index = InvalidIndex;
    std::uint32_t node_index = InvalidIndex;
    std::array<float, 16> transform{
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f};
    std::uint32_t object_id = InvalidIndex;
};

/// LOD 生成配置
struct LODGenerationOptions {
    bool enabled = false;  // 是否生成 LOD

    // --- 自适应模式（默认开）---
    // auto_levels=true 时按原始三角形数几何衰减自动推导层数与每级目标，
    // 直到触及相对比例下限或简化收益耗尽；下方 legacy 数组被忽略。
    bool auto_levels = true;         // true=自适应推导；false=用 legacy 数组
    float decay = 0.5f;              // 每级目标三角形数 ≈ decay × 上一级
    float min_ratio = 0.01f;        // 相对比例下限：最低级不低于 min_ratio × T0
    std::uint32_t min_triangles = 0;  // 可选绝对三角形下限（0=仅用 min_ratio）
    std::uint32_t max_levels = 8;    // 自动推导层数的安全上限（约束 GPU 显存）
    float pixel_error_budget = 1.0f;     // 投影误差预算（像素 @参考视口高度）
    float ref_viewport_height = 1080.0f; // 阈值换算的参考视口高度

    // 蒙皮网格专用（更保守；缺省回退到通用值）。Phase C 使用。
    float skinned_min_ratio = 0.05f;
    std::uint32_t skinned_max_levels = 4;

    // --- legacy 显式模式（auto_levels=false 时使用，保持旧行为）---
    std::uint32_t level_count = 3;                            // LOD 级数（不含 LOD 0）
    std::vector<float> target_ratios = {0.5f, 0.25f, 0.05f};  // 各级三角形保留比例
    std::vector<float> max_errors = {0.05f, 0.2f, 1.0f};      // 各级最大允许误差（越大简化越激进）
    std::vector<std::uint32_t> max_triangles = {0, 0, 200};   // 各级三角形数上限（0=不限制，仅用 ratio）
};

// Assimp 导入选项
struct AssimpImportOptions {
    bool normalize_model = true;
    bool geometry_only = false;
    bool convert_left_handed = true;
    bool flip_uvs = true;
    bool flip_normals = false;
    bool face_normals = false;
    bool simplify_mesh = true;           // 是否启用网格简化
    float simplification_error = 0.01f;  // 简化误差阈值
    // 静态网格使用共享 MeshData + 每节点 MeshInstanceData；蒙皮网格仍走旧路径。
    bool share_static_mesh_instances = true;
    LODGenerationOptions lod_options;    // LOD 生成配置
    ImageImportOptions image_options;    // 纹理导入选项
};

// 透明度混合模式
enum class AlphaMode : std::uint32_t {
    Opaque = 0,  // 完全不透明，忽略 alpha
    Mask = 1,    // Alpha 测试（cutoff）
    Blend = 2    // Alpha 混合
};

// Linear material factors. Texture colour spaces/channels are handled by the
// native material uploader, never inferred from the pixel values.
struct MaterialParameters {
    std::array<float, 4> base_color{1.0f, 1.0f, 1.0f, 1.0f};
    float metallic = 0.0f;
    float roughness = 0.5f;
    float transmission = 0.0f;
    float anisotropic = 0.0f;
    float ior = 1.5f;
    float specular_factor = 1.0f;
    std::array<float, 3> specular_color{1.0f, 1.0f, 1.0f};
    std::array<float, 3> emissive{0.0f, 0.0f, 0.0f};
    float normal_scale = 1.0f;
    float occlusion_strength = 1.0f;
    float clearcoat = 0.0f;
    float clearcoat_roughness = 0.0f;
    bool unlit = false;
    bool double_sided = false;
};

struct MaterialData : MaterialParameters {
    // glTF packs roughness in G and metalness in B; standalone maps use R.
    std::uint32_t metallic_channel = 0;
    std::uint32_t roughness_channel = 0;

    // 透明度相关属性
    AlphaMode alpha_mode = AlphaMode::Opaque;
    float alpha_cutoff = 0.5f;  // 仅在 AlphaMode::Mask 时使用

    std::uint64_t albedo_texture = InvalidTextureId;
    std::uint64_t normal_texture = InvalidTextureId;
    std::uint64_t metallic_texture = InvalidTextureId;
    std::uint64_t roughness_texture = InvalidTextureId;
    std::uint64_t opacity_texture = InvalidTextureId;  // 独立的透明度纹理
    std::uint64_t occlusion_texture = InvalidTextureId;
    std::uint64_t emissive_texture = InvalidTextureId;
    std::uint64_t specular_texture = InvalidTextureId; // glTF specular weight in A
    std::uint64_t specular_color_texture = InvalidTextureId;
    std::string name;
};

struct LightData {
    enum class LightType : std::uint32_t {
        Point = 0,
        Directional = 1,
        Spot = 2,
        Area = 3
    };

    LightType type = LightType::Point;
    float intensity = 1.0f;
    float radius = 1.0f;
    float inner_angle = 30.0f;
    float outer_angle = 45.0f;
    std::array<float, 3> color{1.0f, 1.0f, 1.0f};
    std::array<float, 2> size{1.0f, 1.0f};
    float _padding[2]{};
};

struct CameraData {
    float fov = 60.0f;
    float near_clip = 0.1f;
    float far_clip = 1000.0f;
    float aspect_ratio = 1.77778f;
};

struct NodeData {
    Transform transform;
    std::int32_t parent_index = -1;
    std::array<float,16> local_matrix{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    bool has_local_matrix = false;

    NodeData* parent = nullptr;
    std::vector<NodeData*> children;

    std::uint32_t mesh_index = InvalidIndex;
    std::vector<std::uint32_t> mesh_instance_indices;
    std::uint32_t light_index = InvalidIndex;
    std::uint32_t camera_index = InvalidIndex;

    std::string name;
};

// ============================================================================
// 骨骼动画数据（绑定期导入，运行时只读）
// ============================================================================

/// 单根骨骼的元信息：在 final_bone_matrices 数组中的索引 + offset 矩阵。
/// offset（assimp mOffsetMatrix）把顶点从「网格绑定空间」变到「该骨骼空间」。
/// 矩阵以列主序（column-major，4 列各 4 个 float）存储，与 ktm/glsl 一致；
/// 导入期由 ai_to_mat4_colmajor 完成行主→列主转置。
struct BoneInfo {
    std::int32_t id = -1;
    std::array<float, 16> offset{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

/// 骨架层级节点（扁平存储，children 用索引引用，避免裸指针 / 复制悬挂）。
/// local 为该节点相对父节点的绑定姿态局部变换（列主序）。
struct BoneNode {
    std::string name;
    std::array<float, 16> local{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::vector<int> children;  // SkeletonData::nodes 中的下标
    int parent = -1;            // 父节点下标（根为 -1）。IK 需沿链从末端上溯到根，
                                // 仅有 children 无法反向遍历，故导入期回填。
};

/// 一根骨骼的动画通道：位置/旋转/缩放关键帧（各自带时间戳，单位 tick）。
/// 旋转用四元数 (x, y, z, w)，运行时用 Slerp 插值。
struct AnimChannel {
    std::string bone_name;
    std::vector<std::pair<float, std::array<float, 3>>> positions;  // (time, xyz)
    std::vector<std::pair<float, std::array<float, 4>>> rotations;  // (time, quat xyzw)
    std::vector<std::pair<float, std::array<float, 3>>> scales;     // (time, xyz)
};

/// 一个动画片段（对应 assimp aiAnimation）。
struct AnimationClip {
    std::string name;
    float duration = 0.0f;          // 总时长（tick）
    float ticks_per_second = 25.0f;  // 每秒 tick 数（0 时回退默认）
    std::vector<AnimChannel> channels;
};

/// 骨架：层级 + 骨骼映射 + 全局逆变换（global inverse）。
struct SkeletonData {
    std::vector<BoneNode> nodes;                          // 扁平层级树
    int root = 0;                                         // 根节点下标
    std::unordered_map<std::string, BoneInfo> bone_map;   // 骨骼名 → {id, offset}
    int bone_count = 0;                                   // 唯一骨骼数（= final 矩阵数组长度）
    std::array<float, 16> global_inverse{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
};

/// 一条 IK 链（CCD 求解，运行时可写）。
/// 语义：让 end_node 从末端沿 parent 上溯 chain_length 个关节组成的链，
/// 其末端尽量够到 target（模型空间）。求解产出被改写关节的新 local，
/// 经 compute_pose 的 local_overrides 注入 FK，叠加在原动画姿态之上。
struct IkChain {
    // 链的语义类型，影响 contact_normal_offset 默认值与碰撞入队行为。
    // Contact   ：通用碰撞反馈（手臂/肢体碰墙），目标推离表面。
    // FootPlant ：脚踩地，目标贴地面（offset=0），快速激活慢速衰减。
    // LookAt    ：头/眼朝向跟随，由外部 API 直接写入 target，不走碰撞通路。
    // WeaponAim ：武器挥向，与 LookAt 逻辑相同，末端骨骼为手腕。
    enum class Mode : uint8_t { Contact, FootPlant, LookAt, WeaponAim };

    std::string id;                           // Stable per-instance configuration identity (editor/API).
    std::string end_bone_name;                // Persisted name; resolved after asynchronous model import.
    int end_node = -1;                        // 末端骨骼节点下标（SkeletonData::nodes）
    int chain_length = 2;                     // 参与求解的关节数（含末端，沿 parent 上溯）
    std::array<float, 3> target{0, 0, 0};     // 目标点（模型空间，与蒙皮网格同空间；solve_ccd 内部会
                                              // 用 inverse(global_inverse) 变换到节点空间求解）
    float weight = 1.0f;                      // User-controlled maximum influence; never changed by contact/probe.
    int max_iterations = 10;                  // CCD 最大迭代轮数
    float tolerance = 1e-3f;                  // End-target convergence distance in output model space.
    float damping = 1.0f;                     // [0,1]：每步旋转的衰减系数，<1 压抖动
    bool enabled = false;                     // User permission; automatic activation lives in runtime.
    Mode mode = Mode::Contact;                // 链语义类型

    // Contact uses collision feedback when true. FootPlant always uses ground queries.
    // Automatic drivers update runtime only, once per animation frame; configuration
    // target/weight/enabled remain owned by the caller.
    bool contact_driven = false;              // true=碰撞系统驱动；false=脚本/编辑器控制
    float contact_weight_decay = 2.0f;        // 碰撞结束后 weight 每秒衰减速率（默认 0.5s 归零）

    // 碰撞接触点沿法线方向的偏移量（米）。
    // 正值把目标推离接触面（通用碰撞反弹）；0 = 目标贴面（FootPlant）；负值嵌入表面。
    // register_foot_plant_chain 自动设为 0.0f；通用 Contact 链默认 +0.03f。
    float contact_normal_offset = 0.03f;

    // weight 激活时的上升速率（每秒增量）。0 表示与 contact_weight_decay 相同。
    // FootPlant 建议 8.0f（约 0.13s 升满）；Contact 链通常与衰减速率一致即可。
    float contact_weight_rise = 0.0f;

    float probe_max_drop = 0.5f;               // World-space ground search depth.
    float foot_height = 0.0f;                  // End-node height above the support surface.
    float plant_threshold = 0.08f;            // Begin support only near the surface, not during a high swing.

    struct RuntimeState {
        bool has_target = false;
        bool grounded = false;
        bool releasing = false; // Finish fading the old support before acquiring another anchor.
        float weight = 0.0f;                  // Activation [0,1], multiplied by configuration weight.
        std::array<float, 3> target{0, 0, 0};  // Valid output-model-space target.
        std::array<float, 3> normal{0, 1, 0};
        std::uintptr_t ground_handle = 0;     // 0 denotes the scene's infinite floor.
        std::array<float, 3> anchor_local{0, 0, 0};
    } runtime;

    // 预留：每关节角度约束（首版不实现，需要时再启用）。
    // std::vector<std::array<float,2>> angle_limits;  // 每关节 [min,max]
};

struct SceneData {
    std::array<float,16> node_instance_prefix{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    bool has_node_instance_prefix=false;
    // 唯一网格资产。共享实例通过 MeshInstanceData::mesh_index 引用这里的数据。
    std::vector<MeshData> meshes;
    std::vector<MeshInstanceData> mesh_instances;
    std::vector<MaterialData> materials;
    std::vector<LightData> lights;
    std::vector<CameraData> cameras;

    std::deque<NodeData> nodes;

    // 骨骼动画（仅蒙皮模型非空）。skeleton 有值即视为蒙皮场景。
    std::optional<SkeletonData> skeleton;
    std::vector<AnimationClip> animations;
};

class Scene : public IResource {
   public:
    explicit Scene(const std::filesystem::path& path);
    ~Scene() override = default;

    SceneData data;

    [[nodiscard]] std::string_view get_node_name(std::uint32_t node_idx) const;
    [[nodiscard]] std::string_view get_material_name(std::uint32_t mat_idx) const;

    std::uint32_t add_node(std::string_view name, std::uint32_t parent = InvalidIndex);

    template <typename F>
    void for_each_child(std::uint32_t node_idx, F&& func) const {
        const auto& nd = data.nodes[node_idx];
        for (auto* child_ptr : nd.children) {
            std::uint32_t idx = 0;
            for (const auto& candidate : data.nodes) {
                if (&candidate == child_ptr) break;
                ++idx;
            }
            if (idx < data.nodes.size()) {
                func(idx);
            }
        }
    }
    std::uint32_t add_mesh(MeshData&& mesh);
    std::uint32_t add_mesh_instance(MeshInstanceData instance);

    // 修改：返回底层容器的常量引用（零拷贝）
    [[nodiscard]] const std::vector<Vertex>& get_mesh_vertices(std::uint32_t mesh_idx) const;
    [[nodiscard]] const std::vector<std::uint16_t>& get_mesh_indices(std::uint32_t mesh_idx) const;

    [[nodiscard]] const Vertex& get_vertex_global(std::uint32_t mesh_idx, std::uint16_t local_index) const;

    /// 获取指定 mesh 的 LOD 级数（不含 LOD 0）
    [[nodiscard]] std::uint32_t get_mesh_lod_count(std::uint32_t mesh_idx) const;
    /// 获取指定 mesh 的指定 LOD 级别数据（0=最高精度即 mesh 本身的 vertices/indices，1..N 为低精度）
    [[nodiscard]] const LODLevel& get_mesh_lod(std::uint32_t mesh_idx, std::uint32_t lod_level) const;

    /// 计算整个场景所有 mesh 合并后的 AABB 包围盒
    [[nodiscard]] AABB get_scene_aabb() const;

    /// 是否为蒙皮场景（已导入骨架数据）。运行时据此调度 GPU 蒙皮。
    [[nodiscard]] bool is_skinned() const { return data.skeleton.has_value(); }
};

class SceneParser : public IParser {
   public:
    SceneParser();
    ~SceneParser() override = default;

    /// 设置 Assimp 导入选项（在 import 之前调用）
    AssimpImportOptions assimp_options;

   protected:
    std::shared_ptr<IResource> parse_assimp(const std::filesystem::path& path);
};

}  // namespace Corona::Resource
