// T12.4: what a camera in the water sees. Per pixel: is the near plane below the surface here? Then everything up to the
// nearest thing in the depth buffer (a rock, the bed, or the surface from below) lies in water.
//   colour   Beer-Lambert absorption along the view and along the light's way down (same coefficients as Water.hlsl)
//   shafts   a short march; sunlight at each step is what the waves above focus there, behind the scene's shadow maps
//   caustics the same focus lines on everything that stands in the water
// The mask tells the fog pass which pixels are not in air.
#include "Water.hlsl"

// push: as SurfaceVS up to [13]; [2] mask UAV, [7] depth SRV, [14] colour UAV. fogVolumes[1].z: 1 = sea with waves, 0 = flat at [6].
float SeaHeight(float2 xz, float radius, bool fine)
{
    if (g_View.fogVolumes[1].z<0.5) return PushF(6);
    Texture2D<float4> disp = ResourceDescriptorHeap[PushU(1)];
    float3 d = 0;
    // The waves also move sideways: find the point that ends up here.
    [unroll] for (uint k=0;k<3;k++)
    {
        float2 b = xz-d.xz;
        float2 q = (b+g_View.worldTile.xz)*(TauOcean/4096);
        float2 at = b+3*sin(q.yx*float2(13,17)+sin(q*23))+0.6*sin(q*59+q.yx*31);
        d = 0;
        [unroll] for (uint c=0;c<3;c++) d += (1-smoothstep(Domain(c),Domain(c)*4,radius))*Displacement(disp,OceanUV(at,c)+float2(0,129*c),fine);
    }
    return PushF(6)+d.y;
}

float3 Focus(float2 p, float depth, float time)
{
    // Fine lines near the surface, broad ones below; both only where they change over.
    float blur = min(0.7,0.05+0.05*depth), broad = smoothstep(0.5,3,depth);
    float3 lines = 0;
    [branch] if (broad<1) lines += (1-broad)*FocusLines(p*13,time*0.86,blur);
    [branch] if (broad>0) lines += broad*FocusLines(p*6.7,-time*0.61,blur);
    return lines;
}

[numthreads(8,8,1)]
void UnderwaterCS(uint2 id : SV_DispatchThreadID)
{
    if (any(float2(id)>=g_View.viewport)) return;
    RWTexture2D<float> mask = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> color = ResourceDescriptorHeap[PushU(14)];
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(7)];
    float2 ndc = (float2(id)+0.5)*g_View.invViewport*float2(2,-2)+float2(-1,1);
    float4 q = mul(float4(ndc,1,1),g_View.invViewProj);
    float3 cam = g_View.cameraPos.xyz, lens = q.xyz/q.w;
    float above = lens.y-SeaHeight(lens.xz,0,false), film = 0.010*g_View.cameraForward.w;
    [branch] if (abs(above)<0.06) above = lens.y-SeaHeight(lens.xz,0,true);
    mask[id] = above<=0 ? 1 : 0;
    if (above>film) return;
    float3 c = color[id].rgb;
    if (above>0)
    {
        // Water creeps up the lens: a thin dark line with a bright upper edge.
        float t = above/film;
        color[id] = float4(c*lerp(0.45,1.25,t*t),1);
        return;
    }
    float3 dir = normalize(lens-cam), sun = g_View.sunDirection.xyz;
    float d = depth[id], time = g_View.cameraPos.w;
    float3 hit = cam+dir*120;
    if (d>0)
    {
        float4 h = mul(float4(ndc,d,1),g_View.invViewProj);
        hit = h.xyz/h.w;
    }
    float path = min(120,length(hit-cam));
    // The rest of the meniscus, below the line: a dark rim that also covers the few millimetres by which the triangles of the
    // surface miss the true height of the waves. There the surface would be seen from above, without any water before it.
    float rim = saturate(-above/(0.07*g_View.cameraForward.w));
    if (rim<1) path = max(path,2.5);
    float3 extinction = max(0,g_View.fogVolumes[0].rgb)+0.025;
    float3 scatter = float3(0.003,0.009,0.008);
    // The sun's way in water is steeper; less gets in when it is low.
    float3 down = float3(sun.x,0,sun.z)/1.333;
    down.y = sqrt(max(0.05,1-dot(down.xz,down.xz)));
    float enter = g_View.sunDirection.w>0 ? 1-(0.021+0.979*pow(1-saturate(sun.y),5)) : 0;
    float3 direct = g_View.sunColor.rgb*CloudShadow(cam)*enter*smoothstep(0,0.05,sun.y);
    float3 ambient = SkyIrradiance(float3(0,1,0));

    // Depth below the surface right there: the surface itself is no receiver, also in a trough.
    float under = d>0 ? SeaHeight(hit.xz,length(hit.xz-cam.xz),false)-hit.y : 0;
    float receives = smoothstep(0.06,0.22,under);
    if (receives>0)
    {
        // Light that reached it came through water too, focused by the waves.
        float3 lit = direct*saturate(sun.y)*SunShadowPoint(hit-dir*0.02);
        float3 share = lit/(lit+ambient+1e-4);
        float3 focus = Focus(hit.xz+g_View.worldTile.xz+down.xz/down.y*under,under,time);
        c *= lerp(1,share*exp(-extinction*under/down.y)*lerp(1,0.55+1.3*focus,exp(-0.12*under))+(1-share)*exp(-extinction*under),receives);
    }

    float noise = frac(52.9829189*frac(dot(float2(id)+float(g_View.frameIndex&63u)*5.588238,float2(0.06711056,0.00583715))));
    float cosine = dot(dir,sun), phase = lerp(1,(1-0.49)/pow(1.49-1.4*cosine,1.5),0.7);
    float3 sum = 0, seen = 1;
    float from = 0, reach = min(path,60);
    [loop] for (uint i=0;i<8;i++)
    {
        float to = reach*pow((i+1)/8.0,1.7), len = to-from;
        float3 p = cam+dir*(from+len*noise);
        float deep = max(0,PushF(6)-p.y);
        float shaft = Focus(p.xz+g_View.worldTile.xz+down.xz/down.y*deep,deep+0.12*from,time).g;
        float3 light = ambient*exp(-extinction*deep)+
                       direct*(phase*(0.35+1.4*shaft)*SunShadowPoint(p))*exp(-extinction*deep/down.y);
        float3 through = exp(-extinction*len);
        sum += seen*light*(1-through)/extinction;
        seen *= through;
        from = to;
    }
    color[id] = float4((c*exp(-extinction*path)+sum*scatter)*lerp(0.38,1,rim*rim*(3-2*rim)),1);
}
