// Double precision CPU check of the ground views in Hillaire (2020), section 6.
// Independent of the GPU code, the four LUTs, and the geometric-series closure.
// The disk and ground reflectance are disabled, matching the paper's RMSE setup.
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <numbers>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
constexpr double pi = std::numbers::pi;
constexpr double ground = 6360, top = 6460, g = 0.8;
constexpr int width = 1280, height = 720;
constexpr int nx = 12, ny = 8, max_orders = 40;
constexpr double solar_altitudes[2] = {34, 1};
constexpr const char* views[] = {"clear", "evening"};

struct V {
    double x{}, y{}, z{};
    V operator+(V b) const { return {x+b.x,y+b.y,z+b.z}; }
    V operator*(double a) const { return {x*a,y*a,z*a}; }
};
double dot(V a,V b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
V cross(V a,V b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
V unit(V a) { return a*(1/std::sqrt(dot(a,a))); }
double sq(double a) { return a*a; }
V direction(double elevation,double longitude) {
    const double e = elevation*pi/180, l = longitude*pi/180;
    return {std::sin(l)*std::cos(e),std::sin(e),std::cos(l)*std::cos(e)};
}
V camera(int x,int y) {
    const V f = direction(28,0), right{1,0,0}, up = cross(f,right);
    double q = std::tan(26*pi/180)/height;
    return unit(f+right*((2*x+1-width)*q)+up*((height-2*y-1)*q));
}
// Distance to the top, or a negative sentinel if this segment hits the ground.
double exit_distance(V p,V v) {
    double b = dot(p,v), r2 = dot(p,p);
    if (b<0 && b*b >= r2-ground*ground) return -1;
    return std::sqrt(std::max(0.,b*b+top*top-r2))-b;
}
struct Volume {
    double r,m,t;
    double phase_weight(double mu) const {
        double pr = (3./(16*pi))*(1+sq(mu));
        double a = 1+g*g-2*g*mu;
        double pm = 2*pr*(1-g*g)/((2+g*g)*a*std::sqrt(a));
        return r*pr + m*pm;
    }
};
struct Band {
    double rayleigh, ozone;
    double bound() const { return rayleigh+ozone+.00444; }
    Volume operator()(V p) const {
        double h = std::max(0.,std::sqrt(dot(p,p))-ground);
        double t = std::exp(-h/1.2), r = rayleigh*std::exp(-h/8);
        return {r,.003996*t,r+.00444*t+ozone*std::max(0.,1-std::abs(h-25)/15)};
    }
};
constexpr Band bands[] = {{.005802,.000650},{.013558,.001881},{.0331,.000085}};
constexpr V eye{0,ground+.002,0};

// Direct integral. Nested midpoint rules in distance and optical thickness,
// with a denser grid near the observer. This is also a control variate.
double direct(Band band,V view,V sun,int steps) {
    double far = exit_distance(eye,view), optical = 0, sum = 0;
    for (int i=0; i<steps; ++i) {
        double a = far*sq(double(i)/steps), b = far*sq(double(i+1)/steps);
        V p = eye + view*(.5*(a+b));
        auto s = band(p);
        double dt = s.t*(b-a), to_sun = exit_distance(p,sun);
        if (to_sun>0) {
            double tau = 0;
            for (int j=0; j<steps; ++j) {
                double lo = to_sun*sq(double(j)/steps), hi = to_sun*sq(double(j+1)/steps);
                tau += band(p+sun*(.5*(lo+hi))).t*(hi-lo);
            }
            sum += (b-a)*std::exp(-optical-.5*dt-tau)*s.phase_weight(dot(view,sun));
        }
        optical += dt;
    }
    return sum;
}

// SplitMix64 with separate deterministic streams per pixel and wavelength.
struct RNG {
    uint64_t state;
    double operator()() {
        uint64_t z = (state += 0x9e3779b97f4a7c15ull);
        z = (z^(z>>30))*0xbf58476d1ce4e5b9ull;
        z = (z^(z>>27))*0x94d049bb133111ebull;
        return (double((z^(z>>31))>>12)+.5)/4503599627370496.;
    }
    // Rayleigh = uniform sphere * (1+mu^2), Cornette-Shanks = HG * (1+mu^2),
    // followed by normalization. The rejection test handles both exact PDFs.
    V scatter(V v, Volume s) {
        bool mie = operator()()*(s.r+s.m) < s.m;
        double mu;
        do {
            double u = operator()();
            mu = mie ? (1+g*g-sq((1-g*g)/(1-g+2*g*u)))/(2*g) : u*2-1;
        } while (2*operator()()>1+mu*mu);
        double phi = 2*pi*operator()();
        V a = unit(cross(v,std::abs(v.y)<.9 ? V{0,1,0}:V{1,0,0})), b = cross(v,a);
        return unit(v*mu + (a*std::cos(phi)+b*std::sin(phi))*std::sqrt(std::max(0.,1-mu*mu)));
    }
    // Ratio tracking estimates transmittance along the sun connection.
    double visibility(Band band,V p,V sun) {
        const double distance = exit_distance(p,sun), bound = band.bound();
        if (distance<0) return 0;
        double transmittance = 1;
        for (double t = 0; (t -= std::log(operator()())/bound)<distance;)
            transmittance *= 1-band(p+sun*t).t/bound;
        return transmittance;
    }
};

// Analog free flights with delta tracking. Keep all the orders above the
// deterministic single scattering term, including paths toward the ground.
double indirect(RNG& rng, Band band,V v,V sun) {
    V p = eye;
    const double bound = band.bound();
    double sum = 0, throughput = 1;
    for (int order=1; order<=max_orders; ++order) {
        double d = exit_distance(p,v);
        if (d<0) {
            double b = dot(p,v);
            d = -b-std::sqrt(std::max(0.,b*b+ground*ground-dot(p,p)));
        }
        Volume s{};
        double t = 0;
        do {
            t -= std::log(rng())/bound;
            if (t>=d) return sum;
            s = band(p+v*t);
        } while (rng()*bound>s.t);
        p = p+v*t;
        if (order>1)
            sum += throughput*s.phase_weight(dot(v,sun))/s.t*rng.visibility(band,p,sun);
        throughput *= (s.r+s.m)/s.t;
        v = rng.scatter(v,s);
    }
    return sum;
}

struct Estimate {
    int x{},y{},band{},scene{};
    double direct{}, indirect{}, error{}, delta{}, gpu_single{}, gpu_ms{};
};
Estimate probe(size_t i, unsigned samples) {
    Estimate out;
    RNG rng{(i+1)*0x34bee64545acde19ull};
    out.band = int(i%3);
    out.scene = int(i/(3*nx*ny));
    i /= 3;
    out.x = int((2*(i%nx)+1)*width/(2*nx));
    out.y = int((2*(i/nx%ny)+1)*height/(2*ny));
    V view = camera(out.x,out.y), sun = direction(solar_altitudes[out.scene],17);
    auto channel = bands[out.band];
    out.direct = direct(channel,view,sun,384);
    out.delta = out.direct-direct(channel,view,sun,192);
    double sum = 0, sum2 = 0;
    for (unsigned j=0; j<samples; ++j) {
        double value = indirect(rng,channel,view,sun);
        sum += value;
        sum2 += value*value;
    }
    out.indirect = sum/samples;
    out.error = std::sqrt(std::max(0.,sum2/samples-sq(out.indirect))/(samples-1));
    return out;
}
void load(const fs::path& file,std::vector<Estimate>& data,int scene,bool single) {
    auto bytes = uint64_t(width)*height*16;
    if (fs::file_size(file)!=bytes) throw std::runtime_error("Expected 1280x720 RGBA32F");
    std::ifstream f(file,std::ios::binary);
    for (auto& p : data) if (p.scene==scene) {
        float x;
        f.seekg((p.y*width+p.x)*16+p.band*4);
        if (!f.read(reinterpret_cast<char*>(&x),4) || !std::isfinite(x))
            throw std::runtime_error("Invalid GPU data");
        (single ? p.gpu_single : p.gpu_ms) = x;
    }
}
} // namespace

int main(int argc,char** argv) try {
    if (argc<2 || argc>4) {
        std::cout << "corona_sky_reference RESULT_DIR [samples_per_pixel_per_band=65536] [threads=4]\n";
        return 2;
    }
    const auto path = fs::path(argv[1])/"sky";
    const auto count = argc>2 ? std::stoul(argv[2]) : 65536ul;
    const auto threads = argc>3 ? std::stoul(argv[3]) : 4ul;
    if (threads<1 || threads>128 || count<256 || count>16777216)
        throw std::runtime_error("Expected 1..128 threads and 256..16777216 samples");
    std::vector<Estimate> data(2*nx*ny*3);
    for (auto scene : views) {
        if (!fs::exists(path/(std::string(scene)+".rgba32f")))
            throw std::runtime_error("Run corona_paper_demo --sky RESULT_DIR first");
    }
    std::atomic_size_t cursor{0};
    {
        std::vector<std::jthread> workers;
        for (size_t i=0; i<threads; ++i)
            workers.emplace_back([&]{
                for (size_t j; (j=cursor.fetch_add(1))<data.size();) data[j]=probe(j,unsigned(count));
            });
    }
    std::ofstream details(path/"reference_pixels.csv"), summary(path/"reference.csv");
    details << std::setprecision(12)
            << "scene,x,y,band,gpu_single,cpu_single,gpu_ms,cpu_ms,mc_stderr,direct_384_minus_192\n";
    summary << std::setprecision(10)
            << "scene,band,pixels,spp,orders,single_rmse,multiple_rmse,single_vs_full_rmse,"
               "mc_stderr_rms,quadrature_delta_rms\n";
    bool ok = true;
    for (int i=0; i<2; ++i) {
        auto name = std::string(views[i]);
        load(path/(name+".rgba32f"),data,i,false);
        load(path/(name+"_single.rgba32f"),data,i,true);
        for (int c=0; c<3; ++c) {
            std::array<double,5> metrics{};
            int n = 0;
            for (const auto& p : data) if (p.scene==i && p.band==c) {
                double ref = p.direct+p.indirect;
                details << name << ',' << p.x << ',' << p.y << ',' << "RGB"[c] << ',' << p.gpu_single
                        << ',' << p.direct << ',' << p.gpu_ms << ',' << ref << ',' << p.error << ',' << p.delta << '\n';
                metrics[0] += sq(p.gpu_single-p.direct);
                metrics[1] += sq(p.gpu_ms-ref);
                metrics[2] += sq(p.gpu_single-ref);
                metrics[3] += sq(p.error);
                metrics[4] += sq(p.delta);
                ++n;
            }
            summary << name << ',' << "RGB"[c] << ',' << n << ',' << count << ',' << max_orders;
            for (double& x : metrics) {
                x = std::sqrt(x/n);
                summary << ',' << x;
                ok = ok && std::isfinite(x);
            }
            summary << '\n';
            std::cout << name << ' ' << "RGB"[c] << "  direct RMSE " << metrics[0] << "  full RMSE " << metrics[1]
                      << "  single vs full " << metrics[2] << "  RMS MC stderr " << metrics[3] << '\n';
            ok = ok && metrics[0] < .001 && metrics[4] < .0001;
        }
    }
    if (!details.good() || !summary.good()) throw std::runtime_error("Cannot write reference checks");
    return ok ? 0 : 1;
} catch (const std::exception& e) {
    std::cerr << "Sky reference: " << e.what() << '\n';
    return 1;
}
