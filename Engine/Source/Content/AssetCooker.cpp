#include <Acheron/Content/AssetCooker.h>
#include <Acheron/Content/Storage.h>
#include <Acheron/Render/Film.h>
#include <Acheron/UI/Interface.h>
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/VFX/Effect.h>
#include <Acheron/Audio/Clip.h>
#include <Acheron/Audio/Sounds.h>
#include <Acheron/World/Sprites.h>
#include <Acheron/World/LightPattern.h>
#include <Acheron/Content/Garment.h>
#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Entity/EntityClass.h>
#include <Acheron/Content/ClusterPages.h>
#include <Acheron/Content/MaterialGraph.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Content/TextureStreamer.h>
#include <Acheron/World/Levels.h>
#include <Acheron/Reflect/Reflect.h>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace acheron::content
{
    namespace
    {
        constexpr const char* kStartup = "pak://startup.achscene";
        constexpr u32 kPakMagic  = 0x4B415041u; // 'APAK'
        constexpr u32 kMeshMagic = 0x48534D41u; // 'AMSH'
        constexpr u32 kSkelMagic = 0x4C4B5341u; // 'ASKL'
        constexpr u32 kAnimMagic = 0x4D4E4141u; // 'AANM'
        constexpr u32 kAudMagic  = 0x44554141u; // 'AAUD'
        constexpr u32 kFormatVer = 1u;
        constexpr u32 kPakVer    = 2u;  // T15.2: tiles and pages start on a storage block
        constexpr u32 kMeshFormatVer = 2u;  // T10.2: + flags and the cluster hierarchy (version 1 still loads)
        constexpr u32 kMeshHasHierarchy = 1u;
        constexpr u32 kMeshHasMorphs = 2u;      // T13.6: morph targets behind the hierarchy
        constexpr u32 kMeshIsTree = 4u;         // T16.2: bends like a tree (MeshData::windHierarchy); its levels of detail come last
        constexpr u32 kMeshStreamedVer = 3u;  // T10.5: proxy + records + 128 KiB cluster pages

        struct ByteWriter
        {
            std::vector<u8> buf;

            template <typename T>
            void writePod(const T& v)
            {
                const usize off = buf.size();
                buf.resize(off + sizeof(T));
                std::memcpy(buf.data() + off, &v, sizeof(T));
            }
            void writeBytes(const void* data, usize n)
            {
                if (n == 0) return;
                const usize off = buf.size();
                buf.resize(off + n);
                std::memcpy(buf.data() + off, data, n);
            }
            void writeStr(const std::string& s)
            {
                const u32 len = static_cast<u32>(s.size());
                writePod(len);
                writeBytes(s.data(), len);
            }
        };

        struct ByteReader
        {
            const u8* data{ nullptr };
            usize size{ 0 };
            usize pos{ 0 };

            template <typename T>
            bool readPod(T& out)
            {
                if (pos + sizeof(T) > size) return false;
                std::memcpy(&out, data + pos, sizeof(T));
                pos += sizeof(T);
                return true;
            }
            bool readBytes(void* dst, usize n)
            {
                if (pos + n > size) return false;
                if (n > 0) std::memcpy(dst, data + pos, n);
                pos += n;
                return true;
            }
            // True when `count` records of at least `minBytes` each can still be in the stream.
            // Called before every resize so a corrupt or hostile count can't allocate gigabytes.
            [[nodiscard]] bool fits(u64 count, usize minBytes) const
            {
                return minBytes > 0 && count <= (size - pos) / minBytes;
            }
            bool readStr(std::string& out)
            {
                u32 len = 0;
                if (!readPod(len) || pos + len > size) return false;
                out.assign(reinterpret_cast<const char*>(data + pos), len);
                pos += len;
                return true;
            }
        };

        std::vector<u8> cookSkeletonBinary(const SkeletonAsset& sk)
        {
            ByteWriter w;
            w.writePod(kSkelMagic);
            w.writePod(kFormatVer);
            const u32 count = static_cast<u32>(sk.bones.size());
            w.writePod(count);
            for (const BoneInfo& b : sk.bones)
            {
                w.writeStr(b.name);
                w.writePod(b.parentIndex);
                w.writePod(b.restPosition);
                w.writePod(b.restRotation);
                w.writePod(b.restScale);
                w.writePod(b.inverseBindMatrix);
            }
            return std::move(w.buf);
        }

        bool loadSkeletonBinary(AssetDatabase& assets, const std::string& path, const std::string& name, const u8* data, usize size)
        {
            ByteReader r{ data, size, 0 };
            u32 magic = 0, ver = 0, count = 0;
            if (!r.readPod(magic) || magic != kSkelMagic || !r.readPod(ver) || ver != kFormatVer || !r.readPod(count)) return false;
            SkeletonAsset sk{};
            sk.name = name;
            if (!r.fits(count, sizeof(u32) + sizeof(BoneInfo::parentIndex) + sizeof(BoneInfo::inverseBindMatrix))) return false;
            sk.bones.resize(count);
            for (u32 i = 0; i < count; ++i)
            {
                BoneInfo& b = sk.bones[i];
                if (!r.readStr(b.name) || !r.readPod(b.parentIndex) || !r.readPod(b.restPosition) ||
                    !r.readPod(b.restRotation) || !r.readPod(b.restScale) || !r.readPod(b.inverseBindMatrix))
                    return false;
            }
            (void)assets.addSkeleton(path, std::move(sk));
            return true;
        }

        std::vector<u8> cookAnimBinary(const AnimClipAsset& clip)
        {
            // T22.1: serialize full .achanim format (curves, events, root motion, compression)
            AnimClipAsset played = clip;
            played.source.reset();  // T22.2: only the editor needs it
            return anim::serializeAnimClip(played);
        }

        bool loadAnimBinary(AssetDatabase& assets, const std::string& path, const std::string& name, const u8* data, usize size)
        {
            // T22.1: support both versioned .achanim ('ACHA') and legacy pak clips ('AANM').
            if (size >= sizeof(u32))
            {
                u32 magic = 0;
                std::memcpy(&magic, data, sizeof(u32));
                if (magic == anim::kAchAnimMagic)
                {
                    AnimClipAsset clip{};
                    if (!anim::deserializeAnimClip(data, size, clip)) return false;
                    if (clip.name.empty()) clip.name = name;
                    (void)assets.addAnimClip(path, std::move(clip));
                    return true;
                }
            }
            ByteReader r{ data, size, 0 };
            u32 magic = 0, ver = 0, tCount = 0;
            u8 loop = 1;
            AnimClipAsset clip{};
            clip.name = name;
            if (!r.readPod(magic) || magic != kAnimMagic || !r.readPod(ver) || ver != kFormatVer ||
                !r.readPod(clip.duration) || !r.readPod(loop) || !r.readPod(tCount))
                return false;
            clip.looping = loop != 0;
            if (!r.fits(tCount, sizeof(BoneTrack::boneIndex) + 4 * sizeof(u32))) return false;
            clip.tracks.resize(tCount);
            for (u32 i = 0; i < tCount; ++i)
            {
                BoneTrack& t = clip.tracks[i];
                u32 pc = 0, rc = 0, sc = 0;
                if (!r.readPod(t.boneIndex) || !r.readStr(t.boneName)) return false;
                if (!r.readPod(pc)) return false;
                if (!r.fits(pc, sizeof(KeyframeVec3))) return false;
                t.positions.resize(pc);
                if (pc && !r.readBytes(t.positions.data(), pc * sizeof(KeyframeVec3))) return false;
                if (!r.readPod(rc)) return false;
                if (!r.fits(rc, sizeof(KeyframeQuat))) return false;
                t.rotations.resize(rc);
                if (rc && !r.readBytes(t.rotations.data(), rc * sizeof(KeyframeQuat))) return false;
                if (!r.readPod(sc)) return false;
                if (!r.fits(sc, sizeof(KeyframeVec3))) return false;
                t.scales.resize(sc);
                if (sc && !r.readBytes(t.scales.data(), sc * sizeof(KeyframeVec3))) return false;
            }
            u32 mCount = 0;
            if (r.readPod(mCount))
            {
                if (!r.fits(mCount, 2 * sizeof(u32))) return false;
                clip.morphs.resize(mCount);
                for (MorphTrack& t : clip.morphs)
                {
                    u32 n = 0;
                    if (!r.readStr(t.name) || !r.readPod(n) || !r.fits(n, sizeof(KeyframeF32))) return false;
                    t.hash = morphHash(t.name);
                    t.keys.resize(n);
                    if (n && !r.readBytes(t.keys.data(), n * sizeof(KeyframeF32))) return false;
                }
            }
            (void)assets.addAnimClip(path, std::move(clip));
            return true;
        }

        // T25.6: always packed to a quarter. Short ones are unpacked when the package is opened, long ones stay in it and are read while they play.
        constexpr u32 kAudVer = 2, kAudHeader = 32;
        std::vector<u8> cookAudioBinary(const AudioClipAsset& ac)
        {
            ByteWriter w;
            w.writePod(kAudMagic);
            w.writePod(kAudVer);
            w.writePod(ac.sampleRate);
            w.writePod(ac.channels);
            w.writePod(ac.frames);
            w.writePod(u64{ 0 });
            std::vector<u8> packed;
            if (ac.pcm16) packed = audio::packSound(*ac.pcm16, ac.channels);
            else if (ac.stream)
            {
                packed.resize(ac.stream->bytes());
                if (!readStored(ac.stream->file, ac.stream->offset, packed.size(), packed.data())) return {};
            }
            w.writeBytes(packed.data(), packed.size());
            return std::move(w.buf);
        }

        bool loadAudioBinary(AssetDatabase& assets, const std::filesystem::path& file, const PakTocEntry& e)
        {
            u8 head[kAudHeader];
            if (e.size < kAudHeader || !readStored(file, e.offset, kAudHeader, head)) return false;
            ByteReader r{ head, kAudHeader, 0 };
            u32 magic = 0, ver = 0;
            AudioClipAsset ac{};
            ac.name = e.name;
            if (!r.readPod(magic) || magic != kAudMagic || !r.readPod(ver) || ver != kAudVer || !r.readPod(ac.sampleRate) || !r.readPod(ac.channels) || !r.readPod(ac.frames)) return false;
            audio::StreamSource s{ file, e.offset + kAudHeader, ac.frames, ac.channels };
            if (ac.channels < 1 || ac.channels > 2 || ac.sampleRate == 0 || ac.frames > (1ull << 36) || s.bytes() != e.size - kAudHeader) return false;
            if (ac.durationSeconds() > audio::kStreamSeconds) ac.stream = std::make_shared<const audio::StreamSource>(std::move(s));
            else
            {
                std::vector<u8> packed(s.bytes());
                if (!readStored(file, s.offset, packed.size(), packed.data())) return false;
                std::vector<i16> samples((ac.frames + audio::kPackFrames - 1) / audio::kPackFrames * audio::kPackFrames * ac.channels);
                for (u64 b = 0; b * audio::kPackFrames < ac.frames; ++b) audio::unpackBlock(&packed[b * audio::kPackBytes * ac.channels], ac.channels, &samples[b * audio::kPackFrames * ac.channels]);
                samples.resize(ac.frames * ac.channels);
                ac.pcm16 = std::make_shared<const std::vector<i16>>(std::move(samples));
            }
            (void)assets.addAudioClip(e.path, std::move(ac));
            return true;
        }

        struct PakHeader
        {
            u32 magic{ kPakMagic };
            u32 version{ kPakVer };
            u32 entryCount{ 0 };
            u32 reserved{ 0 };
            u64 tocOffset{ 0 };
            u64 tocSize{ 0 };
        };
        constexpr const char* kPackageInfo = "pak://package.json";

        // The list at the end, and the head that says where it is. Returns the size of the file.
        u64 writeToc(std::ofstream& f, const std::vector<PakTocEntry>& toc)
        {
            ByteWriter w;
            for (const PakTocEntry& e : toc)
            {
                w.writePod(e.pathHash);
                w.writePod(static_cast<u8>(e.kind));
                w.writePod(e.flags);
                w.writePod(e.offset);
                w.writePod(e.size);
                w.writeStr(e.path);
                w.writeStr(e.name);
            }
            PakHeader hdr{};
            hdr.entryCount = static_cast<u32>(toc.size());
            hdr.tocOffset  = static_cast<u64>(f.tellp());
            hdr.tocSize    = w.buf.size();
            f.write(reinterpret_cast<const char*>(w.buf.data()), static_cast<std::streamsize>(w.buf.size()));
            const u64 end = static_cast<u64>(f.tellp());
            f.seekp(0);
            f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
            f.flush();
            return end;
        }

        // Packed files have two lists of all things of a kind. A part brings only the ones it means; they are read after the others.
        bool isList(PakEntryKind k) { return k == PakEntryKind::MaterialsJson || k == PakEntryKind::MaterialGraphsJson; }
        bool isTexts(const PakTocEntry& e) { return e.kind == PakEntryKind::Script && e.path.ends_with(".achtext"); }
        std::string keyOf(const PakTocEntry& e) { return std::format("{} {}", static_cast<u32>(e.kind), e.path); }
        std::string joinTexts(const std::string& had, const std::string& more)
        {
            const auto a = JsonValue::parse(had), b = JsonValue::parse(more);
            if (!a || !b || !a->isObject() || !(*b)["texts"].isObject()) return had;
            JsonValue::Object out = a->asObject(), texts = (*a)["texts"].isObject() ? (*a)["texts"].asObject() : JsonValue::Object{};
            for (const auto& [text, to] : (*b)["texts"].asObject()) texts[text] = to;
            out["texts"] = JsonValue(std::move(texts));
            return json::write(JsonValue(std::move(out)), false);
        }
    }

    namespace
    {
        void writeHierarchy(ByteWriter& w, const ClusterHierarchy& h)
        {
            const u32 counts[7] = { h.levelCount, h.sourceTriangles, static_cast<u32>(h.clusters.size()), static_cast<u32>(h.groups.size()),
                                    static_cast<u32>(h.groupMembers.size()), static_cast<u32>(h.vertices.size()), static_cast<u32>(h.triangles.size()) };
            w.writeBytes(counts, sizeof(counts));
            w.writeBytes(h.clusters.data(), h.clusters.size() * sizeof(HierarchyCluster));
            w.writeBytes(h.groups.data(), h.groups.size() * sizeof(ClusterGroup));
            w.writeBytes(h.groupMembers.data(), h.groupMembers.size() * sizeof(u32));
            w.writeBytes(h.vertices.data(), h.vertices.size() * sizeof(u32));
            w.writeBytes(h.triangles.data(), h.triangles.size() * sizeof(u32));
        }

        // Reads and bounds-checks a hierarchy: every index stays inside its array, so a corrupt file can't
        // make the runtime read out of bounds.
        bool readHierarchy(ByteReader& r, ClusterHierarchy& h, u32 vertexCount)
        {
            u32 c[7] = {};
            if (!r.readBytes(c, sizeof(c))) return false;
            const u64 bytes = u64{ c[2] } * sizeof(HierarchyCluster) + u64{ c[3] } * sizeof(ClusterGroup) + (u64{ c[4] } + c[5] + c[6]) * 4;
            if (!r.fits(bytes, 1)) return false;
            h.levelCount = c[0];
            h.sourceTriangles = c[1];
            h.clusters.resize(c[2]);
            h.groups.resize(c[3]);
            h.groupMembers.resize(c[4]);
            h.vertices.resize(c[5]);
            h.triangles.resize(c[6]);
            if (!r.readBytes(h.clusters.data(), h.clusters.size() * sizeof(HierarchyCluster)) ||
                !r.readBytes(h.groups.data(), h.groups.size() * sizeof(ClusterGroup)) ||
                !r.readBytes(h.groupMembers.data(), h.groupMembers.size() * 4) || !r.readBytes(h.vertices.data(), h.vertices.size() * 4) ||
                !r.readBytes(h.triangles.data(), h.triangles.size() * 4))
                return false;
            const u32 nc = c[2], ng = c[3];
            for (u32 v : h.vertices)
                if (v >= vertexCount) return false;
            for (u32 m : h.groupMembers)
                if (m >= nc) return false;
            for (const HierarchyCluster& cl : h.clusters)
            {
                if (cl.vertexCount > kClusterMaxVertices || cl.triangleCount > kClusterMaxTriangles ||
                    u64{ cl.vertexOffset } + cl.vertexCount > h.vertices.size() || u64{ cl.triangleOffset } + cl.triangleCount > h.triangles.size() ||
                    (cl.group != kClusterNone && cl.group >= ng) || (cl.generatingGroup != kClusterNone && cl.generatingGroup >= ng))
                    return false;
                for (u32 t = 0; t < cl.triangleCount; ++t)
                {
                    const u32 p = h.triangles[cl.triangleOffset + t];
                    if ((p & 0xFFu) >= cl.vertexCount || ((p >> 8) & 0xFFu) >= cl.vertexCount || ((p >> 16) & 0xFFu) >= cl.vertexCount) return false;
                }
            }
            for (const ClusterGroup& g : h.groups)
                if (u64{ g.firstMember } + g.memberCount > h.groupMembers.size() || u64{ g.firstGenerated } + g.generatedCount > nc) return false;
            return true;
        }
    }

    // .achmesh version 3 (T10.5): a rigid mesh whose hierarchy streams. Head: the proxy mesh and all cluster / group / page
    // records; then the 128 KiB pages. Only the head is read at load.
    namespace
    {
        struct StreamedHeader
        {
            u32 magic{ kMeshMagic }, version{ kMeshStreamedVer };
            u64 headBytes{ 0 };  // the pages start here
            u32 proxyVertices{ 0 }, proxyIndices{ 0 }, sourceVertices{ 0 }, sourceTriangles{ 0 };
            u32 levels{ 0 }, clusters{ 0 }, groups{ 0 }, members{ 0 };
            u32 pages{ 0 }, rootPages{ 0 }, dependencies{ 0 }, reserved{ 0 };
            AABB bounds{};
            Vec4 sphere{};
        };

        template <typename T>
        void writeArray(ByteWriter& w, const std::vector<T>& v) { w.writeBytes(v.data(), v.size() * sizeof(T)); }

        template <typename T>
        bool readArray(ByteReader& r, std::vector<T>& v, u32 count)
        {
            if (!r.fits(count, sizeof(T))) return false;
            v.resize(count);
            return r.readBytes(v.data(), v.size() * sizeof(T));
        }

        std::vector<u8> writeStreamedMesh(const ClusterPageSet& s, const std::vector<u8>& pageData)
        {
            StreamedHeader h{};
            h.proxyVertices   = static_cast<u32>(s.proxy.vertices.size());
            h.proxyIndices    = static_cast<u32>(s.proxy.indices.size());
            h.sourceVertices  = s.sourceVertices;
            h.sourceTriangles = s.hierarchy.sourceTriangles;
            h.levels          = s.hierarchy.levelCount;
            h.clusters        = static_cast<u32>(s.hierarchy.clusters.size());
            h.groups          = static_cast<u32>(s.hierarchy.groups.size());
            h.members         = static_cast<u32>(s.hierarchy.groupMembers.size());
            h.pages           = static_cast<u32>(s.pages.size());
            h.rootPages       = s.rootPages;
            h.dependencies    = static_cast<u32>(s.dependencies.size());
            h.bounds          = s.bounds;
            h.sphere          = s.sphere;
            ByteWriter w;
            w.writePod(h);
            writeArray(w, s.proxy.vertices);
            writeArray(w, s.proxy.indices);
            writeArray(w, s.hierarchy.clusters);
            writeArray(w, s.hierarchy.groups);
            writeArray(w, s.hierarchy.groupMembers);
            writeArray(w, s.clusterPages);
            writeArray(w, s.groupPages);
            writeArray(w, s.pages);
            writeArray(w, s.dependencies);
            h.headBytes = w.buf.size();
            std::memcpy(w.buf.data(), &h, sizeof(h));
            writeArray(w, pageData);
            return std::move(w.buf);
        }

        // Every index is checked, so a corrupt file can't make the CPU or the GPU read out of bounds.
        bool readStreamedHead(const std::vector<u8>& bytes, const StreamedHeader& h, ClusterPageSet& s)
        {
            ByteReader r{ bytes.data(), bytes.size(), sizeof(StreamedHeader) };
            if (!readArray(r, s.proxy.vertices, h.proxyVertices) || !readArray(r, s.proxy.indices, h.proxyIndices) ||
                !readArray(r, s.hierarchy.clusters, h.clusters) || !readArray(r, s.hierarchy.groups, h.groups) ||
                !readArray(r, s.hierarchy.groupMembers, h.members) || !readArray(r, s.clusterPages, h.clusters) ||
                !readArray(r, s.groupPages, h.groups) || !readArray(r, s.pages, h.pages) || !readArray(r, s.dependencies, h.dependencies))
                return false;
            s.sourceVertices            = h.sourceVertices;
            s.hierarchy.sourceTriangles = h.sourceTriangles;
            s.hierarchy.levelCount      = h.levels;
            s.rootPages                 = h.rootPages;
            s.bounds                    = h.bounds;
            s.sphere                    = h.sphere;
            if (h.pages == 0 || h.pages > kClusterMaxPages || h.rootPages == 0 || h.rootPages > h.pages) return false;
            for (u32 i : s.proxy.indices)
                if (i >= h.proxyVertices) return false;
            for (u32 m : s.hierarchy.groupMembers)
                if (m >= h.clusters) return false;
            for (u32 i = 0; i < h.clusters; ++i)
            {
                const HierarchyCluster& c = s.hierarchy.clusters[i];
                if (c.vertexCount > kClusterMaxVertices || c.triangleCount > kClusterMaxTriangles || s.clusterPages[i] >= h.pages ||
                    (u64{ c.vertexOffset } * 4 + c.vertexCount * sizeof(Vertex)) > kClusterPageBytes ||
                    (u64{ c.triangleOffset } + c.triangleCount) * 4 > kClusterPageBytes || (c.group != kClusterNone && c.group >= h.groups) ||
                    (c.generatingGroup != kClusterNone && c.generatingGroup >= h.groups))
                    return false;
            }
            for (u32 g = 0; g < h.groups; ++g)
            {
                const ClusterGroup& cg = s.hierarchy.groups[g];
                const u32 last = (s.groupPages[g] & ~kClusterPageSpan) + ((s.groupPages[g] & kClusterPageSpan) ? 1u : 0u);
                if (u64{ cg.firstMember } + cg.memberCount > h.members || u64{ cg.firstGenerated } + cg.generatedCount > h.clusters || last >= h.pages) return false;
            }
            for (u32 p = 0; p < h.pages; ++p)
            {
                if (u64{ s.pages[p].firstDependency } + s.pages[p].dependencyCount > h.dependencies) return false;
                for (u32 d = 0; d < s.pages[p].dependencyCount; ++d)
                    if (s.dependencies[s.pages[p].firstDependency + d] >= p) return false;
            }
            return true;
        }

        bool readFileRange(const std::string& file, u64 offset, u64 size, std::vector<u8>& out)
        {
            out.resize(size);
            return readStored(file, offset, size, out.data());
        }
    }

    std::vector<u8> cookMeshBinary(const MeshAsset& mesh, const CookOptions& options, CookStats* stats)
    {
        // A streamed mesh only has its proxy in memory: pass its file on.
        if (mesh.clusterPages)
        {
            std::vector<u8> bytes;
            if (readFileRange(mesh.pageFile, mesh.pageFileOffset, mesh.pageFileSize, bytes))
            {
                if (stats)
                {
                    ++stats->clusterHierarchies;
                    ++stats->streamedMeshes;
                    stats->hierarchyClusters += static_cast<u32>(mesh.clusterHierarchy->clusters.size());
                }
                return bytes;
            }
            ACH_LOG_WARN("Cooker", "Could not read the pages of '{}' from '{}': its proxy is cooked instead.", mesh.name, mesh.pageFile);
        }
        // Rigid meshes get a cluster DAG (T10.2); skinned ones keep their LOD chain.
        std::shared_ptr<const ClusterHierarchy> hierarchy = mesh.clusterPages ? nullptr : mesh.clusterHierarchy;
        std::vector<ClusterExtraVertex> extra;
        if (!hierarchy && options.clusterHierarchies && !mesh.windHierarchy && mesh.cpuSkinWeights.empty() && mesh.cpuIndices.size() >= 3)
        {
            std::vector<Vec3> positions(mesh.cpuVertices.size());
            for (usize i = 0; i < positions.size(); ++i) positions[i] = mesh.cpuVertices[i].position;
            auto built = std::make_shared<ClusterHierarchy>();
            ClusterBuildStats bs{};
            if (buildClusterHierarchy(positions, mesh.cpuIndices, *built, &bs, 0, options.leaves ? &extra : nullptr))
            {
                hierarchy = built;
                if (stats) stats->hierarchyMs += bs.totalMs;
            }
        }
        if (!options.clusterHierarchies || mesh.windHierarchy) hierarchy.reset();
        if (stats && hierarchy)
        {
            ++stats->clusterHierarchies;
            stats->hierarchyClusters += static_cast<u32>(hierarchy->clusters.size());
        }
        if (hierarchy && options.clusterStreaming && mesh.cpuSkinWeights.empty())
        {
            const u64 bytes = hierarchy->vertices.size() * sizeof(Vertex) + hierarchy->triangles.size() * 4;
            if (bytes >= u64{ options.minStreamPages } * kClusterPageBytes)
            {
                MeshData md{ mesh.cpuVertices, mesh.cpuIndices, {} };
                for (const ClusterExtraVertex& e : extra)
                {
                    md.vertices.push_back(mesh.cpuVertices[e.source]);
                    md.vertices.back().position = e.position;
                }
                ClusterPageSet set;
                std::vector<u8> pageData;
                if (buildClusterPages(md, *hierarchy, set, pageData) && set.pages.size() <= kClusterMaxPages)
                {
                    if (stats) ++stats->streamedMeshes;
                    return writeStreamedMesh(set, pageData);
                }
            }
        }

        ByteWriter w;
        w.writePod(kMeshMagic);
        w.writePod(kMeshFormatVer);
        const u32 vCount = static_cast<u32>(mesh.cpuVertices.size());
        const u32 iCount = static_cast<u32>(mesh.cpuIndices.size());
        const u32 sCount = static_cast<u32>(mesh.cpuSkinWeights.size());
        w.writePod(vCount);
        w.writePod(iCount);
        w.writePod(sCount);
        w.writePod(mesh.bounds);
        w.writePod(mesh.sphere);
        if (vCount) w.writeBytes(mesh.cpuVertices.data(), vCount * sizeof(Vertex));
        if (iCount) w.writeBytes(mesh.cpuIndices.data(), iCount * sizeof(u32));
        if (sCount) w.writeBytes(mesh.cpuSkinWeights.data(), sCount * sizeof(SkinWeight));
        w.writePod((hierarchy ? kMeshHasHierarchy : 0u) | (mesh.morphs.empty() ? 0u : kMeshHasMorphs) | (mesh.windHierarchy ? kMeshIsTree : 0u));
        if (hierarchy) writeHierarchy(w, *hierarchy);
        if (!mesh.morphs.empty())
        {
            w.writePod(static_cast<u32>(mesh.morphs.size()));
            for (const MorphTarget& t : mesh.morphs)
            {
                w.writeStr(t.name);
                w.writePod(static_cast<u32>(t.deltas.size()));
                if (!t.deltas.empty()) w.writeBytes(t.deltas.data(), t.deltas.size() * sizeof(MorphTarget::Delta));
            }
        }
        if (mesh.windHierarchy)
        {
            w.writePod(static_cast<u32>(mesh.cpuLods.size()));
            for (const MeshData::Lod& l : mesh.cpuLods)
            {
                w.writePod(l.error);
                w.writePod(static_cast<u32>(l.indices.size()));
                if (!l.indices.empty()) w.writeBytes(l.indices.data(), l.indices.size() * sizeof(u32));
            }
        }
        return std::move(w.buf);
    }

    bool parseCookedMesh(const u8* bytes, usize size, MeshData& md, std::vector<SkinWeight>& sw, ClusterHierarchy* hierarchy)
    {
        ByteReader r{ bytes, size, 0 };
        u32 magic = 0, ver = 0, vCount = 0, iCount = 0, sCount = 0;
        AABB bounds{};
        Vec4 sphere{};
        if (!r.readPod(magic) || magic != kMeshMagic || !r.readPod(ver) || (ver != 1u && ver != kMeshFormatVer) ||
            !r.readPod(vCount) || !r.readPod(iCount) || !r.readPod(sCount) || !r.readPod(bounds) || !r.readPod(sphere))
            return false;
        if (!r.fits(u64{ vCount } * sizeof(Vertex) + u64{ iCount } * sizeof(u32) + u64{ sCount } * sizeof(SkinWeight), 1)) return false;
        md.vertices.resize(vCount);
        md.indices.resize(iCount);
        sw.resize(sCount);
        if (vCount && !r.readBytes(md.vertices.data(), vCount * sizeof(Vertex))) return false;
        if (iCount && !r.readBytes(md.indices.data(), iCount * sizeof(u32))) return false;
        if (sCount && !r.readBytes(sw.data(), sCount * sizeof(SkinWeight))) return false;
        if (ver == 1u) return true;
        u32 flags = 0;
        if (!r.readPod(flags)) return false;
        ClusterHierarchy scratch;
        if ((flags & kMeshHasHierarchy) && !readHierarchy(r, hierarchy ? *hierarchy : scratch, vCount)) return false;
        u32 targets = 0;
        if ((flags & kMeshHasMorphs) && (!r.readPod(targets) || !r.fits(targets, 2 * sizeof(u32)))) return false;
        md.morphs.resize(targets);
        for (MorphTarget& t : md.morphs)
        {
            u32 n = 0;
            if (!r.readStr(t.name) || !r.readPod(n) || !r.fits(n, sizeof(MorphTarget::Delta))) return false;
            t.deltas.resize(n);
            if (n && !r.readBytes(t.deltas.data(), n * sizeof(MorphTarget::Delta))) return false;
        }
        if (flags & kMeshIsTree)
        {
            md.windHierarchy = true;
            u32 levels = 0;
            if (!r.readPod(levels) || !r.fits(levels, 2 * sizeof(u32))) return false;
            md.lods.resize(levels);
            for (MeshData::Lod& l : md.lods)
            {
                u32 n = 0;
                if (!r.readPod(l.error) || !r.readPod(n) || !r.fits(n, sizeof(u32))) return false;
                l.indices.resize(n);
                if (n && !r.readBytes(l.indices.data(), n * sizeof(u32))) return false;
                for (const u32 i : l.indices) if (i >= vCount) return false;
            }
        }
        return true;
    }

    u64 loadCookedMeshBinary(AssetDatabase& assets, const std::string& path, const std::string& name, const u8* bytes, usize size)
    {
        MeshData md{};
        std::vector<SkinWeight> sw;
        auto hierarchy = std::make_shared<ClusterHierarchy>();
        if (!parseCookedMesh(bytes, size, md, sw, hierarchy.get())) return 0;

        const u64 existing = AssetDatabase::idFromPath(path);
        if (assets.mesh(existing)) return existing;
        // Skin weights travel in MeshData (version 1 passed them as addMesh's bool argument and lost them). No LOD
        // chain at load: the cooked file is meant to load without running the simplifier.
        if (sw.size() == md.vertices.size()) md.skinWeights = std::move(sw);
        const u64 id = assets.addMesh(path, name, std::move(md), false);
        if (id && !hierarchy->empty()) assets.setClusterHierarchy(id, std::move(hierarchy));
        return id;
    }

    u64 loadCookedMeshFile(AssetDatabase& assets, const std::string& path, const std::string& name, const std::string& file, u64 offset, u64 size)
    {
        std::vector<u8> bytes;
        StreamedHeader h{};
        if (size >= sizeof(h) && readFileRange(file, offset, sizeof(h), bytes)) std::memcpy(&h, bytes.data(), sizeof(h));
        if (h.magic != kMeshMagic || h.version != kMeshStreamedVer)
        {
            return readFileRange(file, offset, size, bytes) ? loadCookedMeshBinary(assets, path, name, bytes.data(), bytes.size()) : 0;
        }
        const u64 existing = AssetDatabase::idFromPath(path);
        if (assets.mesh(existing)) return existing;
        auto set = std::make_shared<ClusterPageSet>();
        if (h.headBytes < sizeof(h) || h.headBytes > size || (size - h.headBytes) / kClusterPageBytes < h.pages ||
            !readFileRange(file, offset, h.headBytes, bytes) || !readStreamedHead(bytes, h, *set))
        {
            ACH_LOG_WARN("Cooker", "Streamed mesh '{}' in '{}' is damaged.", name, file);
            return 0;
        }
        return assets.addStreamedMesh(path, name, std::move(set), file, offset, size, offset + h.headBytes);
    }

    bool cookStreamedMeshFile(const MeshData& mesh, const std::filesystem::path& file, bool leaves)
    {
        MeshAsset asset{};
        asset.cpuVertices = mesh.vertices;
        asset.cpuIndices  = mesh.indices;
        CookOptions options{};
        options.minStreamPages = 0;  // always: the file is loaded page by page
        options.leaves         = leaves;
        const std::vector<u8> bytes = cookMeshBinary(asset, options);
        std::error_code ec;
        std::filesystem::create_directories(file.parent_path(), ec);
        const std::filesystem::path temp = file.string() + ".tmp";
        {
            std::ofstream f(temp, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            if (!f) return false;
        }
        std::filesystem::rename(temp, file, ec);
        return !ec;
    }

    namespace
    {
        // Every text in quotes that is the path of a picture.
        void namedPictures(std::string_view json, AssetDatabase& assets, std::unordered_set<u64>& out)
        {
            for (usize a = json.find('"'); a != std::string_view::npos; a = json.find('"', a + 1))
            {
                usize b = a + 1;
                while (b < json.size() && json[b] != '"') b += json[b] == '\\' ? 2 : 1;
                if (b >= json.size()) return;
                const std::string_view s = json.substr(a + 1, b - a - 1);
                a = b;
                if (s.size() < 5 || s.size() > 512 || s.find('.') == std::string_view::npos) continue;
                u64 id = AssetDatabase::idFromPath(s);
                if (!assets.texture(id))
                {
                    const std::string_view file = s.substr(0, s.find('#'));
                    if (!file.ends_with(".png") && !file.ends_with(".jpg") && !file.ends_with(".jpeg") && !file.ends_with(".tga") && !file.ends_with(".bmp") && !world::isLightProfile(file)) continue;
                    id = assets.resolve(std::string(s), reflect::AssetKind::Texture);
                }
                if (id && assets.texture(id)) out.insert(id);
            }
        }
    }

    namespace
    {
        void namedFilms(std::string_view text, std::set<std::string>& out)  // T26.9
        {
            for (const std::string_view end : { ".mp4", ".m4v", ".mov", ".wmv", ".avi" })
                for (usize at = text.find(end); at != std::string_view::npos; at = text.find(end, at + 1))
                {
                    const usize a = text.rfind("Content/", at);
                    if (a == std::string_view::npos || text.substr(a, at - a).find_first_of("\"'\n:") != std::string_view::npos) continue;
                    out.emplace(text.substr(a, at + end.size() - a));
                }
        }
    }

    bool PakWriter::cookProject(const world::Scene& scene, AssetDatabase& assets,
                                const std::string& pakPath, CookStats& outStats, std::string& outError, const CookOptions& options)
    {
        const auto t0 = std::chrono::steady_clock::now();
        outStats = {};
        outError.clear();

        std::error_code ec;
        const auto parentDir = std::filesystem::path(pakPath).parent_path();
        if (!parentDir.empty()) std::filesystem::create_directories(parentDir, ec);

        for (u64 id : assets.meshes())
        {
            // T10.5: writing would destroy the pages this mesh still streams from the file.
            const MeshAsset* m = assets.mesh(id);
            if (!m || !m->clusterPages || !std::filesystem::equivalent(m->pageFile, pakPath, ec) || ec) continue;
            outError = std::format("'{}' is in use: the open scene streams meshes from it.", pakPath);
            return false;
        }

        assets.fileReader().releaseFiles();
        const bool compress = options.compress && storageAvailable();
        const std::string writePath = compress ? pakPath + ".tmp" : pakPath;
        std::ofstream f(writePath, std::ios::binary | std::ios::trunc);
        if (!f)
        {
            outError = std::format("Cannot open '{}' for writing.", writePath);
            return false;
        }

        const PakHeader hdr{};
        f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));

        std::vector<PakTocEntry> toc;
        auto appendBlob = [&](PakEntryKind kind, const std::string& path, const std::string& name, const void* data, usize size) {
            PakTocEntry e{};
            e.pathHash = AssetDatabase::idFromPath(path);
            e.kind     = kind;
            e.offset   = static_cast<u64>(f.tellp());
            e.size     = size;
            e.path     = path;
            e.name     = name;
            if (size > 0) f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
            toc.push_back(std::move(e));
        };

        // T25.4: each cell of a large world is an entry of its own.
        const std::string startName = options.startLevel.empty() ? std::string("StartupScene") : options.startLevel;
        struct LevelText { std::string path, name, text; };
        std::vector<LevelText> levelTexts;
        const auto cut = [&](const world::Scene& s, const std::string& path, const std::string& entry, const std::string& name) {
            world::LevelPieces pieces = world::cutLevel(s, assets, world::CutFor::Package);
            for (const world::LevelCell& c : pieces.cells)
            {
                levelTexts.push_back({ world::cellPath(path, c.x, c.z), "Cell", json::write(*c.piece, false) });
            }
            levelTexts.push_back({ entry, name, json::write(JsonValue(std::move(pieces.document)), false) });
        };
        for (const CookOptions::Level& l : options.levels) cut(*l.scene, l.path, l.path, "Level");
        cut(scene, startName, kStartup, startName);

        // T26.8: pictures and light profiles that components, classes and effects name.
        std::unordered_set<u64> named;
        for (const LevelText& l : levelTexts) namedPictures(l.text, assets, named);
        for (const u64 id : std::vector<u64>(assets.entityClasses())) if (const ClassAsset* c = assets.entityClass(id)) namedPictures(c->json, assets, named);
        for (const u64 id : std::vector<u64>(assets.effects())) if (const EffectAsset* e = assets.effect(id)) namedPictures(e->json, assets, named);

        // T26.9: films; and what a menu turns in 3D, which no level needs to have.
        {
            std::set<std::string> films;
            for (const LevelText& l : levelTexts) namedFilms(l.text, films);
            for (const u64 id : std::vector<u64>(assets.entityClasses())) if (const ClassAsset* c = assets.entityClass(id)) namedFilms(c->json, films);
            namedFilms(options.project, films);
            for (const u64 id : std::vector<u64>(assets.scripts()))
            {
                const ScriptAsset* s = assets.script(id);
                if (!s) continue;
                const std::string source = s->source, path = s->path;
                namedFilms(source, films);
                if (!achui::isInterfacePath(path)) continue;
                achui::Document::parse(source, path).root.walk([&](const achui::Widget& w, u32) {
                    if (w.kind != achui::Kind::Thing) return true;
                    for (const char* key : { "thing", "material" })
                        if (const std::string t = w.fieldText(key); t.starts_with("Content/")) (void)assets.resolve(t, key[0] == 'm' ? reflect::AssetKind::Material : reflect::AssetKind::Mesh);
                    return true;
                });
            }
            outStats.films.assign(films.begin(), films.end());
        }

        // 1. Cooked meshes (skip generated terrain chunks which are rebuilt from heightfields, include all reusable meshes)
        for (u64 id : assets.meshes())
        {
            const MeshAsset* m = assets.mesh(id);
            if (!m || m->cpuVertices.empty() || m->path.starts_with("generated://terrain/") || m->path.starts_with("generated://building/") || m->path.starts_with("generated://breaking/")) continue;
            const std::vector<u8> blob = cookMeshBinary(*m, options, &outStats);
            StreamedHeader h{};
            if (blob.size() >= sizeof(h)) std::memcpy(&h, blob.data(), sizeof(h));
            if (h.magic == kMeshMagic && h.version == kMeshStreamedVer)  // T15.2: its pages start on a storage block
                f.seekp(static_cast<std::streamoff>(pakMipOffset(static_cast<u64>(f.tellp()) + h.headBytes, true) - h.headBytes));
            appendBlob(PakEntryKind::CookedMesh, m->path, m->name, blob.data(), blob.size());
            ++outStats.meshes;
        }

        // 2. Skeletons
        for (u64 id : assets.skeletons())
        {
            const SkeletonAsset* sk = assets.skeleton(id);
            if (!sk) continue;
            const std::vector<u8> blob = cookSkeletonBinary(*sk);
            appendBlob(PakEntryKind::Skeleton, sk->path, sk->name, blob.data(), blob.size());
            ++outStats.skeletons;
        }

        // 3. Animation clips
        for (u64 id : assets.animClips())
        {
            const AnimClipAsset* c = assets.animClip(id);
            if (!c) continue;
            const std::vector<u8> blob = cookAnimBinary(*c);
            appendBlob(PakEntryKind::AnimClip, c->path, c->name, blob.data(), blob.size());
            ++outStats.animClips;
        }

        // 3b. Animation graphs (T22.4)
        for (u64 id : assets.animGraphs())
        {
            const AnimGraphAsset* g = assets.animGraph(id);
            if (!g || g->path.starts_with("selftest://")) continue;
            appendBlob(PakEntryKind::AnimGraph, g->path, g->name, g->json.data(), g->json.size());
            ++outStats.animGraphs;
        }

        for (const u64 id : assets.effects())  // T25.5
            if (const EffectAsset* e = assets.effect(id); e && !e->path.starts_with("selftest://")) appendBlob(PakEntryKind::Effect, e->path, e->name, e->json.data(), e->json.size());

        for (const u64 id : assets.sounds())  // T25.6
            if (const SoundAsset* s = assets.sound(id); s && !s->path.starts_with("selftest://")) appendBlob(PakEntryKind::Sound, s->path, s->name, s->json.data(), s->json.size());

        for (const u64 id : assets.weathers())  // T26.1
            if (const WeatherAsset* w = assets.weather(id); w && !w->path.starts_with("selftest://")) appendBlob(PakEntryKind::Weather, w->path, w->name, w->json.data(), w->json.size());

        {   // T26.8: what lights throw
            for (const u64 id : assets.textures())
                if (const TextureAsset* t = named.contains(id) ? assets.texture(id) : nullptr; t && world::isLightProfile(t->path))
                    if (const std::string text = world::lightProfileText(assets, t->path); !text.empty()) appendBlob(PakEntryKind::LightProfile, t->path, t->name, text.data(), text.size());
        }

        for (const u64 id : assets.sprites())  // T25.7: lengths of text and three files, then these
            if (const SpriteAsset* s = assets.sprite(id); s && s->sheet && !s->path.starts_with("selftest://"))
            {
                std::vector<std::vector<u8>> parts{ { s->json.begin(), s->json.end() } };
                for (const std::string* file : { &s->sheet->image, &s->sheet->normals, &s->sheet->glow }) parts.push_back(file->empty() ? std::vector<u8>{} : world::spriteFile(assets, *file));
                std::vector<u8> blob;
                for (const auto& p : parts) { const u32 n = static_cast<u32>(p.size()); blob.insert(blob.end(), reinterpret_cast<const u8*>(&n), reinterpret_cast<const u8*>(&n) + 4); }
                for (const auto& p : parts) blob.insert(blob.end(), p.begin(), p.end());
                appendBlob(PakEntryKind::Sprite, s->path, s->name, blob.data(), blob.size());
            }

        // 4. Audio clips
        for (u64 id : assets.audioClips())
        {
            const AudioClipAsset* a = assets.audioClip(id);
            if (!a || a->path.starts_with("selftest://") || a->path.starts_with("builtin://")) continue;  // the player makes the built-in ones itself
            if (render::isFilmFile(a->path)) continue;  // T26.9: the sound of a film stays in the film
            const std::vector<u8> blob = cookAudioBinary(*a);
            if (blob.empty()) { ACH_LOG_WARN("Pak", "Cannot read the sound '{}'", a->path); continue; }
            appendBlob(PakEntryKind::AudioClip, a->path, a->name, blob.data(), blob.size());
            ++outStats.audioClips;
        }

        // 5. Scripts. Those of a class are loaded when the class is used, so use every class once (T21.3).
        for (const u64 id : std::vector<u64>(assets.entityClasses())) (void)assets.classLibrary().find(id);
        // T24.3: what lies in a folder "Examples" is there to try the tools with; it goes along only with a scene that uses some of it.
        const auto isSample = [](std::string_view path) { return path.find("/Examples/") != std::string_view::npos; };
        bool samples = false;
        const auto lookFor = [&](const world::Scene& s) {
            const_cast<world::Scene&>(s).registry().each<entity::ClassInstanceComponent>([&](ecs::EntityId, entity::ClassInstanceComponent& i) {
                const ClassAsset* c = i.cls.id ? assets.entityClass(i.cls.id) : nullptr;
                samples = samples || (c && isSample(c->path)); }); };
        lookFor(scene);
        for (const CookOptions::Level& l : options.levels) lookFor(*l.scene);
        const auto leaveOut = [&](std::string_view path) { return path.starts_with("selftest://") || (!samples && isSample(path)); };
        for (u64 id : assets.scripts())
        {
            const ScriptAsset* s = assets.script(id);
            if (!s || leaveOut(s->path)) continue;
            appendBlob(PakEntryKind::Script, s->path, s->name, s->source.data(), s->source.size());
            ++outStats.scripts;
        }

        // 6. Prefabs
        for (u64 id : assets.prefabs())
        {
            const PrefabAsset* p = assets.prefab(id);
            if (!p) continue;
            appendBlob(PakEntryKind::Prefab, p->path, p->name, p->json.data(), p->json.size());
            ++outStats.prefabs;
        }

        for (u64 id : assets.skeletons())  // T23.3
            if (const RigAsset* r = assets.rig(id))
            {
                const std::string text = json::write(writeRig(*r, false), false);
                appendBlob(PakEntryKind::Rig, r->path, r->name, text.data(), text.size());
            }

        for (u64 id : assets.garments())  // T23.2
            if (const GarmentRecipe* g = assets.garment(id))
            {
                const std::string text = json::write(writeGarment(*g), false);
                appendBlob(PakEntryKind::Garment, g->path, g->name, text.data(), text.size());
            }

        for (u64 id : assets.entityClasses())  // T21.1
        {
            const ClassAsset* c = assets.entityClass(id);
            if (!c || leaveOut(c->path)) continue;
            appendBlob(PakEntryKind::EntityClass, c->path, c->name, c->json.data(), c->json.size());
            ++outStats.classes;
        }

        // T10.6: the scene's impostors, from the derived data cache (the game does not bake)
        u32 missingImpostors = 0;
        std::vector<ImpostorRequest> wanted = wantedImpostors(scene, assets);
        for (const CookOptions::Level& l : options.levels)  // T21.7
            for (const ImpostorRequest& w : wantedImpostors(*l.scene, assets))
                if (std::none_of(wanted.begin(), wanted.end(), [&](const ImpostorRequest& o) { return o.mesh == w.mesh && o.material == w.material && o.fullSphere == w.fullSphere; })) wanted.push_back(w);
        for (const ImpostorRequest& w : wanted)
        {
            std::vector<u8> blob;
            ImpostorHeader h{};
            if (!readWholeFile(impostorCachePath(w.mesh->id, w.material->id, impostorSourceHash(w)), blob) || !parseImpostorHeader(blob.data(), blob.size(), h))
            {
                ++missingImpostors;
                continue;
            }
            appendBlob(PakEntryKind::Impostor, impostorPath(w.mesh->id, w.material->id), "Impostor", blob.data(), blob.size());
            ++outStats.impostors;
        }
        if (missingImpostors > 0)
            ACH_LOG_WARN("Cooker", "{} impostors are not baked yet: those objects keep their mesh at every distance. Open the scene in the editor once, then package again.", missingImpostors);

        // T15.7: include generated material bindings too (e.g. the current megatexture bake).
        if (options.pakTextures)
        {
            std::unordered_set<u64> used;
            for (u64 id : assets.materials())
            {
                const auto& m = *assets.material(id);
                for (auto ref : { m.baseColorTexture, m.normalTexture, m.metallicRoughnessTexture,
                                  m.emissiveTexture, m.thicknessTexture, m.heightTexture, m.detailNormalTexture })
                    if (ref.id) used.insert(ref.id);
            }
            for (u64 id : assets.materialGraphs())
                for (const auto& node : assets.materialGraph(id)->nodes)
                    if (node.texture.id) used.insert(node.texture.id);
            for (const u64 id : achui::interfaceTextures(assets)) used.insert(id);  // T24.4
            used.insert(named.begin(), named.end());  // T26.8

            u32 stored = 0;
            for (u64 id : assets.textures())
            {
                if (!used.contains(id)) continue;
                const auto& t = *assets.texture(id);
                if (t.path.starts_with("builtin://") || world::isLightProfile(t.path)) continue;  // already created by the player, or a file of its own
                const u64 pos = static_cast<u64>(f.tellp());
                f.seekp(static_cast<std::streamoff>(pakMipOffset(pos, true)));
                appendBlob(PakEntryKind::CookedTexture, t.path, t.name, nullptr, 0);
                if (t.streamSlot == kInvalidIndex || !assets.streamer().writePakTexture(t.streamSlot, f))
                {
                    outError = std::format("Could not pack cooked texture '{}'.", t.path);
                    return false;
                }
                toc.back().size = static_cast<u64>(f.tellp()) - toc.back().offset;
                toc.back().flags = static_cast<u32>(t.kind);
                ++stored;
            }
            ACH_LOG_INFO("Cooker", "Stored {} cooked textures.", stored);
        }

        // 7. Material graphs JSON
        {
            const std::string text = json::write(serializeMaterialGraphs(assets), false);
            appendBlob(PakEntryKind::MaterialGraphsJson, "pak://materialGraphs.json", "MaterialGraphs", text.data(), text.size());
            outStats.materialGraphs = static_cast<u32>(assets.materialGraphs().size());
        }

        // 8. Materials JSON
        {
            const std::string text = json::write(assets.serializeMaterials(), false);
            appendBlob(PakEntryKind::MaterialsJson, "pak://materials.json", "Materials", text.data(), text.size());
            outStats.materials = static_cast<u32>(assets.materials().size());
        }

        for (const LevelText& l : levelTexts) appendBlob(PakEntryKind::SceneJson, l.path, l.name, l.text.data(), l.text.size());
        if (!options.project.empty()) appendBlob(PakEntryKind::Project, "pak://Game.achgame", "Game", options.project.data(), options.project.size());

        {   // T26.14: patches and add-ons are made for a certain build
            PackageInfo info;
            info.game  = options.game;
            info.build = world::Scene::newUuid();
            for (const CookOptions::Level& l : options.levels) info.levels.push_back(l.path);
            const std::string text = json::write(info.toJson(), false);
            appendBlob(PakEntryKind::PackageInfo, kPackageInfo, "Package", text.data(), text.size());
        }
        const u64 endPos = writeToc(f, toc);

        if (!f) { outError = "Failed to write pak."; return false; }
        f.close();
        outStats.totalPakBytes = outStats.uncompressedBytes = endPos;
        if (compress)
        {
            CompressStats cs;
            const bool ok = compressFile(writePath, pakPath, assets.device().jobSystem(), cs, outError);
            std::filesystem::remove(writePath, ec);
            if (!ok) return false;
            outStats.totalPakBytes = cs.bytesOut;
            ACH_LOG_INFO("Cooker", "Compressed {:.1f} MiB to {:.1f} MiB ({:.0f}%) in {:.0f} ms.", cs.bytesIn / 1048576.0, cs.bytesOut / 1048576.0, 100.0 * cs.bytesOut / (std::max<u64>)(cs.bytesIn, 1), cs.ms);
        }
        if (outStats.impostors > 0) ACH_LOG_INFO("Cooker", "Stored {} impostors.", outStats.impostors);
        outStats.elapsedMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ACH_LOG_INFO("Cooker", "Cooked '{}' ({:.2f} MiB, {} entries: {} meshes, {} skels, {} anims, {} audio, {} scripts, {} prefabs, {} matGraphs) in {:.1f} ms; cluster hierarchies: {} ({} clusters, {} streamed, {:.1f} ms){}.",
            pakPath, outStats.totalPakBytes / 1048576.0, toc.size(), outStats.meshes, outStats.skeletons, outStats.animClips,
            outStats.audioClips, outStats.scripts, outStats.prefabs, outStats.materialGraphs, outStats.elapsedMs, outStats.clusterHierarchies,
            outStats.hierarchyClusters, outStats.streamedMeshes, outStats.hierarchyMs, options.clusterHierarchies ? "" : " (off)");
        return true;
    }

    bool PakReader::open(const std::string& pakPath, std::string& outError)
    {
        m_entries.clear();
        m_files = { pakPath };
        m_info  = {};
        m_parts.clear();
        outError.clear();

        const u64 fileSize = storedFileSize(pakPath);
        if (fileSize < sizeof(PakHeader)) { outError = std::format("Pak '{}' is missing or damaged", pakPath); return false; }
        if (blockTable(pakPath) && !storageAvailable()) { outError = std::format("Pak '{}' is compressed: dstorage.dll and dstoragecore.dll must lie next to the program", pakPath); return false; }

        PakHeader hdr{};
        if (!readStored(pakPath, 0, sizeof(hdr), &hdr) || hdr.magic != kPakMagic || hdr.version != kPakVer)
        {
            outError = "Invalid Acheron .achpak header or unsupported version";
            return false;
        }
        if (hdr.tocSize > fileSize || hdr.tocOffset > fileSize - hdr.tocSize)
        {
            outError = "Pak TOC out of bounds";
            return false;
        }

        std::vector<u8> tocBuf(hdr.tocSize);
        if (!readStored(pakPath, hdr.tocOffset, hdr.tocSize, tocBuf.data()))
        {
            outError = "Pak TOC could not be read";
            return false;
        }

        ByteReader r{ tocBuf.data(), tocBuf.size(), 0 };
        constexpr usize kMinTocEntry = sizeof(u64) + 1 + sizeof(u32) + 2 * sizeof(u64) + 2 * sizeof(u32);
        if (!r.fits(hdr.entryCount, kMinTocEntry))
        {
            outError = "Pak TOC entry count exceeds the TOC size";
            return false;
        }
        m_entries.reserve(hdr.entryCount);
        for (u32 i = 0; i < hdr.entryCount; ++i)
        {
            PakTocEntry e{};
            u8 k = 0;
            if (!r.readPod(e.pathHash) || !r.readPod(k) || !r.readPod(e.flags) ||
                !r.readPod(e.offset) || !r.readPod(e.size) || !r.readStr(e.path) || !r.readStr(e.name) ||
                e.offset < sizeof(PakHeader) || e.size > hdr.tocOffset || e.offset > hdr.tocOffset - e.size)
            {
                outError = "Corrupt pak TOC";
                m_entries.clear();
                return false;
            }
            e.kind = static_cast<PakEntryKind>(k);
            m_entries.push_back(std::move(e));
        }
        for (const PakTocEntry& e : m_entries)
        {
            std::vector<u8> bytes;
            if (e.kind != PakEntryKind::PackageInfo || !readEntryBytes(e, bytes)) continue;
            if (const auto j = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) m_info.fromJson(*j);
        }
        return true;
    }

    bool PakReader::add(const std::string& partPath, std::string& outError)
    {
        PakReader part;
        if (!isOpen()) { outError = "there is no package"; return false; }
        if (!part.open(partPath, outError)) return false;
        const PackageInfo& i = part.m_info;
        if (i.kind == PackageKind::Game) { outError = "it is a whole game, not a part"; return false; }
        if (i.kind == PackageKind::Patch && (i.of == 0 || i.of != m_info.build)) { outError = "this patch is for another version of the game"; return false; }
        if (i.game != m_info.game) { outError = std::format("it belongs to '{}'", i.game); return false; }
        std::unordered_map<std::string, usize> at;
        for (usize k = 0; k < m_entries.size(); ++k) at.emplace(keyOf(m_entries[k]), k);
        std::vector<bool> gone(m_entries.size(), false);
        for (const std::string& r : i.removed) if (const auto it = at.find(r); it != at.end()) gone[it->second] = true;
        const u32 file = static_cast<u32>(m_files.size());
        std::vector<PakTocEntry> more;
        for (PakTocEntry e : part.m_entries)
        {
            if (e.kind == PakEntryKind::PackageInfo) continue;
            e.file = file;
            const auto it = at.find(keyOf(e));
            // An add-on never replaces what the game has; lists and texts are read one after the other.
            if (it == at.end() || isList(e.kind) || (isTexts(e) && i.kind == PackageKind::AddOn)) more.push_back(std::move(e));
            else if (i.kind == PackageKind::Patch) { gone[it->second] = false; m_entries[it->second] = std::move(e); }
        }
        std::vector<PakTocEntry> all;
        for (usize k = 0; k < m_entries.size(); ++k) if (!gone[k]) all.push_back(std::move(m_entries[k]));
        for (PakTocEntry& e : more) all.push_back(std::move(e));
        m_entries = std::move(all);
        m_files.push_back(partPath);
        m_parts.push_back(i);
        return true;
    }

    bool PakReader::readEntryBytes(const PakTocEntry& entry, std::vector<u8>& outBytes) const
    {
        outBytes.resize(entry.size);
        return entry.file < m_files.size() && readStored(m_files[entry.file], entry.offset, entry.size, outBytes.data());
    }

    std::string PakReader::startLevel() const
    {
        for (const PakTocEntry& e : m_entries) if (e.kind == PakEntryKind::SceneJson && e.path == kStartup) return e.name;
        return {};
    }

    std::optional<JsonValue> PakReader::levelDocument(const std::string& path) const
    {
        for (const PakTocEntry& e : m_entries)
        {
            if (e.kind != PakEntryKind::SceneJson || (e.path != path && !(e.path == kStartup && e.name == path))) continue;
            std::vector<u8> bytes;
            if (!readEntryBytes(e, bytes)) return std::nullopt;
            if (auto j = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) return std::move(*j);
        }
        return std::nullopt;
    }

    std::optional<JsonValue> PakReader::project() const
    {
        for (const PakTocEntry& e : m_entries)
        {
            std::vector<u8> bytes;
            if (e.kind != PakEntryKind::Project || !readEntryBytes(e, bytes)) continue;
            if (auto j = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()))) return std::move(*j);
        }
        return std::nullopt;
    }

    bool PakReader::mountAndLoadScene(world::Scene& scene, AssetDatabase& assets, std::string& outError, JsonValue* outDocument) const
    {
        if (m_entries.empty()) { outError = "Pak is not open"; return false; }

        bool hasTextures = false;
        std::vector<const PakTocEntry*> matGraphs, materials;
        const PakTocEntry* sceneEntry     = nullptr;
        std::vector<u8> bytes;
        std::vector<u64> waiting;  // T22.4: animation graphs that did not compile yet

        // Pass 1: mount binary assets (meshes, skeletons, anims, audio, scripts, prefabs)
        for (const PakTocEntry& e : m_entries)
        {
            switch (e.kind)
            {
                case PakEntryKind::MaterialGraphsJson: matGraphs.push_back(&e); break;
                case PakEntryKind::MaterialsJson:      materials.push_back(&e); break;
                case PakEntryKind::SceneJson:          if (e.path == kStartup) sceneEntry = &e; break;
                case PakEntryKind::Project:
                case PakEntryKind::PackageInfo:        break;
                case PakEntryKind::CookedTexture:
                    hasTextures = true;
                    if (e.flags > static_cast<u32>(TextureKind::Normal) || e.path.empty() || e.pathHash != AssetDatabase::idFromPath(e.path) ||
                        !assets.addPakTexture(e.path, e.name, static_cast<TextureKind>(e.flags), m_files[e.file], e.offset, e.size))
                    {
                        outError = std::format("Invalid or unavailable pak texture '{}'.", e.path);
                        return false;
                    }
                    break;
                case PakEntryKind::CookedMesh:
                    (void)loadCookedMeshFile(assets, e.path, e.name, m_files[e.file], e.offset, e.size);
                    break;
                case PakEntryKind::Skeleton:
                    if (readEntryBytes(e, bytes)) (void)loadSkeletonBinary(assets, e.path, e.name, bytes.data(), bytes.size());
                    break;
                case PakEntryKind::AnimClip:
                    if (readEntryBytes(e, bytes)) (void)loadAnimBinary(assets, e.path, e.name, bytes.data(), bytes.size());
                    break;
                case PakEntryKind::AnimGraph:
                    if (readEntryBytes(e, bytes))
                    {
                        AnimGraphAsset g{};
                        g.name = e.name;
                        g.json.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                        const u64 gid = assets.addAnimGraph(e.path, std::move(g));
                        std::string err;
                        if (!anim::updateAnimGraphAsset(assets, gid, assets.animGraph(gid)->json, err))
                            waiting.push_back(gid);  // it can use a graph that comes later
                    }
                    break;
                case PakEntryKind::Effect:
                    if (readEntryBytes(e, bytes))
                    {
                        std::string err;
                        if (!vfx::updateEffectAsset(assets, assets.addEffect(e.path, {}), std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), err)) ACH_LOG_WARN("Pak", "Effect '{}': {}", e.path, err);
                    }
                    break;
                case PakEntryKind::Weather:
                    if (readEntryBytes(e, bytes))
                    {
                        std::string err;
                        if (!world::updateWeatherAsset(assets, assets.addWeather(e.path, {}), std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), err)) ACH_LOG_WARN("Pak", "Weather '{}': {}", e.path, err);
                    }
                    break;
                case PakEntryKind::LightProfile:
                    if (readEntryBytes(e, bytes)) (void)world::addLightProfile(assets, e.path, { reinterpret_cast<const char*>(bytes.data()), bytes.size() });
                    break;
                case PakEntryKind::Sprite:
                    if (readEntryBytes(e, bytes) && bytes.size() >= 16)
                    {
                        u32 n[4]{};
                        std::memcpy(n, bytes.data(), 16);
                        if (16ull + n[0] + n[1] + n[2] + n[3] > bytes.size()) break;
                        const u8* p = bytes.data() + 16;
                        const std::string text(reinterpret_cast<const char*>(p), n[0]);
                        p += n[0];
                        std::vector<std::vector<u8>> files;
                        for (u32 i = 1; i < 4; ++i) { files.emplace_back(p, p + n[i]); p += n[i]; }
                        std::string err;
                        if (!world::updateSpriteAsset(assets, assets.addSprite(e.path, {}), text, err, &files) || !err.empty()) ACH_LOG_WARN("Pak", "Sprites '{}': {}", e.path, err);
                    }
                    break;
                case PakEntryKind::AudioClip:
                    if (!loadAudioBinary(assets, m_files[e.file], e)) ACH_LOG_WARN("Pak", "Cannot read the sound '{}'", e.path);
                    break;
                case PakEntryKind::Sound:
                    if (readEntryBytes(e, bytes))
                    {
                        std::string err;
                        if (!audio::updateSoundAsset(assets, assets.addSound(e.path, {}), std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()), err)) ACH_LOG_WARN("Pak", "Sound '{}': {}", e.path, err);
                    }
                    break;
                case PakEntryKind::Script:
                    if (readEntryBytes(e, bytes))
                    {
                        ScriptAsset s{};
                        s.name = e.name;
                        s.source.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                        if (e.file > 0 && isTexts(e))  // T26.14: more lines for a language the game has
                            if (const ScriptAsset* had = assets.script(AssetDatabase::idFromPath(e.path)))
                                s.source = joinTexts(had->source, s.source);
                        (void)assets.addScript(e.path, std::move(s));
                    }
                    break;
                case PakEntryKind::Prefab:
                    if (readEntryBytes(e, bytes))
                    {
                        PrefabAsset p{};
                        p.name = e.name;
                        p.json.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                        (void)assets.addPrefab(e.path, std::move(p));
                    }
                    break;
                case PakEntryKind::EntityClass:
                    if (readEntryBytes(e, bytes))
                    {
                        ClassAsset c{};
                        c.name = e.name;
                        c.json.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
                        (void)assets.addClass(e.path, std::move(c));
                    }
                    break;
                case PakEntryKind::Rig:
                    if (readEntryBytes(e, bytes))
                    {
                        auto json = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
                        auto rig  = json ? readRig(*json) : std::nullopt;
                        if (!rig) { outError = std::format("Invalid rig '{}'.", e.path); return false; }
                        rig->path = e.path;
                        (void)assets.setRig(std::move(*rig));
                    }
                    break;
                case PakEntryKind::Garment:
                    if (readEntryBytes(e, bytes))
                    {
                        auto json = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
                        auto g    = json ? readGarment(*json) : std::nullopt;
                        if (!g) { outError = std::format("Invalid garment '{}'.", e.path); return false; }
                        g->path = e.path;
                        (void)assets.setGarment(std::move(*g));
                    }
                    break;
                case PakEntryKind::Impostor:
                    if (readEntryBytes(e, bytes)) (void)assets.addImpostor(bytes.data(), bytes.size(), "");
                    break;
            }
        }

        for (const u64 id : waiting)
        {
            std::string err;
            if (!anim::updateAnimGraphAsset(assets, id, std::string(assets.animGraph(id)->json), err)) ACH_LOG_WARN("Pak", "Animation graph '{}': {}", assets.pathOf(id), err);
        }

        // Pass 2: material graphs -> materials -> scene
        for (const PakTocEntry* list : matGraphs)
        {
            if (!readEntryBytes(*list, bytes)) continue;
            if (auto j = JsonValue::parse(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
                deserializeMaterialGraphs(assets, *j);
        }
        for (const PakTocEntry* list : materials)
        {
            if (!readEntryBytes(*list, bytes)) continue;
            if (auto j = JsonValue::parse(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size())))
                assets.deserializeMaterials(*j, hasTextures);
        }
        if (!sceneEntry || !readEntryBytes(*sceneEntry, bytes))
        {
            outError = "Pak does not contain a startup scene";
            return false;
        }
        auto sceneDoc = JsonValue::parse(std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        if (!sceneDoc)
        {
            outError = std::format("Failed to parse pak scene JSON: {}", sceneDoc.error());
            return false;
        }
        if (!scene.deserializeDocument(*sceneDoc, &assets.resolver()))
        {
            outError = "Failed to deserialize scene from pak";
            return false;
        }
        syncSceneGarments(scene, assets);  // T23.2: restore split-body display & recipes
        scene.updateTransforms();
        if (outDocument) *outDocument = std::move(*sceneDoc);
        return true;
    }
}

namespace acheron::content
{
    bool checkClusterHierarchy(const std::string& name, const MeshData& mesh, std::string& report)
    {
        std::vector<Vec3> positions(mesh.vertices.size());
        for (usize i = 0; i < positions.size(); ++i) positions[i] = mesh.vertices[i].position;
        ClusterHierarchy h;
        ClusterBuildStats st{};
        const bool built = buildClusterHierarchy(positions, mesh.indices, h, &st);
        const ClusterValidation v = built ? validateClusterHierarchy(h, positions, mesh.indices) : ClusterValidation{};
        const bool ok = built && v.ok;
        report += std::format("{}{} {}: {} tris, {} levels, {} clusters, {} roots, {:.0f} ms{}", report.empty() ? "" : "\n", ok ? "ok  " : "FAIL", name,
            mesh.indices.size() / 3, h.levelCount, h.clusters.size(), st.roots, st.totalMs, ok ? std::string() : " - " + v.message);
        return ok;
    }

    u32 checkPrimitiveClusterHierarchies(u32& checked, std::string& report)
    {
        const std::pair<const char*, MeshData> meshes[] = { { "cube", primitives::cube() }, { "uv sphere", primitives::sphere() },
            { "plane 64 (open)", primitives::plane(64) }, { "cylinder", primitives::cylinder() }, { "cone", primitives::cone() },
            { "torus", primitives::torus() }, { "fine torus", primitives::torus(0.35f, 0.15f, 256, 96) }, { "sculpture 24", primitives::sculpture(24) } };
        u32 passed = 0;
        for (const auto& [name, md] : meshes)
        {
            ++checked;
            passed += checkClusterHierarchy(name, md, report) ? 1u : 0u;
        }
        return passed;
    }

    int runClusterHierarchyTest(u32 n, const std::string& outFile)
    {
        if (n == 0)
        {
            u32 checked = 0;
            std::string report;
            const u32 passed = checkPrimitiveClusterHierarchies(checked, report);
            ACH_LOG_INFO("Cluster", "Primitives:\n{}", report);
            ACH_LOG_INFO("Cluster", "Cluster test {} ({} / {} meshes).", passed == checked ? "PASSED" : "FAILED", passed, checked);
            return passed == checked ? 0 : 2;
        }
        const auto t0 = std::chrono::steady_clock::now();
        MeshAsset mesh{};
        {
            MeshData md = primitives::sculpture(n);
            mesh.cpuVertices = std::move(md.vertices);
            mesh.cpuIndices  = std::move(md.indices);
        }
        const f64 genMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
        std::vector<Vec3> positions(mesh.cpuVertices.size());
        for (usize i = 0; i < positions.size(); ++i) positions[i] = mesh.cpuVertices[i].position;
        ACH_LOG_INFO("Cluster", "Sculpture n={}: {} triangles, {} vertices (generated in {:.0f} ms).", n, mesh.cpuIndices.size() / 3,
            positions.size(), genMs);

        auto hierarchy = std::make_shared<ClusterHierarchy>();
        ClusterBuildStats st{};
        u32 threads = 0;  // ACHERON_CLUSTER_THREADS=N measures the build on fewer cores
        char* env = nullptr;
        usize envLen = 0;
        if (_dupenv_s(&env, &envLen, "ACHERON_CLUSTER_THREADS") == 0 && env)
        {
            threads = static_cast<u32>(std::strtoul(env, nullptr, 10));
            std::free(env);
        }
        if (!buildClusterHierarchy(positions, mesh.cpuIndices, *hierarchy, &st, threads))
        {
            ACH_LOG_ERROR("Cluster", "Build failed.");
            return 1;
        }
        std::string perLevel;
        for (usize l = 0; l < st.trianglesPerLevel.size(); ++l)
            perLevel += std::format("{}{}/{}", l ? " " : "", st.trianglesPerLevel[l], st.clustersPerLevel[l]);
        ACH_LOG_INFO("Cluster", "Hierarchy built in {:.0f} ms on {} threads (clusters {:.0f} ms, partition {:.0f} ms, simplify + re-split {:.0f} ms): "
            "{} levels, {} clusters, {} groups, {} roots ({} triangles), {} stalled groups.",
            st.totalMs, st.threads, st.clusterMs, st.partitionMs, st.simplifyMs, st.levels, st.clusters, st.groups, st.roots, st.rootTriangles,
            st.stalledGroups);
        ACH_LOG_INFO("Cluster", "Triangles / clusters per level: {}", perLevel);

        const auto tv = std::chrono::steady_clock::now();
        const ClusterValidation v = validateClusterHierarchy(*hierarchy, positions, mesh.cpuIndices);
        ACH_LOG_INFO("Cluster", "Validation {} in {:.0f} ms: {} (error {} / sphere {} / structure {} violations).", v.ok ? "PASSED" : "FAILED",
            std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - tv).count(), v.message, v.errorViolations,
            v.sphereViolations, v.structureViolations);

        // Round trip through .achmesh v2.
        mesh.clusterHierarchy = hierarchy;
        CookOptions resident{};
        resident.clusterStreaming = false;
        const std::vector<u8> blob = cookMeshBinary(mesh, resident);
        MeshData md{};
        std::vector<SkinWeight> sw;
        ClusterHierarchy back;
        const bool parsed = parseCookedMesh(blob.data(), blob.size(), md, sw, &back);
        MeshAsset again{};
        again.cpuVertices = md.vertices;
        again.cpuIndices  = md.indices;
        again.clusterHierarchy = std::make_shared<ClusterHierarchy>(back);
        const bool same = parsed && cookMeshBinary(again, resident) == blob && back.clusters.size() == hierarchy->clusters.size();
        ACH_LOG_INFO("Cluster", ".achmesh v2 round trip {}: {:.1f} MiB ({:.1f} MiB of hierarchy).", same ? "ok" : "FAILED", blob.size() / 1048576.0,
            (blob.size() - mesh.cpuVertices.size() * sizeof(Vertex) - mesh.cpuIndices.size() * 4) / 1048576.0);
        if (!outFile.empty())
        {
            std::ofstream f(outFile, std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(blob.data()), static_cast<std::streamsize>(blob.size()));
            ACH_LOG_INFO("Cluster", "Wrote {}", outFile);
        }
        // T10.5: the page layout of the same hierarchy, its .achmesh v3 head, and cuts with random pages missing.
        bool pagesOk = false;
        {
            const auto tp = std::chrono::steady_clock::now();
            const MeshData source{ mesh.cpuVertices, mesh.cpuIndices, {} };
            ClusterPageSet set, read;
            std::vector<u8> pageData;
            std::string message = "build failed";
            pagesOk = buildClusterPages(source, *hierarchy, set, pageData);
            const f64 buildMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - tp).count();
            pagesOk = pagesOk && validateClusterPages(source, *hierarchy, set, pageData, message);
            const std::vector<u8> v3 = writeStreamedMesh(set, pageData);
            StreamedHeader sh{};
            std::memcpy(&sh, v3.data(), sizeof(sh));
            const bool headOk = readStreamedHead(std::vector<u8>(v3.begin(), v3.begin() + static_cast<std::ptrdiff_t>(sh.headBytes)), sh, read) && writeStreamedMesh(read, pageData) == v3;
            pagesOk = pagesOk && headOk;
            ACH_LOG_INFO("Cluster", "Pages {} (built in {:.0f} ms): {}; .achmesh v3 round trip {} ({:.1f} MiB, head {:.1f} MiB).", pagesOk ? "ok" : "FAILED", buildMs, message,
                headOk ? "ok" : "FAILED", v3.size() / 1048576.0, sh.headBytes / 1048576.0);
        }
        const bool fast = st.totalMs < 30000.0;
        ACH_LOG_INFO("Cluster", "Cluster test {} (build {:.1f} s, limit 30 s).", v.ok && same && pagesOk && fast ? "PASSED" : "FAILED", st.totalMs / 1000.0);
        return v.ok && same && pagesOk && fast ? 0 : 2;
    }
}
// Patches and add-ons (T26.14): a package that lies on top of a package. Docs/Gameplay/Phase26.md, section T26.14.
namespace acheron::content
{
    JsonValue PackageInfo::toJson() const
    {
        JsonValue::Array gone, all;
        for (const std::string& r : removed) gone.push_back(r);
        for (const std::string& l : levels) all.push_back(l);
        return JsonValue(JsonValue::Object{ { "kind", kind == PackageKind::Game ? "game" : kind == PackageKind::Patch ? "patch" : "addon" }, { "game", game }, { "name", name }, { "build", reflect::uuidText(build) },
            { "of", reflect::uuidText(of) }, { "version", version }, { "removed", JsonValue(std::move(gone)) }, { "levels", JsonValue(std::move(all)) } });
    }

    void PackageInfo::fromJson(const JsonValue& j)
    {
        const auto number = [](const JsonValue& v) { return reflect::uuidOf(v.asString()); };
        kind    = j["kind"].asString() == "patch" ? PackageKind::Patch : j["kind"].asString() == "addon" ? PackageKind::AddOn : PackageKind::Game;
        game    = j["game"].asString();
        name    = j["name"].asString();
        build   = number(j["build"]);
        of      = number(j["of"]);
        version = j["version"].asUint();
        removed.clear(); levels.clear();
        for (const JsonValue& r : j["removed"].asArray()) removed.push_back(r.asString());
        for (const JsonValue& l : j["levels"].asArray()) levels.push_back(l.asString());
    }

    namespace
    {
        // The elements of a list that the other one does not have, or, with `changed`, has differently.
        std::string moreOf(const std::vector<u8>& was, const std::vector<u8>& now, bool changed, u32& count)
        {
            const auto listOf = [](const std::vector<u8>& b) { auto j = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(b.data()), b.size())); return j ? std::move(*j) : JsonValue(JsonValue::Array{}); };
            const JsonValue a = listOf(was), b = listOf(now);
            std::unordered_map<std::string, std::string> known;
            for (const JsonValue& e : a.asArray()) known[e["path"].asString()] = json::write(e, false);
            JsonValue::Array out;
            for (const JsonValue& e : b.asArray())
                if (const auto it = known.find(e["path"].asString()); it == known.end() || (changed && it->second != json::write(e, false))) out.push_back(e);
            count = static_cast<u32>(out.size());
            return json::write(JsonValue(std::move(out)), false);
        }
        std::string moreTexts(const std::vector<u8>& was, const std::vector<u8>& now, u32& count)
        {
            const auto a = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(was.data()), was.size())), b = JsonValue::parse(std::string_view(reinterpret_cast<const char*>(now.data()), now.size()));
            count = 0;
            if (!a || !b || !b->isObject()) return {};
            JsonValue::Object out = b->asObject(), texts;
            for (const auto& [text, to] : (*b)["texts"].asObject()) if ((*a)["texts"][text].isNull()) texts[text] = to;
            count = static_cast<u32>(texts.size());
            out["texts"] = JsonValue(std::move(texts));
            return json::write(JsonValue(std::move(out)), false);
        }
    }

    void PakReader::addParts(const std::string& folder)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const auto files = [&](const char* dir, const char* ending) {
            std::vector<fs::path> out;
            for (const auto& f : fs::directory_iterator(fs::path(folder) / dir, ec)) if (f.path().extension() == ending) out.push_back(f.path());
            std::sort(out.begin(), out.end());
            return out; };
        // A patch holds everything since the game was given out: only the newest counts.
        std::string error;
        fs::path newest;
        u32 version = 0;
        for (const fs::path& f : files("Data", ".achpatch"))
        {
            PakReader r;
            if (!r.open(f.string(), error)) { ACH_LOG_WARN("Pak", "'{}' is left out: {}", f.string(), error); continue; }
            if (r.m_info.kind != PackageKind::Patch || r.m_info.of != m_info.build) { ACH_LOG_WARN("Pak", "'{}' is left out: it is for another version of the game", f.string()); continue; }
            if (r.m_info.version > version) { version = r.m_info.version; newest = f; }
        }
        std::vector<fs::path> all = files("AddOns", ".achaddon");
        if (!newest.empty()) all.insert(all.begin(), newest);
        for (const fs::path& f : all)
        {
            if (!add(f.string(), error)) { ACH_LOG_WARN("Pak", "'{}' is left out: {}", f.string(), error); continue; }
            const PackageInfo& i = m_parts.back();
            if (i.kind == PackageKind::Patch) ACH_LOG_INFO("Pak", "Patch {} is on.", i.version);
            else ACH_LOG_INFO("Pak", "Add-on '{}' is on: {} levels.", i.name, i.levels.size());
        }
    }

    bool writePart(const std::string& given, const std::string& today, const std::string& out, PackageInfo& info, JobSystem* jobs, bool compress, PartStats& stats, std::string& error)
    {
        stats = {};
        PakReader a, b;
        if (!a.open(given, error) || !b.open(today, error)) return false;
        if (a.info().build == 0) { error = "that game was packaged before there were patches and add-ons; package it once more, and give out that one"; return false; }
        if (a.info().game != b.info().game) { error = std::format("that game is called '{}', this one '{}'", a.info().game, b.info().game); return false; }
        const bool addOn = info.kind == PackageKind::AddOn;
        info.of      = a.info().build;
        info.build   = world::Scene::newUuid();
        info.game    = a.info().game;
        info.removed.clear(); info.levels.clear();

        compress = compress && storageAvailable();
        const std::string to = compress ? out + ".tmp" : out;
        std::ofstream f(to, std::ios::binary | std::ios::trunc);
        const PakHeader hdr{};
        f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
        if (!f) { error = std::format("Cannot write '{}'", to); return false; }
        std::vector<PakTocEntry> toc;
        const auto put = [&](const PakTocEntry& of, const void* data, usize size) {
            PakTocEntry e = of;
            // Pages and tiles are read as they lie: the place within a storage block stays the same.
            u64 at = static_cast<u64>(f.tellp());
            at += (of.offset - at) & (kPakTileAlignment - 1);
            f.seekp(static_cast<std::streamoff>(at));
            e.offset = at;
            e.size   = size;
            if (size > 0) f.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
            toc.push_back(std::move(e));
        };

        std::unordered_map<std::string, const PakTocEntry*> had;
        for (const PakTocEntry& e : a.entries()) had.emplace(keyOf(e), &e);
        std::unordered_set<std::string> stays;
        std::vector<u8> was, now;
        for (const PakTocEntry& e : b.entries())
        {
            if (e.kind == PakEntryKind::PackageInfo) continue;
            const std::string key = keyOf(e);
            stays.insert(key);
            const auto it = had.find(key);
            if (!b.readEntryBytes(e, now)) { error = std::format("'{}' cannot be read", e.path); return false; }
            if (it == had.end())
            {
                put(e, now.data(), now.size());
                ++stats.added;
                if (e.kind == PakEntryKind::SceneJson && e.name != "Cell") info.levels.push_back(e.path);
                continue;
            }
            if (!a.readEntryBytes(*it->second, was)) { error = std::format("'{}' of the game that was given out cannot be read", e.path); return false; }
            if (was == now && it->second->flags == e.flags && it->second->name == e.name) { ++stats.same; continue; }
            u32 count = 0;
            if (isList(e.kind) || (addOn && isTexts(e)))
            {
                const std::string more = isList(e.kind) ? moreOf(was, now, !addOn, count) : moreTexts(was, now, count);
                if (count > 0) { put(e, more.data(), more.size()); ++stats.changed; } else ++stats.same;
                if (addOn && isList(e.kind)) { u32 all = 0; (void)moreOf(was, now, true, all); if (all > count) stats.left.push_back(std::format("{} of {}", all - count, e.name)); }
                continue;
            }
            // The project names more levels, for example; an add-on says which it brings.
            if (addOn) { if (e.kind != PakEntryKind::Project) stats.left.push_back(e.path); continue; }
            put(e, now.data(), now.size());
            ++stats.changed;
        }
        if (!addOn)
            for (const PakTocEntry& e : a.entries())
                if (e.kind != PakEntryKind::PackageInfo && !stays.contains(keyOf(e))) { info.removed.push_back(keyOf(e)); ++stats.removed; }
        std::error_code ec;
        if (toc.empty() && info.removed.empty())
        {
            f.close();
            std::filesystem::remove(to, ec);
            error = "nothing has changed since that game was given out";
            return false;
        }
        PakTocEntry head;
        head.kind     = PakEntryKind::PackageInfo;
        head.path     = kPackageInfo;
        head.name     = "Package";
        head.pathHash = AssetDatabase::idFromPath(head.path);
        const std::string text = json::write(info.toJson(), false);
        put(head, text.data(), text.size());
        stats.bytes = writeToc(f, toc);
        if (!f) { error = std::format("Cannot write '{}'", to); return false; }
        f.close();
        if (!compress) return true;
        CompressStats cs;
        const bool ok = compressFile(to, out, jobs, cs, error);
        std::filesystem::remove(to, ec);
        stats.bytes = cs.bytesOut;
        return ok;
    }

    std::string checkParts(AssetDatabase& assets, JobSystem* jobs)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        const fs::path dir = "selftest_parts";
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        const auto file = [&](const char* name) { return (dir / name).string(); };
        const auto put = [&](const char* path, const char* text) { ScriptAsset s; s.name = path; s.source = text; (void)assets.addScript(path, std::move(s)); };
        world::Scene start, second;
        (void)start.createEntity("Start");
        (void)second.createEntity("Before");
        CookOptions o;
        o.pakTextures = false;
        o.game        = "Parts";
        o.project     = "{\"name\":\"Parts\"}";
        o.startLevel  = "parts://Start";
        o.levels      = { { "parts://Second", &second } };
        CookStats cs;
        std::string error;
        const auto cook = [&](const char* name) { return PakWriter::cookProject(start, assets, file(name), cs, error, o); };
        put("parts://Same.ach", "same");
        put("parts://Changed.ach", "before");
        put("parts://xx.achtext", "{\"format\":\"AcheronTexts\",\"language\":\"xx\",\"texts\":{\"One\":\"Eins\"}}");
        const auto result = [&]() -> std::string {
            if (!cook("game.achpak")) return "cooking: " + error;
            if (!cook("same.achpak")) return "cooking again: " + error;
            PackageInfo info;
            PartStats st;
            info.kind = PackageKind::Patch;
            info.version = 1;
            if (writePart(file("game.achpak"), file("same.achpak"), file("none.achpatch"), info, jobs, true, st, error)) return std::format("a game packed twice differs in {} things", st.changed + st.added);
            // A patch: one text and one level are different.
            put("parts://Changed.ach", "after");
            (void)second.createEntity("After");
            if (!cook("later.achpak") || !writePart(file("game.achpak"), file("later.achpak"), file("Patch1.achpatch"), info, jobs, true, st, error)) return "a patch: " + error;
            if (st.changed != 2 || st.added != 0 || st.removed != 0) return std::format("a patch has {} changed, {} new and {} removed things instead of 2, 0, 0", st.changed, st.added, st.removed);
            // An add-on: a level, and lines for a language. What it changed of the game stays behind.
            world::Scene island;
            (void)island.createEntity("Palm");
            o.levels.push_back({ "parts://Island", &island });
            put("parts://xx.achtext", "{\"format\":\"AcheronTexts\",\"language\":\"xx\",\"texts\":{\"One\":\"Uno\",\"Two\":\"Zwei\"}}");
            info = {};
            info.kind = PackageKind::AddOn;
            info.name = "Island";
            if (!cook("more.achpak") || !writePart(file("game.achpak"), file("more.achpak"), file("Island.achaddon"), info, jobs, true, st, error)) return "an add-on: " + error;
            if (st.added != 1 || st.left.size() != 2 || info.levels != std::vector<std::string>{ "parts://Island" }) return std::format("an add-on has {} new things and leaves {}", st.added, st.left.size());


            PakReader game;
            if (!game.open(file("game.achpak"), error) || game.levelDocument("parts://Island")) return "the game alone";
            if (!game.add(file("Patch1.achpatch"), error) || !game.add(file("Island.achaddon"), error)) return "they are not taken: " + error;
            const auto entities = [&](const char* level) { const auto d = game.levelDocument(level); return d ? (*d)["entities"].asArray().size() : usize{ 0 }; };
            if (entities("parts://Second") != 2 || entities("parts://Island") != 1 || game.parts().size() != 2)
                return std::format("the levels have {} and {} entities instead of 2 and 1", entities("parts://Second"), entities("parts://Island"));
            const auto text = [&](const char* path) {  // as mounting reads it
                std::string all;
                std::vector<u8> bytes;
                for (const PakTocEntry& e : game.entries())
                    if (e.path == path && game.readEntryBytes(e, bytes)) { const std::string s(reinterpret_cast<const char*>(bytes.data()), bytes.size()); all = all.empty() ? s : joinTexts(all, s); }
                return all; };
            if (text("parts://Changed.ach") != "after" || text("parts://Same.ach") != "same") return "a script is '" + text("parts://Changed.ach") + "'";
            const auto texts = JsonValue::parse(text("parts://xx.achtext"));
            if (!texts || (*texts)["texts"]["One"].asString() != "Eins" || (*texts)["texts"]["Two"].asString() != "Zwei") return "the texts of the add-on are not with those of the game";
            PakReader other;
            if (!other.open(file("later.achpak"), error) || other.add(file("Patch1.achpatch"), error)) return "a patch is taken by another build";
            return {};
        }();
        assets.fileReader().releaseFiles();
        fs::remove_all(dir, ec);
        return result;
    }
}
