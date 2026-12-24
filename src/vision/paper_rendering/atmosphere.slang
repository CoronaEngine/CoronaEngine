// Hillaire (doi:10.1111/cgf.14050). Kilometres, inverse kilometres, Y up.
// All LUTs store the response to unit solar illuminance, with no tone mapping.
#include "common.slang"

static const float PI = 3.141592653589793;
static const uint2 TRANSMIT = uint2(256, 64);
static const uint2 MULTI = uint2(32, 32);
static const uint AP_XY = 32;
static const uint MOBILE = 1, USE_MS = 2, SUN_DISK = 4, PANORAMA = 8;
static const uint RAY_MARCH = 16, GEOMETRY = 32, SHADOW = 64;
bool active(uint flag) { return (pc.dims.z & flag) != 0; }
uint2 skyExtent() { return active(MOBILE) ? uint2(96, 50) : uint2(200, 100); }
uint apSlices() { return active(MOBILE) ? 16 : 32; }
uint viewSteps() { return active(MOBILE) ? 8 : 30; }

struct Planet {
    float ground, top, hr, hm;
    float3 rayleigh;
    float mie;
    float3 ozone;
    float mieAbsorption;
    float g, albedo;
};
Planet planet() {
    float4 r = read4(pc.tex1.w, 0);
    float4 s = read4(pc.tex1.w, 1);
    float4 a = read4(pc.tex1.w, 2);
    float4 g = read4(pc.tex1.w, 3);
    Planet outp = {r.x, r.y, r.z, r.w, s.xyz, s.w, a.xyz, a.w, g.x, g.y};
    return outp;
}

struct Medium {
    float3 rayleigh;
    float mie;
    float3 extinction;
};
Medium sampleMedium(Planet p, float h) {
    h = max(h, 0.0);
    float3 r = p.rayleigh * exp(-h / p.hr);
    float m = exp(-h / p.hm);
    float3 o = p.ozone * saturate(1.0 - abs(h - 25.0) / 15.0);
    Medium s = {r, p.mie*m, r + (p.mie + p.mieAbsorption)*m + o};
    return s;
}

float safeSqrt(float v) { return sqrt(max(0.0, v)); }
float distToTop(Planet p, float radius, float cosine) {
    float b = radius*cosine;
    float c = (p.top-radius)*(p.top+radius);
    float root = safeSqrt(b*b+c);
    return b > 0.0 ? c/max(1e-6, root+b) : root-b;
}
float horizonCos(Planet p, float r) {
    return -safeSqrt((r-p.ground)*(r+p.ground)) / r;
}
// Nonlinear (rho,d) Bruneton parameterization on the half-domain of rays
// which do not hit the planet. Opposite parameterization is in transmittance().
float3 solarT(Planet p, float r, float mu) {
    r = clamp(r, p.ground, p.top);
    if (mu < horizonCos(p,r)) return float3(0);
    float H = safeSqrt((p.top-p.ground)*(p.top+p.ground));
    float rho = safeSqrt((r-p.ground)*(r+p.ground));
    float lo = p.top-r;
    float2 uv = float2((distToTop(p,r,mu)-lo)/(H+rho-lo), rho/H);
    return bilinear(pc.tex0.x, saturate(uv)*float2(TRANSMIT-1), TRANSMIT).xyz;
}

[numthreads(8,8,1)]
void transmittance(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= TRANSMIT)) return;
    Planet p = planet();
    float2 uv = float2(id.xy) / float2(TRANSMIT-1);
    float H = safeSqrt((p.top-p.ground)*(p.top+p.ground));
    float rho = uv.y * H;
    float r = sqrt(rho*rho + p.ground*p.ground);
    float d = lerp(p.top-r, H+rho, uv.x);
    float mu = d < 1e-5 ? 1.0 : clamp(((p.top-r)*(p.top+r)-d*d)/(2.0*r*d), -1.0, 1.0);
    float3 tau = 0.0;
    for (uint i=0; i<40; ++i) {
        float t = d * (i+0.5)/40.0;
        float h = safeSqrt(r*r + t*(t+2.0*r*mu)) - p.ground;
        tau += sampleMedium(p,h).extinction * (d/40.0);
    }
    write4(pc.tex0.x, pixel(id.xy, TRANSMIT.x), float4(exp(-tau), 1));
}

struct Segment { float begin, end; bool ground; };
Segment clipRay(Planet p, float r, float mu, float maxLength) {
    float b = r*mu;
    float c = (r-p.top)*(r+p.top);
    float delta = b*b-c;
    Segment s = {0, 0, false};
    if (delta < 0.0 || (r > p.top && b >= 0.0)) return s;
    s.begin = max(0.0, -b-sqrt(delta));
    s.end = min(maxLength, -b+sqrt(delta));
    float above = (r-p.ground)*(r+p.ground);
    if (b < 0 && b*b >= above) {
        float t = above / max(1e-6, -b + safeSqrt(b*b-above));
        s.ground = t <= s.end;
        s.end = min(t, s.end);
    }
    return s;
}

// Integral of a constant source over a segment; the series handles vacuum
// without catastrophic cancellation when optical thickness approaches zero.
float3 weight(float3 tau, float3 tr, float ds) {
    float3 ratio = (1.0-tr)/max(tau, float3(1e-7));
    return ds * select(tau < float3(0.001), 1.0-tau*0.5, ratio);
}
float3 lambert(Planet p, float3 point, float3 sun) {
    float mu = dot(normalize(point), sun);
    return (p.albedo/PI)*max(0.0, mu)*solarT(p, p.ground, mu);
}

groupshared float3 secondOrder[64];
groupshared float3 transfer[64];
[numthreads(64,1,1)]
void multipleScattering(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    Planet p = planet();
    float2 uv = float2(group.xy)/float2(MULTI-1);
    float muSun = 2.0*uv.x-1.0;
    float3 sun = float3(safeSqrt(1.0-muSun*muSun), muSun, 0);
    float r = lerp(p.ground+0.001, p.top-0.001, uv.y);
    float3 origin = float3(0, r, 0);
    // One equal-area Fibonacci sample per lane (uniform phase cancels 4*pi).
    float y = 1.0 - (2.0*lane+1.0)/64.0;
    float xz = safeSqrt(1.0-y*y), phi = lane*2.39996323;
    float3 v = float3(xz*cos(phi), y, xz*sin(phi));
    Segment s = clipRay(p,r,y,1e8);
    float3 L = 0, F = 0, T = 1;
    for (uint i=0; i<20; ++i) {
        float lo = i/20.0, hi = (i+1)/20.0;
        float ds = s.end*(hi*hi-lo*lo);
        float3 point = origin+v*(0.5*s.end*(hi*hi+lo*lo));
        float radius = length(point);
        Medium m = sampleMedium(p, radius-p.ground);
        float3 tau = m.extinction*ds, tr = exp(-tau);
        float3 scatter = T*(m.rayleigh+m.mie)*weight(tau,tr,ds);
        L += scatter*solarT(p,radius,dot(point,sun)/radius)/(4.0*PI);  // (5,6)
        F += scatter;                                                  // (7,8)
        T *= tr;
    }
    if (s.ground) L += T*lambert(p,origin+v*s.end,sun);
    secondOrder[lane] = L;
    transfer[lane] = F;
    GroupMemoryBarrierWithGroupSync();
    for (uint step=32; step>0; step>>=1) {
        if (lane < step) {
            secondOrder[lane] += secondOrder[lane+step];
            transfer[lane] += transfer[lane+step];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (lane == 0) {
        float3 f = clamp(transfer[0]/64.0, 0.0, 0.99999);
        float3 psi = (secondOrder[0]/64.0)/(1.0-f);                   // (9,10)
        write4(pc.tex0.y, pixel(group.xy,MULTI.x), float4(psi,max(f.x,max(f.y,f.z))));
    }
}

// Optional depth map in sun-space, normalized light coordinates (u,v,z).
// Only direct scattering is shadowed by local geometry, never the MS LUT.
float localVisibility(float3 relative) {
    if (!active(SHADOW)) return 1.0;
    float4 x = float4(relative, 1);
    float3 uvz = float3(dot(read4(pc.tex1.w,4),x), dot(read4(pc.tex1.w,5),x),
                        dot(read4(pc.tex1.w,6),x));
    if (any(uvz < 0) || any(uvz > 1)) return 1.0;
    float4 params = read4(pc.tex1.w,7);
    uint2 size = uint2(params.xy);
    uint index = clampedIndex(int2(uvz.xy*size),size);
    return uvz.z <= asfloat(heap[pc.tex2.x].Load(4*index)) + params.z ? 1.0 : 0.0;
}

struct Result { float3 L, T; bool ground; };
Result integrate(Planet p, float3 view, float limit, uint count, bool drawGround) {
    float r = p.ground+pc.a.w;
    float3 origin = float3(0,r,0), sun = pc.a.xyz;
    Segment s = clipRay(p, r, view.y, limit);
    Result result = {float3(0), float3(1), s.ground};
    if (s.end <= s.begin) {
        if (s.ground && drawGround)
            result.L = lambert(p,origin,sun) * localVisibility(float3(0));
        return result;
    }
    float mu = clamp(dot(view,sun),-1.0,1.0), gg = p.g*p.g;
    float pr = 3.0*(1.0+mu*mu)/(16.0*PI);
    float pm = 2.0*pr*(1.0-gg) / ((2.0+gg)*pow(max(1e-6,1.0+gg-2.0*p.g*mu),1.5));
    for (uint i=0; i<count; ++i) {
        float lo = float(i)/count, hi = float(i+1)/count;
        // Resolves the denser layers nearest a ground observer.
        if (r < p.ground+12.0) { lo *= lo; hi *= hi; }
        float ds = (s.end-s.begin)*(hi-lo);
        float t = lerp(s.begin,s.end,0.5*(lo+hi));
        float3 point = origin + t*view;
        float radius = length(point);
        float h = radius - p.ground;
        float muS = dot(point,sun) / radius;
        Medium m = sampleMedium(p,h);
        float3 tau = m.extinction*ds, tr = exp(-tau);
        float3 single = (m.rayleigh*pr + m.mie*pm)*solarT(p,radius,muS)*localVisibility(t*view);
        float3 multi = 0;
        if (active(USE_MS)) {
            float2 uv = saturate(float2(0.5+0.5*muS,h/(p.top-p.ground)));
            multi = (m.rayleigh+m.mie)*bilinear(pc.tex0.y,uv*float2(MULTI-1),MULTI).xyz;
        }
        result.L += result.T * (single+multi) * weight(tau,tr,ds);
        result.T *= tr;
    }
    if (s.ground && drawGround)
        result.L += result.T * lambert(p,origin+view*s.end,sun) * localVisibility(view*s.end);
    return result;
}

float3 horizontalSun() {
    float2 s = pc.a.xz;
    return dot(s,s)>1e-8 ? normalize(float3(s.x,0,s.y)) : float3(1,0,0);
}
float horizonAngle(Planet p) { return acos(horizonCos(p, p.ground+pc.a.w)); }
[numthreads(8,8,1)]
void skyView(uint3 id : SV_DispatchThreadID) {
    uint2 size = skyExtent();
    if (any(id.xy >= size)) return;
    Planet p = planet();
    // Both sides of the true, altitude-dependent horizon get a separate half
    // of the LUT. Do not filter across the ground discontinuity.
    float v = (float(id.y)+0.5)*2.0/size.y-1.0;
    float horizon = horizonAngle(p);
    float zenith = horizon + v*abs(v)*(v<0 ? horizon : PI-horizon);
    float phi = PI*float(id.x)/(size.x-1);
    float3 h = horizontalSun();
    float3 azimuth = cos(phi)*h + sin(phi)*float3(-h.z,0,h.x);
    float3 view = azimuth*sin(zenith) + float3(0,cos(zenith),0);
    Result r = integrate(p,view,1e8,viewSteps(),true);
    write4(pc.tex0.z,pixel(id.xy,size.x),float4(r.L,1.0));
}

float3 cameraRay(float2 uv) {
    float3 up = cross(pc.b.xyz,pc.c.xyz);
    float2 screen = (uv*2.0-1.0)*pc.b.w;
    return normalize(pc.b.xyz + pc.c.xyz*screen.x*pc.c.w - up*screen.y);
}

[numthreads(8,8,1)]
void aerialPerspective(uint3 id : SV_DispatchThreadID) {
    float3 view = cameraRay((float2(id.xy)+0.5)/AP_XY);
    // Concentrate samples near the camera while retaining the full depth range.
    float slice = float(id.z+1) / apSlices();
    float distance = pc.d.x * slice * slice;
    // Extend the last valid direction into cells below the planet. Otherwise
    // bilinear filtering mixes metre-long ground hits into kilometre-long
    // paths along the horizon. The surface composite still clips actual hits.
    Planet p = planet();
    float radius = p.ground + pc.a.w;
    float rho2 = (radius-p.ground)*(radius+p.ground);
    float tangent = safeSqrt(rho2);
    float minY = distance >= tangent ? -tangent/radius :
                 -(rho2+distance*distance)/(2.0*radius*distance);
    if (view.y <= minY) {
        float2 h = view.xz;
        float2 azimuth = dot(h,h)>1e-8 ? normalize(h) : float2(1,0);
        view.y = minY + 1e-6;
        view.xz = azimuth*safeSqrt(1.0-view.y*view.y);
    }
    Result r = integrate(p,view,distance,viewSteps(),false);
    write4(pc.tex0.w,id.z*AP_XY*AP_XY+pixel(id.xy,AP_XY),float4(r.L,dot(r.T,float3(1.0/3.0))));
}

float4 lookupAP(float2 uv, float distance) {
    float z = sqrt(saturate(distance/pc.d.x))*apSlices();
    uint hi = min(uint(z)+1,apSlices());
    uint lo = hi-1;
    float2 pixelXY = uv*AP_XY-0.5;
    float4 a = lo == 0 ? float4(0,0,0,1) :
        bilinear(pc.tex0.w,pixelXY,uint2(AP_XY),(lo-1)*AP_XY*AP_XY);
    float4 b = bilinear(pc.tex0.w,pixelXY,uint2(AP_XY),(hi-1)*AP_XY*AP_XY);
    // Linear interpolation in physical distance between the two squared depths.
    return lerp(a,b,saturate((z*z-float(lo*lo))/float(hi*hi-lo*lo)));
}

float3 lookupSky(Planet p, float3 view) {
    uint2 size = skyExtent();
    float hz = horizonAngle(p);
    float offset = acos(clamp(view.y,-1.0,1.0))-hz;
    float v = sign(offset)*sqrt(abs(offset)/(offset<0 ? hz : PI-hz));
    float3 flatView = float3(view.x,0,view.z);
    float cosine = dot(flatView,horizontalSun())/max(1e-7,length(flatView));
    float x = acos(clamp(cosine,-1.0,1.0))/PI*(size.x-1);
    float y = (0.5+0.5*v)*size.y-0.5;
    y = offset>0 ? max(y,size.y*0.5) : min(y,size.y*0.5-1);
    return bilinear(pc.tex0.z,float2(x,y),size).xyz;
}

[numthreads(8,8,1)]
void compositeSky(uint3 id : SV_DispatchThreadID) {
    uint2 size = pc.dims.xy;
    if (any(id.xy >= size)) return;
    uint i = pixel(id.xy,size.x);
    float2 uv = (float2(id.xy)+0.5)/float2(size);
    // Match the actual primary sample position before temporal reconstruction.
    if (active(GEOMETRY)) uv += jitter(read4(pc.tex1.z,i))/float2(size);
    float3 view = cameraRay(uv);
    if (active(PANORAMA)) {
        float phi = 2.0*PI*uv.x, theta = PI*uv.y;
        view = float3(cos(phi)*sin(theta),cos(theta),sin(phi)*sin(theta));
    }
    Planet p = planet();
    float3 color = 0;
    float dist = 0;
    if (active(GEOMETRY)) {
        color = read4(pc.tex1.y,i).xyz;
        dist = read4(pc.tex1.z,i).w * pc.d.z;
    }
    bool perPixel = active(RAY_MARCH) || active(SHADOW) || pc.a.w >= p.top-p.ground;
    if (dist > 0) {
        float sliceKm = pc.d.x / float(apSlices()*apSlices());
        float upper = floor(sqrt(dist/sliceKm))+1.0;
        // A froxel beyond the ground stores an already clipped integral.
        // Interpolating it as a full interval would attenuate the air twice.
        bool clipped = view.y < 0 && clipRay(p,p.ground+pc.a.w,view.y,upper*upper*sliceKm).ground;
        if (perPixel || dist>pc.d.x || clipped || dist<sliceKm) {
            uint steps = perPixel || dist>pc.d.x ? pc.dims.w :
                         min(viewSteps(), max(2u, 2u*uint(upper)));
            Result r = integrate(p,view,dist,steps,false);
            color = color * r.T + pc.d.y * r.L;
        } else {
            float4 air = lookupAP(uv,dist);
            color = color * air.a + pc.d.y * air.rgb;
        }
    } else {
        float3 T = 1.0;
        bool ground = view.y < horizonCos(p,p.ground+pc.a.w);
        if (perPixel) {
            Result r = integrate(p,view,1e8,pc.dims.w,true);
            color = r.L;
            T = r.T;
            ground = r.ground;
        } else {
            color = lookupSky(p,view);
            if (active(SUN_DISK)) T = solarT(p,p.ground+pc.a.w,view.y);
        }
        color *= pc.d.y;
        // The high-frequency disk uses the directional light, not the sky gain.
        if (active(SUN_DISK) && !ground) {
            const float radius = 0.004675;
            float angularDistance = length(view-pc.a.xyz);
            float halfPixel = min(radius*0.95, pc.b.w/size.y);
            float coverage = 1.0-smoothstep(radius-halfPixel,radius+halfPixel,angularDistance);
            color += read4(pc.tex1.w,8).xyz*T*coverage/(PI*radius*radius);
        }
    }
    write4(pc.tex1.x,i,float4(color,1));
}
