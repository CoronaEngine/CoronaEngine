// End-to-end sample. Only the public scene SDK constructs the actors, camera
// and capture request. No direct access to the renderer or test fixtures.
#include <CoronaEngine.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numbers>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using namespace Corona::Sdk;
namespace {
using V = std::array<float,3>;
constexpr float pi = std::numbers::pi_v<float>;
constexpr unsigned frame_count = 8;
constexpr unsigned width = 1920, height = 1080;

void require(bool ok,const std::string& error) {
    if (!ok) throw std::runtime_error(error);
}
void checked(Status status,const char* what) {
    if (status!=Status::Ok) throw std::runtime_error(std::string(what)+" failed ("+to_string(status)+")");
}
template<class T> T take(Result<T> result,const char* what) {
    if (!result) checked(result.status(),what);
    return std::move(result).value();
}

// OBJ with smooth normals. Use one geometry per material and share an actor's
// allocation across all the repeated columns in that geometry.
struct Mesh {
    std::ofstream f;
    unsigned count{};
    explicit Mesh(const fs::path& path) : f(path) { require(f.good(),"Cannot create example OBJ"); }
    void point(V p,V normal) {
        f << "v " << p[0] << ' ' << p[1] << ' ' << p[2] << "\nvn "
          << normal[0] << ' ' << normal[1] << ' ' << normal[2] << '\n';
        ++count;
    }
    void triangle(unsigned a,unsigned b,unsigned c) {
        f << "f " << a<<"//"<<a << ' ' << b<<"//"<<b << ' ' << c<<"//"<<c << '\n';
    }
    void box(V p,V h) {
        for (int a=0;a<3;++a) for (int side : {-1,1}) {
            int b=(a+1)%3, c=(a+2)%3;
            unsigned start = count+1;
            V n{};
            n[a]=float(side);
            for (int v : {0,1,3,2}) {
                V q=p;
                q[a]+=side*h[a];
                q[b]+=((v&1)?side:-side)*h[b];
                q[c]+=((v&2)?1:-1)*h[c];
                point(q,n);
            }
            triangle(start,start+1,start+2);
            triangle(start+2,start+3,start);
        }
    }
    void ridges() {
        // Five physical ridgelines. Position the crests in metres so the
        // aerial perspective pass sees the full range of camera distances.
        constexpr float distance[] = {850.f, 2700.f, 6100.f, 12700.f, 22000.f};
        constexpr int columns = 480;
        for (int layer=0;layer<5;++layer) {
            const float z = distance[layer];
            const float phase = .94f+2.38f*layer;
            for (int i=0;i<=columns;++i) {
                const float u=1.8f*(float(i)/columns-.5f);
                float h=.002f+.025f*layer+.04f*std::abs(u);
                h+=.026f*std::sin(8.4f*u+phase)+.013f*std::cos(19.3f*u+3*phase);
                for (int n=0;n<6;++n) {
                    const float f=std::exp2(float(n));
                    h+=.009f*std::sin((35.f*f+7.f)*u+(2.f*n+1.f)*phase)*std::pow(.59f,float(n));
                }
                const float y=z*std::max(h,.004f);
                point({u*z,-4.f,z*.77f},{0,.66f,-.75127f});
                point({u*z,y,z},{0,.66f,-.75127f});
                if (i) {
                    triangle(count-3,count-2,count-1);
                    triangle(count-1,count-2,count);
                }
            }
        }
        box({0,-.40f,500},{800,.18f,493});
    }
    void orb(bool ring) {
        const int cols=ring?72:48, rows=ring?10:24;
        auto tilt = [](V a) {
            float x=.80f*a[0]+.60f*a[2], z=-.60f*a[0]+.80f*a[2];
            return V{x,.96f*a[1]-.28f*z,.28f*a[1]+.96f*z};
        };
        for (int j=0;j<=rows;++j) for (int i=0;i<=cols;++i) {
            float u=2*pi*i/cols, v=ring?2*pi*j/rows:pi*(.5f-float(j)/rows);
            V n{std::cos(v)*std::cos(u),std::sin(v),std::cos(v)*std::sin(u)};
            V p=n;
            if (ring) {
                n=tilt({n[0],n[2],n[1]});
                p=tilt({1.53f*std::cos(u),1.53f*std::sin(u),0});
                for (int k=0;k<3;++k) p[k]+=.052f*n[k];
            }
            p[1]+=1.78f;
            point(p,n);
            if (i && j) {
                unsigned d=count, c=d-1, b=d-cols-1, a=b-1;
                if (ring || j>1) triangle(a,b,c);
                if (ring || j<rows) triangle(c,b,d);
            }
        }
    }
};
std::string utf8(const fs::path& p) {
    const auto s = p.u8string();
    return {reinterpret_cast<const char*>(s.data()),s.size()};
}
void pose_schedule(const fs::path& dir) {
    auto path = dir/"poses.csv";
    std::ofstream f(path);
    f << "frame,pos_x,pos_y,pos_z,forward_x,forward_y,forward_z,up_x,up_y,up_z\n";
    for (unsigned n=0; n<frame_count; ++n) {
        float x=.28f*(float(n)/(frame_count-1)-.5f);
        f << n << ',' << x << ",1.8,-6.6,0,0.028,1,0,1,0\n";
    }
    f.close();
    require(f.good(),"Could not save camera schedule");
#ifdef _WIN32
    require(_putenv_s("CORONA_PAPER_CAMERA_SEQUENCE",utf8(path).c_str())==0,"Camera schedule unavailable");
#else
    require(setenv("CORONA_PAPER_CAMERA_SEQUENCE",utf8(path).c_str(),1)==0,"Camera schedule unavailable");
#endif
}

void render(Engine& engine,const fs::path& dir) {
    auto scene = take(engine.create_scene(),"create_scene");
    EnvironmentDesc sky{};
    corona_environment_desc_default(&sky);
    sky.sun_direction = ktm::fvec3{-.42f,.29f,1};
    sky.sky_intensity = 7.f;
    sky.sun_intensity = 5.f;
    checked(scene.set_environment(sky),"environment");

    std::vector<Actor> objects;
    auto actor = [&](const char* name, V color, float roughness, float metallic, auto geometry) {
        auto obj = dir/(std::string(name)+".obj");
        {
            Mesh mesh(obj);
            geometry(mesh);
            mesh.f.close();
            require(mesh.f.good(),"Example mesh write failed");
        }
        ActorDesc desc{};
        corona_actor_desc_default(&desc);
        desc.name=name;
        desc.transform.position=ktm::fvec3{0,0,0};
        desc.geometry.emplace();
        corona_geometry_desc_default(&*desc.geometry);
        desc.geometry->model=utf8(obj);
        desc.geometry->import_flags=1u; // scene_geometry preserves world scale and origin.
        auto& material=desc.appearance.emplace();
        material.base_color.constant=ktm::fvec3{color[0],color[1],color[2]};
        material.roughness.constant=ktm::fvec3{roughness,roughness,roughness};
        material.metallic.constant=ktm::fvec3{metallic,metallic,metallic};
        objects.push_back(take(scene.create_actor(desc),name));
    };
    actor("pearl",{.075f,.42f,.49f},.22f,.48f,[](Mesh& mesh){mesh.orb(false);});
    actor("bronze",{.96f,.44f,.095f},.25f,.72f,[](Mesh& mesh){mesh.orb(true);});
    actor("stone",{.55f,.42f,.28f},.65f,.02f,[](Mesh& mesh){
        for (int sign : {-1,1}) for (int i=0;i<5;++i) {
            float x=sign*(2.4f+i*1.42f), y=3.25f+.4f*i, z=2.7f+.55f*i;
            mesh.box({x,y*.5f,z},{.22f,y*.5f,.32f});
            mesh.box({x,y,z},{.34f,.11f,.43f});
            mesh.box({x,.21f,z},{.34f,.21f,.43f});
        }
    });
    actor("plinth",{.14f,.17f,.21f},.4f,.13f,[](Mesh& mesh){
        mesh.box({0,-.09f,0},{12,.09f,12});
        mesh.box({0,.09f,0},{1.35f,.09f,1.35f});
        mesh.box({0,.25f,0},{1.03f,.07f,1.03f});
    });
    actor("ridges",{.065f,.098f,.125f},.85f,0.f,[](Mesh& mesh){mesh.ridges();});

    CameraDesc lens{};
    corona_camera_desc_default(&lens);
    lens.view = View{false,width,height};
    lens.projection.far_plane = 32000.f;
    lens.pose.position = ktm::fvec3{-.14f,1.8f,-6.6f};
    lens.pose.forward = ktm::fvec3{0,.028f,1};
    lens.pose.fov = 42.f;
    auto camera = take(scene.create_camera(lens),"create_camera");
    checked(scene.set_active_camera(camera),"set_active_camera");
    VisionSettings vision{};
    vision.render_mode="path_tracing";
    vision.denoiser="reblur";
    vision.denoise=true;
    checked(camera.set_vision(vision),"set_vision");
    using Clock = std::chrono::steady_clock;
    auto start=Clock::now();
    auto advance = [&] {
        engine.tick(1./60.);
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    };
    for (;;) {
        advance();
        bool ready=true;
        for (auto& object:objects) {
            auto state=object.asset_state();
            require(state!=AssetState::Failed,"OBJ import failed");
            ready &= state==AssetState::Ready;
        }
        if (ready) break;
        require(Clock::now()-start<std::chrono::seconds(90),"Asset import timeout");
    }
    for (int i=0; i<4; ++i) advance();
    checked(engine.flush(),"flush");
    auto output = dir/"scene.png";
    ScreenshotDesc shot{};
    corona_screenshot_desc_default(&shot);
    shot.camera=camera.id();
    shot.path=utf8(output);
    shot.timings_path=utf8(dir/"frames.csv");
    shot.render_frames=frame_count;
    std::cout << "SDK screenshot requested with " << frame_count << " poses in " << dir << std::endl;
    // The SDK times out a request after 30 s, even if first-use construction
    // of the ray-tracing kernels consumes that time. Retry only slow failures,
    // after the previous request has completed. Do not change the SDK timeout.
    for (int attempt=0; ; ++attempt) {
        const auto id=take(scene.request_screenshot(shot),"request_screenshot");
        start=Clock::now();
        bool ok=false;
        for (;;) {
            advance();
            const auto state=scene.screenshot_state(id);
            if (state.done) {
                ok=state.ok;
                break;
            }
            require(Clock::now()-start<std::chrono::seconds(120),"Screenshot timed out");
        }
        if (ok) break;
        require(attempt==0 && Clock::now()-start>=std::chrono::seconds(29),
                "Screenshot failed. Check the optics log.");
        std::cout << "Cold start exceeded the SDK capture budget. Retrying once." << std::endl;
        checked(engine.flush(),"flush before retry");
    }
    checked(engine.flush(),"flush capture");
    std::ifstream png(output,std::ios::binary);
    unsigned char bytes[24]{};
    png.read(reinterpret_cast<char*>(bytes),24);
    auto size = [&](int i) { return uint32_t(bytes[i])<<24|uint32_t(bytes[i+1])<<16|
                                  uint32_t(bytes[i+2])<<8|bytes[i+3]; };
    require(png.good() && size(0)==0x89504e47u && size(16)==width && size(20)==height,
            "Unexpected PNG dimensions from the SDK");
    std::ifstream audit(dir/"camera-sequence-audit.csv");
    std::string line;
    require(bool(std::getline(audit,line)),"Missing camera sequence audit. Enable CORONA_HILLAIRE or CORONA_MOB_FGSR.");
    for (unsigned n=0;n<frame_count;++n) {
        require(bool(std::getline(audit,line)),"Incomplete camera sequence");
        std::replace(line.begin(),line.end(),',',' ');
        std::istringstream row(line);
        unsigned frame,index,event,before_sync,before,after,camera_revision,projection_revision;
        float x;
        require(bool(row>>frame>>index>>event>>before_sync>>before>>after
                        >>camera_revision>>projection_revision>>x)
                && frame==n+1 && index==n && event==1 && after==before+1 && before==before_sync
                && std::abs(x-.28f*(float(n)/(frame_count-1)-.5f))<1e-5f,
                "Incorrect camera pose or temporal history in SDK capture");
    }
    checked(engine.destroy_scene(scene),"destroy_scene");
    std::cout << "PASS: SDK capture " << output << std::endl;
}
} // namespace

int main(int argc,char** argv) {
    if (argc!=2) {
        std::cerr << "corona_paper_scene OUTPUT_DIRECTORY\n";
        return 2;
    }
    auto& engine=Engine::instance();
    bool started=false;
    try {
#ifdef _WIN32
        if (!std::getenv("CORONA_HILLAIRE")) _putenv_s("CORONA_HILLAIRE","pc");
        if (!std::getenv("CORONA_MOB_FGSR")) _putenv_s("CORONA_MOB_FGSR","isr");
#else
        setenv("CORONA_HILLAIRE","pc",0);
        setenv("CORONA_MOB_FGSR","isr",0);
#endif
        const auto folder=fs::absolute(argv[1])/"sdk";
        fs::create_directories(folder);
        pose_schedule(folder);
        EngineDesc desc{};
        corona_engine_desc_default(&desc);
        desc.systems=kSystemGeometry | kSystemMechanics | kSystemOptics;
        checked(engine.initialize(desc),"engine.initialize");
        started=true;
        render(engine,folder);
        engine.shutdown();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "SDK scene: " << error.what() << '\n';
        if (started) engine.shutdown();
        return 1;
    }
}
