#include "Ocean.hlsl"
#include "Shading.hlsli"
#ifdef WATER_RT
#define kPi WaterHitPi
#include "RtHit.hlsli"
#undef kPi
#endif

float WaterNoise(float2 p)
{
    uint2 a = uint2(int2(floor(p))) & 4095;
    float2 f = frac(p);
    f = f*f*(3-2*f);
    uint4 i = (a.xxxx+uint4(0,1,0,1))&4095;
    i += ((a.yyyy+uint4(0,0,1,1))&4095)*4096;
    float4 h = float4(MixOcean(i.x),MixOcean(i.y),MixOcean(i.z),MixOcean(i.w))/4294967296.0;
    return lerp(lerp(h.x,h.y,f.x),lerp(h.z,h.w,f.x),f.y);
}

float3 WaterReflection(float3 p, float3 r, float rough, float dist, float3 sky,
                       Texture2D<float> depth, Texture2D<float4> scene)
{
    float share = RfShare(rough)*(1-smoothstep(12,48,dist))*smoothstep(0,0.12,r.y);
    [branch] if (share<=0) return sky;
    float3 start = p+float3(0,0.04,0);
    float4 clip = mul(float4(start,1),g_View.viewProj);
    float4 delta = mul(float4(r,0),g_View.viewProj);
    // Short, expanding screen march against the saved reversed depth.
    float t = 0.13;
    [loop] for (int j=0;j<12;j++,t*=1.53)
    {
        float4 q = clip+delta*t;
        float2 uv = q.xy/q.w*float2(0.5,-0.5)+0.5;
        if (q.w<=0 || any(uv<0) || any(uv>=1)) break;
        float dz = q.w-g_View.cameraForward.w/max(depth[uint2(uv*g_View.viewport)],1e-7);
        if (dz>=0 && dz<0.08+0.19*t)
            return lerp(sky,scene.SampleLevel(g_LinearClamp,uv,0).rgb,share);
    }
#ifdef WATER_RT
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_View.tlasSrv];
    RayDesc ray;
    ray.Origin = start;
    ray.Direction = r;
    ray.TMin = 0.03;
    ray.TMax = 60;
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> hit;
    hit.TraceRayInline(tlas,RAY_FLAG_NONE,255,ray);
    TRACE_RAY(hit)
    if (hit.CommittedStatus()==COMMITTED_TRIANGLE_HIT)
    {
        float3 c = ShadeReflectionHit(tlas,hit.CommittedInstanceID(),hit.CommittedPrimitiveIndex(),
            hit.CommittedTriangleBarycentrics(),hit.CommittedTriangleFrontFace(),start,r,
            hit.CommittedRayT(),EmitterReflection(rough));
        return lerp(sky,c,share);
    }
#endif
    return sky;
}

float3 FocusLines(float2 p, float t, float blur)
{
    float2 q = p+1.6*sin(p.yx*0.68+t)+0.75*cos(p*0.81-p.yx*0.4-t);
    float a = sin(q.x+t)+cos(q.y*1.17-t)+0.53*sin(dot(q,float2(0.71,0.93)));
    float b = cos(dot(q,float2(0.87,-0.63))+t)+sin(q.y+0.38*q.x-t*0.7);
    float3 split = float3(-0.027,0,0.027);
    float3 d = min(abs(a+split),abs(b-split));
    float3 intensity = exp2(-d*d/(0.019+blur*blur));
    return intensity*(0.4+1.6*exp2(-4*(a*a+b*b)));
}

// T12.4: the surface seen from below. Within 49 degrees of straight up the whole sky is squeezed into Snell's window; outside
// it the surface is a mirror of the water. Underwater.hlsl adds the water between it and the eye.
float3 WaterFromBelow(float3 p, float3 v, float3 n, float2 pixel, float3 light, float3 direct, float3 extinction, float foam,
                      Texture2D<float> bottom, Texture2D<float4> scene)
{
    float3 deep = light*float3(0.003,0.009,0.008)/extinction;
    // The mirror shows the bed and what stands on it, as far as the picture has them, through the water in between.
    float3 mirror = deep, r = reflect(-v,n);
    float4 clip = mul(float4(p,1),g_View.viewProj), delta = mul(float4(r,0),g_View.viewProj);
    float t0 = 0.25;
    [loop] for (int j=0;j<12;j++,t0*=1.45)
    {
        float4 q = clip+delta*t0;
        float2 at = q.xy/q.w*float2(0.5,-0.5)+0.5;
        if (q.w<=0 || any(at<0) || any(at>=1)) break;
        float dz = q.w-g_View.cameraForward.w/max(bottom[uint2(at*g_View.viewport)],1e-7);
        if (dz>=0 && dz<0.15+0.4*t0)
        {
            float2 e = saturate(min(at,1-at)*12);
            mirror = lerp(deep,scene.SampleLevel(g_LinearClamp,at,0).rgb,exp(-extinction*t0)*e.x*e.y);
            break;
        }
    }
    float c = saturate(dot(v,n)), k = 1-1.777*(1-c*c);
    if (k<=0) return mirror;
    float ct = sqrt(k);
    float a = (1.333*c-ct)/(1.333*c+ct), b = (c-1.333*ct)/(c+1.333*ct);
    float fresnel = 0.5*(a*a+b*b);
    float3 t = refract(-v,n,1.333);
    float2 uv = pixel*g_View.invViewport+mul(t+v,(float3x3)g_View.view).xy*float2(0.35,-0.35);
    float3 beyond = SkyColorLod(t,0.04)+direct*pow(saturate(dot(t,g_View.sunDirection.xyz)),700)*18;
    // What stands above the water, where the picture has it.
    if (all(uv>0) && all(uv<1) && bottom[uint2(uv*g_View.viewport)]>0) beyond = scene.SampleLevel(g_LinearClamp,uv,0).rgb;
    return lerp(lerp(beyond,light*0.35,0.7*foam),mirror,fresnel);
}

[earlydepthstencil]
Pixel WaterPS(OceanVertex i)
{
    Texture2D<float4> normals = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> bottom = ResourceDescriptorHeap[PushU(7)];
    Texture2D<float4> scene = ResourceDescriptorHeap[PushU(14)];
    float3 eye = g_View.cameraPos.xyz-i.pos;
    float dist = length(eye);
    float3 v = eye/dist;
    bool inland = PushU(15)!=0;
    float time = g_View.cameraPos.w;
    float2 xz = i.pos.xz+g_View.worldTile.xz;
    float phase = inland ? frac(time*0.67+0.32*WaterNoise(xz*0.23)) : 0;
    float phaseB = frac(phase+0.5);
    float blend = smoothstep(0,1,abs(phase*2-1));
    float2 offsetA = i.current.xy*((phase-0.5)/0.67);
    float2 offsetB = i.current.xy*((phaseB-0.5)/0.67);
    float4 slope = 0;
    [unroll] for (uint c=0;c<3;c++)
    {
        float2 uv = (OceanUV(i.coord-offsetA,c)+float2(0,129*c))/float2(128,387);
        float4 s = normals.SampleLevel(g_LinearWrap,uv,0);
        if (inland)
        {
            float2 uvB = (OceanUV(i.coord-offsetB,c)+float2(0,129*c))/float2(128,387);
            s = lerp(s,normals.SampleLevel(g_LinearWrap,uvB,0),blend);
        }
        slope += s*(1-smoothstep(Domain(c)*2,Domain(c)*10,dist));
    }
    float4 optics = g_View.fogVolumes[0];
    float wind = clamp(g_View.fogVolumes[1].x,0,30);
    float2 flow;
    sincos(radians(g_View.fogVolumes[1].y),flow.y,flow.x);
    float2 drift = inland ? xz-offsetA : xz-flow*time*wind*0.035;
    if (inland)
    {
        Texture2D<float2> wake = ResourceDescriptorHeap[asuint(g_View.fogVolumes[2].z)];
        float2 w = (i.pos.xz-g_View.fogVolumes[2].xy)/32+0.5;
        float2 d = float2(1.0/256,0);
        if (all(w>0) && all(w<1))
            slope.xy += 4*float2(wake.SampleLevel(g_LinearClamp,w-d,0).x-wake.SampleLevel(g_LinearClamp,w+d,0).x,
                                 wake.SampleLevel(g_LinearClamp,w-d.yx,0).x-wake.SampleLevel(g_LinearClamp,w+d.yx,0).x);
        slope.xy += i.current.w*i.current.xy/max(1,length(i.current.xy));
        slope.w = i.current.z;
    }
    float2 ripple = sin(drift*float2(31,43)+sin(drift.yx*19)+time*3);
    if (inland)
    {
        float2 other = xz-offsetB;
        ripple = lerp(ripple,sin(other*float2(31,43)+sin(other.yx*19)+time*3),blend);
    }
    slope.xy += ripple*0.022*saturate(wind/6)*(1-smoothstep(4,24,dist));
    float3 n = normalize(float3(slope.x,max(0.45,1-slope.z),slope.y));
    float3 sun = g_View.sunDirection.xyz;
    uint cascade;
    float3 direct = g_View.sunColor.rgb*CloudShadow(i.pos)*SunShadow(i.pos,n,cascade);
    float3 ambient = SkyIrradiance(float3(0,1,0));
    float3 light = ambient+direct*saturate(sun.y)*0.28;

    float3 facet = normalize(cross(ddx(i.pos),ddy(i.pos)));
    [branch] if (dot(v,facet)*facet.y<0 && abs(facet.y)>0.35)   // not the sheet of a waterfall
    {
        Pixel under;
        under.color = float4(WaterFromBelow(i.pos,v,-n,i.clip.xy,light,direct,max(0,optics.rgb)+0.025,saturate(slope.w),bottom,scene),1);
        under.velocity = (i.prev.xy/max(i.prev.w,0.001)-i.cur.xy/i.cur.w)*float2(0.5,-0.5);
        return under;
    }

    float2 screen = i.clip.xy*g_View.invViewport;
    float nearZ = g_View.cameraForward.w;
    float thickness = max(0,nearZ/max(bottom[uint2(i.clip.xy)],1e-7)-i.cur.w);
    float2 bend = mul(n,(float3x3)g_View.view).xy*float2(1,-1);
    float2 uv = screen+bend*min(0.045,0.17*thickness/dist);
    float z = nearZ/max(bottom[min(uint2(saturate(uv)*g_View.viewport),uint2(g_View.viewport)-1)],1e-7);
    if (z<i.cur.w || any(uv<=0) || any(uv>=1)) uv = screen;
    else thickness = z-i.cur.w;
    float path = min(100,thickness*dist/max(i.cur.w,0.01));
    float3 extinction = max(0,optics.rgb)+0.025;
    float3 tr = exp(-path*extinction);
    float3 bed = scene.SampleLevel(g_LinearClamp,uv,0).rgb;
    float2 ca = xz-v.xz*path;
    float h = path*max(0.15,v.y);
    float speed = inland ? length(i.current.xy) : 0;
    float blur = min(0.65,0.09*h+0.009*dist+0.3*saturate(speed));
    [branch] if (h<8 && dist<48)
    {
        float3 focus = lerp(FocusLines(ca*13,time*0.86,blur),
                            FocusLines(ca*6.7,-time*0.61,blur),smoothstep(0.5,3,h));
        bed *= 1+direct*(inland ? 0.075/(1+speed) : 0.29)*focus*exp(-h*0.61)*(1-smoothstep(20,48,dist));
    }
    float3 body = bed*tr+light*float3(0.003,0.009,0.008)*(1-tr)/extinction;
    float crest = saturate(slope.z*1.6+(inland ? 0 : 0.35*(i.pos.y-PushF(6))));
    body += max(0,optics.w)*direct*float3(0.012,0.18,0.13)*crest*pow(saturate(dot(v,-sun+n*0.55)),3);

    float3 r = reflect(-v,n);
    float rough = 0.075+wind*0.013+0.35*smoothstep(6,48,dist)+0.4*saturate(slope.w);
    float3 sky = SkyColorLod(float3(r.x,abs(r.y),r.z),min(0.55,rough));
    float3 reflected = WaterReflection(i.pos,r,rough,dist,sky,bottom,scene);
    float power = lerp(900,90,saturate(rough));
    reflected += direct*pow(saturate(dot(r,sun)),power)*power*0.022;
    float fresnel = 0.021+0.979*pow(1-saturate(dot(n,v)),5);
    float3 water = lerp(body,reflected,fresnel);

    float noise = 0.65*WaterNoise(drift*3)+0.35*WaterNoise(drift*17);
    if (inland)
    {
        float2 other = xz-offsetB;
        noise = lerp(noise,0.65*WaterNoise(other*3)+0.35*WaterNoise(other*17),blend);
    }
    float shore = 1-smoothstep(0,inland ? 0.32 : 0.7,path*max(0.2,v.y));
    if (inland) shore *= saturate(0.38*(speed-0.6)+0.8*i.current.w+slope.w)*smoothstep(0.28,0.7,noise);
    float coverage = max(shore,saturate(slope.w+0.3*slope.z));
    float foam = smoothstep(0.52,1.04,coverage*(0.5+noise));
    if (inland)
    {
        foam *= 0.72;
        float u = i.cascadeUV.x, t = i.cascadeUV.y;
        [branch] if (t>0 && t<=1)
        {
            // Flight time stretches details as vertical velocity increases.
            float ribbons = WaterNoise(float2(u*9,t*2-time*1.9));
            float threads = WaterNoise(float2(u*44+ribbons,t*5-time*5.2));
            float fine = WaterNoise(float2(u*132+threads,t*12-time*12.4));
            float density = 0.46*ribbons+0.32*threads+0.22*fine;
            float edge = 1-smoothstep(0.49,0.79,abs(u)+0.23*(0.5-ribbons));
            float mask = edge*smoothstep(0.21,0.54,density+0.12*(1-t));
            float air = smoothstep(0.06,0.8,t+0.35*(density-0.5));
            float3 sheet = lerp(water*0.6+light*float3(0.025,0.06,0.07),
                                light*(0.18+0.52*density*density),air);
            water = lerp(water,lerp(scene.SampleLevel(g_LinearClamp,screen,0).rgb,sheet,mask),smoothstep(0,0.12,t));
            foam = 0;
        }
        if (t>=1 && t<5)
        {
            float radius = length(float2(3*u,t-1));
            float rings = pow(saturate(cos(radius*13-time*8)),5);
            foam = max(foam,(1-smoothstep(0.4,3.8,radius))*(0.25+0.65*noise+0.24*rings));
        }
    }
    if (inland)
    {
        // No film with a hard rim: the last centimetres of depth and the outermost part of the strip let the bank through.
        float rim = min(smoothstep(0,0.05,path*v.y),1-smoothstep(0.86,0.99,abs(i.cascadeUV.x)));
        bool falling = i.cascadeUV.y>0 && i.cascadeUV.y<1;
        if (!falling) { water = lerp(scene.SampleLevel(g_LinearClamp,screen,0).rgb,water,rim); foam *= rim; }
    }
    Pixel o;
    o.color = float4(lerp(water,light*0.86,foam),1);
    o.velocity = (i.prev.xy/max(i.prev.w,0.001)-i.cur.xy/i.cur.w)*float2(0.5,-0.5);
    return o;
}
