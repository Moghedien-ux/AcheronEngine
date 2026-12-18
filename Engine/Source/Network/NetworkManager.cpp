#include <Acheron/Network/NetworkManager.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Scene/Scene.h>

#include <WinSock2.h>
#include <WS2tcpip.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>

namespace acheron
{
    namespace
    {
        constexpr u32 kNetMagic = 0x41434838u; // 'ACH8'
        std::atomic<i32> g_wsaRefCount{ 0 };

        bool ensureWsaStarted()
        {
            if (g_wsaRefCount.fetch_add(1) == 0)
            {
                WSADATA wsa{};
                if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
                {
                    g_wsaRefCount.fetch_sub(1);
                    return false;
                }
            }
            return true;
        }

        void releaseWsa()
        {
            if (g_wsaRefCount.fetch_sub(1) == 1)
            {
                WSACleanup();
            }
        }

#pragma pack(push, 1)
        struct NetPacketHeader
        {
            u32 magic{ kNetMagic };
            u8  kind{ 0 };
            u8  reserved{ 0 };
            u16 seq{ 0 };
            u32 senderId{ 0 };
        };

        struct HandshakePacket
        {
            NetPacketHeader hdr{};
            f32 clientTime{ 0.0f };
        };

        struct HandshakeAckPacket
        {
            NetPacketHeader hdr{};
            u32 assignedPeerId{ 0 };
            f32 echoedTime{ 0.0f };
        };

        struct EntitySnapshotPacket
        {
            NetPacketHeader hdr{};
            u32 netId{ 0 };
            f32 pos[3]{ 0.0f, 0.0f, 0.0f };
            f32 rot[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
            f32 hp{ 100.0f };
        };

        struct RpcActionPacket
        {
            NetPacketHeader hdr{};
            u8  rpcKind{ 0 };
            u8  pad[3]{ 0, 0, 0 };
            f32 pos[3]{ 0.0f, 0.0f, 0.0f };
            f32 dir[3]{ 0.0f, 0.0f, 1.0f };
            u32 param{ 0 };
        };
#pragma pack(pop)
    }

    NetworkManager::NetworkManager()
    {
        ensureWsaStarted();
    }

    NetworkManager::~NetworkManager()
    {
        disconnect();
        releaseWsa();
    }

    bool NetworkManager::hostServer(u16 port)
    {
        disconnect();

        SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == INVALID_SOCKET)
        {
            m_stats.statusText = "Failed to create UDP socket";
            return false;
        }

        u_long nonBlocking = 1;
        ::ioctlsocket(sock, FIONBIO, &nonBlocking);

        int reuse = 1;
        ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        sockaddr_in addr{};
        addr.sin_family      = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port        = htons(port);

        if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
        {
            ::closesocket(sock);
            m_stats.statusText = "Failed to bind UDP port " + std::to_string(port);
            return false;
        }

        sockaddr_in bound{};
        int boundLen = sizeof(bound);
        u16 actualPort = port;
        if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0)
        {
            actualPort = ntohs(bound.sin_port);
        }

        m_socketHandle     = static_cast<u64>(sock);
        m_localPeerId      = 1;
        m_snapshotAccum    = 0.0f;
        m_heartbeatAccum   = 0.0f;
        m_peers.clear();

        m_stats = NetStats{};
        m_stats.role       = NetRole::ListenServer;
        m_stats.boundPort  = actualPort;
        m_stats.statusText = "Listening UDP :" + std::to_string(actualPort);

        ACH_LOG_INFO("Network", "WinSock2 UDP Listen Server started on port {}.", actualPort);
        return true;
    }

    bool NetworkManager::connectClient(const std::string& hostIp, u16 port)
    {
        disconnect();

        in_addr parsed{};
        if (::inet_pton(AF_INET, hostIp.c_str(), &parsed) != 1)
        {
            m_stats.statusText = "Invalid IPv4 address: " + hostIp;
            return false;
        }

        SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (sock == INVALID_SOCKET)
        {
            m_stats.statusText = "Failed to create client UDP socket";
            return false;
        }

        u_long nonBlocking = 1;
        ::ioctlsocket(sock, FIONBIO, &nonBlocking);

        sockaddr_in localAddr{};
        localAddr.sin_family      = AF_INET;
        localAddr.sin_addr.s_addr = htonl(INADDR_ANY);
        localAddr.sin_port        = 0;
        if (::bind(sock, reinterpret_cast<const sockaddr*>(&localAddr), sizeof(localAddr)) == SOCKET_ERROR)
        {
            ::closesocket(sock);
            m_stats.statusText = "Failed to bind client ephemeral UDP port";
            return false;
        }

        sockaddr_in bound{};
        int boundLen = sizeof(bound);
        u16 actualPort = 0;
        if (::getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0)
        {
            actualPort = ntohs(bound.sin_port);
        }

        m_socketHandle   = static_cast<u64>(sock);
        m_serverAddrIpv4 = parsed.s_addr;
        m_serverPortNet  = htons(port);
        m_localPeerId    = 0;
        m_snapshotAccum  = 0.0f;
        m_heartbeatAccum = 0.0f;

        m_stats = NetStats{};
        m_stats.role       = NetRole::Client;
        m_stats.boundPort  = actualPort;
        m_stats.remotePort = port;
        m_stats.statusText = "Connecting to " + hostIp + ":" + std::to_string(port) + "...";

        // Fire initial handshake
        HandshakePacket hs{};
        hs.hdr.kind     = static_cast<u8>(NetPacketKind::Handshake);
        hs.hdr.seq      = m_nextSeq++;
        hs.hdr.senderId = m_localPeerId;
        hs.clientTime   = m_clock;
        sendPacketTo(&hs, sizeof(hs), m_serverAddrIpv4, m_serverPortNet);

        ACH_LOG_INFO("Network", "WinSock2 UDP Client connecting to {}:{} (local :{}).", hostIp, port, actualPort);
        return true;
    }

    void NetworkManager::disconnect()
    {
        if (m_socketHandle != ~0ull)
        {
            ::closesocket(static_cast<SOCKET>(m_socketHandle));
            m_socketHandle = ~0ull;
        }
        m_peers.clear();
        m_serverAddrIpv4 = 0;
        m_serverPortNet  = 0;
        m_stats = NetStats{};
        m_stats.statusText = "Offline";
    }

    void NetworkManager::sendPacketTo(const void* data, usize size, u32 addrIpv4, u16 portNet)
    {
        if (m_socketHandle == ~0ull || size == 0) return;
        sockaddr_in dst{};
        dst.sin_family      = AF_INET;
        dst.sin_addr.s_addr = addrIpv4;
        dst.sin_port        = portNet;
        const int sent = ::sendto(
            static_cast<SOCKET>(m_socketHandle),
            static_cast<const char*>(data),
            static_cast<int>(size),
            0,
            reinterpret_cast<const sockaddr*>(&dst),
            sizeof(dst));
        if (sent > 0)
        {
            ++m_stats.packetsSent;
            m_stats.bytesSent += static_cast<u64>(sent);
        }
    }

    void NetworkManager::broadcastPacket(const void* data, usize size, u32 excludeAddr, u16 excludePort)
    {
        for (const auto& peer : m_peers)
        {
            if (excludeAddr != 0 && peer.addrIpv4 == excludeAddr && peer.portNet == excludePort) continue;
            sendPacketTo(data, size, peer.addrIpv4, peer.portNet);
        }
    }

    void NetworkManager::sendRpc(NetRpcKind kind, const Vec3& pos, const Vec3& dir, u32 param)
    {
        if (m_stats.role == NetRole::Offline || m_socketHandle == ~0ull) return;
        RpcActionPacket pkt{};
        pkt.hdr.kind     = static_cast<u8>(NetPacketKind::RpcAction);
        pkt.hdr.seq      = m_nextSeq++;
        pkt.hdr.senderId = m_localPeerId;
        pkt.rpcKind      = static_cast<u8>(kind);
        pkt.pos[0] = pos.x; pkt.pos[1] = pos.y; pkt.pos[2] = pos.z;
        pkt.dir[0] = dir.x; pkt.dir[1] = dir.y; pkt.dir[2] = dir.z;
        pkt.param  = param;

        if (m_stats.role == NetRole::ListenServer)
        {
            broadcastPacket(&pkt, sizeof(pkt));
        }
        else if (m_stats.role == NetRole::Client)
        {
            sendPacketTo(&pkt, sizeof(pkt), m_serverAddrIpv4, m_serverPortNet);
        }
    }

    void NetworkManager::sendEntitySnapshots(Scene& scene)
    {
        u32 count = 0;
        auto& reg = scene.registry();
        reg.each<ecs::TransformComponent, ecs::NetworkIdentityComponent>(
            [&](ecs::EntityId e, const ecs::TransformComponent& tr, const ecs::NetworkIdentityComponent& net) {
                if (net.netId == 0 || !net.replicateTransform) return;
                // Clients only transmit their locally-owned entity; server broadcasts all authoritative entities.
                if (m_stats.role == NetRole::Client && !net.isLocalOwned) return;

                EntitySnapshotPacket pkt{};
                pkt.hdr.kind     = static_cast<u8>(NetPacketKind::EntitySnapshot);
                pkt.hdr.seq      = m_nextSeq++;
                pkt.hdr.senderId = m_localPeerId;
                pkt.netId        = net.netId;
                pkt.pos[0] = tr.position.x; pkt.pos[1] = tr.position.y; pkt.pos[2] = tr.position.z;
                pkt.rot[0] = tr.rotation.x; pkt.rot[1] = tr.rotation.y; pkt.rot[2] = tr.rotation.z; pkt.rot[3] = tr.rotation.w;
                if (const auto* cs = reg.tryGet<ecs::CombatStatsComponent>(e))
                {
                    pkt.hp = cs->hp;
                }

                if (m_stats.role == NetRole::ListenServer)
                {
                    broadcastPacket(&pkt, sizeof(pkt));
                }
                else if (m_stats.role == NetRole::Client && m_stats.clientConnected)
                {
                    sendPacketTo(&pkt, sizeof(pkt), m_serverAddrIpv4, m_serverPortNet);
                }
                ++count;
            });
        m_stats.replicatedEntities = count;
    }

    void NetworkManager::applyIncomingPackets(Scene& scene)
    {
        if (m_socketHandle == ~0ull) return;
        u8 buf[512]{};

        for (int iter = 0; iter < 128; ++iter)
        {
            sockaddr_in from{};
            int fromLen = sizeof(from);
            const int n = ::recvfrom(
                static_cast<SOCKET>(m_socketHandle),
                reinterpret_cast<char*>(buf),
                static_cast<int>(sizeof(buf)),
                0,
                reinterpret_cast<sockaddr*>(&from),
                &fromLen);
            if (n <= 0) break;

            ++m_stats.packetsRecv;
            m_stats.bytesRecv += static_cast<u64>(n);

            if (static_cast<usize>(n) < sizeof(NetPacketHeader)) continue;
            NetPacketHeader hdr{};
            std::memcpy(&hdr, buf, sizeof(hdr));
            if (hdr.magic != kNetMagic) continue;

            const auto kind = static_cast<NetPacketKind>(hdr.kind);
            if (m_stats.role == NetRole::ListenServer)
            {
                // Register or refresh peer
                PeerEndpoint* found = nullptr;
                for (auto& p : m_peers)
                {
                    if (p.addrIpv4 == from.sin_addr.s_addr && p.portNet == from.sin_port)
                    {
                        p.timeSinceLastPacket = 0.0f;
                        found = &p;
                        break;
                    }
                }
                if (!found)
                {
                    PeerEndpoint np{};
                    np.addrIpv4 = from.sin_addr.s_addr;
                    np.portNet  = from.sin_port;
                    np.peerId   = static_cast<u32>(m_peers.size() + 2);
                    m_peers.push_back(np);
                    found = &m_peers.back();
                }

                if (kind == NetPacketKind::Handshake && static_cast<usize>(n) >= sizeof(HandshakePacket))
                {
                    HandshakePacket hs{};
                    std::memcpy(&hs, buf, sizeof(hs));
                    HandshakeAckPacket ack{};
                    ack.hdr.kind       = static_cast<u8>(NetPacketKind::HandshakeAck);
                    ack.hdr.seq        = m_nextSeq++;
                    ack.hdr.senderId   = m_localPeerId;
                    ack.assignedPeerId = found->peerId;
                    ack.echoedTime     = hs.clientTime;
                    sendPacketTo(&ack, sizeof(ack), from.sin_addr.s_addr, from.sin_port);
                }
                else if (kind == NetPacketKind::EntitySnapshot && static_cast<usize>(n) >= sizeof(EntitySnapshotPacket))
                {
                    EntitySnapshotPacket snap{};
                    std::memcpy(&snap, buf, sizeof(snap));
                    auto& reg = scene.registry();
                    reg.each<ecs::NetworkIdentityComponent>([&](ecs::EntityId e, ecs::NetworkIdentityComponent& net) {
                        if (net.netId == snap.netId && !net.isLocalOwned)
                        {
                            net.targetNetPos = { snap.pos[0], snap.pos[1], snap.pos[2] };
                            net.targetNetRot = Quat{ snap.rot[0], snap.rot[1], snap.rot[2], snap.rot[3] }.normalized();
                            net.hasNetTarget = true;
                            if (auto* cs = reg.tryGet<ecs::CombatStatsComponent>(e); cs && net.replicateVitals)
                            {
                                cs->hp = std::clamp(snap.hp, 0.0f, cs->maxHp);
                            }
                        }
                    });
                    // Relay snapshot to all other peers
                    broadcastPacket(&snap, sizeof(snap), from.sin_addr.s_addr, from.sin_port);
                }
                else if (kind == NetPacketKind::RpcAction && static_cast<usize>(n) >= sizeof(RpcActionPacket))
                {
                    RpcActionPacket pkt{};
                    std::memcpy(&pkt, buf, sizeof(pkt));
                    NetRpcEvent ev{};
                    ev.kind      = static_cast<NetRpcKind>(pkt.rpcKind);
                    ev.senderId  = found->peerId;
                    ev.position  = { pkt.pos[0], pkt.pos[1], pkt.pos[2] };
                    ev.direction = { pkt.dir[0], pkt.dir[1], pkt.dir[2] };
                    ev.param     = pkt.param;
                    m_recentRpcs.push_back(ev);
                    if (m_recentRpcs.size() > 32) m_recentRpcs.erase(m_recentRpcs.begin());
                    if (m_rpcCallback) m_rpcCallback(ev);
                    broadcastPacket(&pkt, sizeof(pkt), from.sin_addr.s_addr, from.sin_port);
                }
            }
            else if (m_stats.role == NetRole::Client)
            {
                if (kind == NetPacketKind::HandshakeAck && static_cast<usize>(n) >= sizeof(HandshakeAckPacket))
                {
                    HandshakeAckPacket ack{};
                    std::memcpy(&ack, buf, sizeof(ack));
                    m_localPeerId           = ack.assignedPeerId;
                    m_stats.clientConnected = true;
                    m_stats.pingMs          = (std::max)(0.2f, (m_clock - ack.echoedTime) * 1000.0f);
                    m_stats.statusText      = "Connected (Peer #" + std::to_string(m_localPeerId) + ")";
                }
                else if (kind == NetPacketKind::EntitySnapshot && static_cast<usize>(n) >= sizeof(EntitySnapshotPacket))
                {
                    EntitySnapshotPacket snap{};
                    std::memcpy(&snap, buf, sizeof(snap));
                    auto& reg = scene.registry();
                    reg.each<ecs::NetworkIdentityComponent>([&](ecs::EntityId e, ecs::NetworkIdentityComponent& net) {
                        if (net.netId == snap.netId && !net.isLocalOwned)
                        {
                            net.targetNetPos = { snap.pos[0], snap.pos[1], snap.pos[2] };
                            net.targetNetRot = Quat{ snap.rot[0], snap.rot[1], snap.rot[2], snap.rot[3] }.normalized();
                            net.hasNetTarget = true;
                            if (auto* cs = reg.tryGet<ecs::CombatStatsComponent>(e); cs && net.replicateVitals)
                            {
                                cs->hp = std::clamp(snap.hp, 0.0f, cs->maxHp);
                            }
                        }
                    });
                }
                else if (kind == NetPacketKind::RpcAction && static_cast<usize>(n) >= sizeof(RpcActionPacket))
                {
                    RpcActionPacket pkt{};
                    std::memcpy(&pkt, buf, sizeof(pkt));
                    NetRpcEvent ev{};
                    ev.kind      = static_cast<NetRpcKind>(pkt.rpcKind);
                    ev.senderId  = pkt.hdr.senderId;
                    ev.position  = { pkt.pos[0], pkt.pos[1], pkt.pos[2] };
                    ev.direction = { pkt.dir[0], pkt.dir[1], pkt.dir[2] };
                    ev.param     = pkt.param;
                    m_recentRpcs.push_back(ev);
                    if (m_recentRpcs.size() > 32) m_recentRpcs.erase(m_recentRpcs.begin());
                    if (m_rpcCallback) m_rpcCallback(ev);
                }
            }
        }
    }

    void NetworkManager::interpolateRemoteEntities(Scene& scene, f32 deltaTime)
    {
        const f32 alpha = std::clamp(deltaTime * 14.0f, 0.0f, 1.0f);
        auto& reg = scene.registry();
        reg.each<ecs::TransformComponent, ecs::NetworkIdentityComponent>(
            [&](ecs::EntityId, ecs::TransformComponent& tr, ecs::NetworkIdentityComponent& net) {
                if (net.isLocalOwned || !net.hasNetTarget) return;
                tr.position = Vec3::lerp(tr.position, net.targetNetPos, alpha);
                tr.rotation = Quat::slerp(tr.rotation, net.targetNetRot, alpha);
            });
    }

    void NetworkManager::tick(Scene& scene, f32 deltaTime)
    {
        if (m_stats.role == NetRole::Offline || m_socketHandle == ~0ull) return;
        m_clock += deltaTime;

        applyIncomingPackets(scene);

        // Age out silent peers on server (>12s silence)
        if (m_stats.role == NetRole::ListenServer)
        {
            for (auto& p : m_peers) p.timeSinceLastPacket += deltaTime;
            std::erase_if(m_peers, [](const PeerEndpoint& p) { return p.timeSinceLastPacket > 12.0f; });
            m_stats.peerCount = static_cast<u32>(m_peers.size());
        }
        else if (m_stats.role == NetRole::Client)
        {
            m_stats.peerCount = m_stats.clientConnected ? 1u : 0u;
            m_heartbeatAccum += deltaTime;
            if (!m_stats.clientConnected && m_heartbeatAccum >= 0.4f)
            {
                m_heartbeatAccum = 0.0f;
                HandshakePacket hs{};
                hs.hdr.kind     = static_cast<u8>(NetPacketKind::Handshake);
                hs.hdr.seq      = m_nextSeq++;
                hs.hdr.senderId = m_localPeerId;
                hs.clientTime   = m_clock;
                sendPacketTo(&hs, sizeof(hs), m_serverAddrIpv4, m_serverPortNet);
            }
            else if (m_stats.clientConnected && m_heartbeatAccum >= 2.0f)
            {
                m_heartbeatAccum = 0.0f;
                NetPacketHeader hb{};
                hb.kind     = static_cast<u8>(NetPacketKind::Heartbeat);
                hb.seq      = m_nextSeq++;
                hb.senderId = m_localPeerId;
                sendPacketTo(&hb, sizeof(hb), m_serverAddrIpv4, m_serverPortNet);
            }
        }

        // 20 Hz Entity Transform & Vitals Replication
        m_snapshotAccum += deltaTime;
        if (m_snapshotAccum >= 0.05f)
        {
            m_snapshotAccum = 0.0f;
            sendEntitySnapshots(scene);
        }

        interpolateRemoteEntities(scene, deltaTime);
    }
}
