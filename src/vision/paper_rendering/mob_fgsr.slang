// Mob-FGSR (doi:10.1145/3641519.3657424). Integer coordinates denote pixel centers.
// Vectors are current minus previous, always in low-resolution pixels.
#include "common.slang"

static const uint HAS_HISTORY = 4, NO_PRIOR_MOTION = 16;
static const uint EMPTY = 0xffffffffu;
bool flag(uint bits) { return (pc.dims.z & bits) != 0; }
uint2 inputSize() { return pc.dims.xy; }
// Ceil-half input dimensions can map to an odd output extent.
uint2 outputSize() { return uint2(pc.c.xy); }
float2 scale() { return float2(outputSize()) / float2(inputSize()); }
bool inside(float2 p) {
    return all(p >= -0.5) && all(p < float2(inputSize())-0.5);
}
uint nearest(float2 p) { return clampedIndex(int2(floor(p+0.5)), inputSize()); }
float luma(float3 c) { return dot(c,float3(0.2126,0.7152,0.0722)); }
float depth(float4 guide) {
    // Map physical distance to [0,1), reserving 1 for misses.
    return guide.w > 0 ? guide.w/(pc.b.x+guide.w) : 1.0;
}
float2 toHR(float2 lr) { return (lr+0.5)*scale()-0.5; }
float2 toLR(uint2 hr) { return (float2(hr)+0.5)/scale()-0.5; }

// Slot assignments are mirrored by MobFGSR::push and interpolate.
// tex0: unused, previous guide, current color/guide. tex1: min depth, winner,
// refined pair, output. tex2: learned LUT, previous SR and current SR.
float4 currentGuide(uint index) { return read4(pc.tex0.w,index); }
float4 previousGuide(uint index) { return read4(pc.tex0.y,index); }

float4 projectedMotions(uint index, bool linear) {
    float2 p1 = float2(index % pc.dims.x,index / pc.dims.x);
    float4 g = currentGuide(index);
    float2 m1 = g.xy;
    float2 prev = p1-m1;
    float2 m0 = m1;
    if (!linear && !flag(NO_PRIOR_MOTION) && inside(prev)) {
        float4 g0 = previousGuide(nearest(prev));
        // Do not extrapolate the old velocity across a stop or reversal.
        if (abs(depth(g)-depth(g0)) <= pc.a.y && dot(m1,g0.xy)>0.0) m0 = g0.xy;
    }
    float t = pc.a.x;
    // Fig. 3 at t = 0.5. m0 must follow the surface to p0.
    float2 from1 = (t-1.0)*m1 + (0.5*t*(t-1.0))*(m1-m0);
    return float4(from1+m1,from1);
}
void scatter(uint2 p, bool chooseOwner) {
    if (any(p>=inputSize())) return;
    uint i = pixel(p,pc.dims.x);
    float2 target = float2(p)+projectedMotions(i,false).zw;
    if (!inside(target)) return;
    uint offset = nearest(target)*4;
    // Two 32-bit passes avoid reduced depth precision, 64-bit atomics and
    // races between updating a Z buffer and writing its associated motion.
    uint z = asuint(depth(currentGuide(i)));
    uint unused;
    if (!chooseOwner) {
        heap[pc.tex1.x].InterlockedMin(offset,z,unused);
    } else if (heap[pc.tex1.x].Load(offset)==z) {
        heap[pc.tex1.y].InterlockedMin(offset,i,unused);
    }
}
[numthreads(8,8,1)]
void splatDepth(uint3 id : SV_DispatchThreadID) { scatter(id.xy,false); }
[numthreads(8,8,1)]
void splatOwner(uint3 id : SV_DispatchThreadID) { scatter(id.xy,true); }

[numthreads(8,8,1)]
void refineMotion(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy>=inputSize())) return;
    uint i = pixel(id.xy,pc.dims.x);
    uint winner = heap[pc.tex1.y].Load(i*4);
    // Uncovered regions initially reuse I1 motion.
    float4 motion = (winner==EMPTY) ? projectedMotions(i,true) : projectedMotions(winner,false);
    if (winner==EMPTY) {
        // The I1 splat leaves holes where the approaching foreground covers
        // the background. Estimate a constant-velocity background motion from
        // the farther of the two visible surfaces, before the 3x3 repair.
        float4 g0 = previousGuide(i);
        if (depth(g0) > depth(currentGuide(i))+pc.a.y && !flag(NO_PRIOR_MOTION)) {
            motion = float4(pc.a.x*g0.xy, (pc.a.x-1.0)*g0.xy);
        }
    }
    float center = winner == EMPTY ? 2.0 : asfloat(heap[pc.tex1.x].Load(4*i));
    uint similar = 0;
    float best = 2.0;
    uint owners[9];
    float depths[9];
    [unroll] for (int j=0; j<9; ++j) {
        int2 q = int2(id.xy)+int2(j%3-1,j/3-1);
        uint k = clampedIndex(q,inputSize());
        uint owner = heap[pc.tex1.y].Load(4*k);
        float z = owner == EMPTY ? 2.0 : asfloat(heap[pc.tex1.x].Load(4*k));
        owners[j] = owner;
        depths[j] = z;
        if (center-z <= pc.a.y) similar |= 1u<<j;
        else best = min(best,z);
    }
    // A 2x2 block in the 3x3 neighborhood means this is not a thin gap.
    bool block = ((similar&27u)==27u || (similar&54u)==54u ||
                  (similar&216u)==216u || (similar&432u)==432u);
    if (!block && best <= 1.0) {
        float4 sum = 0;
        uint n = 0;
        for (int j=0; j<9; ++j) {
            if (owners[j]!=EMPTY && abs(depths[j]-best)<=pc.a.y) {
                sum += projectedMotions(owners[j],false);
                ++n;
            }
        }
        if (n>0) motion = sum / float(n);
    }
    write4(pc.tex1.z,i,motion);
}

float4 cubicWeights(float t) {
    float u = 1.0-t;
    // A stronger negative lobe near integer positions amplifies alternating
    // columns or rows on repeated subpixel warps. Limit it near both ends.
    float slope = 0.5+0.29*smoothstep(0.1,0.45,min(t,u));
    float a = -slope*t*u*u;
    float b = -slope*u*t*t;
    return float4(a,u-2.0*a+b,t+a-2.0*b,b);
}

float3 resample(uint slot, float2 pos, uint2 size, bool centered) {
    int2 base = int2(floor(pos));
    float2 d = frac(pos);
    uint2 offset = uint2(floor(d*31.0+0.5));
    uint lut = pixel(offset,32)*16;
    float4 wx = cubicWeights(d.x), wy = cubicWeights(d.y);
    float3 color = 0;
    float3 lo = float3(1e30), hi = float3(-1e30);
    float peak = 0;
    [unroll] for (uint j=0; j<4; ++j) {
        float4 weights = centered ? asfloat(heap[pc.tex2.x].Load4((lut+4*j)*4)) : wx*wy[j];
        [unroll] for (uint i=0; i<4; ++i) {
            int2 o = int2(i,j)-1;
            float3 tap = read4(slot,clampedIndex(base+o,size)).xyz;
            peak = max(peak, tap.y);
            color += tap*weights[i];
            if (all(o>=0) && all(o<=1)) {
                lo = min(lo,tap);
                hi = max(hi,tap);
            }
        }
    }
    // Bound signed cubic lobes to the four texels bracketing the sample.
    if (!centered) return clamp(color,lo,hi);
    // Keep signed lobes of the learned filter off the HDR solar disk. Without
    // this guard a tap with radiance ~1e4 produces a black ring after clamping.
    if (peak > 64.0) return bilinear(slot,pos,size).xyz;
    return max(color,0.0);
}

// Warp both SR endpoints with the same phase response.
float3 warpEndpoint(uint slot, float2 pos, uint2 size) {
    float2 t = frac(pos);
    float2 q = floor(pos)+lerp(t,smoothstep(0.0,1.0,t),0.55);
    return bilinear(slot,q,size).xyz;
}

[numthreads(8,8,1)]
void reconstruct(uint3 id : SV_DispatchThreadID) {
    uint2 size = outputSize();
    if (any(id.xy>=size)) return;
    float2 p = toLR(id.xy);
    float4 motion = read4(pc.tex1.z,nearest(p));
    float2 p0 = p-motion.xy, p1 = p-motion.zw;
    float4 g0 = previousGuide(nearest(p0)), g1 = currentGuide(nearest(p1));
    // Both SR endpoints are ready. Mixing different resolutions here
    // would change the appearance of edges on alternating frames.
    float3 c0 = warpEndpoint(pc.tex2.y,toHR(p0),size);
    float3 c1 = warpEndpoint(pc.tex2.z,toHR(p1),size);
    float d0 = depth(g0), d1 = depth(g1);
    float a = pc.a.x;
    if (!inside(p0)) a = 1.0;
    else if (!inside(p1)) a = 0.0;
    else {
        // Ease into the exposed background choice at depth discontinuities.
        float w = smoothstep(pc.a.y,2.0*pc.a.y,abs(d0-d1));
        a = lerp(a,d0>d1 ? 0.0 : 1.0,w);
    }
    // Limit the influence of HDR highlights without changing constant colors.
    float w0 = (1.0-a)/(1.0+max(0.0,luma(c0)));
    float w1 = a/(1.0+max(0.0,luma(c1)));
    float3 result = (w0*c0+w1*c1)/(w0+w1);
    write4(pc.tex1.w,pixel(id.xy,size.x),float4(result,1));
}

[numthreads(8,8,1)]
void superResolve(uint3 id : SV_DispatchThreadID) {
    uint2 size = outputSize();
    if (any(id.xy>=size)) return;
    float2 p = toLR(id.xy);
    float4 g = currentGuide(nearest(p));
    float2 prev = p-g.xy;
    // Centered primary rays have no subpixel phase to accumulate.
    bool centered = g.z == 0.0;
    // The primary-ray phase is coherent over the entire frame.
    float2 offset = jitter(g);
    float3 lo = float3(1e30), hi = float3(-1e30), weighted = 0;
    float total = 0;
    int2 center = int2(floor(p+0.5));
    [unroll] for (int j=0; j<9; ++j) {
        int2 q = center+int2(j%3-1,j/3-1);
        if (any(q<0) || any(q>=int2(inputSize()))) continue;
        uint k = pixel(uint2(q),pc.dims.x);
        float3 sampleColor = read4(pc.tex0.z,k).xyz;
        lo = min(lo,sampleColor);
        hi = max(hi,sampleColor);
        float2 t = saturate(1.0-abs(float2(q)+offset-p));
        if (centered) t = lerp(t,smoothstep(0.0,1.0,t),0.48);
        float w = t.x*t.y / (1.0+1.25*max(luma(sampleColor),0.0));
        weighted += w*sampleColor;
        total += w;
    }
    // Normalize the current sample to preserve constant radiance under jitter.
    float3 current = total>0 ? weighted/total : read4(pc.tex0.z,nearest(p)).xyz;
    float3 result = current;
    if (flag(HAS_HISTORY) && inside(prev)) {
        float d0 = depth(previousGuide(nearest(prev)));
        bool sameDepth = abs(depth(g)-d0) <= pc.a.y;
        if (sameDepth || !centered) {
            float speed = length(g.xy);
            float3 history = !centered && speed < 0.001
                ? read4(pc.tex2.y,pixel(id.xy,size.x)).xyz
                : resample(pc.tex2.y,toHR(prev),size,centered);
            float alpha;
            if (centered) {
                // Restrict stale history even when both surfaces occur in the
                // local box. Increase the current weight as screen motion grows.
                float3 radius = 0.6*(hi-lo)+0.02;
                history = clamp(history,max(lo,current-radius),min(hi,current+radius));
                alpha = lerp(0.18,0.26,saturate(speed*0.8));
            } else {
                // One of the four phases hits this output pixel directly.
                // Reduce the contribution of interpolated samples at rest.
                float2 delta = float2(center)+offset-p;
                float confidence = saturate(1.0-4.0*dot(delta,delta));
                float motion = saturate(speed*0.8);
                alpha = lerp(lerp(0.001,0.10,confidence),0.115,motion);
                alpha *= lerp(1.0,lerp(0.92,1.24,confidence),motion);
                // Phase changes alone can switch the nearest surface at a silhouette.
                if (!sameDepth) alpha = lerp(alpha,0.18,motion);
                history = clamp(history,lo-0.02,hi+0.02);
                float wh = (1.0-alpha)/(1.0+max(0.0,luma(history)));
                float wc = alpha/(1.0+max(0.0,luma(current)));
                alpha = wc/(wc+wh);
            }
            result = lerp(history,current,alpha);
        }
    }
    write4(pc.tex2.z,pixel(id.xy,size.x),float4(result,1));
}
