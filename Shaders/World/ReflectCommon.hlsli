#ifndef ACHERON_REFLECT_COMMON_HLSLI
#define ACHERON_REFLECT_COMMON_HLSLI
// =====================================================================================
// T9.8: what the material resolve hands to the hybrid reflection passes (Reflections.hlsl).
//   surface: RG32_UINT  x = octahedral shading normal 16+16
//                       y = view depth (half float) 16, bit 16 = reflective, roughness 10 (top)
//   factor:  R11G11B10F  what the traced radiance is multiplied by (0 = not traced)
// The resolve keeps the share 1 - RfShare(roughness) for the sky / DDGI lookup it already does.
// =====================================================================================

// Traced share of the reflection: everything up to roughness 0.5, gone at 0.65 (0.6 still gets a quarter).
float RfShare(float roughness)
{
    return 1.0 - smoothstep(0.5, 0.65, roughness);
}

uint2 RfPackSurface(float3 n, float roughness, float viewZ, bool reflective)
{
    const uint2 e = uint2(saturate(OctEncode(n) * 0.5 + 0.5) * 65535.0 + 0.5);
    return uint2(e.x | (e.y << 16), f32tof16(min(viewZ, 65000.0)) | (reflective ? 0x10000u : 0u) | (uint(saturate(roughness) * 1023.0 + 0.5) << 22));
}

float3 RfNormal(uint2 p)     { return OctDecode(float2(p.x & 0xFFFFu, p.x >> 16) / 65535.0 * 2.0 - 1.0); }
float  RfViewZ(uint2 p)      { return f16tof32(p.y & 0xFFFFu); }
float  RfRoughness(uint2 p)  { return max(float(p.y >> 22) / 1023.0, 0.02); }
bool   RfReflective(uint2 p) { return (p.y & 0x10000u) != 0u; }

#endif
