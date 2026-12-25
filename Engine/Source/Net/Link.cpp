#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <Acheron/Net/Link.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

namespace acheron::net
{
    // ---- bits -----------------------------------------------------------------------------------------------------------
    void BitWriter::bits(u64 value, u32 count)
    {
        if (count < 64) value &= (u64{ 1 } << count) - 1;
        while (count > 0)
        {
            if (m_free == 0) { m_out.push_back(0); m_free = 8; }
            const u32 n = (std::min)(count, m_free);
            m_out.back() |= static_cast<u8>((value & ((1u << n) - 1u)) << (8 - m_free));
            value >>= n;
            m_free -= n;
            count  -= n;
        }
    }

    void BitWriter::number(u64 v)
    {
        // 4, 8, 16, 32 or 64 bits
        const u32 size = v < 16 ? 0 : v < 256 ? 1 : v < 65536 ? 2 : v <= 0xFFFFFFFFull ? 3 : 4;
        for (u32 i = 0; i < size; ++i) flag(true);
        if (size < 4) flag(false);
        bits(v, 4u << size);
    }

    void BitWriter::real(f32 v) { bits(std::bit_cast<u32>(v), 32); }
    void BitWriter::real64(f64 v) { bits(std::bit_cast<u64>(v), 64); }

    void BitWriter::part(f32 v, f32 most, u32 count)
    {
        const f32 steps = static_cast<f32>((1u << (count - 1)) - 1u);  // zero stays zero
        bits(static_cast<u32>(static_cast<i32>(std::lround(std::clamp(v / most, -1.0f, 1.0f) * steps)) + static_cast<i32>(steps)), count);
    }

    // The biggest of the four numbers follows from the others.
    void BitWriter::turn(const Quat& q)
    {
        const f32 v[4]{ q.x, q.y, q.z, q.w };
        u32 most = 0;
        for (u32 i = 1; i < 4; ++i) if (std::abs(v[i]) > std::abs(v[most])) most = i;
        const f32 sign = v[most] < 0.0f ? -1.0f : 1.0f;
        bits(most, 2);
        for (u32 i = 0; i < 4; ++i) if (i != most) part(v[i] * sign, 0.70711f, 11);
    }

    void BitWriter::text(std::string_view s) { number(s.size()); bytes({ reinterpret_cast<const u8*>(s.data()), s.size() }); }

    void BitWriter::bytes(std::span<const u8> b)
    {
        if (m_free == 0) { m_out.insert(m_out.end(), b.begin(), b.end()); return; }
        for (const u8 x : b) bits(x, 8);
    }

    void BitWriter::append(const BitWriter& other)
    {
        const usize n = other.bitCount();
        if (n == 0) return;
        bytes(std::span(other.m_out).first(n / 8));
        if (n % 8) bits(other.m_out.back(), static_cast<u32>(n % 8));
    }

    u64 BitReader::bits(u32 count)
    {
        if (!m_ok || count > left()) { m_ok = false; return 0; }
        u64 out = 0;
        for (u32 have = 0; have < count;)
        {
            const u32 at = static_cast<u32>(m_at & 7), n = (std::min)(count - have, 8 - at);
            out |= static_cast<u64>((m_in[m_at >> 3] >> at) & ((1u << n) - 1u)) << have;
            m_at += n;
            have += n;
        }
        return out;
    }

    u64 BitReader::number()
    {
        u32 size = 0;
        while (size < 4 && flag()) ++size;
        return bits(4u << size);
    }

    f32 BitReader::real()
    {
        const f32 v = std::bit_cast<f32>(static_cast<u32>(bits(32)));
        if (std::isfinite(v)) return v;
        m_ok = false;
        return 0.0f;
    }
    f64 BitReader::real64()
    {
        const f64 v = std::bit_cast<f64>(bits(64));
        if (std::isfinite(v)) return v;
        m_ok = false;
        return 0.0;
    }

    f32 BitReader::part(f32 most, u32 count)
    {
        const f32 steps = static_cast<f32>((1u << (count - 1)) - 1u);
        return std::clamp((static_cast<f32>(bits(count)) - steps) / steps, -1.0f, 1.0f) * most;
    }

    Quat BitReader::turn()
    {
        const u32 most = static_cast<u32>(bits(2));
        f32 v[4]{}, sum = 0.0f;
        for (u32 i = 0; i < 4; ++i) if (i != most) { v[i] = part(0.70711f, 11); sum += v[i] * v[i]; }
        v[most] = std::sqrt((std::max)(0.0f, 1.0f - sum));
        return Quat{ v[0], v[1], v[2], v[3] }.normalized();
    }

    std::string BitReader::text(usize most)
    {
        const u64 n = number();
        if (n > most || n * 8 > left()) { m_ok = false; return {}; }
        std::string s(static_cast<usize>(n), '\0');
        for (char& c : s) c = static_cast<char>(bits(8));
        return s;
    }

    std::vector<u8> BitReader::bytes(usize count)
    {
        if (count > left() / 8) { m_ok = false; return {}; }
        std::vector<u8> out(count);
        for (u8& b : out) b = static_cast<u8>(bits(8));
        return out;
    }

    // ---- the network ----------------------------------------------------------------------------------------------------
    namespace
    {
        // Once for the program; Windows counts it and takes it back at its end.
        bool startSockets()
        {
            static const bool ok = [] { WSADATA data{}; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
            return ok;
        }
        sockaddr_in nativeOf(const Address& a)
        {
            sockaddr_in s{};
            s.sin_family = AF_INET;
            s.sin_addr.s_addr = htonl(a.ip);
            s.sin_port = htons(a.port);
            return s;
        }

        class UdpWire final : public Wire
        {
        public:
            explicit UdpWire(SOCKET s) : m_socket(s) {}
            ~UdpWire() override { closesocket(m_socket); }
            void send(const Address& to, std::span<const u8> packet) override
            {
                const sockaddr_in s = nativeOf(to);
                (void)sendto(m_socket, reinterpret_cast<const char*>(packet.data()), static_cast<int>(packet.size()), 0, reinterpret_cast<const sockaddr*>(&s), sizeof(s));
            }
            bool receive(Address& from, std::vector<u8>& packet) override
            {
                packet.resize(2048);
                for (u32 tries = 0; tries < 64; ++tries)
                {
                    sockaddr_in s{};
                    int length = sizeof(s);
                    const int n = recvfrom(m_socket, reinterpret_cast<char*>(packet.data()), static_cast<int>(packet.size()), 0, reinterpret_cast<sockaddr*>(&s), &length);
                    if (n < 0)
                    {
                        const int e = WSAGetLastError();
                        if (e == WSAEMSGSIZE || e == WSAECONNRESET || e == WSAENETRESET) continue;  // too long, or nobody was there for something sent before
                        break;
                    }
                    packet.resize(static_cast<usize>(n));
                    from = { ntohl(s.sin_addr.s_addr), ntohs(s.sin_port) };
                    return true;
                }
                packet.clear();
                return false;
            }
            [[nodiscard]] Address local() const override
            {
                sockaddr_in s{};
                int length = sizeof(s);
                if (getsockname(m_socket, reinterpret_cast<sockaddr*>(&s), &length) != 0) return {};
                return { ntohl(s.sin_addr.s_addr), ntohs(s.sin_port) };
            }

        private:
            SOCKET m_socket;
        };

        struct Pipe { std::deque<std::vector<u8>> to[2]; };
        class PipeWire final : public Wire
        {
        public:
            PipeWire(std::shared_ptr<Pipe> pipe, u32 side) : m_pipe(std::move(pipe)), m_side(side) {}
            void send(const Address&, std::span<const u8> packet) override { m_pipe->to[1 - m_side].emplace_back(packet.begin(), packet.end()); }
            bool receive(Address& from, std::vector<u8>& packet) override
            {
                auto& q = m_pipe->to[m_side];
                if (q.empty()) return false;
                packet = std::move(q.front());
                q.pop_front();
                from = { 0x7F000001u, static_cast<u16>(2 - m_side) };
                return true;
            }
            [[nodiscard]] Address local() const override { return { 0x7F000001u, static_cast<u16>(m_side + 1) }; }

        private:
            std::shared_ptr<Pipe> m_pipe;
            u32 m_side;
        };
    }

    std::string Address::text() const { return std::format("{}.{}.{}.{}:{}", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, port); }

    Address Address::parse(const std::string& text, u16 standardPort)
    {
        Address a;
        a.port = standardPort;
        std::string host = text;
        if (const usize colon = host.rfind(':'); colon != std::string::npos)
        {
            const std::string tail = host.substr(colon + 1);
            if (tail.empty() || tail.size() > 5 || !std::all_of(tail.begin(), tail.end(), [](char c) { return c >= '0' && c <= '9'; })) return {};
            const int port = std::stoi(tail);
            if (port < 1 || port > 65535) return {};
            a.port = static_cast<u16>(port);
            host.resize(colon);
        }
        if (host.empty() || host == "localhost") { a.ip = 0x7F000001u; return a; }
        if (!startSockets()) return {};
        in_addr ip{};
        if (inet_pton(AF_INET, host.c_str(), &ip) == 1) { a.ip = ntohl(ip.s_addr); return a; }
        addrinfo hints{}, *found = nullptr;
        hints.ai_family   = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &found) != 0 || !found) return {};
        a.ip = ntohl(reinterpret_cast<const sockaddr_in*>(found->ai_addr)->sin_addr.s_addr);
        freeaddrinfo(found);
        return a;
    }

    std::unique_ptr<Wire> openWire(u16 port, bool onlyThisComputer, std::string& error)
    {
        if (!startSockets()) { error = "Windows gives no network"; return nullptr; }
        const SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (s == INVALID_SOCKET) { error = std::format("no socket (error {})", WSAGetLastError()); return nullptr; }
        const Address here{ onlyThisComputer ? 0x7F000001u : 0u, port };
        const sockaddr_in at = nativeOf(here);
        u_long on = 1;
        BOOL yes = TRUE;
        int space = 1 << 20;
        (void)setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&yes), sizeof(yes));
        (void)setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&space), sizeof(space));
        (void)setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&space), sizeof(space));
        if (!onlyThisComputer) (void)setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&yes), sizeof(yes));
        if (bind(s, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) != 0 || ioctlsocket(s, FIONBIO, &on) != 0)
        {
            const int e = WSAGetLastError();
            error = e == WSAEADDRINUSE || e == WSAEACCES ? std::format("port {} is taken by another program", port) : std::format("port {} cannot be used (error {})", port, e);
            closesocket(s);
            return nullptr;
        }
        return std::make_unique<UdpWire>(s);
    }

    std::pair<std::unique_ptr<Wire>, std::unique_ptr<Wire>> joinedWires()
    {
        auto pipe = std::make_shared<Pipe>();
        return { std::make_unique<PipeWire>(pipe, 0u), std::make_unique<PipeWire>(pipe, 1u) };
    }

    std::vector<Address> ownAddresses()
    {
        std::vector<Address> out;
        if (!startSockets()) return out;
        char name[256]{};
        if (gethostname(name, sizeof(name)) != 0) return out;
        addrinfo hints{}, *found = nullptr;
        hints.ai_family = AF_INET;
        if (getaddrinfo(name, nullptr, &hints, &found) != 0) return out;
        for (const addrinfo* i = found; i; i = i->ai_next) out.push_back({ ntohl(reinterpret_cast<const sockaddr_in*>(i->ai_addr)->sin_addr.s_addr), 0 });
        freeaddrinfo(found);
        return out;
    }

    void Outbox::send(Wire& wire, f64 now, const Address& to, std::vector<u8> packet)
    {
        if (!weather.any()) { wire.send(to, packet); return; }
        const auto chance = [&] { return static_cast<f32>(m_random() % 100000u) / 1000.0f; };
        if (chance() < weather.lossPercent) return;
        const auto due = [&] { return now + (weather.delayMs + weather.jitterMs * chance() * 0.01f) * 0.001; };
        if (chance() < weather.twicePercent) m_waiting.push_back({ due(), to, packet });
        m_waiting.push_back({ due(), to, std::move(packet) });
    }

    void Outbox::flush(Wire& wire, f64 now)
    {
        if (m_waiting.empty()) return;
        std::stable_sort(m_waiting.begin(), m_waiting.end(), [](const Waiting& a, const Waiting& b) { return a.due < b.due; });
        usize n = 0;
        while (n < m_waiting.size() && m_waiting[n].due <= now) { wire.send(m_waiting[n].to, m_waiting[n].packet); ++n; }
        m_waiting.erase(m_waiting.begin(), m_waiting.begin() + static_cast<std::ptrdiff_t>(n));
    }

    // ---- one other side -------------------------------------------------------------------------------------------------
    // Head: number 32, newest received 32, those before it 64, answers something 1; then a piece of the stream 1 [index 32, length 11, bytes].
    namespace
    {
        constexpr usize kHead = 17, kPieceHead = 6, kPiece = 900;
        constexpr usize kFlying = 64;             // pieces of the stream on their way at a time
        constexpr usize kMostMessage = 32u << 20;
    }

    void Link::say(std::vector<u8> message)
    {
        const u32 n = static_cast<u32>(message.size());
        for (u32 i = 0; i < 4; ++i) m_unsent.push_back(static_cast<u8>(n >> (8 * i)));
        m_unsent.insert(m_unsent.end(), message.begin(), message.end());
    }

    bool Link::hear(std::vector<u8>& message)
    {
        if (m_stream.size() - m_read < 4) return false;
        u32 n = 0;
        for (u32 i = 0; i < 4; ++i) n |= static_cast<u32>(m_stream[m_read + i]) << (8 * i);
        if (n > kMostMessage || m_stream.size() - m_read - 4 < n) return false;
        const auto at = m_stream.begin() + static_cast<std::ptrdiff_t>(m_read + 4);
        message.assign(at, at + n);
        m_read += 4 + n;
        if (m_read == m_stream.size() || m_read > 65536) { m_stream.erase(m_stream.begin(), m_stream.begin() + static_cast<std::ptrdiff_t>(m_read)); m_read = 0; }
        return true;
    }

    usize Link::room() const noexcept
    {
        const bool piece = !m_unsent.empty() || std::any_of(m_chunks.begin(), m_chunks.end(), [](const Chunk& c) { return !c.out; });
        return kMostPacket - kHead - 1 - (piece ? kPieceHead + kPiece : 0);
    }

    bool Link::wantsToSpeak(f64 now) const noexcept
    {
        if (!m_unsent.empty() && m_chunks.size() < kFlying) return true;
        if (std::any_of(m_chunks.begin(), m_chunks.end(), [](const Chunk& c) { return !c.out; })) return true;
        return (m_owesAnswer && now - m_lastSent > 0.05) || now - m_lastSent > 0.5;
    }

    std::vector<u8> Link::pack(f64 now, std::span<const u8> body, u32* number)
    {
        Chunk* piece = nullptr;
        for (Chunk& c : m_chunks) if (!c.out) { piece = &c; break; }
        if (!piece && !m_unsent.empty() && m_chunks.size() < kFlying)
        {
            const usize n = (std::min)(m_unsent.size(), kPiece);
            m_chunks.push_back({ m_nextChunk++, { m_unsent.begin(), m_unsent.begin() + static_cast<std::ptrdiff_t>(n) }, false });
            m_unsent.erase(m_unsent.begin(), m_unsent.begin() + static_cast<std::ptrdiff_t>(n));
            piece = &m_chunks.back();
        }
        if (piece && kHead + 1 + kPieceHead + piece->bytes.size() + body.size() > kMostPacket) piece = nullptr;
        BitWriter w;
        w.bits(m_next, 32);
        w.bits(m_newest, 32);
        w.bits(m_have, 64);
        w.flag(piece != nullptr);
        if (piece) { w.bits(piece->index, 32); w.bits(piece->bytes.size(), 11); }
        w.bits(0, static_cast<u32>((8 - w.bitCount() % 8) % 8));
        if (piece) { w.bytes(piece->bytes); piece->out = true; }
        w.bytes(body);
        m_flying.push_back({ m_next, now, piece ? static_cast<i64>(piece->index) : -1 });
        if (number) *number = m_next;
        ++m_next;
        m_lastSent   = now;
        m_owesAnswer = false;
        ++m_stats.packetsSent;
        m_stats.bytesSent += w.size() + 28;  // and what UDP and IP put before it
        return w.data();
    }

    void Link::settle(const Sent& s, bool arrived)
    {
        m_loss += ((arrived ? 0.0f : 1.0f) - m_loss) * 0.01f;
        if (!arrived) ++m_stats.packetsLost;
        if (s.chunk >= 0)
            for (usize i = 0; i < m_chunks.size(); ++i)
                if (m_chunks[i].index == static_cast<u32>(s.chunk))
                {
                    if (arrived) m_chunks.erase(m_chunks.begin() + static_cast<std::ptrdiff_t>(i));
                    else m_chunks[i].out = false;
                    break;
                }
        if (settled) settled(s.number, arrived);
    }

    bool Link::unpack(f64 now, std::span<const u8> packet, std::vector<u8>& body)
    {
        BitReader r(packet);
        const u32 number = static_cast<u32>(r.bits(32)), newest = static_cast<u32>(r.bits(32));
        const u64 have = r.bits(64);
        const bool piece = r.flag();
        const u32 index = piece ? static_cast<u32>(r.bits(32)) : 0, length = piece ? static_cast<u32>(r.bits(11)) : 0;
        if (const usize odd = r.left() % 8) (void)r.bits(static_cast<u32>(odd));
        if (!r.ok() || number == 0 || newest >= m_next || r.left() / 8 < length || length > kPiece) return false;
        // A number far ahead of the last one is none of ours.
        if (m_newest != 0 && number > m_newest + 100000u) return false;
        if (number > m_newest)
        {
            const u32 by = number - m_newest;
            m_have   = by > 64 ? 0 : by == 64 ? u64{ 1 } << 63 : (m_have << by) | (m_newest ? u64{ 1 } << (by - 1) : 0);
            m_newest = number;
        }
        else
        {
            const u32 back = m_newest - number;
            if (back == 0 || back > 64 || (m_have >> (back - 1)) & 1u) return false;  // twice, or too late to say that it came
            m_have |= u64{ 1 } << (back - 1);
        }
        m_lastHeard  = now;
        m_owesAnswer = true;
        ++m_stats.packetsReceived;
        m_stats.bytesReceived += packet.size() + 28;

        // What became of ours. Missing: three later ones are there, or it is long gone.
        for (usize i = 0; i < m_flying.size();)
        {
            const Sent s = m_flying[i];
            if (s.number > newest) break;
            const u32 back = newest - s.number;
            const bool there = back == 0 || (back <= 64 && ((have >> (back - 1)) & 1u));
            if (!there && back < 3 && now - s.at < 1.0) { ++i; continue; }
            if (there)
            {
                const f32 took = static_cast<f32>(now - s.at);
                if (!m_pinged) { m_ping = took; m_pinged = true; }
                m_pingSpread += (std::abs(took - m_ping) - m_pingSpread) * 0.1f;
                m_ping += (took - m_ping) * 0.1f;
            }
            m_flying.erase(m_flying.begin() + static_cast<std::ptrdiff_t>(i));
            settle(s, there);
        }

        if (piece)
        {
            std::vector<u8> bytes = r.bytes(length);
            if (index >= m_wantChunk && index < m_wantChunk + 4 * kFlying) m_early.try_emplace(index, std::move(bytes));
            for (auto it = m_early.begin(); it != m_early.end() && it->first == m_wantChunk; it = m_early.erase(it), ++m_wantChunk) m_stream.insert(m_stream.end(), it->second.begin(), it->second.end());
        }
        body = r.bytes(r.left() / 8);
        if (now - m_rateFrom >= 1.0)
        {
            const f32 s = static_cast<f32>(now - m_rateFrom) * 1024.0f;
            m_stats.sentKBs     = static_cast<f32>(m_stats.bytesSent - m_rateSent) / s;
            m_stats.receivedKBs = static_cast<f32>(m_stats.bytesReceived - m_rateReceived) / s;
            m_rateFrom = now; m_rateSent = m_stats.bytesSent; m_rateReceived = m_stats.bytesReceived;
        }
        return true;
    }

    LinkStats Link::stats() const
    {
        LinkStats s = m_stats;
        s.pingMs      = m_pinged ? m_ping * 1000.0f : 0.0f;
        s.jitterMs    = m_pingSpread * 1000.0f;
        s.lossPercent = m_loss * 100.0f;
        s.waiting     = m_unsent.size();
        for (const Chunk& c : m_chunks) s.waiting += c.bytes.size();
        return s;
    }

    // ---- self-test ------------------------------------------------------------------------------------------------------
    std::string checkLinks(std::string& report)
    {
        // Numbers come back as they went in.
        {
            BitWriter w, inner;
            inner.bits(5, 3); inner.text("in between");
            w.flag(true); w.number(3); w.number(200); w.number(70000); w.number(~0ull); w.whole(-1234567); w.real(1.25f); w.real64(-3.5e9); w.part(-0.5f, 2.0f, 12);
            const Quat q = Quat::fromEulerDegrees({ 20, -130, 45 });
            w.turn(q); w.append(inner); w.text("end");
            BitReader r(w.data());
            bool ok = r.flag() && r.number() == 3 && r.number() == 200 && r.number() == 70000 && r.number() == ~0ull && r.whole() == -1234567 && r.real() == 1.25f && r.real64() == -3.5e9;
            ok = ok && std::abs(r.part(2.0f, 12) + 0.5f) < 0.002f;
            const Quat b = r.turn();
            ok = ok && std::abs(q.x * b.x + q.y * b.y + q.z * b.z + q.w * b.w) > 0.99999f && r.bits(3) == 5 && r.text() == "in between" && r.text() == "end" && r.ok();
            if (!ok) return "numbers do not come back as they were written";
            if (r.left() >= 8 || r.bits(32) != 0 || r.ok()) return "reading behind the end is not noticed";
        }
        if (Address::parse("10.0.0.7:81", 5) != Address{ 0x0A000007u, 81 } || Address::parse("127.0.0.1", 5) != Address{ 0x7F000001u, 5 } || Address::parse("1.2.3.4:x", 5).isValid()) return "addresses are read wrongly";

        // A real socket on this computer.
        {
            std::string error;
            const auto a = openWire(0, true, error), b = openWire(0, true, error);
            if (!a || !b) return "no socket: " + error;
            const u8 hello[]{ 1, 2, 3 };
            a->send(b->local(), hello);
            Address from;
            std::vector<u8> got;
            for (u32 i = 0; i < 100 && !b->receive(from, got); ++i) Sleep(1);
            if (got.size() != 3 || got[2] != 3 || from != a->local()) return "a packet to this computer does not arrive";
        }

        // Two sides, 100 ms each way, a fifth lost, some twice: the stream arrives whole, and every packet is settled once.
        auto [left, right] = joinedWires();
        Outbox outs[2];
        for (Outbox& o : outs) o.weather = { 100.0f, 40.0f, 20.0f, 5.0f };
        Link links[2];
        Wire* wires[2]{ left.get(), right.get() };
        std::map<u32, u32> fate[2];
        std::vector<u8> truth[2];
        u32 wrong = 0;
        std::minstd_rand random(99);
        for (u32 s = 0; s < 2; ++s) links[s].settled = [&fate, s](u32 n, bool) { ++fate[s][n]; };
        std::vector<std::vector<u8>> said[2], heard[2];
        for (u32 s = 0; s < 2; ++s)
            for (u32 i = 0; i < 40; ++i)
            {
                std::vector<u8> m(i == 7 ? 60000u : random() % 300u);
                for (u8& b : m) b = static_cast<u8>(random());
                said[s].push_back(m);
                links[s].say(m);
            }
        f64 now = 0.0, done = -1.0;
        std::map<u32, bool> bodies[2];
        for (u32 step = 0; step < 6000; ++step, now += 1.0 / 60.0)
        {
            for (u32 s = 0; s < 2; ++s)
            {
                Address from;
                std::vector<u8> packet, body, message;
                outs[s].flush(*wires[s], now);
                while (wires[s]->receive(from, packet))
                {
                    if (random() % 50 == 0 && !packet.empty())  // nonsense must do no harm
                    {
                        std::vector<u8> bad = packet;
                        bad.resize(random() % bad.size());
                        std::vector<u8> ignored;
                        Link other;
                        (void)other.unpack(now, bad, ignored);
                        for (u8& b : bad) b = static_cast<u8>(random());
                        (void)other.unpack(now, bad, ignored);
                    }
                    if (!links[s].unpack(now, packet, body)) continue;
                    if (body.size() != 4) { ++wrong; continue; }
                    const u32 n = static_cast<u32>(body[0]) | (static_cast<u32>(body[1]) << 8) | (static_cast<u32>(body[2]) << 16);
                    if (!bodies[s].emplace(n, true).second) ++wrong;  // twice
                }
                while (links[s].hear(message)) heard[s].push_back(message);
                const u8 count[4]{ static_cast<u8>(step), static_cast<u8>(step >> 8), static_cast<u8>(step >> 16), 7 };
                outs[s].send(*wires[s], now, {}, links[s].pack(now, count));
            }
            if (done < 0.0 && heard[0].size() == 40 && heard[1].size() == 40) done = now;
        }
        if (heard[0] != said[1] || heard[1] != said[0]) return std::format("the stream did not arrive as it was sent: {} and {} of 40 messages", heard[0].size(), heard[1].size());
        if (wrong) return std::format("{} packets arrived twice or damaged", wrong);
        for (u32 s = 0; s < 2; ++s)
        {
            if (fate[s].size() < 5900) return std::format("of 6000 packets only {} were settled", fate[s].size());
            for (const auto& [n, times] : fate[s]) if (times != 1) return std::format("packet {} was settled {} times", n, times);
        }
        const LinkStats st = links[0].stats();
        if (st.pingMs < 200.0f || st.pingMs > 330.0f || st.lossPercent < 5.0f || st.lossPercent > 40.0f) return std::format("a ping of {:.0f} ms and {:.0f} % loss were measured, not about 250 and 20", st.pingMs, st.lossPercent);
        report = std::format("stream of 66 KB each way through 20 % loss in {:.1f} s, ping {:.0f} ms", done, st.pingMs);
        return {};
    }
}
