#pragma once
// Sound files (T25.6): reading, packing to a quarter of their size, and reading long ones piece by piece while they play.
// Docs/Gameplay/Phase25.md, section T25.6.
#include <Acheron/Core/Types.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace acheron::content { class AssetDatabase; struct AudioClipAsset; }

namespace acheron::audio
{
    // Packed sound: blocks of 1024 frames, 4 bits per sample. Each block can be read without the ones before it.
    inline constexpr u32 kPackFrames = 1024, kPackBytes = 520;  // bytes per channel
    [[nodiscard]] std::vector<u8> packSound(const std::vector<i16>& samples, u32 channels);
    void unpackBlock(const u8* block, u32 channels, i16* out);  // kPackFrames * channels samples

    struct StreamSource  // packed sound in a file, or in a package
    {
        std::filesystem::path file;
        u64 offset{ 0 }, frames{ 0 };
        u32 channels{ 1 };
        [[nodiscard]] u64 bytes() const noexcept { return (frames + kPackFrames - 1) / kPackFrames * kPackBytes * channels; }
    };

    // One reader and one writer: a loading thread fills it, the mixer takes from it.
    class SoundStream : NonCopyable
    {
    public:
        SoundStream(std::shared_ptr<const StreamSource> source, u64 from, bool loop, u64 loopStart, u64 loopEnd);
        void pump();  // reads until it is full
        [[nodiscard]] u64 written() const noexcept { return m_written.load(std::memory_order_acquire); }  // frames since the start
        void done(u64 before) noexcept { m_read.store(before, std::memory_order_release); }                 // these are not needed any more
        [[nodiscard]] i16 sample(u64 frame, u32 channel) const noexcept { return m_ring[(frame & (kRing - 1)) * m_channels + channel]; }
        std::atomic<bool> closed{ false };

    private:
        static constexpr u64 kRing = 32768;
        std::shared_ptr<const StreamSource> m_source;
        u32 m_channels;
        bool m_loop;
        u64 m_loopStart, m_loopEnd, m_next;
        std::vector<i16> m_ring, m_block;
        std::vector<u8> m_chunk;
        u64 m_chunkFirst{ ~0ull }, m_blockIndex{ ~0ull };
        std::atomic<u64> m_written{ 0 }, m_read{ 0 };
    };

    struct SoundData { std::vector<i16> samples; u32 channels{ 1 }, rate{ 48000 }; };
    // WAV with own code; MP3, FLAC, M4A, WMA, AAC with the decoders of Windows. At most two channels come out.
    [[nodiscard]] bool readSoundFile(const std::filesystem::path& file, SoundData& out, std::string& error);
    [[nodiscard]] bool writeWav(const std::filesystem::path& file, const std::vector<i16>& samples, u32 channels, u32 rate);
    [[nodiscard]] bool isSoundFile(const std::filesystem::path& file);

    inline constexpr f32 kStreamSeconds = 12.0f;  // longer ones are not kept in memory
    // `path` seen from the content root. The first time a long or a packed file is seen it goes to the cache of cooked data.
    u64 loadSoundClip(content::AssetDatabase& assets, const std::string& path, std::string* error = nullptr);
    // T26.9: the same without the database, for another thread; then AssetDatabase::addAudioClip. The sound of a film is read like this too.
    [[nodiscard]] bool readSoundClip(const std::string& contentRoot, const std::string& path, content::AudioClipAsset& out, std::string& error);

    [[nodiscard]] std::string checkClips();  // self-test, empty = passed
}
