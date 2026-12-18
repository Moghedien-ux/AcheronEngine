// Acheron Engine 16.0 — GPU Compute Spectral Ocean Swell Synthesis & 2D Interactive Ripple Wave Simulation (cs_6_0)
// Generates tileable 256x256 JONSWAP directional displacement + normal/foam maps, plus
// a world-scrolling 256x256 damped 2D wave-equation heightfield driven by avatar/object wakes.

cbuffer OceanSimCB : register(b0)
{
    float4 gSimTimeAndWind;   // x: elapsedTime, y: windSpeed, z: choppiness, w: waveAmp
    float4 gWindDirAndPatch;  // xy: normalized windDir, z: spectrumDomainMeters (64), w: ripplePatchMeters (48)
    float4 gRippleCenterMove; // xy: ripplePatchCenterXZ, zw: prevCenterDeltaUV
    float4 gRippleImpulse;    // xy: impulsePosXZ, z: impulseStrength, w: resetHistory (>0.5)
};

Texture2D<float2>   gPrevRipple   : register(t0);
Texture2D<float4>   gFftIn0       : register(t1);
Texture2D<float2>   gFftIn1       : register(t2);
Texture2D<float4>   gDispIn       : register(t3);
RWTexture2D<float4> gOutDisp      : register(u0); // xyz: displacement, w: Jacobian folding foam
RWTexture2D<float4> gOutNormal    : register(u1); // xyz: world-tangent normal, w: slope energy
RWTexture2D<float2> gOutRipple    : register(u2); // r: currentHeight, g: previousHeight
RWTexture2D<float4> gFftTemp0     : register(u3); // xy: h complex, zw: dx complex
RWTexture2D<float2> gFftTemp1     : register(u4); // xy: dz complex
SamplerState        gLinearClamp  : register(s0);

static const float kTwoPi = 6.28318530718;

// 16 periodic wave vectors integer-aligned to 64m domain for zero-seam hardware WRAP tiling
struct SpecComp
{
    float2 kInt;
    float  amp;
    float  speedMul;
};

static const SpecComp kSpec[16] = {
    { float2( 1,  1), 0.360, 1.00 },
    { float2( 2, -1), 0.250, 1.18 },
    { float2(-1,  2), 0.210, 1.24 },
    { float2( 3,  2), 0.145, 1.42 },
    { float2( 2, -3), 0.120, 1.48 },
    { float2(-3,  1), 0.110, 1.38 },
    { float2( 4,  1), 0.085, 1.62 },
    { float2( 1, -4), 0.078, 1.66 },
    { float2(-4, -3), 0.062, 1.80 },
    { float2( 5,  2), 0.054, 1.92 },
    { float2(-2,  5), 0.048, 1.96 },
    { float2( 6, -3), 0.038, 2.15 },
    { float2(-5,  4), 0.034, 2.12 },
    { float2( 7,  3), 0.026, 2.35 },
    { float2(-3, -7), 0.024, 2.40 },
    { float2( 8, -5), 0.018, 2.65 }
};

[numthreads(8, 8, 1)]
void CSOceanSpectrum(uint3 dtid : SV_DispatchThreadID)
{
    const uint kRes = 256u;
    if (dtid.x >= kRes || dtid.y >= kRes) return;

    float2 uv      = float2(dtid.xy) / float(kRes);
    float  domainL = max(gWindDirAndPatch.z, 16.0);
    float2 worldXZ = uv * domainL;
    float  t       = gSimTimeAndWind.x;
    float  wSpd    = max(gSimTimeAndWind.y, 0.35);
    float  chp     = saturate(gSimTimeAndWind.z);
    float  baseAmp = max(gSimTimeAndWind.w, 0.05);
    float2 windDir = normalize(gWindDirAndPatch.xy + float2(1e-4, 0.0));

    float3 disp    = float3(0.0, 0.0, 0.0);
    float  dYdx    = 0.0;
    float  dYdz    = 0.0;
    float  dXdx    = 1.0;
    float  dZdz    = 1.0;

    [unroll]
    for (int i = 0; i < 16; ++i)
    {
        float2 kVec  = kSpec[i].kInt * (kTwoPi / domainL);
        float  kLen  = max(length(kVec), 1e-4);
        float2 kDir  = kVec / kLen;

        // Directional Phillips/JONSWAP wind alignment energy weighting
        float  align = max(dot(kDir, windDir), -0.35);
        float  dirW  = lerp(0.32, 1.35, saturate(align * 0.65 + 0.35));
        float  omega = sqrt(9.81 * kLen) * wSpd * kSpec[i].speedMul * 0.45;
        float  a     = baseAmp * kSpec[i].amp * dirW * 0.42;

        float  phase = dot(kVec, worldXZ) - omega * t;
        float  s     = sin(phase);
        float  c     = cos(phase);

        float  q     = chp / max(kLen * a * 8.0, 1.0);
        disp.x += q * a * kDir.x * c;
        disp.z += q * a * kDir.y * c;
        disp.y += a * s;

        dYdx   += kVec.x * a * c;
        dYdz   += kVec.y * a * c;
        dXdx   -= q * kVec.x * a * kDir.x * s;
        dZdz   -= q * kVec.y * a * kDir.y * s;
    }

    float3 n = normalize(float3(-dYdx, 1.0, -dYdz));
    float  jac = dXdx * dZdz;
    float  foam = saturate((1.0 - jac) * 1.45);
    float  slopeEnergy = saturate(length(float2(dYdx, dYdz)) * 0.5);

    gOutDisp[dtid.xy]   = float4(disp, foam);
    gOutNormal[dtid.xy] = float4(n, slopeEnergy);
}

[numthreads(8, 8, 1)]
void CSWaterRippleSim(uint3 dtid : SV_DispatchThreadID)
{
    const uint kRes = 256u;
    if (dtid.x >= kRes || dtid.y >= kRes) return;

    if (gRippleImpulse.w > 0.5)
    {
        gOutRipple[dtid.xy] = float2(0.0, 0.0);
        return;
    }

    float2 texel   = 1.0 / float(kRes);
    float2 uv      = (float2(dtid.xy) + 0.5) * texel + gRippleCenterMove.zw;

    if (uv.x <= 0.01 || uv.x >= 0.99 || uv.y <= 0.01 || uv.y >= 0.99)
    {
        gOutRipple[dtid.xy] = float2(0.0, 0.0);
        return;
    }

    float2 c = gPrevRipple.SampleLevel(gLinearClamp, uv, 0);
    float  l = gPrevRipple.SampleLevel(gLinearClamp, uv + float2(-texel.x, 0.0), 0).r;
    float  r = gPrevRipple.SampleLevel(gLinearClamp, uv + float2( texel.x, 0.0), 0).r;
    float  u = gPrevRipple.SampleLevel(gLinearClamp, uv + float2(0.0, -texel.y), 0).r;
    float  d = gPrevRipple.SampleLevel(gLinearClamp, uv + float2(0.0,  texel.y), 0).r;

    float curH  = c.r;
    float prevH = c.g;
    float lap   = (l + r + u + d) * 0.25;
    float nextH = (2.0 * lap - prevH) * 0.980;

    // Inject avatar/vehicle wake ripple when impulse strength > 0
    if (gRippleImpulse.z > 0.005)
    {
        float patchSize = max(gWindDirAndPatch.w, 8.0);
        float2 worldXZ  = gRippleCenterMove.xy + (uv - 0.5) * patchSize;
        float  dist     = length(worldXZ - gRippleImpulse.xy);
        float  ring     = exp(-dist * dist * 1.45) - 0.55 * exp(-(dist - 0.65) * (dist - 0.65) * 4.5);
        nextH += ring * gRippleImpulse.z * 0.16;
    }

    nextH = clamp(nextH, -0.45, 0.45);
    gOutRipple[dtid.xy] = float2(nextH, curH);
}

// =============================================================================
// Acheron 20.0 — True 256x256 2D GPU Stockham Radix-2 IFFT Ocean Swells
// =============================================================================
static const uint kFftN     = 256u;
static const uint kHalfFftN = 128u;
static const uint kLog2FftN = 8u;

groupshared float2 s_fftH[2][256];
groupshared float2 s_fftDx[2][256];
groupshared float2 s_fftDz[2][256];

float2 Cmul(float2 a, float2 b)
{
    return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

float OcHash21(float2 p)
{
    p = frac(p * float2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return frac(p.x * p.y);
}

float2 EvaluateSpectrumH0(int nx, int ny, float domainL, float wSpd, float2 windDir)
{
    if (nx == 0 && ny == 0) return float2(0.0, 0.0);
    float2 kVec = float2(float(nx), float(ny)) * (kTwoPi / domainL);
    float  k2   = dot(kVec, kVec);
    float  kLen = sqrt(max(k2, 1e-8));
    float2 kDir = kVec / kLen;

    // Phillips directional wave energy spectrum
    float L_ph = (wSpd * wSpd) / 9.81;
    float kL   = kLen * L_ph;
    float damping = exp(-k2 * 0.0025);
    float align   = max(dot(kDir, windDir), -0.35);
    float dirW    = lerp(0.18, 1.45, saturate(align * 0.65 + 0.35));
    float phillips = (0.045 * exp(-1.0 / max(kL * kL, 1e-4)) / max(k2 * k2, 1e-8)) * (dirW * dirW) * damping;

    float2 seed = float2(float(nx) + 257.0, float(ny) + 521.0);
    float u1 = clamp(OcHash21(seed), 1e-4, 0.9999);
    float u2 = OcHash21(seed + float2(71.3, 19.7));
    float mag = sqrt(-2.0 * log(u1)) * sqrt(phillips * 0.5);
    float ang = kTwoPi * u2;
    return float2(cos(ang), sin(ang)) * mag;
}

void RunStockhamIfftPass(uint t, uint passIdx)
{
    uint m     = 1u << passIdx;
    uint ping  = passIdx & 1u;
    uint pong  = 1u - ping;

    if (t < kHalfFftN)
    {
        uint k   = t & (m - 1u);
        uint g   = t >> passIdx;
        uint inA = g * m + k;
        uint inB = inA + kHalfFftN;
        uint outA = (g * 2u) * m + k;
        uint outB = outA + m;

        float angle = kTwoPi * (float(k) / float(2u * m));
        float2 w = float2(cos(angle), sin(angle));

        float2 h0  = s_fftH[ping][inA];
        float2 h1  = Cmul(s_fftH[ping][inB], w);
        s_fftH[pong][outA] = h0 + h1;
        s_fftH[pong][outB] = h0 - h1;

        float2 dx0 = s_fftDx[ping][inA];
        float2 dx1 = Cmul(s_fftDx[ping][inB], w);
        s_fftDx[pong][outA] = dx0 + dx1;
        s_fftDx[pong][outB] = dx0 - dx1;

        float2 dz0 = s_fftDz[ping][inA];
        float2 dz1 = Cmul(s_fftDz[ping][inB], w);
        s_fftDz[pong][outA] = dz0 + dz1;
        s_fftDz[pong][outB] = dz0 - dz1;
    }
    GroupMemoryBarrierWithGroupSync();
}

[numthreads(256, 1, 1)]
void CSOceanFftH(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    uint x = gtid.x;
    uint y = gid.y;
    if (x >= kFftN || y >= kFftN) return;

    int nx = (x < kHalfFftN) ? int(x) : int(x) - int(kFftN);
    int ny = (y < kHalfFftN) ? int(y) : int(y) - int(kFftN);

    float  domainL = max(gWindDirAndPatch.z, 16.0);
    float  wSpd    = max(gSimTimeAndWind.y, 0.35);
    float  t       = gSimTimeAndWind.x;
    float2 windDir = normalize(gWindDirAndPatch.xy + float2(1e-4, 0.0));

    float2 h0    = EvaluateSpectrumH0( nx,  ny, domainL, wSpd, windDir);
    float2 h0Neg = EvaluateSpectrumH0(-nx, -ny, domainL, wSpd, windDir);
    h0Neg.y = -h0Neg.y; // H0*(-k)

    float2 kVec  = float2(float(nx), float(ny)) * (kTwoPi / domainL);
    float  kLen  = length(kVec);
    float  omega = sqrt(9.81 * kLen) * 1.15;
    float  phase = omega * t;
    float2 expP  = float2(cos(phase),  sin(phase));
    float2 expM  = float2(cos(phase), -sin(phase));

    float2 ht = Cmul(h0, expP) + Cmul(h0Neg, expM);
    float2 dx = float2(0.0, 0.0);
    float2 dz = float2(0.0, 0.0);
    if (kLen > 1e-4)
    {
        // -i * (kx/k) * ht = (kx/k) * (ht.y, -ht.x)
        float kx = kVec.x / kLen;
        float kz = kVec.y / kLen;
        dx = float2(ht.y * kx, -ht.x * kx);
        dz = float2(ht.y * kz, -ht.x * kz);
    }

    s_fftH[0][x]  = ht;
    s_fftDx[0][x] = dx;
    s_fftDz[0][x] = dz;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint s = 0u; s < kLog2FftN; ++s)
    {
        RunStockhamIfftPass(x, s);
    }

    gFftTemp0[uint2(x, y)] = float4(s_fftH[0][x], s_fftDx[0][x]);
    gFftTemp1[uint2(x, y)] = s_fftDz[0][x];
}

[numthreads(256, 1, 1)]
void CSOceanFftV(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    uint x = gid.x;
    uint y = gtid.x;
    if (x >= kFftN || y >= kFftN) return;

    float4 v0 = gFftIn0[uint2(x, y)];
    float2 v1 = gFftIn1[uint2(x, y)];
    s_fftH[0][y]  = v0.xy;
    s_fftDx[0][y] = v0.zw;
    s_fftDz[0][y] = v1;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint s = 0u; s < kLog2FftN; ++s)
    {
        RunStockhamIfftPass(y, s);
    }

    float baseAmp = max(gSimTimeAndWind.w, 0.05) * 0.22;
    float chp     = saturate(gSimTimeAndWind.z) * baseAmp * 1.35;
    float hy = s_fftH[0][y].x  * baseAmp;
    float hx = s_fftDx[0][y].x * chp;
    float hz = s_fftDz[0][y].x * chp;
    gOutDisp[uint2(x, y)] = float4(hx, hy, hz, 0.0);
}

[numthreads(8, 8, 1)]
void CSOceanFftNormal(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= kFftN || dtid.y >= kFftN) return;

    uint xm = (dtid.x + kFftN - 1u) & (kFftN - 1u);
    uint xp = (dtid.x + 1u) & (kFftN - 1u);
    uint ym = (dtid.y + kFftN - 1u) & (kFftN - 1u);
    uint yp = (dtid.y + 1u) & (kFftN - 1u);

    float4 dC = gDispIn[dtid.xy];
    float3 dL = gDispIn[uint2(xm, dtid.y)].xyz;
    float3 dR = gDispIn[uint2(xp, dtid.y)].xyz;
    float3 dD = gDispIn[uint2(dtid.x, ym)].xyz;
    float3 dU = gDispIn[uint2(dtid.x, yp)].xyz;

    float inv2h  = float(kFftN) / (2.0 * max(gWindDirAndPatch.z, 16.0));
    float dYdx   = (dR.y - dL.y) * inv2h;
    float dYdz   = (dU.y - dD.y) * inv2h;
    float dDxdx  = (dR.x - dL.x) * inv2h;
    float dDzdz  = (dU.z - dD.z) * inv2h;
    float dDxdz  = (dU.x - dD.x) * inv2h;
    float dDzdx  = (dR.z - dL.z) * inv2h;

    float3 n   = normalize(float3(-dYdx, 1.0, -dYdz));
    float  jac = (1.0 + dDxdx) * (1.0 + dDzdz) - dDxdz * dDzdx;
    float  foam = saturate((0.88 - jac) * 1.45);
    float  slopeEnergy = saturate(length(float2(dYdx, dYdz)) * 0.5);

    gOutDisp[dtid.xy]   = float4(dC.xyz, foam);
    gOutNormal[dtid.xy] = float4(n, slopeEnergy);
}
