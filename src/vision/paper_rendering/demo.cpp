#include "rendering.h"
#include "settings.h"
#include "quality.h"
#include <thread>
#include <iomanip>
#include <sstream>
#include <tuple>
#include <type_traits>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <numbers>
#include <numeric>
#include <stdexcept>
#include <string_view>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace {
using namespace vision::papers;
namespace fs = std::filesystem;
using Image = std::vector<Vec4>;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
HardwareBuffer make_buffer(Extent size) {
    return HardwareBuffer::deviceLocal(size.pixels(),sizeof(Vec4),HardwareBuffer::Usage::StorageBuffer);
}
struct Runner {
    HardwareExecutor executor;
    Commands cmds;
    void submit() {
        for (auto& op : cmds) executor << std::move(op);
        cmds.clear();
        executor.commit().wait();
    }
    HardwareBuffer upload(const Image& data) {
        auto b = HardwareBuffer::deviceLocal(uint32_t(data.size()),sizeof(Vec4),HardwareBuffer::Usage::StorageBuffer);
        cmds.push_back(HardwareBuffer::upload(uint32_t(data.size()*sizeof(Vec4)),data.data()).copyTo(b));
        return b;
    }
    template<class T=Vec4>
    std::vector<T> read(const HardwareBuffer& b) {
        uint32_t bytes = uint32_t(b.getElementCount()*b.getElementSize());
        auto staging = HardwareBuffer::readback(bytes);
        cmds.push_back(b.copyTo(staging));
        submit();
        std::vector<T> pixels(bytes/sizeof(T));
        expect(staging.copyToData(pixels.data(),bytes),"GPU readback failed");
        if constexpr (std::is_same_v<T,Vec4>) {
            for (const auto& rgb : pixels)
                for (float v : rgb) expect(std::isfinite(v),"NaN/Inf in GPU result");
        }
        return pixels;
    }
};

void test_mob(Runner& gpu) {
    const Extent size{37,19};
    const auto count = size.pixels();
    Image color(count,{0.4f,0.6f,0.8f,1}), guides(count,{2,0,0,12});
    MobFGSR mob;
    MobOptions opt;
    opt.upscale = false;
    auto out = make_buffer(size);
    Frame frame{size,gpu.upload(color),gpu.upload(guides)};
    (void)mob.push(gpu.cmds,frame,opt);
    expect(!mob.generate(gpu.cmds,Prediction::Interpolate,0.5f,out),"Expected first-frame fallback");
    expect(gpu.read(out)==color, "First-frame copy mismatch");
    for (auto& g : guides) g[0]=6;
    frame.guides = gpu.upload(guides);
    (void)mob.push(gpu.cmds,frame,opt);
    expect(mob.generate(gpu.cmds,Prediction::Interpolate,0.5f,out),"Missing B frame");
    auto m = gpu.read(mob.motion_pairs())[10*size.width+15];
    expect(std::abs(m[0]-2.5f)<1e-4f && std::abs(m[2]+3.5f)<1e-4f,"Wrong quadratic interpolation");
    mob.generate(gpu.cmds,Prediction::Extrapolate,0.5f,out);
    m = gpu.read(mob.motion_pairs())[10*size.width+15];
    expect(std::abs(m[2]-4.5f)<1e-4f,"Wrong quadratic extrapolation");
    opt.upscale = true;
    (void)mob.push(gpu.cmds,frame,opt);
    expect(!mob.ready(),"Scale change must discard history");
    auto sr = mob.push(gpu.cmds,frame,opt);
    auto pixels = gpu.read(sr);
    expect(pixels.size()==4*count,"Invalid 2x output size");
    for (auto v : pixels) for (int i=0; i<3; ++i)
        expect(std::abs(v[i]-color[0][i])<1e-5f,"DC energy changed");
    (void)mob.push(gpu.cmds,frame,opt,true);
    expect(!mob.ready(),"Cut did not reset history");
    gpu.submit();
    std::cout << "Mob-FGSR GPU tests passed\n";
}

void test_sky(Runner& gpu) {
    Atmosphere sky;
    SkyView v;
    v.sun_disk = false;
    AtmosphereParameters p;
    Extent size{129,71};
    auto output = make_buffer(size);
    sky.record(gpu.cmds,p,v,size,output);
    auto view = gpu.read(output);
    auto t = gpu.read(sky.tables().transmittance);
    for (auto w : t) for (auto c : w) expect(c>=0 && c<=1,"Transmittance outside [0,1]");
    expect(t[0][0]>t[0][1] && t[0][1]>t[0][2],"Zenith color order");
    auto ms = gpu.read(sky.tables().multiple_scattering);
    for (auto w : ms) expect(w[3]>=0 && w[3]<1,"Unstable MS gain");
    sky.record(gpu.cmds,p,v,size,output);
    expect(gpu.cmds.size()==1,"Recomputed stable LUTs");
    expect(gpu.read(output)==view,"Cache output changed");
    std::cout << "Transmittance at zenith " << t[0][0] << ' ' << t[0][1] << ' ' << t[0][2] << "\n";
    std::cout << "Atmosphere GPU tests passed\n";
}


// Reference images and diagnostics are CPU-side only. The engine paths never
// use these routines to reconstruct or upsample a frame.
constexpr float pi = std::numbers::pi_v<float>;
float rad(float degrees) { return degrees*pi/180.f; }
float saturate(float v) { return std::clamp(v,0.f,1.f); }
Vec3 sun(float elevation, float azimuth) {
    float e = rad(elevation), a = rad(azimuth);
    return {std::sin(a)*std::cos(e),std::sin(e),std::cos(a)*std::cos(e)};
}
void save_raw(const fs::path& path, const Image& rgb) {
    std::ofstream out(path,std::ios::binary);
    out.write(reinterpret_cast<const char*>(rgb.data()),rgb.size()*sizeof(Vec4));
    expect(out.good(),"Cannot write float4 image");
}
Image load_raw(const fs::path& path, Extent size) {
    if (fs::file_size(path) != uint64_t(size.pixels())*16)
        throw std::runtime_error("Unexpected float4 file size: "+path.string());
    Image data(size.pixels());
    std::ifstream in(path,std::ios::binary);
    in.read(reinterpret_cast<char*>(data.data()),data.size()*sizeof(Vec4));
    expect(in.good(),"Cannot read float4 input");
    for (const auto& v : data) for (float c : v) expect(std::isfinite(c),"Non-finite input");
    return data;
}
std::vector<unsigned char> display_rgb(Extent s, const Image& image, float exposure=0) {
    expect(image.size()==s.pixels(),"Unexpected image dimensions");
    std::vector<unsigned char> bytes(size_t(s.pixels())*3);
    for (size_t k=0; k<image.size(); ++k) {
        for (size_t c=0; c<3; ++c) {
            float v = std::max(0.f,image[k][c]);
            if (exposure>0) {
                v *= exposure;
                v = saturate(v*(2.51f*v+0.03f)/(v*(2.43f*v+0.59f)+0.14f));
            }
            v = v < 0.0031308f ? 12.92f*v : 1.055f*std::pow(v,1.f/2.4f)-0.055f;
            bytes[k*3+c] = static_cast<unsigned char>(255.f*saturate(v)+0.5f);
        }
    }
    return bytes;
}
void save(const fs::path& file, Extent s, const Image& image, float exposure=0) {
    auto bytes = display_rgb(s,image,exposure);
    std::ofstream stream(file,std::ios::binary);
    int ok = stbi_write_png_to_func([](void* opaque,void* data,int n) {
        static_cast<std::ofstream*>(opaque)->write(static_cast<const char*>(data),n);
    }, &stream,int(s.width),int(s.height),3,bytes.data(),int(s.width*3));
    expect(ok && stream.good(),"PNG export failed");
}

struct Error {
    std::array<double,3> rmse{};
    double psnr{};
};
Error compare(const Image& a, const Image& b) {
    expect(a.size()==b.size() && !a.empty(),"Invalid comparison");
    Error e;
    for (size_t i=0; i<a.size(); ++i) for (int c=0; c<3; ++c) {
        double d = double(a[i][c])-b[i][c];
        e.rmse[c] += d*d;
    }
    double mse = std::accumulate(e.rmse.begin(),e.rmse.end(),0.0)/(3*a.size());
    for (auto& v : e.rmse) v = std::sqrt(v/a.size());
    e.psnr = -10*std::log10(std::max(mse,1e-20));
    return e;
}

void test_more_mob(Runner& gpu) {
    // Foreground wins when two distinct source pixels target the same pixel.
    const Extent s{31,19};
    const auto n = s.pixels();
    const int i = 10*int(s.width)+14;
    Image color(n,{0.25f,0.25f,0.25f,1}), guides(n,{0,0,0,20});
    auto frame = [&] { return Frame{s,gpu.upload(color),gpu.upload(guides)}; };
    MobOptions opt;
    opt.upscale = false;
    opt.acceleration = false;
    MobFGSR mob;
    auto target = make_buffer(s);
    (void)mob.push(gpu.cmds,frame(),opt);
    guides[i+3] = {6,0,0,2};
    (void)mob.push(gpu.cmds,frame(),opt);
    mob.generate(gpu.cmds,Prediction::Interpolate,0.5f,target);
    auto owner = gpu.read<uint32_t>(mob.winning_sources());
    expect(owner[i]==uint32_t(i+3),"Foreground did not win atomic Z test");
    expect(owner[i+3]==UINT32_MAX,"Hole lost invalid marker");

    // Native P must remove the current subpixel offset just as native B does.
    // A linear ramp has an analytic answer with the bilinear test kernel.
    opt.filter = Filter::Bilinear;
    for (uint32_t j=0; j<n; ++j) {
        color[j][0] = (float(j%s.width)+0.25f)/s.width;
        guides[j] = {0,0,pack_jitter(.25f,0),20};
    }
    (void)mob.push(gpu.cmds,frame(),opt,true);
    (void)mob.push(gpu.cmds,frame(),opt);
    for (auto mode : {Prediction::Interpolate,Prediction::Extrapolate}) {
        mob.generate(gpu.cmds,mode,.5f,target);
        const float measured = gpu.read(target)[i][0];
        const float expected = 14.f/s.width;
        std::cout << "Native jitter " << (mode==Prediction::Interpolate ? 'B':'P')
                  << " observed " << measured << " expected " << expected << std::endl;
        expect(std::abs(measured-expected)<.00002f,"Native jitter mismatch");
    }
    opt.filter = Filter::Learned;

    // Bright disk two texels to the left, outside the bilinear footprint.
    // Signed 4x4 taps must not produce a dark halo in the adjacent sky.
    color.assign(n,{.25f,.25f,.25f,1});
    color[i-2]={12000.f,12000.f,12000.f,1};
    guides.assign(n,{1,0,0,0});
    (void)mob.push(gpu.cmds,frame(),opt,true);
    (void)mob.push(gpu.cmds,frame(),opt);
    mob.generate(gpu.cmds,Prediction::Extrapolate,.5f,target);
    expect(std::abs(gpu.read(target)[i][1]-.25f)<1e-5f,"Solar disk introduced a ringing artifact");

    // Eq. 1, all five cases plus non-halfway times.
    auto uniform = [&](float val, float distance) {
        color.assign(n,{val,val,val,1});
        guides.assign(n,{0,0,0,distance});
        return frame();
    };
    auto sample = [&](float alpha,float expected) {
        mob.generate(gpu.cmds,Prediction::Interpolate,alpha,target);
        expect(std::abs(gpu.read(target)[i][0]-expected)<0.0001f,"Eq. 1 selection mismatch");
    };
    (void)mob.push(gpu.cmds,uniform(0.2f,20),opt,true);
    (void)mob.push(gpu.cmds,uniform(0.3f,20),opt);
    sample(0.5f,0.2f); sample(0.8f,0.3f);
    (void)mob.push(gpu.cmds,uniform(0.9f,20),opt);
    sample(0.25f,0.45f);
    (void)mob.push(gpu.cmds,uniform(0.6f,2),opt);
    sample(0.75f,0.9f);
    (void)mob.push(gpu.cmds,uniform(0.1f,20),opt);
    sample(0.25f,0.1f);
    // A generated image must not contaminate the next I-frame.
    opt.upscale = true;
    auto target2 = make_buffer(s.scaled(2));
    (void)mob.push(gpu.cmds,uniform(0.6f,8),opt);
    auto sr = mob.push(gpu.cmds,uniform(0.3f,2),opt);
    expect(std::abs(gpu.read(sr)[i][0]-0.3f)<1e-5f,"Disocclusion rejected incorrectly");
    mob.generate(gpu.cmds,Prediction::Interpolate,0.5f,target2);
    auto isr = gpu.read(target2)[i][0];
    expect(std::abs(isr-0.6f)<1e-5f,"ISR sampled wrong I-frame");
    mob.generate(gpu.cmds,Prediction::Extrapolate,0.5f,target2);
    auto esr = gpu.read(target2)[i][0];
    expect(std::abs(esr-0.3f)<1e-5f,"ESR sampled wrong I-frame");
    sr = mob.push(gpu.cmds,uniform(0.3f,2),opt);
    expect(std::abs(gpu.read(sr)[i][0]-0.3f)<1e-5f,"History contaminated by B/P output");
    (void)mob.push(gpu.cmds,uniform(0.9f,2),opt);
    sr = mob.push(gpu.cmds,uniform(0.2f,2),opt);
    expect(std::abs(gpu.read(sr)[i][0]-0.2f)<1e-5f,"History AABB clipping failed");
    opt.literal_eq2 = true;
    (void)mob.push(gpu.cmds,uniform(0.5f,2),opt);
    sr = mob.push(gpu.cmds,uniform(0.5f,2),opt);
    float literal = gpu.read(sr)[10*s.width*2+10][0];
    float meanDistance = (std::sqrt(0.125f)+2*std::sqrt(0.625f))/3;
    expect(std::abs(literal-0.5f*(1-opt.a*opt.b*meanDistance))<1e-5f,"Eq. 2 mismatch");
    std::cout << "Literal Eq. 2 on 0.5 flat input " << literal << "; normalized 0.5\n";
    bool rejected = false;
    try { mob.generate(gpu.cmds,Prediction::Extrapolate,1.f,target2); }
    catch (const std::invalid_argument&) { rejected=true; }
    expect(rejected,"Invalid alpha not rejected");
    expect(parse_settings("mobile","isr","literal").render_divisor(960,540)==2 &&
           parse_settings("pc","esr","").render_divisor(961,540)==1,"Invalid viewport scale");
}


void test_atmosphere(Runner& gpu) {
    Atmosphere atm;
    AtmosphereParameters p;
    SkyView v;
    v.sun_disk = false;
    Extent size{113,63};
    auto out = make_buffer(size);
    Frame frame{size,gpu.upload(Image(size.pixels(),{0.15f,0.22f,0.3f,1})),
                gpu.upload(Image(size.pixels(),{0,0,0,6500}))};
    atm.record(gpu.cmds,p,v,size,out,&frame);
    auto aerial = gpu.read(out);
    auto t = gpu.read(atm.tables().transmittance);
    for (int ch=0; ch<3; ++ch) {
        double tau = p.rayleigh[ch]*8.0*(1-std::exp(-100.0/8)) +
                     (p.mie+p.mie_absorption)*1.2*(1-std::exp(-100.0/1.2)) + p.ozone[ch]*15;
        expect(std::abs(t[0][ch]-std::exp(-tau))<0.0025,"Beer-Lambert vertical column mismatch");
    }
    auto voxels = gpu.read(atm.tables().aerial_perspective);
    expect(voxels.size()==32*32*32,"Wrong AP volume dimensions");
    for (size_t i=0; i<voxels.size(); ++i) {
        expect(voxels[i][3]>=0 && voxels[i][3]<=1.00001f,"Invalid atmospheric alpha");
        if (i>=1024) expect(voxels[i][3]<=voxels[i-1024][3]+0.001f,"Transmission increased along ray");
    }
    v.forward = {0.1f,0.15f,1};
    atm.record(gpu.cmds,p,v,size,out,&frame);
    expect(gpu.cmds.size()==2,"Camera motion should only update AP and composite");
    gpu.submit();
    v.mobile = true;
    atm.record(gpu.cmds,p,v,size,out,&frame);
    expect(atm.tables().sky_size==Extent{96,50} && atm.tables().slices==16,"Wrong mobile LUTs");
    (void)gpu.read(out);
    p.rayleigh = p.ozone = {0,0,0};
    p.mie = p.mie_absorption = 0;
    atm.record(gpu.cmds,p,v,size,out,&frame);
    auto vacuum = gpu.read(out);
    expect(compare(vacuum,gpu.read(frame.color)).psnr>105,"Vacuum must leave surfaces unchanged");
    v.altitude_km = 16000;
    v.forward = {0,-1,0};
    v.sun = {0,1,0};
    v.mobile = false;
    p = AtmosphereParameters{};
    atm.record(gpu.cmds,p,v,size,out);
    auto space = gpu.read(out);
    expect(space[space.size()/2][2]>0 && space[0][2]==0,"Space intersection failed");
    v = SkyView{};
    v.sun_disk = false;
    v.forward = {0,1,0};
    v.multiple_scattering = false;
    v.ray_march = true;
    atm.record(gpu.cmds,p,v,size,out);
    auto visible = gpu.read(out);
    SunShadow shadow;
    shadow.depth = gpu.upload(Image(1,{0,0,0,0}));
    shadow.size = {1,1};
    shadow.projection[2][3] = 0.5f;
    atm.record(gpu.cmds,p,v,size,out,nullptr,&shadow);
    auto dark = gpu.read(out);
    expect(visible[0][2]>0 && dark[0][2]==0,"Direct visibility was not applied");
    p.anisotropy = 1;
    bool rejected = false;
    try { atm.record(gpu.cmds,p,v,size,out); }
    catch(const std::invalid_argument&) { rejected=true; }
    expect(rejected,"Phase singularity accepted");
    std::cout << "Geometry, vacuum, shadow, orbit and analytic optical depth passed\n";
}


float hash01(int x) {
    uint32_t u = uint32_t(x)*747796405u+2891336453u;
    uint32_t v = ((u >> ((u>>28u)+4u))^u)*277803737u;
    return float((v>>22u)^v)/4294967296.0f;
}
float noise(float x) {
    int cell = int(std::floor(x));
    float u = x-cell;
    return std::lerp(hash01(cell),hash01(cell+1),u*u*(3-2*u));
}

Frame ridge_scene(Runner& gpu, Extent size, const SkyView& v, float surface_scale=1) {
    // A deterministic set of mountain silhouettes, at measured distances.
    // Their unlit albedo is deliberately very dark to isolate the AP signal.
    Image color(size.pixels(),{0,0,0,1}), guide(size.pixels());
    constexpr float km[] = {1.3f,3.7f,7.5f,13.0f,20.0f,29.5f};
    for (uint32_t x=0; x<size.width; ++x) {
        float u = (x+0.5f)/size.width;
        float slope[6];
        float tone[6];
        for (int j=0;j<6;++j) {
            float h = -0.277f + j*0.052f;
            h += (j%2==0 ? 0.10f : -0.10f)*(u-0.5f);
            h += (0.38f-0.024f*j)*std::abs(u-0.55f);
            float seed = 29.38f*j + 0.6f;
            for (int o=0; o<9; ++o) {
                float f = std::exp2(float(o));
                h += 0.13f*std::pow(0.54f,float(o))*(noise(u*3.2f*f+seed)-0.5f);
            }
            slope[j] = h;
            tone[j] = 0.0013f+0.0002f*j+0.00025f*noise(u*5+seed);
        }
        for (uint32_t y=0; y<size.height; ++y) {
            float sy = (1-2*(y+0.5f)/size.height)*v.tan_half_fov_y;
            float sx = (2*u-1)*v.tan_half_fov_y*size.width/size.height;
            float elevation = (v.forward[1]+sy*v.forward[2])/(v.forward[2]-sy*v.forward[1]);
            for (int j=0;j<6;++j) {
                if (elevation>slope[j]) continue;
                uint32_t i = y*size.width+x;
                // Do not put synthetic terrain beneath the opaque planet.
                const float len = std::sqrt(1+sx*sx+sy*sy);
                const float descent = -(v.forward[1]+sy*v.forward[2])/len;
                const float ground = (v.altitude_km-0.01f)/std::max(0.001f,descent);
                guide[i][3]=1000*std::min({km[j]*len,31.95f,ground});
                float c = tone[j]*surface_scale;
                color[i]={c*0.6f,c*0.85f,c,1};
                break;
            }
        }
    }
    return {size,gpu.upload(color),gpu.upload(guide)};
}

// A distant ridge at constant Z, seen by both camera rays and a directional
// light. The orthographic depth map and camera surface use the same function.
Frame shadow_scene(Runner& gpu, Extent size, const SkyView& v, SunShadow& shadow) {
    constexpr float z=13.8f;
    auto crest = [](float x) {
        float height=1.9f+0.74f*std::sin(x*1.55f)+.34f*std::sin(3.6f*x)-1.55f*std::exp(-x*x);
        for (int k=0;k<5;++k) {
            const float f=std::exp2(float(k));
            height+=.58f*(noise(3.f*f*x+3.21f*k)-.5f)/std::sqrt(f);
        }
        return height;
    };
    shadow.size={1024,512};
    const float c=v.sun[2], s=v.sun[1];
    shadow.projection={{{1.f/36,0,0,.5f},{0,c/20,-s/20,.5f},{0,-s/64,-c/64,.5f}}};
    std::vector<float> depth(shadow.size.pixels(),1.f);
    for (unsigned x=0;x<shadow.size.width;++x) {
        float hi=crest(36*((x+.5f)/shadow.size.width-.5f));
        for (unsigned y=0;y<shadow.size.height;++y) {
            float h=(20*((y+.5f)/shadow.size.height-.5f)+s*z)/c;
            if (h<=hi && h>=-v.altitude_km) depth[y*shadow.size.width+x]=.5f-(s*h+c*z)/64;
        }
    }
    shadow.depth=HardwareBuffer::deviceLocal(shadow.size.pixels(),4,HardwareBuffer::Usage::StorageBuffer);
    gpu.cmds.push_back(HardwareBuffer::upload(shadow.size.pixels()*4,depth.data()).copyTo(shadow.depth));
    Image color(size.pixels(),{.0005f,.0008f,.0012f,1}), guide(size.pixels());
    for (unsigned y=0;y<size.height;++y) {
        const float sy=(1-2*(y+.5f)/size.height)*v.tan_half_fov_y;
        const float t=z/(v.forward[2]-v.forward[1]*sy);
        const float h=t*(v.forward[1]+v.forward[2]*sy);
        for (unsigned x=0;x<size.width;++x) {
            float sx=(2*x+1.f-size.width)*v.tan_half_fov_y/size.height;
            if (h>crest(t*sx)) continue;
            float limit=h < -v.altitude_km ? -v.altitude_km/h : 1.f;
            guide[y*size.width+x][3]=1000*limit*t*std::sqrt(1+sx*sx+sy*sy);
        }
    }
    return {size,gpu.upload(color),gpu.upload(guide)};
}

void sky_suite(Runner& gpu, const fs::path& dir, Extent size) {
    fs::create_directories(dir);
    Atmosphere sky;
    auto target = make_buffer(size);
    std::ofstream csv(dir/"sky.csv");
    csv << "view,width,height,red_rmse,green_rmse,blue_rmse\n" << std::setprecision(9);
    auto render = [&](const std::string& name,const AtmosphereParameters& material,SkyView view,
                      float exposure,const Frame* surface=nullptr,bool raw=false) {
        sky.record(gpu.cmds,material,view,size,target,surface);
        auto image = gpu.read(target);
        save(dir/(name+".png"),size,image,exposure);
        if (raw) save_raw(dir/(name+".rgba32f"),image);
        return image;
    };
    AtmosphereParameters p;
    SkyView v;
    v.forward = sun(8,0);
    v.altitude_km = 2.4f;
    v.sun = sun(32,-24);
    v.tan_half_fov_y=std::tan(rad(28));
    auto mountains = ridge_scene(gpu,size,v);
    auto day = render("day",p,v,7,&mountains);
    auto printed = p;
    printed.mie_absorption = .00440f; // literal absorption column, Table 1
    render("day_table1",printed,v,7,&mountains);
    v.mobile = true;
    auto mobile = render("day_mobile",p,v,7,&mountains);
    auto row = [&](std::string name,const Image& a,const Image& b) {
        const auto e = compare(a,b);
        csv << name << ',' << size.width << ',' << size.height;
        for (double x : e.rmse) csv << ',' << x;
        csv << '\n';
    };
    row("mobile_vs_pc_ap",mobile,day);
    v.mobile = false;
    v.multiple_scattering = false;
    render("day_single",p,v,7,&mountains);
    v.multiple_scattering = true;
    v.sun = sun(10,12);
    render("low_sun",p,v,12,&mountains);
    v.sun = sun(1.2f,9);
    render("sunset",p,v,22,&mountains);
    auto dark_mountains = ridge_scene(gpu,size,v,.022f);
    v.sun = sun(-4,10);
    render("twilight",p,v,165,&dark_mountains);
    v.sun = sun(-4,178);
    render("earth_shadow",p,v,225,&dark_mountains);
    {
        SkyView beams = v;
        beams.sun = sun(8,0);
        beams.forward = sun(4,0);
        beams.tan_half_fov_y=.34f;
        beams.ray_march=true;
        beams.march_steps=96;
        AtmosphereParameters haze=p;
        haze.mie=.017f;
        haze.mie_height_km=3.2f;
        SunShadow shadow;
        auto ridge=shadow_scene(gpu,size,beams,shadow);
        auto unshadowed=render("shafts_off",haze,beams,9,&ridge);
        sky.record(gpu.cmds,haze,beams,size,target,&ridge,&shadow);
        auto shadowed=gpu.read(target);
        save(dir/"shafts_on.png",size,shadowed,9);
        double removed=0;
        for (size_t i=0;i<shadowed.size();++i)
            removed+=unshadowed[i][1]-shadowed[i][1];
        expect(removed>size.pixels()*1e-5,"Volume shadows must attenuate direct in-scattering");
    }
    v.sun = sun(20,0);
    v.altitude_km=14500;
    v.forward = {0,-1,0};
    v.tan_half_fov_y=0.39f;
    v.march_steps=160;
    v.sun_disk=false;
    auto blackGround = p;
    blackGround.ground_albedo = 0.0f;
    render("orbit",blackGround,v,13);
    // Additional curvature tests inspired by Fig. 10. These are illustrative
    // parameters, not measured optical properties of the Martian atmosphere.
    auto dust = blackGround;
    dust.ground_km = 3390;
    dust.top_km = 3490;
    dust.rayleigh = {0.011f,0.0048f,0.0019f};
    dust.mie = 0.002f;
    dust.mie_height_km = 9.f;
    dust.ozone = {};
    v.altitude_km=7800;
    render("dust",dust,v,12);
    auto tiny = blackGround;
    tiny.ground_km=100;
    tiny.top_km=140;
    tiny.rayleigh = {0.08f,0.016f,0.12f};
    v.altitude_km=290;
    render("tiny",tiny,v,9);
    // The reference below isolates LUT discretization. It uses the same MS
    // approximation, not a claim of equivalence to full volumetric path tracing.
    // Fig. 9 evaluation setup: black ground and no direct disk.
    p.ground_albedo = 0;
    v = SkyView{};
    v.sun_disk=false;
    v.forward = sun(28,0);
    v.tan_half_fov_y=std::tan(rad(26));
    for (const auto& [name,elevation,exposure] :
            {std::tuple{"clear",34.f,6.f},std::tuple{"evening",1.f,24.f}}) {
        v.sun = sun(elevation,17);
        v.ray_march = false;
        v.multiple_scattering = true;
        auto fast = render(name,p,v,exposure,nullptr,true);
        v.ray_march = true;
        v.march_steps = 192;
        auto reference = render(std::string(name)+"_march",p,v,exposure);
        row(std::string(name)+"_vs_192_steps",fast,reference);
        v.multiple_scattering = false;
        v.ray_march = false;
        auto single = render(std::string(name)+"_single",p,v,exposure,nullptr,true);
        row(std::string(name)+"_single_vs_ms",single,fast);
    }
    auto tables = sky.tables();
    save(dir/"transmittance.png",{256,64},gpu.read(tables.transmittance));
    save(dir/"multiple_scattering.png",{32,32},gpu.read(tables.multiple_scattering),70);
    save(dir/"sky_view.png",tables.sky_size,gpu.read(tables.sky_view),24);
    // Refresh the volume for the same view as the displayed diagnostic.
    v.multiple_scattering=true;
    sky.record(gpu.cmds,p,v,size,target,&mountains);
    save(dir/"aerial_slices.png",{32,32*32},gpu.read(sky.tables().aerial_perspective),30);
    expect(csv.good(),"Sky metrics write failed");
}


// Analytic layered test sequence. Camera motion, an accelerating projectile,
// a rotating rotor and stationary thin foreground edges have exact velocities.
// All reference images are re-evaluated at the requested time at 3x3 samples.
struct Sample {
    Vec3 rgb{};
    float vx{}, vy{}, z{};
};
float fract(float x) { return x-std::floor(x); }
float square(float x) { return x*x; }
Vec3 tint(Vec3 x,float gain) {
    for (float& c : x) c*=gain;
    return x;
}
Sample fixture(float x, float y, float time, int scene, float ball_time, float prior_ball_time) {
    const float speed = scene==1 ? 0.031f : 0.009f;
    float u = x+speed*time;
    Sample s{{0.28f+0.45f*y,0.55f+0.22f*y,0.76f+0.06f*y},-speed,0,24};
    // Repeated colonnade with alternating sunlit and shaded faces.
    if (y>0.13f) {
        float repeat = fract(4.3f*u);
        float local = (repeat-0.5f)*2;
        float arch = square(local)+square(std::min(0.f,(y-0.41f)/0.19f));
        float mortar = std::min(fract((y-0.13f)*22),fract(u*10+std::floor(y*22)*0.5f));
        if (arch>=0.58f && y<0.78f) {
            float shade = (repeat>0.9f ? 0.42f : 1.f)*(mortar<0.024f?0.68f:1.f);
            if (y<0.18f) shade *= y<0.166f ? 0.8f : 0.45f;
            if (std::abs(arch-0.72f)<0.022f) shade*=0.6f;
            s.rgb=tint({0.83f,0.56f,0.34f},shade);
        } else {
            float shade = 0.7f-0.36f*local;
            s.rgb=tint({0.11f,0.21f,0.27f},shade);
            if (y>0.42f && y<0.71f && fract(u*23)<0.086f)
                s.rgb={0.73f,0.48f,0.18f};
        }
    }
    if (y>0.73f) {
        float scale = (y-0.6f)*0.95f;
        float tile = (x-0.89f)/scale+time*0.15f;
        float row = 2.0f/scale;
        int parity = (int(std::floor(tile))+int(std::floor(row)))&1;
        s.rgb = parity ? Vec3{0.46f,0.39f,0.31f} : Vec3{0.23f,0.28f,0.31f};
        if (fract(tile)<0.019f || fract(row)<0.025f) s.rgb=tint(s.rgb,0.55f);
        s.vx=-0.15f*scale;
        s.z=1.6f/scale;
    }
    if (scene==1) {
        // Fast rotor with a known rigid transform and narrow exposed gaps.
        float a = 0.147f*time;
        float dx=x-0.92f,dy=y-0.47f;
        float r=std::sqrt(dx*dx+dy*dy);
        float theta=std::atan2(dy,dx)-a;
        float blade=fract(theta*5/(2*pi)+1.15f-r*0.66f);
        if (r<0.371f && (blade<0.405f || r<0.074f || r>0.354f)) {
            float bands = fract(r*39);
            Vec3 c = (blade<0.08f || bands<0.08f) ? Vec3{0.96f,0.65f,0.08f} : Vec3{0.015f,0.26f,0.31f};
            if (r<0.074f) c = (r<0.036f ? Vec3{0.95f,0.27f,0.06f} : Vec3{0.9f,0.76f,0.46f});
            s.rgb=tint(c,0.78f+0.2f*std::cos(2*pi*blade));
            s.vx=dx-(0.989215f*dx+0.146471f*dy);
            s.vy=dy-(-0.146471f*dx+0.989215f*dy);
            s.z=3.5f;
        }
    } else {
        for (int j=0;j<3;++j) {
            auto position = [&](float t) {
                if (j==0) return std::pair{0.43f-0.017f*t,0.51f-0.014f*t};
                if (j==1) return std::pair{1.46f-0.06f*t,0.63f+0.008f*t};
                return std::pair{0.91f+0.082f*t+0.004f*t*t,0.395f-0.058f*t+0.021f*t*t};
            };
            auto [cx,cy] = position(ball_time);
            auto [px,py] = position(prior_ball_time);
            float radius = j==0 ? 0.107f : j==1 ? 0.149f : 0.213f;
            float nx = (x-cx)/radius, ny = (cy-y)/radius;
            float r2 = nx*nx+ny*ny;
            if (r2>=1) continue;
            float nz = std::sqrt(1-r2);
            float ndl = saturate(-0.51f*nx+0.72f*ny+0.47f*nz);
            float specular = 0.75f*std::pow(saturate(-0.29f*nx+0.43f*ny+0.855f*nz),88.f);
            float band = std::abs(0.66f*nx+0.70f*ny+0.27f*nz);
            Vec3 base = j==0 ? Vec3{0.95f,0.46f,0.055f} :
                        j==1 ? Vec3{0.024f,0.44f,0.46f} : Vec3{0.91f,0.087f,0.026f};
            if (band<0.135f || (band>0.19f && band<0.215f)) base={0.97f,0.89f,0.68f};
            if (band>0.65f && fract(40*band)<0.22f) base = tint(base,0.42f);
            for (int c=0;c<3;c++) {
                s.rgb[c]=saturate(base[c]*(0.16f+0.82f*ndl)+specular+0.12f*std::pow(1-nz,3.f));
            }
            s.vx=cx-px; s.vy=cy-py; s.z=5.5f-1.3f*j-0.35f*nz;
        }
    }
    if (scene==2 || scene==3) {
        // Occluder and illumination transition that is not explained by motion.
        float q = x+time*0.031f;
        if ((fract(q*7)<0.041f && y>0.1f) || (y>0.685f && y<0.701f)) {
            s={{0.038f,0.058f,0.088f},-0.031f,0,1.1f};
        }
        // Use a gentle lighting change for the playable clip. The benchmark
        // retains the much larger brightness discontinuity to test Eq. 1.
        s.rgb=tint(s.rgb,scene==3 ? .82f+.17f*std::sin(.24f*time) : 0.5f+0.45f*std::sin(time*1.4f));
    }
    return s;
}

struct Raster { Image color, guides; };
Raster render_fixture(Extent size, float time, int scene, int spp, float jx=0, float jy=0,
                      bool continuous=false) {
    Raster result{Image(size.pixels()),Image(spp==1?size.pixels():0u)};
    // Bound the trajectory in long sequences. Derive displacement by
    // subtracting the two actual poses, including at direction reversals.
    auto pose = [=](float t) { return continuous ? 1.f+3.3f*std::sin(.28f*t) : t; };
    const float now = pose(time), prior = pose(time-1);
    auto rows = [&](uint32_t begin,uint32_t end) {
        for (uint32_t y=begin; y<end; ++y) for (uint32_t x=0; x<size.width; ++x) {
            const auto i = size.width*y+x;
            Vec4 rgb{0,0,0,1};
            for (int sy=0; sy<spp; ++sy) for (int sx=0; sx<spp; ++sx) {
                auto sample = fixture((x+jx+(sx+0.5f)/spp)/size.height,(y+jy+(sy+0.5f)/spp)/size.height,
                                      time,scene,now,prior);
                for (int c=0; c<3; ++c) rgb[c]+=sample.rgb[c]/(spp*spp);
                if (spp==1) result.guides[i]={sample.vx*size.height,sample.vy*size.height,pack_jitter(jx,jy),sample.z};
            }
            result.color[i]=rgb;
        }
    };
    if (size.height>128) {
        const auto part = size.height/4;
        std::jthread a(rows,0u,part), b(rows,part,part*2), c(rows,part*2,part*3);
        rows(part*3,size.height);
    } else rows(0,size.height);
    return result;
}

void mob_suite(Runner& gpu,const fs::path& dir,Extent size) {
    fs::create_directories(dir);
    std::ofstream csv(dir/"linear_metrics.csv");
    csv << "scene,mode,psnr_rgb_db,red_rmse,green_rmse,blue_rmse,ssim_y\n";
    const Extent lr{size.width/2,size.height/2};
    const char* scenes[]{"arcade","rotor","railings"};
    for (int scene=0;scene<3;++scene) {
        const fs::path sub = dir/scenes[scene];
        fs::create_directories(sub);
        auto truth = [&](float time,const std::string& mode) {
            auto ref = render_fixture(size,time,scene,3).color;
            save(sub/("ref_"+mode+".png"),size,ref);
            return ref;
        };
        const auto B = truth(0.5f,"B");
        const auto I = truth(1.f,"I");
        const auto P = truth(1.5f,"P");
        auto evaluate = [&](const std::string& name,const Image& pixels,const Image& reference) {
            auto e = compare(pixels,reference);
            csv << scenes[scene] << ',' << name << ',' << e.psnr;
            for (auto c : e.rmse) csv << ',' << c;
            csv << ',' << evaluation::ssim(size,pixels,reference) << '\n';
            save(sub/(name+".png"),size,pixels);
        };
        std::array<Frame,6> inputs;
        Frame native[2];
        auto upload = [&](Extent extent,int n,float jx,float jy) {
            auto raster = render_fixture(extent,float(n),scene,1,jx,jy);
            return Frame{extent,gpu.upload(raster.color),gpu.upload(raster.guides)};
        };
        for (int i=0; i<6; ++i) {
            float x = (i&1) ? 0.25f : -0.25f;
            float y = ((i^(i>>1))&1) ? -0.25f : 0.25f;
            inputs[i]=upload(lr,i-4,x,y);
        }
        native[0]=upload(size,0,0,0);
        native[1]=upload(size,1,0,0);
        auto out = make_buffer(size);
        save(sub/"input_0.png",size,gpu.read(native[0].color));
        save(sub/"input_1.png",size,gpu.read(native[1].color));
        save(sub/"lr_1.png",lr,gpu.read(inputs[5].color));
        MobFGSR mob;
        MobOptions opt;
        opt.upscale=false;
        auto generate = [&](Prediction prediction,const char* mode,const Image& reference) {
            expect(mob.generate(gpu.cmds,prediction,0.5f,out),"No history during comparison");
            evaluate(mode,gpu.read(out),reference);
        };
        for (bool quadratic : {false,true}) {
            opt.acceleration=quadratic;
            (void)mob.push(gpu.cmds,native[0],opt,true);
            (void)mob.push(gpu.cmds,native[1],opt);
            generate(Prediction::Interpolate,quadratic?"I":"I_uniform",B);
            if (quadratic) {
                auto motion=gpu.read(mob.motion_pairs());
                auto winner=gpu.read<uint32_t>(mob.winning_sources());
                Image raw(motion.size());
                for (size_t k=0; k<motion.size(); ++k) {
                    auto v=motion[k];
                    float limit = 0.16f*size.height;
                    motion[k]={saturate(0.35f+v[0]/limit),saturate(0.35f-v[1]/limit),0.67f,1};
                    raw[k] = winner[k]==UINT32_MAX ? Vec4{0.02f,0.02f,0.03f,1} : motion[k];
                }
                save(sub/"coverage.png",size,raw);
                save(sub/"motion.png",size,motion);
            }
            generate(Prediction::Extrapolate,quadratic?"E":"E_uniform",P);
        }
        opt.upscale=true;
        for (int variant=0; variant<4; ++variant) {
            opt.filter=variant==0 ? Filter::Bilinear : variant==1 ? Filter::Bicubic : Filter::Learned;
            opt.literal_eq2=variant==2;
            const char* label[]{"SR_bilinear","SR_cubic","SR_literal","SR"};
            HardwareBuffer sr;
            for (int n=0; n<6; ++n) sr = mob.push(gpu.cmds,inputs[n],opt,n==0);
            evaluate(label[variant],gpu.read(sr),I);
        }
        generate(Prediction::Interpolate,"ISR",B);
        generate(Prediction::Extrapolate,"ESR",P);
        std::cout << scenes[scene] << " finished\n" << std::flush;
    }
    expect(csv.good(),"Cannot write metrics");
}

void sequence(Runner& gpu,const fs::path& input,const fs::path& output,Extent size,
              int count,bool upscale,float alpha) {
    expect(count>=2 && alpha>0 && alpha<1,"Expected at least 2 real frames and alpha in (0,1)");
    fs::create_directories(output);
    MobFGSR mob;
    MobOptions opts;
    opts.upscale=upscale;
    auto outSize=size.scaled(upscale ? 2u:1u);
    auto dst=make_buffer(outSize);
    for (int n=0;n<count;++n) {
        std::ostringstream index;
        index << std::setw(5) << std::setfill('0') << n;
        auto read = [&](std::string ext) { return gpu.upload(load_raw(input/(index.str()+ext),size)); };
        auto guide=load_raw(input/(index.str()+".guide.f32"),size);
        for (const auto& g:guide)
            expect(g[2]>=0 && g[2]<=4194304 && std::floor(g[2])==g[2] && g[3]>=0,
                   "Invalid packed jitter or negative guide distance");
        Frame frame{size,read(".color.f32"),gpu.upload(guide)};
        auto real=mob.push(gpu.cmds,frame,opts,false,n!=0);
        auto export_result = [&](const char* label,const HardwareBuffer& b) {
            auto data=gpu.read(b);
            auto base=index.str()+"_"+label;
            save_raw(output/(base+".rgba32f"),data);
            save(output/(base+".png"),outSize,data);
        };
        export_result(upscale?"SR":"real",real);
        if (!n) continue;
        mob.generate(gpu.cmds,Prediction::Interpolate,alpha,dst);
        export_result(upscale?"ISR":"I",dst);
        mob.generate(gpu.cmds,Prediction::Extrapolate,alpha,dst);
        export_result(upscale?"ESR":"E",dst);
    }
}

// Score disjoint sets of valid SSIM windows with ten overlapping input rows.
double banded_ssim(Extent size, const Image& image, const Image& reference) {
    constexpr int bands = 4;
    std::array<double,bands> scores{};
    std::array<std::jthread,bands> threads;
    for (unsigned i=0;i<bands;++i) {
        threads[i]=std::jthread([&,i] {
            const uint32_t y=(size.height-10)*i/bands;
            const uint32_t n=(size.height-10)*(i+1)/bands-y;
            const Extent band{size.width,n+10};
            auto slice = [&](const Image& src) {
                return std::span<const Vec4>(src).subspan(y*size.width,band.pixels());
            };
            scores[i] = n*evaluation::ssim(band,slice(image),slice(reference));
        });
    }
    for (auto& t:threads) t.join();
    return std::accumulate(scores.begin(),scores.end(),0.)/(size.height-10);
}

// Eight or 150 times per scene after three warm-up frames. The B reference
// for each step is the preceding P reference, but never an input to the GPU.
void evaluate_sequences(Runner& gpu,const fs::path& dir,bool continuous=false,int count=8) {
    expect(count>1 && count<=1000,"Expected 2 to 1000 evaluation frames");
    fs::create_directories(dir);
    std::ofstream csv(dir/(continuous?"long_metrics.csv":"sequence_metrics.csv"));
    csv << "scene,mode,i1_frame,target_time,width,height,psnr_rgb_db,ssim_y";
    if (continuous) csv << ",temporal_mae_rgb";
    csv << '\n' << std::setprecision(9);
    const char* scenes[]{"arcade","rotor","railings"};
    for (int scene=0; scene<3; ++scene) for (bool upscale : {false,true}) {
        const Extent input = upscale ? Extent{960,540} : continuous ? Extent{1920,1080} : Extent{1280,720};
        const Extent target = input.scaled(upscale ? 2u:1u);
        auto out = make_buffer(target);
        MobFGSR primary, baseline;
        MobOptions opt;
        opt.upscale = upscale;
        auto base = opt;
        if (upscale) base.filter = Filter::Bilinear;
        else base.acceleration = false;
        Image previous;
        std::map<std::string,Image> previous_error;
        auto reference = [&](float t) { return render_fixture(target,t,scene,3,0,0,continuous).color; };
        for (int i=-4; i<count-1; ++i) {
            int phase = i+4;
            float x = upscale ? ((phase&1) ? 0.25f:-0.25f):0;
            float y = upscale ? (((phase^(phase>>1))&1) ? -0.25f:0.25f):0;
            auto raster = render_fixture(input,float(i),scene,1,x,y,continuous);
            Frame f{input,gpu.upload(raster.color),gpu.upload(raster.guides)};
            auto real = primary.push(gpu.cmds,f,opt,i==-4,i!=-4);
            auto other = baseline.push(gpu.cmds,f,base,i==-4,i!=-4);
            if (i<-1) { gpu.submit(); continue; }

            auto metric = [&](const char* mode,const Image& ref,float time,const HardwareBuffer& buffer) {
                const auto pixels = gpu.read(buffer);
                const double psnr = compare(pixels,ref).psnr;
                const double ssim = banded_ssim(target,pixels,ref);
                csv << scenes[scene] << ',' << mode << ',' << i << ',' << time << ',' << target.width
                    << ',' << target.height << ',' << psnr << ',' << ssim;
                if (continuous) {
                    // |(P_t-P_{t-1}) - (R_t-R_{t-1})| at fixed screen
                    // coordinates, per method. The first row has no pair.
                    auto& error = previous_error[mode];
                    bool first = error.empty();
                    if (first) error.resize(ref.size());
                    double delta=0;
                    for (size_t k=0;k<ref.size();++k) for (int c=0;c<3;++c) {
                        float e=pixels[k][c]-ref[k][c];
                        delta+=std::abs(e-error[k][c]);
                        error[k][c]=e;
                    }
                    csv << ',';
                    if (!first) csv << delta/(3*ref.size());
                }
                csv << '\n';
            };
            if (upscale) {
                auto truth = reference(float(i));
                metric("SR",truth,float(i),real);
                metric("SR_bilinear",truth,float(i),other);
            }
            if (previous.empty()) previous = reference(i-.5f);
            for (bool future : {false,true}) {
                float time = i+(future?.5f:-.5f);
                if (future) previous = reference(time);
                auto mode = future ? Prediction::Extrapolate : Prediction::Interpolate;
                expect(primary.generate(gpu.cmds,mode,.5f,out),"Expected two inputs");
                metric(upscale ? (future?"ESR":"ISR") : (future?"E":"I"),previous,time,out);
                if (!upscale) {
                    expect(baseline.generate(gpu.cmds,mode,.5f,out),"Expected two baseline inputs");
                    metric(future?"E_uniform":"I_uniform",previous,time,out);
                }
            }
            csv.flush();
            expect(csv.good(),"Sequence metrics write failed");
            std::cout << scenes[scene] << (upscale?" SR ":" FG ") << target.height << "p  "
                      << i+2 << '/' << count << '\n' << std::flush;
        }
    }
}


// Export uncompressed frames to a temporary directory. The companion
// video.py encodes them only after all GPU work is finished. No optical-flow
// interpolation or retiming is applied by the video codec.
void film(Runner& gpu, const fs::path& dir) {
    fs::create_directories(dir);
    auto write = [](std::ofstream& stream,const std::vector<unsigned char>& bytes) {
        stream.write(reinterpret_cast<const char*>(bytes.data()),std::streamsize(bytes.size()));
        expect(stream.good(),"Raw video frame write failed");
    };
    {
        constexpr Extent size{1280,720};
        auto output=make_buffer(size);
        Atmosphere sky;
        SkyView v;
        v.altitude_km=2.4f;
        v.tan_half_fov_y=std::tan(rad(28));
        v.forward=sun(8,0);
        auto landscape=ridge_scene(gpu,size,v,.022f);
        std::ofstream video(dir/"sky.rgb",std::ios::binary);
        for (int i=0;i<240;++i) {
            const float t=float(i)/239;
            float elevation=-5.5f+37.5f*square(1-t);
            v.sun=sun(elevation,-25.f+42.f*t);
            const float exposure=7.f+11.f*std::exp(-std::max(0.f,elevation)/10.f)
                                +215.f/(1.f+std::exp(1.08f*(elevation+3.8f)));
            sky.record(gpu.cmds,{},v,size,output,&landscape);
            write(video,display_rgb(size,gpu.read(output),exposure));
        }
        std::cout << "Rendered 240 sky frames\n" << std::flush;
    }
    for (int scene=0;scene<3;++scene) {
        const bool upscale=scene!=2;
        const bool predict=scene==1;
        const Extent target{960,540};
        const Extent size=upscale ? Extent{480,270} : target;
        std::ofstream left(dir/("input"+std::to_string(scene)+".rgb"),std::ios::binary);
        std::ofstream right(dir/("output"+std::to_string(scene)+".rgb"),std::ios::binary);
        MobFGSR mob;
        MobOptions opt;
        opt.upscale=upscale;
        auto output=make_buffer(target);
        std::vector<unsigned char> prior;
        for (int i=-4;i<60;++i) {
            int phase=i+4;
            float x=upscale ? ((phase&1)?.25f:-.25f):0;
            float y=upscale ? (((phase^(phase>>1))&1)?-.25f:.25f):0;
            auto raster=render_fixture(size,float(i),scene==2?3:scene,1,x,y,true);
            Frame f{size,gpu.upload(raster.color),gpu.upload(raster.guides)};
            auto real=mob.push(gpu.cmds,f,opt,i==-4,i!=-4);
            if (i<-1) { gpu.submit(); continue; }
            // Left panel holds the most recent real sample until the next
            // input. At t-0.5 the left image must therefore be the prior one.
            auto input=display_rgb(size,raster.color);
            if (i<0) { prior=std::move(input); gpu.submit(); continue; }
            auto kind=predict?Prediction::Extrapolate:Prediction::Interpolate;
            expect(mob.generate(gpu.cmds,kind,.5f,output),"Film history lost");
            auto generated=display_rgb(target,gpu.read(output));
            auto current=display_rgb(target,gpu.read(real));
            write(left,predict?input:prior);
            write(left,input);
            write(right,predict?current:generated);
            write(right,predict?generated:current);
            prior=std::move(input);
        }
        std::cout << "Rendered motion pair " << scene+1 << "/3\n" << std::flush;
    }
}

void benchmark(Runner& gpu,const fs::path& output) {
    fs::create_directories(output);
    std::ofstream file(output/"gpu_timings.csv");
    file << "pass,render_width,render_height,output_width,output_height,samples,median_ms,p95_ms\n";
    constexpr uint32_t reps = 25;
    HardwareExecutor::TimestampPool pool(2);
    expect(pool.supported(),"This device does not provide GPU timestamps");
    std::ofstream detail(output/"gpu_stages.csv");
    detail << "mode,stage,samples,median_ms,p95_ms\n";
    // Record markers within one dispatch sequence. A separate pass keeps
    // instrumentation overhead out of the end-to-end measurements below.
    using Labels=std::array<const char*,6>;
    HardwareExecutor::TimestampPool stages(7);
    auto breakdown=[&](const char* mode,const Labels& labels,auto&& record) {
        std::array<std::array<double,reps>,6> samples{};
        for (int r=-4;r<int(reps);++r) {
            Commands commands;
            record(commands);
            expect(commands.size()==labels.size(),"Update stage definitions after changing the command list");
            gpu.cmds.push_back(stages.write(0));
            for (unsigned i=0;i<commands.size();++i) {
                gpu.cmds.push_back(std::move(commands[i]));
                gpu.cmds.push_back(stages.write(i+1));
            }
            gpu.submit();
            std::array<uint64_t,7> ticks{};
            expect(stages.read(ticks),"GPU stage timestamps unavailable");
            if (r>=0) for (unsigned k=0;k<samples.size();++k)
                samples[k][r] = ((ticks[k+1]-ticks[k])&stages.validMask())*stages.periodNs()*1e-6;
        }
        for (unsigned i=0;i<labels.size();++i) {
            auto& times=samples[i];
            std::sort(times.begin(),times.end());
            detail << mode << ',' << labels[i] << ',' << reps << ',' << times[reps/2] << ',' << times[23] << '\n';
        }
    };
    auto measure = [&](const char* label,Extent in,Extent out,auto&& record) {
        for(int k=0;k<4;++k) { record(); gpu.submit(); }
        std::array<double,reps> times;
        for (double& time : times) {
            gpu.cmds.push_back(pool.write(0));
            record();
            gpu.cmds.push_back(pool.write(1));
            gpu.submit();
            std::array<uint64_t,2> ticks{};
            expect(pool.read(ticks),"Timestamp data unavailable");
            time = ((ticks[1]-ticks[0])&pool.validMask())*pool.periodNs()*1e-6;
            expect(time>0 && std::isfinite(time),"Invalid timestamp measurement");
        }
        std::sort(times.begin(),times.end());
        file << label << ',' << in.width << ',' << in.height << ',' << out.width << ',' << out.height
             << ',' << reps << ',' << times[reps/2] << ',' << times[23] << '\n';
        std::cout << label << "  " << times[reps/2] << " ms (GPU median)\n";
    };
    const Extent hd{1280,720}, lr{960,540}, fhd{1920,1080};
    Atmosphere atm;
    SkyView view;
    view.altitude_km=2.4f;
    auto out=make_buffer(hd);
    auto surface=ridge_scene(gpu,hd,view);
    gpu.submit();
    measure("sky_full",hd,hd,[&] { atm.invalidate(); atm.record(gpu.cmds,{},view,hd,out,&surface); });
    measure("sky_cached",hd,hd,[&] { atm.record(gpu.cmds,{},view,hd,out,&surface); });
    const Labels sky_passes={"parameters","transmittance","multi_scattering","sky_view","aerial","composite"};
    auto sky_update=[&](Commands& cmds){ atm.invalidate(); atm.record(cmds,{},view,hd,out,&surface); };
    breakdown("PC",sky_passes,sky_update);
    view.mobile=true;
    measure("sky_mobile_full",hd,hd,[&] { atm.invalidate(); atm.record(gpu.cmds,{},view,hd,out,&surface); });
    breakdown("Mobile",sky_passes,sky_update);
    for(bool upscale : {false,true}) {
        MobFGSR mob;
        MobOptions opt;
        opt.upscale=upscale;
        Extent size=upscale?lr:hd, dst=upscale?fhd:hd;
        auto raster=render_fixture(size,1,0,1);
        Frame f{size,gpu.upload(raster.color),gpu.upload(raster.guides)};
        auto target=make_buffer(dst);
        (void)mob.push(gpu.cmds,f,opt);
        (void)mob.push(gpu.cmds,f,opt);
        gpu.submit();
        auto push = [&] { (void)mob.push(gpu.cmds,f,opt); };
        measure(upscale?"SR_with_snapshot":"snapshot",size,dst,push);
        measure(upscale?"ISR":"I",size,dst,[&]{ mob.generate(gpu.cmds,Prediction::Interpolate,0.5f,target); });
        measure(upscale?"ESR":"E",size,dst,[&]{ mob.generate(gpu.cmds,Prediction::Extrapolate,0.5f,target); });
        if (upscale) {
            measure("SR_plus_ISR",size,dst,[&]{ push(); mob.generate(gpu.cmds,Prediction::Interpolate,0.5f,target); });
            measure("SR_plus_ESR",size,dst,[&]{ push(); mob.generate(gpu.cmds,Prediction::Extrapolate,0.5f,target); });
        }
        const Labels fg={"clear_z","clear_owner","depth","owner","refine","warp"};
        breakdown(upscale?"ISR":"I",fg,[&](Commands& c){ mob.generate(c,Prediction::Interpolate,.5f,target); });
        breakdown(upscale?"ESR":"E",fg,[&](Commands& c){ mob.generate(c,Prediction::Extrapolate,.5f,target); });
    }
    expect(file.good() && detail.good(),"Cannot write GPU timing data");
}



} // namespace

int main(int argc, char** argv) try {
    const std::string_view action = argc>1 ? argv[1] : "--demo";
    if (action=="--help") {
        std::cout << "corona_paper_demo [--test | --sky DIR | --mob DIR | --benchmark DIR | --evaluate DIR | --demo DIR]\n"
                     "corona_paper_demo --long DIR [frames=150]\n"
                     "corona_paper_demo --film RAW_RGB_DIRECTORY\n"
                     "corona_paper_demo --sequence INPUT OUTPUT WIDTH HEIGHT COUNT SCALE ALPHA\n";
        return 0;
    }
    Runner gpu;
    if (action=="--sequence") {
        expect(argc==9,"Expected INPUT OUTPUT WIDTH HEIGHT COUNT SCALE ALPHA");
        int scale = std::stoi(argv[7]);
        expect(scale==1 || scale==2,"Scale must be 1 or 2");
        sequence(gpu,argv[2],argv[3],{uint32_t(std::stoul(argv[4])),uint32_t(std::stoul(argv[5]))},
                 std::stoi(argv[6]),scale==2,std::stof(argv[8]));
        return 0;
    }
    const fs::path dir = argc>2 ? argv[2] : "paper-results";
    if (action=="--film") {
        film(gpu,dir);
        return 0;
    }
    if (action=="--long") {
        evaluate_sequences(gpu,dir/"mob",true,argc>3?std::stoi(argv[3]):150);
        return 0;
    }
    if (action=="--test" || action=="--demo") {
        test_sky(gpu);
        test_mob(gpu);
        test_more_mob(gpu);
        test_atmosphere(gpu);
        if (action=="--test") return 0;
    } else if (action!="--mob" && action!="--sky" && action!="--benchmark" && action!="--evaluate") {
        throw std::invalid_argument("Unknown action. See --help.");
    }
    if (action=="--sky" || action=="--demo") sky_suite(gpu,dir/"sky",{1280,720});
    if (action=="--mob" || action=="--demo") mob_suite(gpu,dir/"mob",{960,540});
    if (action=="--evaluate") evaluate_sequences(gpu,dir/"mob");
    if (action=="--benchmark") benchmark(gpu,dir);
    std::cout << "Wrote " << fs::absolute(dir) << '\n';
    return 0;
} catch (const std::exception& e) {
    std::cerr << "paper_rendering: " << e.what() << '\n';
    return 1;
}
