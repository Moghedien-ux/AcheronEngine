#include "OceanSystem.h"
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <bit>
#include <cmath>

namespace acheron::world
{
    namespace
    {
        constexpr float tau = 6.28318530718f;
        u32 mixOcean(u32 n)
        {
            n ^= n >> 16;
            n *= 0x7feb352du;
            n ^= n >> 15;
            return n * 0x846ca68bu;
        }
    }

    // Independent Fourier synthesis for occasional buoyancy samples. Sum
    // both conjugates at once, choosing the one travelling downwind.
    Vec3 OceanComponent::displacement(f64 x, f64 z, f32 seconds) const
    {
        const float u = std::cos(heading*tau/360), v = std::sin(heading*tau/360);
        const float speed = std::clamp(wind, 0.f, 30.f);
        Vec3 d{};
        for (int c = 0; c < 3; ++c)
        {
            const float size = domain(c), dk = tau/size;
            const float px = static_cast<float>(std::remainder(x, size)/size);
            const float pz = static_cast<float>(std::remainder(z, size)/size);
            for (int j = -48; j <= 48; ++j)
            for (int i = -48; i <= 48; ++i)
            {
                const float a = static_cast<float>(i), b = static_cast<float>(j);
                const float along = a*u+b*v;
                const float r = std::sqrt(a*a+b*b);
                if (along <= 0 || r > 48 || (c && r <= 7)) continue;
                const float w = r*dk, q = 9.81f/(w*std::max(0.01f,speed*speed));
                const float amp = 0.084f*std::min(speed/7,1.f)*dk*(along/r)*std::exp(-0.5f*q*q)/(w*w);
                const float rnd = static_cast<float>(mixOcean((i+64)+(j+64)*128+c*16384)&65535)/65536;
                const float phase = tau*(rnd+a*px+b*pz)-std::sqrt(9.81f*w)*seconds;
                const float chop = -amp*std::sin(phase)*std::clamp(choppiness,0.f,2.f)/r;
                d.x += a*chop;
                d.y += amp*std::cos(phase);
                d.z += b*chop;
            }
        }
        return d;
    }

    f32 OceanComponent::waveHeight(f64 x, f64 z, f32 seconds) const
    {
        Vec3 d{};
        // Invert the horizontal displacement for a fixed world-space point.
        for (int step=0; step<3; ++step)
        {
            const double a = x-d.x, b = z-d.z;
            const double u = std::remainder(a,4096.0)*tau/4096;
            const double v = std::remainder(b,4096.0)*tau/4096;
            d = displacement(a+3*std::sin(v*13+std::sin(u*23))+0.6*std::sin(u*59+v*31),
                             b+3*std::sin(u*17+std::sin(v*23))+0.6*std::sin(v*59+u*31), seconds);
        }
        return seaLevel+d.y;
    }

    f32 OceanComponent::domain(int c) const
    {
        return std::clamp(c==0 ? swell : c==1 ? waves : ripples, 1.f, 1024.f);
    }
}

namespace acheron::render::detail
{
    using namespace gfx;
    using world::OceanComponent;
    static u32 bits(f32 f) { return std::bit_cast<u32>(f); }

    OceanSystem::OceanSystem(GfxDevice& dev) : device(dev)
    {
        auto& pc = device.pipelines();
        ripple = pc.createCompute({"Water.Ripples", {"World/Ocean.hlsl","CSWaterRippleSim","cs_6_6"}});
        rows = pc.createCompute({"Ocean.Rows", {"World/Ocean.hlsl","Rows","cs_6_6"}});
        columns = pc.createCompute({"Ocean.Columns", {"World/Ocean.hlsl","Columns","cs_6_6"}});
        normals = pc.createCompute({"Ocean.Normals", {"World/Ocean.hlsl","Normals","cs_6_6"}});
        bottom = pc.createCompute({"Ocean.Bottom", {"World/Ocean.hlsl","Bottom","cs_6_6"}});
        under = pc.createCompute({"Water.Under", {"World/Underwater.hlsl","UnderwaterCS","cs_6_6"}});
        GraphicsPipelineDesc g{};
        g.name = "Ocean.Surface";
        g.vs = {"World/Ocean.hlsl","SurfaceVS","vs_6_6"};
        g.ps = {"World/Ocean.hlsl","SurfacePS","ps_6_6"};
        g.renderTargetCount = 2;
        g.renderTargetFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        g.renderTargetFormats[1] = DXGI_FORMAT_R16G16_FLOAT;
        g.depthFormat = DXGI_FORMAT_D32_FLOAT;
        g.cullMode = D3D12_CULL_MODE_NONE;
        surface = pc.createGraphics(g);
        g.name = "Ocean.Water";
        g.ps = {"World/Water.hlsl","WaterPS","ps_6_6"};
        shaded = pc.createGraphics(g);
        if (device.caps().supportsRaytracing())
        {
            g.name = "Ocean.WaterRT";
            g.ps = {"World/WaterRT.hlsl","WaterPS","ps_6_6"};
            traced = pc.createGraphics(g);
        }
    }

    OceanSystem::~OceanSystem()
    {
        for (auto p : {rows,columns,normals,bottom,surface,shaded,traced,ripple,under}) if (p.isValid()) device.pipelines().destroy(p);
    }

    bool OceanSystem::intersectsWater(Vec3 p, float radius) const
    {
        for (usize i=1;i<grid.size();++i)
        {
            const auto& row=grid[i];
            if (row.tangent.w>0) continue;
            const auto a=grid[i-1].center,b=row.center;
            const float dx=b.x-a.x,dz=b.z-a.z;
            float t=std::clamp(((p.x-a.x)*dx+(p.z-a.z)*dz)/std::max(0.0001f,dx*dx+dz*dz),0.f,1.f);
            if (std::abs(p.y-std::lerp(a.y,b.y,t))>radius) continue;
            const float x=p.x-std::lerp(a.x,b.x,t),z=p.z-std::lerp(a.z,b.z,t);
            // Lake strips span chords, so only extend along the row normal by the contact radius.
            const float along=x*row.tangent.x+z*row.tangent.y;
            const float across=x*row.tangent.y-z*row.tangent.x;
            if (std::abs(along)<=radius && std::abs(across)<=std::lerp(a.w,b.w,t)+radius) return true;
        }
        return false;
    }

    std::optional<float> OceanSystem::inlandLevel(Vec3 p) const
    {
        std::optional<float> level;
        for (usize i=1;i<grid.size();++i)
        {
            const auto& row=grid[i];
            if (row.tangent.w>0) continue;
            const auto a=grid[i-1].center,b=row.center;
            const float dx=b.x-a.x,dz=b.z-a.z;
            const float t=((p.x-a.x)*dx+(p.z-a.z)*dz)/std::max(0.0001f,dx*dx+dz*dz);
            if (t<-0.1f || t>1.1f) continue;
            const float s=std::clamp(t,0.f,1.f), y=std::lerp(a.y,b.y,s);
            const float across=(p.x-std::lerp(a.x,b.x,s))*row.tangent.y-(p.z-std::lerp(a.z,b.z,s))*row.tangent.x;
            // Close above the surface counts: the lens may dip in at its lower edge.
            if (std::abs(across)>std::lerp(a.w,b.w,s) || p.y>y+0.6f || p.y<y-60) continue;
            if (!level || y<*level) level=y;
        }
        return level;
    }

    InlandFrame OceanSystem::prepare(world::Scene& scene, DVec3 origin)
    {
        using namespace world;
        auto& reg=scene.registry();
        grid.clear();
        Vec4 rocks[32];
        u32 count=0;
        reg.each<WaterObstacleComponent,TransformComponent>([&](ecs::EntityId, WaterObstacleComponent& rock, TransformComponent& t) {
            if (count<32) rocks[count++]=Vec4((t.worldPosition-origin).toFloat(),rock.radius);
        });
        auto append=[&](Vec4 p,float dx,float dz,float speed,float grade,bool first,float fall=0.f) {
            // Mark the first row so the vertex shader culls connecting strips.
            auto& row=grid.emplace_back();
            row.center=p;
            row.tangent={dx,dz,grade,first ? 1.f : 0.f};
            for (int j=0;j<=32;++j)
            {
                float u=float(j)/16-1;
                float x=p.x+dz*p.w*u,z=p.z-dx*p.w*u;
                float s=speed*(1-0.65f*u*u)*std::sqrt(1+8*std::max(0.f,grade));
                float vx=dx*s,vz=dz*s,foam=std::clamp(grade*1.1f,0.f,1.f);
                // Potential flow about a cylinder: radial component vanishes at the wall.
                for (u32 k=0;k<count && speed>0;++k)
                {
                    Vec4 r=rocks[k];
                    if (std::abs(p.y-r.y)>r.w) continue;
                    float a=x-r.x,b=z-r.z,d2=std::max(0.001f,a*a+b*b);
                    float q=std::min(1.f,r.w*r.w/d2), radial=2*(a*vx+b*vz)/d2;
                    vx+=q*(vx-a*radial);
                    vz+=q*(vz-b*radial);
                    float along=(a*dx+b*dz)/r.w, side=std::abs(a*dz-b*dx)/r.w;
                    float gap=along<0 ? std::abs(std::sqrt(d2)/r.w-1) : std::abs(side-1-0.21f*along);
                    float strength=std::clamp(s,0.f,1.f)*std::clamp(1-0.21f*along,0.f,1.f);
                    foam=std::max(foam,strength*std::max(0.f,1-gap*2.35f));
                }
                row.flow[j]={vx,vz,foam,fall};
            }
        };
        reg.each<RiverComponent>([&](ecs::EntityId e,RiverComponent& river) {
            waterCurve(scene,e,origin,knots,path,&flight);
            for (usize j=0;j<path.size();++j)
            {
                auto a=path[j ? j-1 : 0],b=path[std::min(j+1,path.size()-1)];
                float len=std::max(0.001f,std::hypot(b.x-a.x,b.z-a.z));
                append(path[j],(b.x-a.x)/len,(b.z-a.z)/len,river.speed,(a.y-b.y)/len,j==0,flight[j]);
            }
        });
        reg.each<LakeComponent>([&](ecs::EntityId e,LakeComponent&) {
            waterCurve(scene,e,origin,knots,path);
            auto p=path.front();
            for (int j=0;j<=64;++j)
            {
                float a=float(j)*3.14159265f/64;
                append({p.x,p.y,p.z-p.w*std::cos(a),p.w*std::sin(a)},0,1,0,0,j==0);
            }
        });
        InlandFrame f{};
        if (grid.size()>1 && device.pipelines().get(ripple))
        {
            f.map=device.uploadFrameStructured(grid.data(),u32(grid.size()));
            if (f.map!=kInvalidIndex) f.strips=u32(grid.size()-1);
        }
        return f;
    }

    struct OceanStep { RGTexture src, dst, history; };

    RGTexture OceanSystem::simulate(RenderGraph& graph, const OceanComponent& o, f32 time, f32 previousTime, bool impulse)
    {
        RGTexture data{};
        for (bool vertical : {false,true})
        {
            const auto pipe = vertical ? columns : rows;
            const auto& pass = graph.addPass<OceanStep>(vertical ? "Ocean FFT Y" : "Ocean Spectrum FFT X", RGQueue::Graphics,
                [&](RGBuilder& b, OceanStep& d) {
                    b.computePass();
                    if (vertical) d.src = b.read(data);
                    RGTextureDesc t{};
                    t.width = 128;
                    t.height = vertical ? 774 : 768;
                    t.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    d.dst = b.write(b.createTexture(vertical ? "OceanDisplacement" : "OceanRows",t),RGAccess::UnorderedAccess);
                },
                [=](const OceanStep& d, RGContext& ctx) {
                    auto& cmd = ctx.cmd;
                    cmd.setPipeline(pipe);
                    if (!cmd.hasValidPipeline()) return;
                    const float angle = o.heading*6.28318530718f/360;
                    const u32 args[] = {vertical ? ctx.srv(d.src) : 0, ctx.uav(d.dst),
                        bits(o.domain(0)),bits(o.domain(1)),bits(o.domain(2)),bits(std::cos(angle)),bits(std::sin(angle)),
                        bits(std::clamp(o.wind,0.f,30.f)),bits(std::clamp(o.choppiness,0.f,2.f)),bits(time),u32(impulse),bits(previousTime)};
                    cmd.setPushConstants(args,12);
                    cmd.dispatch(128,6);
                });
            data = pass.dst;
        }
        return data;
    }

    bool OceanSystem::draw(RenderGraph& graph, const WorldViewCB& cb, const AtmosphereFrame& sky,
                           const WaterInputs& water, const OceanComponent& o,
                           DVec3 origin, f32 previousTime, u32 width, u32 height,
                           RGTexture& color, RGTexture& depth, RGTexture& velocity, RGTexture& wet)
    {
        for (auto p : {rows,columns,normals,bottom,surface})
            if (!p.isValid() || !device.pipelines().get(p)) return false;
        if (!water.inland.sea && !water.inland.strips) return false;
        const bool advanced = water.copy.isValid() && device.pipelines().get(shaded);
        const bool rt = advanced && water.tlas.isValid() && traced.isValid() && device.pipelines().get(traced);
        const auto pipeline = rt ? traced : advanced ? shaded : surface;
        RGTexture background{};
        if (advanced)
        {
            // T8.3 mip zero, before fog. Water uses sharp, distorted transmission.
            background = graph.addPass<OceanStep>("Ocean Refraction Copy", RGQueue::Graphics,
                [&](RGBuilder& b, OceanStep& d) {
                    b.computePass();
                    RGTextureDesc t{};
                    t.width = width;
                    t.height = height;
                    t.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    d.src = b.read(color);
                    d.dst = b.write(b.createTexture("OceanBackground",t),RGAccess::UnorderedAccess);
                },
                [=](const OceanStep& d, RGContext& ctx) {
                    ctx.cmd.setPipeline(water.copy);
                    ctx.cmd.setViewConstants(cb);
                    const u32 args[] = {ctx.srv(d.src),ctx.uav(d.dst),width,height};
                    ctx.cmd.setPushConstants(args,4);
                    ctx.cmd.dispatch((width+7)/8,(height+7)/8);
                }).dst;
        }
        const auto inland=water.inland;
        RGTexture waves{};
        if (inland.strips)
        {
            const auto pipe=ripple;
            waves=graph.addPass<OceanStep>("River Ripples",RGQueue::Graphics,
                [&](RGBuilder& b, OceanStep& d) {
                    b.computePass();
                    d.src=b.read(inland.previous);
                    d.dst=b.write(inland.next,RGAccess::UnorderedAccess);
                },[=](const OceanStep& d,RGContext& ctx) {
                    ctx.cmd.setPipeline(pipe);
                    const u32 args[]={ctx.srv(d.src),ctx.uav(d.dst),inland.impulseSrv,inland.count,
                                      bits(inland.center.z),bits(inland.center.w),u32(inland.reset)};
                    ctx.cmd.setPushConstants(args,7);
                    ctx.cmd.dispatch(32,32,1);
                }).dst;
        }
        const auto displacement = simulate(graph,o,cb.cameraPos.w,previousTime,false);
        auto compute = [&](bool slopes) {
            const auto pipe = slopes ? normals : bottom;
            return graph.addPass<OceanStep>(slopes ? "Ocean Normals" : "Ocean Bottom Depth",RGQueue::Graphics,
                [&](RGBuilder& b, OceanStep& d) {
                    b.computePass();
                    d.src = b.read(slopes ? displacement : depth);
                    if (slopes && advanced) d.history = b.write(water.foam,RGAccess::UnorderedAccess);
                    RGTextureDesc t{};
                    t.width = slopes ? 128 : width;
                    t.height = slopes ? 387 : height;
                    t.format = slopes ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R32_FLOAT;
                    d.dst = b.write(b.createTexture(slopes ? "OceanNormals" : "OceanDepth",t),RGAccess::UnorderedAccess);
                },
                [=](const OceanStep& d, RGContext& ctx) {
                    auto& cmd = ctx.cmd;
                    cmd.setPipeline(pipe);
                    const u32 args[] = {ctx.srv(d.src),ctx.uav(d.dst),bits(o.domain(0)),bits(o.domain(1)),bits(o.domain(2)),
                        d.history.isValid() ? ctx.uav(d.history) : kInvalidIndex,
                        bits(water.keepFoam ? std::exp(-2.f*std::abs(cb.cameraPos.w-previousTime)) : 0.f)};
                    cmd.setPushConstants(args,7);
                    if (slopes) cmd.dispatch(16,16,3);
                    else cmd.dispatch((width+7)/8,(height+7)/8);
                }).dst;
        };
        const auto slope = compute(true), floorDepth = compute(false);
        struct Draw { RGTexture disp, slope, floor, color, depth, velocity, scene, waves; FogInputs light; RGBuffer tlas; };
        const auto& pass = graph.addPass<Draw>(inland.strips ? "River Surface" : "Ocean Surface",RGQueue::Graphics,
            [&](RGBuilder& b, Draw& d) {
                sky.readSky(b);
                if (advanced)
                {
                    d.scene = b.read(background);
                    const auto& l = water.lighting;
                    if (l.atlas.isValid()) d.light.atlas = b.read(l.atlas);
                    if (l.vsmPool.isValid())
                    {
                        d.light.vsmPool = b.read(l.vsmPool);
                        d.light.vsmTable = b.read(l.vsmTable);
                        d.light.vsmTags = b.read(l.vsmTags);
                    }
                    if (rt)
                    {
                        d.tlas = b.read(water.tlas,RGAccess::AccelerationStructure);
                        if (l.ddgiIrr.isValid())
                        {
                            d.light.ddgiIrr = b.read(l.ddgiIrr);
                            d.light.ddgiVis = b.read(l.ddgiVis);
                            if (l.ddgiProbe.isValid()) d.light.ddgiProbe = b.read(l.ddgiProbe);
                        }
                    }
                }
                if (inland.strips) d.waves=b.read(waves);
                d.disp = b.read(displacement);
                d.slope = b.read(slope);
                d.floor = b.read(floorDepth);
                d.color = b.write(color,RGAccess::RenderTarget);
                d.depth = b.write(depth,RGAccess::DepthWrite);
                d.velocity = b.write(velocity,RGAccess::RenderTarget);
            },
            [=](const Draw& d, RGContext& ctx) {
                auto& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE targets[] = {ctx.rtv(d.color),ctx.rtv(d.velocity)};
                const auto ds = ctx.dsv(d.depth);
                cmd.setRenderTargets(targets,&ds);
                cmd.setViewportAndScissor(width,height);
                cmd.setPipeline(pipeline);
                auto view = cb;
                const auto& l = d.light;
                if (l.atlas.isValid()) view.shadowAtlasSrv = ctx.srv(l.atlas);
                if (l.vsmPool.isValid())
                {
                    view.vsmPoolSrv = ctx.srv(l.vsmPool);
                    view.vsmPageTableSrv = ctx.srv(l.vsmTable);
                    view.vsmTagSrv = ctx.srv(l.vsmTags);
                }
                if (rt) view.tlasSrv = ctx.srv(d.tlas);
                if (l.ddgiIrr.isValid())
                {
                    view.ddgiIrradianceSrv = ctx.srv(l.ddgiIrr);
                    view.ddgiVisibilitySrv = ctx.srv(l.ddgiVis);
                    if (l.ddgiProbe.isValid()) view.ddgiProbeSrv = ctx.srv(l.ddgiProbe);
                }
                // Pass-local constants. Fog injection uses its own unmodified CB.
                view.fogVolumes[0] = {o.absorption.x,o.absorption.y,o.absorption.z,o.crestGlow};
                view.fogVolumes[1] = {o.wind,o.heading,0,0};
                if (inland.strips)
                {
                    view.fogVolumes[2]=inland.center;
                    view.fogVolumes[2].z=std::bit_cast<float>(ctx.srv(d.waves));
                }
                cmd.setViewConstants(view);
                u32 args[15] = {ctx.srv(d.disp),ctx.srv(d.slope),bits(o.domain(0)),bits(o.domain(1)),bits(o.domain(2)),
                                bits(o.seaLevel),ctx.srv(d.floor)};
                for (int c=0;c<3;c++)
                {
                    args[7+2*c] = bits(static_cast<float>(std::remainder(origin.x,o.domain(c))/o.domain(c)));
                    args[8+2*c] = bits(static_cast<float>(std::remainder(origin.z,o.domain(c))/o.domain(c)));
                }
                if (advanced) args[13] = ctx.srv(d.scene);
                cmd.setPushConstants(args,15);
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
                if (inland.sea) cmd.draw(514,160);
                if (inland.strips)
                {
                    args[14]=inland.map+1;
                    cmd.setPushConstants(args,15);
                    cmd.draw(66,inland.strips);
                }
            });
        color = pass.color;
        depth = pass.depth;
        velocity = pass.velocity;

        // ---- T12.4: the water between the eye and everything else ----
        if (advanced && water.under && device.pipelines().get(under))
        {
            struct Under { RGTexture disp, depth, color, mask; FogInputs light; };
            const auto pipe = under;
            const auto& u = graph.addPass<Under>("Underwater",RGQueue::Graphics,
                [&](RGBuilder& b, Under& d) {
                    b.computePass();
                    sky.readSky(b);
                    const auto& l = water.lighting;
                    if (l.atlas.isValid()) d.light.atlas = b.read(l.atlas);
                    if (l.vsmPool.isValid())
                    {
                        d.light.vsmPool = b.read(l.vsmPool);
                        d.light.vsmTable = b.read(l.vsmTable);
                        d.light.vsmTags = b.read(l.vsmTags);
                    }
                    d.disp = b.read(displacement);
                    d.depth = b.read(depth);
                    d.color = b.write(color,RGAccess::UnorderedAccess);
                    RGTextureDesc t{};
                    t.width = width;
                    t.height = height;
                    t.format = DXGI_FORMAT_R8_UNORM;
                    d.mask = b.write(b.createTexture("WetPixels",t),RGAccess::UnorderedAccess);
                },
                [=](const Under& d, RGContext& ctx) {
                    auto& cmd = ctx.cmd;
                    cmd.setPipeline(pipe);
                    if (!cmd.hasValidPipeline()) return;
                    auto view = cb;
                    if (d.light.atlas.isValid()) view.shadowAtlasSrv = ctx.srv(d.light.atlas);
                    if (d.light.vsmPool.isValid())
                    {
                        view.vsmPoolSrv = ctx.srv(d.light.vsmPool);
                        view.vsmPageTableSrv = ctx.srv(d.light.vsmTable);
                        view.vsmTagSrv = ctx.srv(d.light.vsmTags);
                    }
                    view.fogVolumes[0] = {o.absorption.x,o.absorption.y,o.absorption.z,0};
                    view.fogVolumes[1] = {o.wind,o.heading,water.underSea ? 1.f : 0.f,0};
                    cmd.setViewConstants(view);
                    u32 args[14] = {ctx.srv(d.disp),ctx.uav(d.mask),bits(o.domain(0)),bits(o.domain(1)),bits(o.domain(2)),
                                    bits(water.underLevel),ctx.srv(d.depth)};
                    for (int c=0;c<3;c++)
                    {
                        args[7+2*c] = bits(static_cast<float>(std::remainder(origin.x,o.domain(c))/o.domain(c)));
                        args[8+2*c] = bits(static_cast<float>(std::remainder(origin.z,o.domain(c))/o.domain(c)));
                    }
                    args[13] = ctx.uav(d.color);
                    cmd.setPushConstants(args,14);
                    cmd.dispatch((width+7)/8,(height+7)/8);
                });
            color = u.color;
            wet = u.mask;
        }
        return advanced;
    }

    bool OceanSystem::selfTest()
    {
        if (!device.pipelines().get(rows) || !device.pipelines().get(columns)) return false;
        OceanComponent o{};
        o.choppiness = 0;
        o.swell = 256;
        o.waves = 64;
        o.ripples = 16;
        constexpr f32 time = 3.25f;
        BufferDesc bd{};
        bd.size = 7*512;
        bd.usage = BufferUsage::None;
        bd.memory = MemoryType::Readback;
        bd.name = "OceanTest";
        auto buffer = device.createBuffer(bd);
        RenderGraph graph(device);
        graph.reset();
        auto rb = graph.importBuffer(buffer);
        for (bool impulse : {true,false})
        {
            auto tex = simulate(graph,o,time,time,impulse);
            struct Read { RGTexture src; RGBuffer dst; };
            graph.addPass<Read>("Ocean Test",RGQueue::Graphics,
                [&](RGBuilder& b, Read& d) {
                    d.src = b.read(tex,RGAccess::CopySource);
                    rb = d.dst = b.write(rb,RGAccess::CopyDest);
                    b.sideEffect();
                },
                [impulse](const Read& d, RGContext& ctx) {
                    D3D12_TEXTURE_COPY_LOCATION dst{},src{};
                    dst.pResource = ctx.buffer(d.dst).resource.Get();
                    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dst.PlacedFootprint.Footprint = {DXGI_FORMAT_R16G16B16A16_FLOAT,1,1,1,256};
                    src.pResource = ctx.texture(d.src).resource.Get();
                    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    ctx.cmd.flushBarriers();
                    for (u32 c=0;c<(impulse ? 1u : 3u);++c)
                    {
                        const u32 x = 1u<<(2*c), y = 129*c+2*x;
                        dst.PlacedFootprint.Offset = impulse ? 0 : (1+c)*512;
                        const D3D12_BOX box{x,y,0,x+1,y+1,1};
                        ctx.cmd.native()->CopyTextureRegion(&dst,0,0,0,&src,&box);
                        if (!impulse)
                        {
                            dst.PlacedFootprint.Offset += 3*512;
                            const D3D12_BOX zero{0,129*c,0,1,129*c+1,1};
                            ctx.cmd.native()->CopyTextureRegion(&dst,0,0,0,&src,&zero);
                        }
                    }
                });
        }
        graph.execute();
        device.waitIdle(); // isolated self-test only
        auto sample = [&](int slot) {
            const u16 h = reinterpret_cast<const u16*>(device.get(buffer).mapped)[slot*256+1];
            const int exponent = (h>>10)&31;
            return std::ldexp(float((h&1023)+(exponent ? 1024 : 0))*(h&32768 ? -1.f : 1.f),std::max(exponent,1)-25);
        };
        const float dc = sample(0), gpu = sample(1)+sample(2)+sample(3);
        const float atOrigin = sample(4)+sample(5)+sample(6);
        device.destroy(buffer);
        const float cpu = o.displacement(2,4,time).y;
        const float height = o.waveHeight(0,0,time);
        ACH_LOG_INFO("Ocean","FFT DC {}, height CPU {} GPU {}, offset CPU {} GPU {}",dc,height,atOrigin,cpu,gpu);
        return dc==1 && std::abs(height-atOrigin)<0.002f && std::abs(cpu-gpu)<0.002f;
    }
}
