#include "WorldShared.hlsli"

// Three 128x128 periodic grids stacked vertically. Duplicate row zero at
// row 128 so a hardware bilinear lookup never crosses cascade boundaries.
static const float TauOcean = 6.28318530718;
float Domain(uint c) { return c == 0 ? PushF(3) : (c == 1 ? PushF(4) : PushF(5)); }

uint MixOcean(uint n)
{
    n ^= n >> 16;
    n *= 0x7feb352du;
    n ^= n >> 15;
    return n * 0x846ca68bu;
}

// One travelling wave per conjugate pair. Phillips power per frequency
// cell with a random phase. Fourier series coefficients already normalized.
float4 Spectrum(int2 k, uint c, float time)
{
    if (PushU(11)) return all(k == 0) ? float4(1,0,0,0) : 0;
    float r = length(float2(k));
    if (r < 1 || r > 48 || (c != 0 && r <= 7)) return 0;
    float dk = TauOcean / Domain(c);
    float w = r * dk;
    float2 dir = float2(k) / r;
    float along = dot(dir, float2(PushF(6),PushF(7)));
    float signK = along < 0 ? -1 : 1;
    if (along == 0) return 0;
    int2 seed = int2(k * signK) + 64;
    float rnd = (MixOcean(seed.x + seed.y * 128 + c * 16384) & 65535) / 65536.0;
    float wind = PushF(8);
    float q = 9.81 / (w * max(0.01,wind*wind));
    float a = 0.042 * saturate(wind/7) * dk * abs(along) * exp(-0.5*q*q) / (w*w);
    float2 h;
    sincos(signK * (TauOcean*rnd - sqrt(9.81*w)*time), h.y, h.x);
    h *= a;
    // D = i k/|k| H. Pack height + i Dx and Dz into two complex lanes.
    float2 d = dir * PushF(9);
    return float4(h * (1-d.x), float2(-h.y,h.x)*d.y);
}

groupshared float4 fftData[128];
float4 Inverse(uint i, float4 value)
{
    fftData[reversebits(i)>>25] = value;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint halfSize=1; halfSize<128; halfSize*=2)
    {
        if (i<64)
        {
            uint j = i & (halfSize-1);
            uint lo = i*2-j;
            float s, c;
            sincos(3.14159265*j/halfSize,s,c);
            float4 a = fftData[lo], b = fftData[lo+halfSize];
            float4 t = b*c + b.yxwz*float4(-s,s,-s,s);
            fftData[lo] = a+t;
            fftData[lo+halfSize] = a-t;
        }
        GroupMemoryBarrierWithGroupSync();
    }
    return fftData[i];
}

[numthreads(128,1,1)]
void Rows(uint i : SV_GroupIndex, uint3 g : SV_GroupID)
{
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];
    int2 k = int2((uint2(i,g.x)+64)&127)-64;
    float4 h = Spectrum(k,g.y%3,g.y<3 ? PushF(10) : PushF(12));
    dst[uint2(i,g.x+128*g.y)] = Inverse(i,h);
}

[numthreads(128,1,1)]
void Columns(uint i : SV_GroupIndex, uint3 g : SV_GroupID)
{
    Texture2D<float4> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];
    float4 d = Inverse(i,src[uint2(g.x,i+128*g.y)]).yxzw;
    dst[uint2(g.x,i+129*g.y)] = d;
    if (i==0) dst[uint2(g.x,128+129*g.y)] = d;
}

[numthreads(8,8,1)]
void Normals(uint3 p : SV_DispatchThreadID)
{
    Texture2D<float4> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];
    uint2 base = uint2(0,129*p.z);
    float scale = 64 / Domain(p.z);
    float3 x = (src[base+((p.xy+uint2(1,0))&127)].xyz-src[base+((p.xy-uint2(1,0))&127)].xyz)*scale;
    float3 z = (src[base+((p.xy+uint2(0,1))&127)].xyz-src[base+((p.xy-uint2(0,1))&127)].xyz)*scale;
    float3 n = cross(z+float3(0,0,1),x+float3(1,0,0));
    float4 v = float4(n.xz,1-n.y,0); // y of cross product is horizontal Jacobian
    if (PushU(6)!=kInvalidIndex)
    {
        RWTexture2D<float> foam = ResourceDescriptorHeap[PushU(6)];
        uint2 cell = p.xy + uint2(0,128*p.z);
        float memory = 0;
        if (PushF(7)>0) memory = foam[cell]*PushF(7);
        v.w = max(memory,smoothstep(0.23,0.62,v.z));
        foam[cell] = v.w;
    }
    dst[base+p.xy] = v;
    if (p.y==0) dst[base+uint2(p.x,128)] = v;
}

[numthreads(8,8,1)]
void Bottom(uint2 p : SV_DispatchThreadID)
{
    Texture2D<float> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float> dst = ResourceDescriptorHeap[PushU(2)];
    uint w,h;
    dst.GetDimensions(w,h);
    if (p.x<w && p.y<h) dst[p] = src[p];
}

float2 OceanUV(float2 p, uint c)
{
    float2 origin = c==0 ? float2(PushF(8),PushF(9)) :
                    c==1 ? float2(PushF(10),PushF(11)) : float2(PushF(12),PushF(13));
    return frac(p/Domain(c)+origin)*128+0.5;
}
// The sampler knows 256 places between two texels, and one texel is metres wide: seen through the lens those are stairs.
float3 Displacement(Texture2D<float4> disp, float2 texel, bool fine)
{
    if (!fine) return disp.SampleLevel(g_LinearWrap,texel/float2(128,774),0).xyz;
    const float2 t = texel-0.5, f = frac(t);
    const int3 a = int3(int2(floor(t)),0);
    // Each band has a row more than it needs, so only the columns wrap.
    const int x0 = (a.x+128)&127, x1 = (a.x+129)&127, y = max(a.y,0);
    return lerp(lerp(disp.Load(int3(x0,y,0)).xyz,disp.Load(int3(x1,y,0)).xyz,f.x),
                lerp(disp.Load(int3(x0,y+1,0)).xyz,disp.Load(int3(x1,y+1,0)).xyz,f.x),f.y);
}
// v15 CSWaterRippleSim. Integer scrolling preserves both time slices.
[numthreads(8,8,1)]
void CSWaterRippleSim(uint3 tid : SV_DispatchThreadID)
{
    Texture2D<float2> history = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float2> outputWave = ResourceDescriptorHeap[PushU(2)];
    int2 p = int2(tid.xy)+int2(PushF(5),PushF(6));
    if (PushU(7) || any(p<2) || any(p>253))
    {
        outputWave[tid.xy]=0;
        return;
    }
    float2 h = history[p];
    float sum = history[p+int2(1,0)].r+history[p-int2(1,0)].r+
                history[p+int2(0,1)].r+history[p-int2(0,1)].r;
    float height = (0.5*sum-h.g)*0.98;
    float2 pos = (float2(tid.xy)-127.5)*0.125;
    for (uint j=0;j<PushU(4);++j)
    {
        StructuredBuffer<float4> contacts = ResourceDescriptorHeap[PushU(3)];
        float4 c = contacts[j];
        float d = length(pos-c.xy)/c.z;
        height += (exp(-1.45*d*d)-0.55*exp(-4.5*(d-0.65)*(d-0.65)))*c.w*0.16;
    }
    outputWave[tid.xy]=float2(clamp(height,-0.15,0.15),h.x);
}

struct RiverRow { float4 center, tangent; float4 flow[33]; };

struct OceanVertex
{
    float4 clip : SV_Position;
    float3 pos : POSITION;
    float2 coord : TEXCOORD0;
    float4 prev : TEXCOORD1;
    float4 cur : TEXCOORD2;
    float cull : SV_CullDistance0;
    float4 current : TEXCOORD3;
    float2 cascadeUV : TEXCOORD4;
};

OceanVertex SurfaceVS(uint id : SV_VertexID, uint ring : SV_InstanceID)
{
    OceanVertex o = (OceanVertex)0;
    [branch] if (PushU(15))
    {
        StructuredBuffer<RiverRow> rows = ResourceDescriptorHeap[PushU(15)-1];
        uint index = ring+(id&1);
        float4 t = rows[index].tangent;
        float4 center = rows[index].center;
        o.pos = center.xyz;
        o.pos.xz += float2(t.y,-t.x)*center.w*(float(id>>1)/16-1);
        o.current = float4(rows[index].flow[id>>1].xyz,t.z);
        o.cascadeUV = float2(float(id>>1)/16-1,rows[index].flow[id>>1].w);
        o.coord = o.pos.xz;
        o.clip = mul(float4(o.pos,1),g_View.viewProj);
        o.cur = mul(float4(o.pos,1),g_View.viewProjNoJitter);
        o.prev = mul(float4(o.pos,1),g_View.prevViewProj);
        o.cull = 1-2*rows[ring+1].tangent.w;
        return o;
    }
    float2 dir;
    sincos(((id>>1)&255)*(TauOcean/256),dir.x,dir.y);
    float radius = 2*(exp2((ring+(id&1))*0.085)-1);
    float3 base = float3(g_View.cameraPos.x,PushF(6),g_View.cameraPos.z);
    base.xz += dir*radius;
    float4 centre = mul(float4(base,1),g_View.viewProj);
    o.cull = centre.w+32;
    if (o.cull<0) return o;
    // Smooth domain warp with a 4096 m period, continuous across origin shifts.
    float2 q = (base.xz+g_View.worldTile.xz)*(TauOcean/4096);
    o.coord = base.xz + 3*sin(q.yx*float2(13,17)+sin(q*23)) + 0.6*sin(q*59+q.yx*31);
    Texture2D<float4> disp = ResourceDescriptorHeap[PushU(1)];
    float3 now = base, prev = base;
    [unroll] for (uint c=0;c<3;c++)
    {
        float2 texel = OceanUV(o.coord,c)+float2(0,129*c);
        float weight = 1-smoothstep(Domain(c),Domain(c)*4,radius);
        now += weight*Displacement(disp,texel,radius<8);
        prev += weight*Displacement(disp,texel+float2(0,387),radius<8);
    }
    o.pos = now;
    o.clip = mul(float4(now,1),g_View.viewProj);
    o.cur = mul(float4(now,1),g_View.viewProjNoJitter);
    o.prev = mul(float4(prev,1),g_View.prevViewProj);
    return o;
}

struct Pixel { float4 color : SV_Target0; float2 velocity : SV_Target1; };
Pixel SurfacePS(OceanVertex i)
{
    Texture2D<float4> normals = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> bottom = ResourceDescriptorHeap[PushU(7)];
    float3 eye = g_View.cameraPos.xyz-i.pos;
    float dist = length(eye);
    float3 v = eye/dist;
    float3 slope = 0;
    [unroll] for (uint c=0;c<3;c++)
    {
        float2 uv = (OceanUV(i.coord,c)+float2(0,129*c))/float2(128,387);
        slope += normals.SampleLevel(g_LinearWrap,uv,0).xyz*(1-smoothstep(Domain(c)*2,Domain(c)*10,dist));
    }
    float3 n = normalize(float3(slope.x,max(0.45,1-slope.z),slope.y));
    float foam = smoothstep(0.32,0.72,slope.z);
    float3 r = reflect(-v,n);
    r.y = abs(r.y);
    float fresnel = 0.021+0.979*pow(1-saturate(dot(n,v)),5);
    float depth = g_View.cameraForward.w/max(bottom[uint2(i.clip.xy)],1e-7);
    float3 body = lerp(float3(0.007,0.07,0.105),float3(0.04,0.38,0.32),exp(-0.4*max(depth-i.cur.w,0)));
    float3 light = SkyIrradiance(float3(0,1,0))+g_View.sunColor.rgb*saturate(g_View.sunDirection.y)*0.22;
    float3 glint = g_View.sunColor.rgb*pow(saturate(dot(r,g_View.sunDirection.xyz)),600)*12;
    Pixel o;
    float3 water = lerp(body*light,SkyColorLod(r,0.13)+glint,fresnel);
    o.color = float4(lerp(water,light*0.86,foam),1);
    o.velocity = (i.prev.xy/max(i.prev.w,0.001)-i.cur.xy/i.cur.w)*float2(0.5,-0.5);
    return o;
}
