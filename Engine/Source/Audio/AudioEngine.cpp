#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Math/Math.h>
#include <Windows.h>
#include <xaudio2.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <random>
#include <unordered_map>

namespace acheron
{
    using Microsoft::WRL::ComPtr;

    namespace
    {
        constexpr u32 kSampleRate = 44100;
        constexpr usize kVoicePoolSize = 16;

        struct PcmClip
        {
            WAVEFORMATEX format{};
            std::vector<u8> data;
        };

        PcmClip makeMono16Clip(const std::vector<f32>& samples)
        {
            PcmClip clip;
            clip.format.wFormatTag      = WAVE_FORMAT_PCM;
            clip.format.nChannels       = 1;
            clip.format.nSamplesPerSec  = kSampleRate;
            clip.format.wBitsPerSample  = 16;
            clip.format.nBlockAlign     = 2;
            clip.format.nAvgBytesPerSec = kSampleRate * 2;

            clip.data.resize(samples.size() * 2);
            auto* out = reinterpret_cast<i16*>(clip.data.data());
            for (usize i = 0; i < samples.size(); ++i)
            {
                const f32 s = std::clamp(samples[i], -1.0f, 1.0f);
                out[i] = static_cast<i16>(s * 32767.0f);
            }
            return clip;
        }

        PcmClip synthesizeImpact(f32 baseFreq, f32 decayRate, f32 noiseMix, f32 durationSec)
        {
            const usize n = static_cast<usize>(durationSec * kSampleRate);
            std::vector<f32> buf(n);
            std::mt19937 rng(static_cast<u32>(baseFreq * 100.0f));
            std::uniform_real_distribution<f32> dist(-1.0f, 1.0f);
            f32 lpNoise = 0.0f;

            for (usize i = 0; i < n; ++i)
            {
                const f32 t = static_cast<f32>(i) / static_cast<f32>(kSampleRate);
                const f32 env = std::exp(-t * decayRate);
                const f32 freq = baseFreq * (1.0f + 0.4f * std::exp(-t * 35.0f));
                const f32 tone = std::sin(kTwoPi * freq * t) * 0.7f
                               + std::sin(kTwoPi * freq * 1.63f * t) * 0.3f;
                lpNoise = lpNoise * 0.75f + dist(rng) * 0.25f;
                buf[i] = env * ((1.0f - noiseMix) * tone + noiseMix * lpNoise);
            }
            return makeMono16Clip(buf);
        }

        PcmClip synthesizeSweep(f32 startFreq, f32 endFreq, f32 durationSec)
        {
            const usize n = static_cast<usize>(durationSec * kSampleRate);
            std::vector<f32> buf(n);
            f32 phase = 0.0f;
            for (usize i = 0; i < n; ++i)
            {
                const f32 u = static_cast<f32>(i) / static_cast<f32>(n);
                const f32 freq = startFreq + (endFreq - startFreq) * u;
                phase += kTwoPi * freq / static_cast<f32>(kSampleRate);
                const f32 env = std::sin(kPi * u) * std::exp(-u * 2.0f);
                buf[i] = std::sin(phase) * env * 0.65f;
            }
            return makeMono16Clip(buf);
        }
    }

    struct AudioEngine::Impl
    {
        ComPtr<IXAudio2> xaudio;
        IXAudio2MasteringVoice* masteringVoice{ nullptr };
        u32 masterChannels{ 2 };
        std::array<IXAudio2SourceVoice*, kVoicePoolSize> voices{};
        usize nextVoice{ 0 };
        std::unordered_map<SoundEffect, PcmClip> clips;
        std::unordered_map<std::string, PcmClip> wavCache;
        std::chrono::steady_clock::time_point lastCollisionSound{};
    };

    AudioEngine::AudioEngine() : m_impl(std::make_unique<Impl>()) {}

    AudioEngine::~AudioEngine()
    {
        shutdown();
    }

    bool AudioEngine::initialize()
    {
        HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        (void)hr; // May already be initialized on this thread

        if (FAILED(XAudio2Create(m_impl->xaudio.GetAddressOf(), 0, XAUDIO2_DEFAULT_PROCESSOR)))
        {
            ACH_LOG_WARN("Audio", "XAudio2 initialization failed — audio disabled.");
            return false;
        }

        if (FAILED(m_impl->xaudio->CreateMasteringVoice(&m_impl->masteringVoice)))
        {
            ACH_LOG_WARN("Audio", "No audio output device available — audio disabled.");
            m_impl->xaudio.Reset();
            return false;
        }

        XAUDIO2_VOICE_DETAILS masterDetails{};
        m_impl->masteringVoice->GetVoiceDetails(&masterDetails);
        m_impl->masterChannels = (std::max)(1u, static_cast<u32>(masterDetails.InputChannels));
        m_impl->masteringVoice->SetVolume(m_masterVolume);

        // Synthesize procedural engine & AAA adventure sound effects
        m_impl->clips[SoundEffect::CollisionLight] = synthesizeImpact(240.0f, 28.0f, 0.35f, 0.14f);
        m_impl->clips[SoundEffect::CollisionHeavy] = synthesizeImpact(95.0f,  14.0f, 0.45f, 0.28f);
        m_impl->clips[SoundEffect::UiClick]        = synthesizeImpact(880.0f, 65.0f, 0.10f, 0.045f);
        m_impl->clips[SoundEffect::JumpImpulse]    = synthesizeSweep(160.0f, 520.0f, 0.18f);
        m_impl->clips[SoundEffect::ProjectileFire] = synthesizeSweep(420.0f, 110.0f, 0.22f);
        m_impl->clips[SoundEffect::FootstepSnow]   = synthesizeImpact(145.0f, 22.0f, 0.88f, 0.12f);
        m_impl->clips[SoundEffect::FootstepStone]  = synthesizeImpact(310.0f, 45.0f, 0.40f, 0.07f);
        m_impl->clips[SoundEffect::FootstepWater]  = synthesizeImpact(220.0f, 16.0f, 0.78f, 0.16f);
        m_impl->clips[SoundEffect::BowRelease]     = synthesizeSweep(620.0f, 195.0f, 0.16f);
        m_impl->clips[SoundEffect::SwordSlash]     = synthesizeSweep(740.0f, 210.0f, 0.14f);
        m_impl->clips[SoundEffect::LeverPull]      = synthesizeImpact(130.0f, 10.0f, 0.55f, 0.34f);
        m_impl->clips[SoundEffect::RelicChime]     = synthesizeSweep(520.0f, 1040.0f, 0.32f);
        m_impl->clips[SoundEffect::EnemyHit]       = synthesizeImpact(115.0f, 18.0f, 0.60f, 0.20f);

        // Create reusable 44.1kHz mono 16-bit source voice pool
        const auto& fmt = m_impl->clips[SoundEffect::UiClick].format;
        for (auto& voice : m_impl->voices)
        {
            if (FAILED(m_impl->xaudio->CreateSourceVoice(&voice, &fmt)))
            {
                voice = nullptr;
            }
        }

        m_initialized = true;
        ACH_LOG_INFO("Audio", "XAudio2 Spatial 3D Audio initialized ({} pooled voices, {} output ch).",
                     kVoicePoolSize, m_impl->masterChannels);
        return true;
    }

    void AudioEngine::updateListener(const Vec3& position, const Vec3& forward, const Vec3& right) noexcept
    {
        m_listenerPos   = position;
        m_listenerFwd   = (forward.lengthSq() > 1e-6f) ? forward.normalized() : Vec3::unitZ();
        m_listenerRight = (right.lengthSq()   > 1e-6f) ? right.normalized()   : Vec3::unitX();
    }

    void AudioEngine::shutdown()
    {
        if (!m_impl) return;
        for (auto& voice : m_impl->voices)
        {
            if (voice)
            {
                voice->Stop();
                voice->FlushSourceBuffers();
                voice->DestroyVoice();
                voice = nullptr;
            }
        }
        if (m_impl->masteringVoice)
        {
            m_impl->masteringVoice->DestroyVoice();
            m_impl->masteringVoice = nullptr;
        }
        m_impl->xaudio.Reset();
        m_initialized = false;
    }

    void AudioEngine::playEffect(SoundEffect fx, f32 volume, f32 pitch)
    {
        if (!m_initialized || m_muted) return;
        auto it = m_impl->clips.find(fx);
        if (it == m_impl->clips.end()) return;

        IXAudio2SourceVoice* voice = m_impl->voices[m_impl->nextVoice];
        m_impl->nextVoice = (m_impl->nextVoice + 1) % kVoicePoolSize;
        if (!voice) return;

        voice->Stop();
        voice->FlushSourceBuffers();
        if (m_impl->masterChannels >= 2)
        {
            std::vector<f32> matrix(m_impl->masterChannels, 0.0f);
            matrix[0] = 0.707f;
            matrix[1] = 0.707f;
            voice->SetOutputMatrix(m_impl->masteringVoice, 1, m_impl->masterChannels, matrix.data());
        }
        voice->SetVolume(std::clamp(volume, 0.0f, 2.0f));
        voice->SetFrequencyRatio(std::clamp(pitch, 0.5f, 2.0f));

        XAUDIO2_BUFFER buf{};
        buf.AudioBytes = static_cast<UINT32>(it->second.data.size());
        buf.pAudioData = it->second.data.data();
        buf.Flags      = XAUDIO2_END_OF_STREAM;

        if (SUCCEEDED(voice->SubmitSourceBuffer(&buf)))
        {
            voice->Start();
        }
    }

    void AudioEngine::playEffect3D(SoundEffect fx, const Vec3& worldPos, f32 volume, f32 maxDist, f32 pitch)
    {
        if (!m_initialized || m_muted) return;
        const Vec3 delta = worldPos - m_listenerPos;
        const f32 dist = delta.length();
        const f32 clampedMax = (std::max)(1.0f, maxDist);
        if (dist >= clampedMax) return;

        // Smooth physical inverse-distance rolloff + stereo equal-power panning!
        const f32 atten = 1.0f / (1.0f + (dist / (clampedMax * 0.22f)) * (dist / (clampedMax * 0.22f)));
        const f32 edgeFade = 1.0f - std::clamp(dist / clampedMax, 0.0f, 1.0f);
        const f32 finalVol = volume * atten * (0.25f + 0.75f * edgeFade);
        if (finalVol <= 0.004f) return;

        auto it = m_impl->clips.find(fx);
        if (it == m_impl->clips.end()) return;

        IXAudio2SourceVoice* voice = m_impl->voices[m_impl->nextVoice];
        m_impl->nextVoice = (m_impl->nextVoice + 1) % kVoicePoolSize;
        if (!voice) return;

        voice->Stop();
        voice->FlushSourceBuffers();

        if (m_impl->masterChannels >= 2)
        {
            const f32 pan = (dist > 0.05f) ? std::clamp(Vec3::dot(delta / dist, m_listenerRight), -1.0f, 1.0f) : 0.0f;
            const f32 angle = (pan + 1.0f) * 0.25f * kPi; // 0..pi/2 equal-power pan
            std::vector<f32> matrix(m_impl->masterChannels, 0.0f);
            matrix[0] = std::cos(angle);
            matrix[1] = std::sin(angle);
            voice->SetOutputMatrix(m_impl->masteringVoice, 1, m_impl->masterChannels, matrix.data());
        }

        voice->SetVolume(std::clamp(finalVol, 0.0f, 2.0f));
        voice->SetFrequencyRatio(std::clamp(pitch, 0.5f, 2.0f));

        XAUDIO2_BUFFER buf{};
        buf.AudioBytes = static_cast<UINT32>(it->second.data.size());
        buf.pAudioData = it->second.data.data();
        buf.Flags      = XAUDIO2_END_OF_STREAM;

        if (SUCCEEDED(voice->SubmitSourceBuffer(&buf)))
        {
            voice->Start();
        }
    }

    void AudioEngine::playCollisionImpact(f32 impulseMagnitude)
    {
        if (!m_initialized || m_muted || impulseMagnitude < 1.2f) return;

        const auto now = std::chrono::steady_clock::now();
        const auto elapsedMs = std::chrono::duration<f32, std::milli>(now - m_impl->lastCollisionSound).count();
        if (elapsedMs < 35.0f) return; // Rate-limit rapid resting contacts
        m_impl->lastCollisionSound = now;

        const f32 norm = std::clamp((impulseMagnitude - 1.2f) / 30.0f, 0.05f, 1.0f);
        const f32 pitch = 0.85f + 0.3f * (1.0f - norm);
        playEffect(impulseMagnitude > 10.0f ? SoundEffect::CollisionHeavy : SoundEffect::CollisionLight,
                   norm * 0.7f, pitch);
    }

    bool AudioEngine::loadAndPlayWav(const std::string& filePath, f32 volume)
    {
        if (!m_initialized || m_muted) return false;

        auto it = m_impl->wavCache.find(filePath);
        if (it == m_impl->wavCache.end())
        {
            std::ifstream f(filePath, std::ios::binary);
            if (!f.is_open()) return false;

            std::vector<u8> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (bytes.size() < 44 || std::memcmp(bytes.data(), "RIFF", 4) != 0) return false;

            PcmClip clip;
            usize pos = 12;
            bool gotFmt = false, gotData = false;
            while (pos + 8 <= bytes.size())
            {
                const char* id = reinterpret_cast<const char*>(bytes.data() + pos);
                u32 chunkSize = 0;
                std::memcpy(&chunkSize, bytes.data() + pos + 4, 4);
                pos += 8;
                if (pos + chunkSize > bytes.size()) break;

                if (std::memcmp(id, "fmt ", 4) == 0 && chunkSize >= 16)
                {
                    std::memcpy(&clip.format, bytes.data() + pos, (std::min)(usize{ chunkSize }, sizeof(WAVEFORMATEX)));
                    gotFmt = true;
                }
                else if (std::memcmp(id, "data", 4) == 0)
                {
                    clip.data.assign(bytes.begin() + static_cast<std::ptrdiff_t>(pos),
                                     bytes.begin() + static_cast<std::ptrdiff_t>(pos + chunkSize));
                    gotData = true;
                }
                pos += chunkSize + (chunkSize & 1u);
            }
            if (!gotFmt || !gotData) return false;
            it = m_impl->wavCache.emplace(filePath, std::move(clip)).first;
        }

        // Only play via pooled voices if format matches; otherwise log notice
        if (it->second.format.nChannels == 1 && it->second.format.nSamplesPerSec == kSampleRate &&
            it->second.format.wBitsPerSample == 16)
        {
            IXAudio2SourceVoice* voice = m_impl->voices[m_impl->nextVoice];
            m_impl->nextVoice = (m_impl->nextVoice + 1) % kVoicePoolSize;
            if (!voice) return false;
            voice->Stop();
            voice->FlushSourceBuffers();
            voice->SetVolume(volume);
            XAUDIO2_BUFFER buf{};
            buf.AudioBytes = static_cast<UINT32>(it->second.data.size());
            buf.pAudioData = it->second.data.data();
            buf.Flags      = XAUDIO2_END_OF_STREAM;
            if (SUCCEEDED(voice->SubmitSourceBuffer(&buf)))
            {
                voice->Start();
                return true;
            }
        }
        return false;
    }

    void AudioEngine::setMasterVolume(f32 volume)
    {
        m_masterVolume = std::clamp(volume, 0.0f, 1.0f);
        if (m_impl && m_impl->masteringVoice && !m_muted)
        {
            m_impl->masteringVoice->SetVolume(m_masterVolume);
        }
    }

    void AudioEngine::setMuted(bool muted)
    {
        m_muted = muted;
        if (m_impl && m_impl->masteringVoice)
        {
            m_impl->masteringVoice->SetVolume(m_muted ? 0.0f : m_masterVolume);
        }
    }
}
