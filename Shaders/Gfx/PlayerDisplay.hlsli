// What a player chooses for the finished picture (T25.10): brightness, and colours that people with a colour vision deficiency can
// tell apart. The deficiency is simulated (Machado, Oliveira, Fernandes 2009), and what it hides is moved into colours that are seen
// (Fidaner, Lin, Ozguven 2005). Packed: bits 0-1 kind (1 red, 2 green, 3 blue), 2-8 strength, 9-16 brightness (0 = as it is).
#ifndef ACHERON_PLAYER_DISPLAY
#define ACHERON_PLAYER_DISPLAY

float3 PlayerDisplay(float3 srgb, uint packed)
{
    const uint kind = packed & 3u;
    if (kind != 0u)
    {
        const float3 c = select(srgb <= 0.04045, srgb / 12.92, pow((srgb + 0.055) / 1.055, 2.4));
        static const float3x3 kRed   = float3x3( 0.152286, 1.052583, -0.204868,  0.114503, 0.786281, 0.099216, -0.003882, -0.048116, 1.051998);
        static const float3x3 kGreen = float3x3( 0.367322, 0.860646, -0.227968,  0.280085, 0.672501, 0.047413, -0.011820,  0.042940, 0.968881);
        static const float3x3 kBlue  = float3x3( 1.255528, -0.076749, -0.178779, -0.078411, 0.930809, 0.147602, 0.004733,  0.691367, 0.303900);
        const float3 lost = c - mul(kind == 1u ? kRed : kind == 2u ? kGreen : kBlue, c);
        const float3 add  = kind == 3u ? float3(lost.r + 0.7 * lost.b, lost.g + 0.7 * lost.b, 0.0) : float3(0.0, 0.7 * lost.r + lost.g, 0.7 * lost.r + lost.b);
        const float3 o    = saturate(c + add * (float((packed >> 2) & 127u) / 127.0));
        srgb = select(o <= 0.0031308, o * 12.92, 1.055 * pow(o, 1.0 / 2.4) - 0.055);
    }
    const uint light = (packed >> 9) & 255u;
    if (light != 0u) srgb = pow(saturate(srgb), 100.0 / (light + 45.0));
    return srgb;
}
#endif
