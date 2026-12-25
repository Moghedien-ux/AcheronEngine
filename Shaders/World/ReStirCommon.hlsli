#ifndef ACHERON_RESTIR_COMMON_HLSLI
#define ACHERON_RESTIR_COMMON_HLSLI
// T9.7: packing of the surface the material resolve hands to the ReSTIR passes and their denoiser
// (layout: ReStir.hlsl). OctEncode / OctDecode are in WorldShared.hlsli.

uint RsPackNormal(float3 n)
{
    const uint2 e = uint2(saturate(OctEncode(n) * 0.5 + 0.5) * 65535.0 + 0.5);
    return e.x | (e.y << 16);
}

float3 RsNormal(uint p)
{
    return OctDecode(float2(p & 0xFFFFu, p >> 16) / 65535.0 * 2.0 - 1.0);
}

uint RsPackFace(float3 n, float roughness)
{
    const uint2 e = uint2(saturate(OctEncode(n) * 0.5 + 0.5) * 2047.0 + 0.5);
    return e.x | (e.y << 11) | (uint(saturate(roughness) * 1023.0 + 0.5) << 22);
}

float3 RsFaceNormal(uint p)
{
    return OctDecode(float2(p & 0x7FFu, (p >> 11) & 0x7FFu) / 2047.0 * 2.0 - 1.0);
}

float RsRoughness(uint p) { return max(float(p >> 22) / 1023.0, 0.03); }

// View depth in a packed reservoir (1.2 % steps), 0 = sky.
float RsUnpackZ(uint resY)
{
    const uint z = resY >> 22;
    return z == 0u ? 0.0 : exp2(float(z - 1u) * (18.0 / 1022.0) - 5.0);
}

uint RsPackZ(float z)
{
    return z > 0.0 ? (uint(clamp((log2(z) + 5.0) * (1022.0 / 18.0) + 0.5, 0.0, 1022.0)) + 1u) << 22 : 0u;
}

// Directional albedo the specular signal is divided by before denoising (the resolve's environment term).
float3 RsSpecularAlbedo(float3 f0, float roughness, float nv)
{
    return max(f0 + (max(1.0 - roughness, f0) - f0) * pow(1.0 - nv, 5.0), 0.02);
}

#endif
