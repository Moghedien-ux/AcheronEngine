// Acheron Engine 4.0 — Ember GPU-Instanced HDR Particle & VFX Billboard Shader

cbuffer ParticleCB : register(b0)
{
    row_major float4x4 gViewProj;
    float4 gCamRight; // xyz: camera right vector
    float4 gCamUp;    // xyz: camera up vector
};

struct GpuParticleInstance
{
    float4 posAndSize;     // xyz: world pos, w: billboard radius
    float4 color;          // rgba: HDR linear color + opacity
    float4 rotAndShape;    // x: rotation rad, y: softness (0=spark, 1=soft puff), z: stretch, w: pad
};

StructuredBuffer<GpuParticleInstance> gParticles : register(t0);

struct PSIn
{
    float4 pos   : SV_Position;
    float2 uv    : TEXCOORD0;
    float4 color : COLOR0;
    float  shape : TEXCOORD1;
};

static const float2 kQuadCorners[6] =
{
    float2(-1.0, -1.0), float2(-1.0,  1.0), float2( 1.0,  1.0),
    float2(-1.0, -1.0), float2( 1.0,  1.0), float2( 1.0, -1.0)
};

PSIn VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    GpuParticleInstance p = gParticles[iid];
    float2 corner = kQuadCorners[vid % 6];

    float c = cos(p.rotAndShape.x);
    float s = sin(p.rotAndShape.x);
    float2 rotCorner = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
    rotCorner.y *= max(p.rotAndShape.z, 1.0);

    float3 worldPos = p.posAndSize.xyz
                    + gCamRight.xyz * (rotCorner.x * p.posAndSize.w)
                    + gCamUp.xyz    * (rotCorner.y * p.posAndSize.w);

    PSIn o;
    o.pos   = mul(float4(worldPos, 1.0), gViewProj);
    o.uv    = corner; // -1..+1
    o.color = p.color;
    o.shape = p.rotAndShape.y;
    return o;
}

float4 PSMain(PSIn input) : SV_Target
{
    float r2 = dot(input.uv, input.uv);
    if (r2 >= 1.0) discard;

    float r = sqrt(r2);
    // Sharp bright core for sparks/fire (shape ~ 0), smooth radial falloff for mist/smoke (shape ~ 1)
    float coreFalloff = pow(saturate(1.0 - r), lerp(2.4, 1.5, input.shape));
    float hotCore     = exp(-r2 * lerp(7.5, 2.2, input.shape));
    float alpha       = saturate(coreFalloff * input.color.a);
    float3 rgb        = input.color.rgb * (0.65 + hotCore * lerp(1.8, 0.35, input.shape));

    return float4(rgb, alpha);
}
