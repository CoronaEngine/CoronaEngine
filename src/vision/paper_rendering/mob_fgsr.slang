// Yang et al. SIGGRAPH 2024. Integer coordinates refer to pixel centers.
// Vectors are current minus previous, always in low-resolution pixels.
#include "common.slang"

static const uint UPSCALE = 1, PREDICT = 2, HAS_HISTORY = 4, LITERAL_EQ2 = 8;
static const uint LINEAR_FILTER = 16, UNIFORM_SPEED = 32, NO_REFINEMENT = 64;
static const uint CUBIC_FILTER = 128, NO_PRIOR_MOTION = 256, DISABLE_GUARD = 512;
static const uint EMPTY = 0xffffffffu;
bool flag(uint bits) { return (pc.dims.z & bits) != 0; }
uint2 inputSize() { return pc.dims.xy; }
uint scale() { return flag(UPSCALE) ? 2 : 1; }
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

// Slot assignments are mirrored by MobFGSR::push and generate.
// tex0: previous color/guide, current color/guide. tex1: min depth, winner,
// refined pair, output. tex2: learned LUT, previous SR and current SR.
float4 currentGuide(uint index) { return read4(pc.tex0.w,index); }
float4 previousGuide(uint index) { return read4(pc.tex0.y,index); }

float4 projectedMotions(uint index, bool linear) {
    float2 p1 = float2(index % pc.dims.x,index / pc.dims.x);
    float4 g = currentGuide(index);
    float2 m1 = g.xy;
    float2 prev = p1-m1;
    float2 m0 = m1;
    if (!linear && !flag(UNIFORM_SPEED) && inside(prev)) {
        float4 g0 = previousGuide(nearest(prev));
        if (abs(depth(g)-depth(g0)) <= pc.a.y) m0 = g0.xy;
    }
    float t = pc.a.x + (flag(PREDICT) ? 1.0 : 0.0);
    // Fig. 3 at t = alpha or 1 + alpha. m0 must follow the surface to p0.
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
    // Uncovered regions (including P-frame disocclusions) reuse I1 motion.
    float4 motion = (winner==EMPTY) ? projectedMotions(i,true) : projectedMotions(winner,false);
    if (winner==EMPTY && !flag(PREDICT) && !flag(DISABLE_GUARD)) {
        // The I1 splat leaves holes where the approaching foreground covers
        // the background. Estimate a constant-velocity background motion from
        // the farther of the two visible surfaces, before the 3x3 repair.
        float4 g0 = previousGuide(i);
        if (depth(g0) > depth(currentGuide(i))+pc.a.y && !flag(NO_PRIOR_MOTION)) {
            motion = float4(pc.a.x*g0.xy, (pc.a.x-1.0)*g0.xy);
        }
    }
    if (!flag(NO_REFINEMENT)) {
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
    }
    write4(pc.tex1.z,i,motion);
}

float cubic(float x) {
    x = abs(x);
    return x < 1 ? (1.5*x-2.5)*x*x+1 : ((-0.5*x+2.5)*x-4)*x+2;
}
float3 resample(uint slot, float2 pos, uint2 size) {
    if (flag(LINEAR_FILTER)) return bilinear(slot,pos,size).xyz;
    int2 base = int2(floor(pos));
    float2 d = frac(pos);
    uint2 offset = uint2(floor(d*31.0+0.5));
    uint lut = pixel(offset,32)*16;
    float3 color = 0;
    float peak = 0;
    [unroll] for (uint j=0; j<4; ++j) {
        float4 weights = asfloat(heap[pc.tex2.x].Load4((lut+4*j)*4));
        [unroll] for (uint i=0; i<4; ++i) {
            int2 o = int2(i,j)-1;
            float w = flag(CUBIC_FILTER) ? cubic(d.x-o.x)*cubic(d.y-o.y) : weights[i];
            float3 tap = read4(slot,clampedIndex(base+o,size)).xyz;
            peak = max(peak, tap.y);
            color += tap*w;
        }
    }
    // Keep signed lobes of the learned filter off the HDR solar disk. Without
    // this guard a tap with radiance ~1e4 produces a black ring after clamping.
    if (peak > 64.0) return bilinear(slot,pos,size).xyz;
    return max(color,0.0);
}

// Eq. 1 chooses the exposed background at a depth discontinuity.
// Brightness-only changes blend; otherwise use the temporally closer I-frame.
float3 selectPixel(float3 c0, float3 c1, float d0, float d1, bool in0, bool in1) {
    if (!in0) return c1;
    if (!in1) return c0;
    if (d0-d1 > pc.a.y) return c0;
    if (d1-d0 > pc.a.y) return c1;
    if (abs(luma(c0)-luma(c1)) <= pc.a.z) return pc.a.x <= 0.5 ? c0 : c1;
    return lerp(c0,c1,pc.a.x);
}

[numthreads(8,8,1)]
void reconstruct(uint3 id : SV_DispatchThreadID) {
    uint2 size = inputSize()*scale();
    if (any(id.xy>=size)) return;
    float2 p = toLR(id.xy);
    float4 motion = read4(pc.tex1.z,nearest(p));
    float2 p0 = p-motion.xy, p1 = p-motion.zw;
    float3 result;
    if (flag(PREDICT)) {
        // P-frames do not sample future color. ESR uses only SR(I1).
        // A disocclusion can straddle the foreground silhouette. Keep a
        // known farther I1 pixel if the fallback would drag foreground into it.
        if (!flag(DISABLE_GUARD) && heap[pc.tex1.y].Load(4*nearest(p)) == EMPTY &&
            depth(currentGuide(nearest(p))) > depth(currentGuide(nearest(p1))) + pc.a.y) p1 = p;
        result = flag(UPSCALE) ? resample(pc.tex2.z,toHR(p1),size)
                               : resample(pc.tex0.z,p1-jitter(currentGuide(nearest(p1))),size);
    } else {
        float4 g0 = previousGuide(nearest(p0)), g1 = currentGuide(nearest(p1));
        // Low-latency ISR consumes SR(I0) and LR(I1), not SR(I1).
        float3 c0 = flag(UPSCALE) ? resample(pc.tex2.y,toHR(p0),size)
                                   : resample(pc.tex0.x,p0-jitter(g0),inputSize());
        float3 c1 = resample(pc.tex0.z,p1-jitter(g1),inputSize());
        result = selectPixel(c0,c1,depth(g0),depth(g1),inside(p0),inside(p1));
    }
    write4(pc.tex1.w,pixel(id.xy,size.x),float4(result,1));
}

[numthreads(8,8,1)]
void superResolve(uint3 id : SV_DispatchThreadID) {
    uint2 size = inputSize()*2;
    if (any(id.xy>=size)) return;
    float2 p = toLR(id.xy);
    float4 g = currentGuide(nearest(p));
    float2 prev = p-g.xy;
    float3 lo = float3(1e30), hi = float3(-1e30), weighted = 0;
    float total = 0, count = 0;
    int2 center = int2(floor(p+0.5));
    [unroll] for (int j=0; j<9; ++j) {
        int2 q = center+int2(j%3-1,j/3-1);
        if (any(q<0) || any(q>=int2(inputSize()))) continue;
        uint k = pixel(uint2(q),pc.dims.x);
        float3 sampleColor = read4(pc.tex0.z,k).xyz;
        lo = min(lo,sampleColor);
        hi = max(hi,sampleColor);
        float dist = length(float2(q)+jitter(currentGuide(k))-p);
        if (dist<=1.0) {
            float w = 1.0-pc.a.w*dist;
            weighted += w*sampleColor;
            total += w;
            count += 1.0;
        }
    }
    // Literal Eq. 2 divides by sample count. Normalized mode preserves DC
    // energy for constant inputs with any jitter (see the flat-field test).
    float3 current = total>0 ? weighted/total : read4(pc.tex0.z,nearest(p)).xyz;
    float3 result = current;
    if (flag(HAS_HISTORY) && inside(prev)) {
        float d0 = depth(previousGuide(nearest(prev)));
        if (abs(depth(g)-d0) <= pc.a.y) {
            float3 history = resample(pc.tex2.y,toHR(prev),size);
            // Keep a low-contrast silhouette from persisting on the sky even
            // if its residual brightness drops below the change threshold.
            if (g.w <= 0 || abs(luma(history)-luma(current)) > pc.a.z) history = clamp(history,lo,hi);
            float3 term = (flag(LITERAL_EQ2) && count>0) ? weighted/count : current;
            result = lerp(history,term,pc.b.y);
        }
    }
    write4(pc.tex2.z,pixel(id.xy,size.x),float4(result,1));
}
