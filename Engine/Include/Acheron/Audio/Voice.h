#pragma once
// T26.7: what a mouth does while a voice is heard, read from the sound itself (any language, any speaker), or from written text when nobody
// has recorded it. Docs/Gameplay/Phase26.md.
#include <Acheron/Core/Types.h>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::audio
{
    inline constexpr f32 kVoiceRate = 50.0f;  // frames a second

    struct VoiceFrame       // each 0..255 = 0..1
    {
        u8 open{ 0 };       // the jaw
        u8 wide{ 0 };       // the lips, like in "see"
        u8 round{ 0 };      // like in "you"
        u8 press{ 0 };      // lips closed: p, b, m
        u8 teeth{ 0 };      // s, sh, f: teeth together
        u8 stress{ 0 };     // louder than the rest of the sentence
    };
    struct MouthNow { f32 open{ 0 }, wide{ 0 }, round{ 0 }, press{ 0 }, teeth{ 0 }, stress{ 0 }; };

    struct VoiceShapes
    {
        std::vector<VoiceFrame> frames;
        [[nodiscard]] f32 seconds() const noexcept { return static_cast<f32>(frames.size()) / kVoiceRate; }
        [[nodiscard]] MouthNow at(f32 seconds) const noexcept;  // all 0 outside
    };

    [[nodiscard]] VoiceShapes readVoice(const i16* samples, usize frames, u32 channels, u32 rate);
    [[nodiscard]] VoiceShapes voiceOfText(std::string_view utf8);  // about 15 letters a second
    [[nodiscard]] std::string checkVoice();                        // self-test, empty = passed
}
