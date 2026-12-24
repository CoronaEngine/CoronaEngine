#include <host/ui/vulk/ui_texture_registry.h>

#include <host/ui/vulk/paint_upload.h>

#include <utility>

namespace Corona::Systems::UI {
namespace {
std::size_t frame_bytes(int width, int height) {
    if (width <= 0 || height <= 0) return 0;
    // The staging transfer takes a 32-bit byte count.
    const auto bytes = static_cast<std::uint64_t>(width) * height * 4;
    return bytes <= UINT32_MAX ? static_cast<std::size_t>(bytes) : 0;
}
}  // namespace

UiTextureRegistry& UiTextureRegistry::instance() {
    static UiTextureRegistry registry;
    return registry;
}

UiTextureId UiTextureRegistry::insert(Lease texture) {
    const auto id = next_id_;
    next_id_ += 2;
    textures_.emplace(id, std::move(texture));
    return id;
}

UiTextureId UiTextureRegistry::register_texture(HardwareImage image, Gpu::Submission ready) {
    if (!image) return k_invalid_texture_id;
    const auto usage = image.viewInfo().usage;
    if (usage != HardwareImage::Usage::SampledImage && usage != HardwareImage::Usage::SampledStorageImage)
        return k_invalid_texture_id;
    auto texture = std::make_shared<Texture>();
    texture->image_ = std::move(image);
    texture->last_use_ = std::move(ready);
    return insert(std::move(texture));
}

UiTextureId UiTextureRegistry::create(int width, int height) {
    const auto bytes = frame_bytes(width, height);
    if (!bytes) return k_invalid_texture_id;
    return upload_new(width, height, std::vector<std::uint8_t>(bytes, 0));
}

UiTextureId UiTextureRegistry::upload_new(int width, int height, std::span<const std::uint8_t> bgra) {
    auto texture = std::make_shared<Texture>();
    texture->image_ = HardwareImage(width, height, HardwareImage::Format::BGRA8_SRGB,
                                    HardwareImage::Usage::SampledImage);
    if (!texture->image_) return k_invalid_texture_id;
    texture->width_ = width;
    texture->height_ = height;
    texture->last_use_ = uploads_.stream() << texture->image_.copyFrom(bgra.data()) << Gpu::commit();
    return insert(std::move(texture));
}

bool UiTextureRegistry::update(UiTextureId& id, int requested_width, int requested_height,
                               int paint_width, int paint_height, std::span<const std::uint8_t> bgra) {
    const auto it = textures_.find(id);
    if (it == textures_.end() || bgra.empty() || bgra.size() != frame_bytes(paint_width, paint_height))
        return false;

    const auto& current = it->second;
    if (!current->width_) return false;
    const auto action = decide_paint_upload(paint_width, paint_height, current->width_, current->height_,
                                            requested_width, requested_height);
    if (action == PaintUploadAction::RefuseStalePaint) return false;

    // A callback may update an image that a pending draw has already acquired.
    // In that case the read has no submission yet, so leave its old image intact.
    if (action == PaintUploadAction::RecreateThenUpload || current.use_count() > 1) {
        const auto replacement = upload_new(paint_width, paint_height, bgra);
        if (!is_valid_texture_id(replacement)) return false;
        release(std::exchange(id, replacement));
        return true;
    }
    uploads_.wait(current->last_use_);
    current->last_use_ = uploads_.stream() << current->image_.copyFrom(bgra.data()) << Gpu::commit();
    return true;
}

UiTextureRegistry::Lease UiTextureRegistry::acquire(UiTextureId id) const {
    const auto found = textures_.find(id);
    return found == textures_.end() ? nullptr : found->second;
}

void UiTextureRegistry::release(UiTextureId id) {
    auto it = textures_.find(id);
    if (it == textures_.end()) return;
    retired_[retirement_slot_].push_back(std::move(it->second));
    textures_.erase(it);
}

void UiTextureRegistry::collect() {
    retirement_slot_ = (retirement_slot_ + 1) % retired_.size();
    auto& bucket = retired_[retirement_slot_];
    for (const auto& texture : bucket) Gpu::Queue::wait_completed(texture->last_use_);
    bucket.clear();
}

void UiTextureRegistry::shutdown() {
    for (std::size_t i = 0; i < retired_.size(); ++i) collect();
    for (const auto& [id, texture] : textures_) Gpu::Queue::wait_completed(texture->last_use_);
    textures_.clear();
    uploads_ = {};
}

}  // namespace Corona::Systems::UI
