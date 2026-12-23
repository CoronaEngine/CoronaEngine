"""CPU checks of production BC7 byte layouts and bindless descriptors.

Exercise Horizon's transfer validation, image format mappings and Slang slot
decoder without a GPU. Keep the source fixtures in sync with the pinned package.
"""
from functools import lru_cache
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
from unittest import SkipTest


ROOT = Path(__file__).resolve().parents[3]
TEMP = ROOT / '.workspace/tmp/optics-tests/bc7-texture-layout'


def _definition(source, signature, semicolon=False):
    start = source.index(signature)
    opening = source.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end] + (';' if semicolon else '')


def _production():
    image = (ROOT / 'Horizon/src/core/image/image_base.h').read_text(encoding='utf-8-sig')
    hardware = ROOT / 'Horizon/src/HardwareWrapper/HardwareVulkan'
    command = (hardware / 'ResourceCommand.cpp').read_text(encoding='utf-8-sig')
    manager = (hardware / 'ResourceManager.h').read_text(encoding='utf-8-sig')
    enum = _definition(image, 'enum struct PixelStorage : uint', True)
    helpers = image[image.index('OC_NDSC_INLINE'):image.index('class OC_CORE_API ImageBase')]
    image_accessors = '\n'.join(_definition(image, signature) for signature in (
        '[[nodiscard]] size_t pitch_byte_size()', '[[nodiscard]] size_t size_in_bytes()'))
    return (enum + '\n' + helpers, image_accessors,
            _definition(manager, 'VkExtent3D extent('),
            _definition(command, 'void validateBufferImageRegion('))


PROGRAM = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#define OC_NDSC_INLINE [[nodiscard]] inline
#define OC_ASSERT(condition) assert(condition)
using uint = std::uint32_t;
using uchar = std::uint8_t;
template<class T> struct Vec2 { T x{}, y{}; };
template<class T> struct Vec4 { T x{}, y{}, z{}, w{}; };
using uchar2 = Vec2<uchar>; using uchar4 = Vec4<uchar>;
using uint2 = Vec2<uint>; using uint4 = Vec4<uint>;
using float2 = Vec2<float>; using float4 = Vec4<float>;
namespace ocarina {
__FORMATS__
struct ImageProbe {
    uint2 resolution_;
    PixelStorage pixel_storage_;
    size_t pixel_num() const { return size_t(resolution_.x) * resolution_.y; }
    uint width() const { return resolution_.x; }
    uint height() const { return resolution_.y; }
    __IMAGE_ACCESSORS__
};
using VkDeviceSize = uint64_t;
struct VkExtent3D { uint width, height, depth; };
struct ResourceManager {
    struct BufferHardwareWrap { uint elementCount, elementSize; };
    struct ImageHardwareWrap {
        uint2 imageSize;
        uint depth;
        float pixelSize;
        bool compressed;
        uint mipLevels{1}, arrayLayers{1};
        __EXTENT__
    };
};
__VALIDATE__
}
using namespace ocarina;
void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}
size_t tiled_bytes(uint width, uint height) {
    // Count physical 16-byte tiles, including partial right/bottom tiles.
    size_t result = 0u;
    for (uint y = 0u; y < height; y += 4u)
        for (uint x = 0u; x < width; x += 4u) result += 16u;
    return result;
}
void verify(PixelStorage storage, uint width, uint height, size_t row, size_t slice) {
    const bool compressed = is_block_compressed(storage);
    ResourceManager::ImageHardwareWrap texture{
        {width, height}, 1u, compressed ? 1.f : float(pixel_size(storage)), compressed};
    ImageProbe image{{width, height}, storage};
    validateBufferImageRegion({uint(slice + 16), 1}, texture, 0, 0, 1, 16);
    bool rejected = false;
    try { validateBufferImageRegion({uint(slice + 15), 1}, texture, 0, 0, 1, 16); }
    catch (const std::out_of_range &) { rejected = true; }
    require(rejected, "transfer validation accepted a one-byte undersized buffer");
    require(texture_row_bytes(storage, width) == row && texture_size_bytes(storage, width, height) == slice,
            "shared texture byte helpers disagree with transfer layout");
    // CPU Image remains decoded; compressed bytes enter only the texture upload path.
    if (!is_block_compressed(storage))
        require(image.pitch_byte_size() == row && image.size_in_bytes() == slice, "legacy CPU ImageBase layout changed");
}
void enum_test() {
    const std::array<PixelStorage, 17> legacy{
        PixelStorage::BYTE1, PixelStorage::BYTE2, PixelStorage::BYTE4,
        PixelStorage::UINT1, PixelStorage::UINT2, PixelStorage::UINT4,
        PixelStorage::FLOAT1, PixelStorage::FLOAT2, PixelStorage::FLOAT4,
        PixelStorage::UNKNOWN, PixelStorage::UNORM1, PixelStorage::UNORM2,
        PixelStorage::HALF1, PixelStorage::HALF4, PixelStorage::USHORT1,
        PixelStorage::RGB10A2, PixelStorage::SNORM4};
    for (uint i = 0u; i < legacy.size(); ++i)
        require(static_cast<uint>(legacy[i]) == i, "BC7 insertion changed a legacy serialized enum ID");
    for (auto storage : legacy) require(!is_block_compressed(storage), "legacy format became block-compressed");
    require(static_cast<uint>(PixelStorage::BC7_UNORM) == 17u, "BC7_UNORM must append after legacy values");
    require(static_cast<uint>(PixelStorage::BC7_SRGB) == 18u, "BC7_SRGB must have its own appended ID");
    require(is_block_compressed(PixelStorage::BC7_UNORM) && is_block_compressed(PixelStorage::BC7_SRGB),
            "both BC7 color spaces must use block layout");
    require(format_size_in_bytes(PixelStorage::UNKNOWN) == 0u, "unknown format size changed");
    std::cout << "PASS all 17 legacy enum IDs and distinct appended BC7 formats\n";
}
void blocks_test() {
    unsigned cases = 0;
    for (auto storage : {PixelStorage::BC7_UNORM, PixelStorage::BC7_SRGB}) {
        for (uint height = 1u; height <= 17u; ++height)
            for (uint width = 1u; width <= 17u; ++width) {
                verify(storage, width, height, tiled_bytes(width, 1u), tiled_bytes(width, height));
                ++cases;
            }
        for (auto size : {uint2{127u, 255u}, uint2{1023u, 513u}, uint2{4095u, 2049u},
                          uint2{1u, 4097u}, uint2{4097u, 1u}}) {
            verify(storage, size.x, size.y, tiled_bytes(size.x, 1u), tiled_bytes(size.x, size.y));
            ++cases;
        }
    }
    std::cout << "PASS " << cases << " BC7 layouts including all small dimensions and NPOT edges\n";
}
void mips_test() {
    struct Case { uint width, height, levels; size_t bytes; };
    for (auto storage : {PixelStorage::BC7_UNORM, PixelStorage::BC7_SRGB}) {
        for (const auto test : std::array<Case, 7>{{
                {1u, 1u, 1u, 16u}, {4u, 4u, 3u, 48u}, {8u, 8u, 4u, 112u},
                {5u, 3u, 3u, 64u}, {7u, 9u, 4u, 144u}, {1u, 17u, 5u, 160u},
                {17u, 9u, 5u, 320u}}}) {
            uint width = test.width, height = test.height, levels = 0u;
            size_t bytes = 0u;
            for (;;) {
                const auto size = texture_size_bytes(storage, width, height);
                ResourceManager::ImageHardwareWrap texture{
                    {test.width, test.height}, 1u, 1.f, true, test.levels};
                validateBufferImageRegion({uint(size), 1}, texture, levels, 0, 1, 0);
                bytes += size;
                ++levels;
                if (width == 1u && height == 1u) break;
                width = width > 1u ? width / 2u : 1u;
                height = height > 1u ? height / 2u : 1u;
            }
            require(levels == test.levels && bytes == test.bytes, "NPOT BC7 mip chain lost partial blocks or small tail levels");
        }
    }
    std::cout << "PASS 14 BC7 mip chains with floor-halved extents and complete 16-byte tails\n";
}
void legacy_test() {
    struct Format { PixelStorage storage; uint bytes; };
    for (const auto format : std::array<Format, 16>{{
            {PixelStorage::BYTE1, 1u}, {PixelStorage::BYTE2, 2u}, {PixelStorage::BYTE4, 4u},
            {PixelStorage::UINT1, 4u}, {PixelStorage::UINT2, 8u}, {PixelStorage::UINT4, 16u},
            {PixelStorage::FLOAT1, 4u}, {PixelStorage::FLOAT2, 8u}, {PixelStorage::FLOAT4, 16u},
            {PixelStorage::UNORM1, 1u}, {PixelStorage::UNORM2, 2u}, {PixelStorage::HALF1, 2u},
            {PixelStorage::HALF4, 8u}, {PixelStorage::USHORT1, 2u}, {PixelStorage::RGB10A2, 4u},
            {PixelStorage::SNORM4, 4u}}}) {
        require(pixel_size(format.storage) == format.bytes, "legacy pixel stride changed");
        require(format_size_in_bytes(format.storage) == format.bytes, "legacy format stride changed");
        for (uint width : {1u, 3u, 4u, 5u, 17u}) for (uint height : {1u, 3u, 7u, 19u})
            verify(format.storage, width, height, size_t(width) * format.bytes,
                   size_t(width) * height * format.bytes);
        ResourceManager::ImageHardwareWrap volume{{5u, 7u}, 3u, float(format.bytes), false};
        validateBufferImageRegion({105u, format.bytes}, volume, 0, 0, 1, 0);
        bool rejected = false;
        try { validateBufferImageRegion({104u, format.bytes}, volume, 0, 0, 1, 0); }
        catch (const std::out_of_range &) { rejected = true; }
        require(rejected, "volume transfer omitted depth");
        require(texture_size_bytes(format.storage, 5u, 7u, 3u) == 105u * format.bytes,
                "whole-resource helper must retain the separate volume depth factor");
    }
    std::cout << "PASS all 16 uncompressed formats, 320 layouts and volume transfer validation\n";
}
int main(int argc, char **argv) {
    try {
        require(argc == 2, "one fixture name is required");
        const std::string name = argv[1];
        if (name == "enum") enum_test();
        else if (name == "blocks") blocks_test();
        else if (name == "mips") mips_test();
        else if (name == "legacy") legacy_test();
        else throw std::runtime_error("unknown fixture");
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
'''


def _compile(program, name):
    compiler = shutil.which('g++') or shutil.which('clang++') or shutil.which('cl')
    if not compiler:
        raise SkipTest('A C++20 compiler is required for BC7 checks')
    TEMP.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix=name + '-', dir=TEMP))
    source = directory / (name + '.cpp')
    executable = directory / (name + '.exe')
    source.write_text(program, encoding='utf-8')
    if Path(compiler).stem.lower() == 'cl':
        args = ['/nologo', '/std:c++20', '/utf-8', '/EHsc', str(source), '/Fe:' + str(executable)]
    else:
        args = ['-std=c++20', '-O2', str(source), '-o', str(executable)]
    result = subprocess.run([compiler, *args], cwd=directory, text=True, capture_output=True, check=False)
    assert result.returncode == 0, result.stdout + result.stderr
    return executable


@lru_cache(maxsize=1)
def _executable():
    formats, image, extent, validate = _production()
    program = PROGRAM.replace('__FORMATS__', formats).replace('__IMAGE_ACCESSORS__', image)
    program = program.replace('__EXTENT__', extent).replace('__VALIDATE__', validate)
    return _compile(program, 'bc7_texture_layout')


def _run(fixture):
    result = subprocess.run([str(_executable()), fixture], text=True, capture_output=True, check=False)
    assert result.returncode == 0, result.stdout + result.stderr
    print(result.stdout, end='')


def test_bc7_formats_append_without_renumbering_existing_storage():
    _run('enum')


def test_bc7_small_and_npot_dimensions_cover_complete_blocks():
    _run('blocks')


def test_bc7_npot_mip_chains_keep_all_small_tail_blocks():
    _run('mips')


def test_uncompressed_layout_and_volume_command_semantics_are_unchanged():
    _run('legacy')


def test_bindless_bc7_preserves_full_descriptor_index_and_color_space():
    src = ROOT / 'Horizon/src'
    public = (ROOT / 'Horizon/include/Horizon.h').read_text(encoding='utf-8-sig')
    hardware = (src / 'HardwareWrapper/HardwareImage.cpp').read_text(encoding='utf-8-sig')
    resources = (src / 'dsl/arguments/resources.cpp').read_text(encoding='utf-8-sig')
    slang = (src / 'generator/slang/builtin/slang/slang_device_math.slang').read_text(encoding='utf-8-sig')
    vk_format = _definition(hardware, 'ImageFormatInfo convertImageFormat(')
    format_names = list(dict.fromkeys(re.findall(r'VK_FORMAT_[A-Za-z0-9_]+', vk_format)))
    # Keep the real bindless image encoder and Slang decoder. Stand-ins for the
    # argument allocator and descriptor patch record the packet without Vulkan.
    encode = _definition(resources, 'void BindlessArray::Slots::encode(')
    image_encoder = _definition(encode, 'const auto images =', True)
    sample = _definition(slang, 'float[N] oc_tex3d_sample_float<uint N>')
    route = re.search(r'if \(([^\n]+)\)\s+return oc_tex2d_sample_float<N>', sample)
    assert route, 'Missing sampled-2D path for depth-one BC7 image arguments'
    parts = {
        '__FORMATS__': _production()[0],
        '__LAYOUT__': _definition(public, 'struct RuntimeShaderLayout', True),
        '__HARDWARE_FORMAT__': _definition(public, 'enum class Format : uint32_t', True),
        '__VK_ENUM__': 'enum VkFormat {' + ','.join(format_names) + '};',
        '__FORMAT_INFO__': _definition(hardware, 'struct ImageFormatInfo', True),
        '__VK_FORMAT__': vk_format,
        '__PIXEL_STORAGE__': _definition(resources, 'PixelStorage pixel_storage('),
        '__SLOT__': _definition(resources, 'const detail::ImageBinding &sampled_slot('),
        '__EMPLACE__': _definition(resources, 'size_t BindlessArray::emplace(const Texture3D &'),
        '__UPDATE__': _definition(resources, 'void BindlessArray::set_texture3d(size_t'),
        '__CHECK__': _definition(resources, 'void BindlessArray::check_capacity('),
        '__ENCODE__': image_encoder,
        '__DECODE__': _definition(slang, 'OCTextureDesc oc_sampled_slot('),
        '__SAMPLE_2D__': route.group(1),
    }
    program = PROGRAM.split('namespace ocarina {')[0] + r'''
#include <cstring>
#include <optional>
#include <vector>
namespace ocarina {
__FORMATS__
__LAYOUT__
struct HardwareImage { __HARDWARE_FORMAT__ };
__VK_ENUM__
__FORMAT_INFO__
__VK_FORMAT__
__PIXEL_STORAGE__
struct Texture3D {
    struct Binding { std::optional<uint32_t> sampled; PixelStorage format; } binding_;
};
struct BindlessArray {
    struct Slots { std::vector<Texture3D::Binding> images3d; } slots;
    Slots *slots_ = &slots;
    void check_capacity(size_t size);
    size_t emplace(const Texture3D &texture);
    void set_texture3d(size_t index, const Texture3D &texture);
};
namespace detail { using ImageBinding = Texture3D::Binding; }
__CHECK__
__SLOT__
__EMPLACE__
__UPDATE__
enum class Target { Arguments };
struct Params {
    struct Pointer { Target target; uint32_t field, start; };
    struct Binding {
        uint32_t index; Target target; uint32_t start, unused; bool narrow; uint32_t tag;
    };
    std::vector<Pointer> pointers;
    std::vector<Binding> bindings;
    std::vector<uint8_t> arguments;
    uint32_t allocate(size_t count, size_t stride) { arguments.resize(count * stride); return 0; }
};
uint32_t packet(const BindlessArray &array) {
    Params params;
    Target target = Target::Arguments;
    uint32_t offset = 0;
    __ENCODE__
    images(array.slots.images3d, 0);
    if (params.bindings.size() != 1 || !params.bindings[0].narrow || params.bindings[0].start != 0)
        throw std::runtime_error("wrong descriptor patch");
    const auto &entry = params.bindings[0];
    return entry.index | entry.tag;
}
constexpr uint OC_DESCRIPTOR_BITS = RuntimeShaderLayout::indexBits;
constexpr uint OC_DESCRIPTOR_MASK = RuntimeShaderLayout::indexMask;
struct OCTextureDesc { uint64_t tex_index, surf_index; uint pixel_storage, padding; };
__DECODE__
bool samples_2d(OCTextureDesc desc) { return __SAMPLE_2D__; }
}
using namespace ocarina;
int main() {
    using F = HardwareImage::Format;
    for (auto physical : {F::BC7_UNORM, F::BC7_SRGB, F::RGBA32_FLOAT}) {
        const auto format = pixel_storage(physical, PixelStorage::UNKNOWN);
        const auto info = convertImageFormat(physical);
        const bool bc7 = physical != F::RGBA32_FLOAT;
        assert(info.isCompressed == bc7);
        if (bc7) {
            const bool srgb = physical == F::BC7_SRGB;
            assert(format == (srgb ? PixelStorage::BC7_SRGB : PixelStorage::BC7_UNORM));
            assert(info.vkFormat == (srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK));
        }
        for (uint index : {0u, 32768u, 50000u, 99999u, RuntimeShaderLayout::indexMask}) {
            BindlessArray array;
            const auto slot = array.emplace(Texture3D{{index, format}});
            assert(slot == 0u);
            auto desc = oc_sampled_slot(packet(array));
            assert(desc.tex_index == index && desc.surf_index == UINT64_MAX);
            assert(desc.pixel_storage == uint(format) && samples_2d(desc) == bc7);
            array.set_texture3d(slot, Texture3D{{7u, PixelStorage::FLOAT4}});
            desc = oc_sampled_slot(packet(array));
            assert(desc.tex_index == 7u && !samples_2d(desc));
            assert(desc.pixel_storage == uint(PixelStorage::FLOAT4));
        }
    }
    BindlessArray empty;
    try {
        empty.emplace(Texture3D{{std::nullopt, PixelStorage::UNKNOWN}});
        assert(false && "empty bindless slot was accepted");
    } catch (const std::invalid_argument &) {}
    std::cout << "PASS BC7 Vulkan mapping, bindless updates and Slang slot decoding\n";
}
'''
    for token, value in parts.items():
        program = program.replace(token, value)
    executable = _compile(program, 'bc7_bindless_route')
    result = subprocess.run([str(executable)], text=True, capture_output=True, check=False)
    assert result.returncode == 0, result.stdout + result.stderr
    print(result.stdout, end='')
