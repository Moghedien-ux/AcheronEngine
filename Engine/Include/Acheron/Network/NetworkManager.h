#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <functional>
#include <string>
#include <vector>

namespace acheron
{
    class Scene;

    enum class NetRole : u8
    {
        Offline = 0,
        ListenServer,
        Client
    };

    enum class NetPacketKind : u8
    {
        Handshake      = 1,
        HandshakeAck   = 2,
        EntitySnapshot = 3,
        RpcAction      = 4,
        Heartbeat      = 5
    };

    enum class NetRpcKind : u8
    {
        FireShot        = 1,
        PlaceBuildPiece = 2,
        SkillCheckAlert = 3,
        InteractEvent   = 4
    };

    struct NetRpcEvent
    {
        NetRpcKind kind{ NetRpcKind::FireShot };
        u32  senderId{ 0 };
        Vec3 position{ 0.0f };
        Vec3 direction{ 0.0f, 0.0f, 1.0f };
        u32  param{ 0 };
    };

    struct NetStats
    {
        NetRole role{ NetRole::Offline };
        u16  boundPort{ 0 };
        u16  remotePort{ 0 };
        bool clientConnected{ false };
        u32  peerCount{ 0 };
        u64  packetsSent{ 0 };
        u64  packetsRecv{ 0 };
        u64  bytesSent{ 0 };
        u64  bytesRecv{ 0 };
        u32  replicatedEntities{ 0 };
        f32  pingMs{ 0.0f };
        std::string statusText{ "Offline" };
    };

    // Real non-blocking WinSock2 UDP multiplayer & entity replication layer.
    // Supports authoritative Listen Server, Client, and localhost loopback testing
    // with 20 Hz entity transform/vital snapshot replication and RPC broadcast.
    class NetworkManager final : NonCopyable
    {
    public:
        NetworkManager();
        ~NetworkManager();

        // Pass port = 0 to request an ephemeral OS-assigned UDP port.
        bool hostServer(u16 port = 27015);
        bool connectClient(const std::string& hostIp = "127.0.0.1", u16 port = 27015);
        void disconnect();

        void tick(Scene& scene, f32 deltaTime);
        void sendRpc(NetRpcKind kind, const Vec3& pos, const Vec3& dir, u32 param = 0);

        void setRpcCallback(std::function<void(const NetRpcEvent&)> cb) { m_rpcCallback = std::move(cb); }

        [[nodiscard]] NetRole role() const noexcept { return m_stats.role; }
        [[nodiscard]] bool isActive() const noexcept { return m_stats.role != NetRole::Offline; }
        [[nodiscard]] u16 boundPort() const noexcept { return m_stats.boundPort; }
        [[nodiscard]] const NetStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] const std::vector<NetRpcEvent>& recentRpcs() const noexcept { return m_recentRpcs; }
        void clearRecentRpcs() { m_recentRpcs.clear(); }

    private:
        struct PeerEndpoint
        {
            u32 addrIpv4{ 0 };     // network byte order
            u16 portNet{ 0 };      // network byte order
            u32 peerId{ 0 };
            f32 timeSinceLastPacket{ 0.0f };
        };

        void sendPacketTo(const void* data, usize size, u32 addrIpv4, u16 portNet);
        void broadcastPacket(const void* data, usize size, u32 excludeAddr = 0, u16 excludePort = 0);
        void sendEntitySnapshots(Scene& scene);
        void applyIncomingPackets(Scene& scene);
        void interpolateRemoteEntities(Scene& scene, f32 deltaTime);

        u64 m_socketHandle{ ~0ull };
        u32 m_localPeerId{ 1 };
        u16 m_nextSeq{ 1 };
        u32 m_serverAddrIpv4{ 0 };
        u16 m_serverPortNet{ 0 };
        f32 m_snapshotAccum{ 0.0f };
        f32 m_heartbeatAccum{ 0.0f };
        f32 m_clock{ 0.0f };

        std::vector<PeerEndpoint> m_peers;
        std::vector<NetRpcEvent>  m_recentRpcs;
        std::function<void(const NetRpcEvent&)> m_rpcCallback;
        NetStats m_stats{};
    };
}
