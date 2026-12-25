#pragma once
// Packets between two programs (T25.8): UDP, who is there, what arrived, and a stream that arrives whole and in order.
// Docs/Gameplay/Phase25.md, section T25.8.
//   * Every packet has a number and says which of the other side's packets arrived. Whoever sent something learns what became of it and
//     sends what still matters again, with the newest values. Nothing waits for something older but the stream.
//   * Whatever comes from outside is checked: a packet that does not fit is thrown away, never believed.
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::net
{
    // ---- bits -----------------------------------------------------------------------------------------------------------
    class BitWriter
    {
    public:
        void bits(u64 value, u32 count);  // the lower `count`, at most 64
        void flag(bool v) { bits(v ? 1u : 0u, 1); }
        void number(u64 v);               // few bits for small ones
        void whole(i64 v) { number((static_cast<u64>(v) << 1) ^ static_cast<u64>(v >> 63)); }
        void real(f32 v);
        void real64(f64 v);
        void part(f32 v, f32 most, u32 count);  // -most .. most in 2^count steps
        void vec(const Vec3& v) { real(v.x); real(v.y); real(v.z); }
        void turn(const Quat& q);         // 35 bits
        void text(std::string_view s);
        void bytes(std::span<const u8> b);  // without their number
        [[nodiscard]] usize size() const noexcept { return m_out.size(); }  // in bytes, the last one may be half full
        [[nodiscard]] usize bitCount() const noexcept { return m_out.size() * 8 - m_free; }
        [[nodiscard]] const std::vector<u8>& data() const noexcept { return m_out; }
        void append(const BitWriter& other);
        void clear() { m_out.clear(); m_free = 0; }

    private:
        std::vector<u8> m_out;
        u32 m_free{ 0 };  // bits of the last byte
    };

    // Behind the end everything is 0 and ok() is false.
    class BitReader
    {
    public:
        explicit BitReader(std::span<const u8> in) : m_in(in) {}
        [[nodiscard]] u64 bits(u32 count);
        [[nodiscard]] bool flag() { return bits(1) != 0; }
        [[nodiscard]] u64 number();
        [[nodiscard]] i64 whole() { const u64 v = number(); return static_cast<i64>(v >> 1) ^ -static_cast<i64>(v & 1); }
        [[nodiscard]] f32 real();         // never NaN or endless
        [[nodiscard]] f64 real64();
        [[nodiscard]] f32 part(f32 most, u32 count);
        [[nodiscard]] Vec3 vec() { const f32 x = real(), y = real(), z = real(); return { x, y, z }; }
        [[nodiscard]] Quat turn();
        [[nodiscard]] std::string text(usize most = 65536);
        [[nodiscard]] std::vector<u8> bytes(usize count);
        [[nodiscard]] bool ok() const noexcept { return m_ok; }
        void fail() noexcept { m_ok = false; }
        [[nodiscard]] usize left() const noexcept { return m_in.size() * 8 - m_at; }  // bits

    private:
        std::span<const u8> m_in;
        usize m_at{ 0 };
        bool m_ok{ true };
    };

    // ---- the network ----------------------------------------------------------------------------------------------------
    struct Address
    {
        u32 ip{ 0 };    // 127.0.0.1 = 0x7F000001
        u16 port{ 0 };
        bool operator==(const Address&) const = default;
        [[nodiscard]] bool isValid() const noexcept { return ip != 0 && port != 0; }
        [[nodiscard]] std::string text() const;
        // "192.168.0.5", "192.168.0.5:7777", "localhost" or the name of a computer. Not valid: there is none.
        [[nodiscard]] static Address parse(const std::string& text, u16 standardPort);
    };
    inline constexpr u16 kStandardPort = 27750;
    inline constexpr usize kMostPacket = 1200;  // bytes: fits through every network whole

    // Makes a good connection a bad one, to try a game with. For what this side sends.
    struct Weather
    {
        f32 delayMs{ 0.0f }, jitterMs{ 0.0f };  // jitter: up to so much more
        f32 lossPercent{ 0.0f }, twicePercent{ 0.0f };
        [[nodiscard]] bool any() const noexcept { return delayMs > 0.0f || jitterMs > 0.0f || lossPercent > 0.0f || twicePercent > 0.0f; }
    };

    // Where packets go out and come in.
    class Wire
    {
    public:
        virtual ~Wire() = default;
        virtual void send(const Address& to, std::span<const u8> packet) = 0;
        virtual bool receive(Address& from, std::vector<u8>& packet) = 0;  // false: nothing more
        [[nodiscard]] virtual Address local() const = 0;
    };
    // Null with the reason. port 0: any. `onlyThisComputer`: nobody else can reach it.
    [[nodiscard]] std::unique_ptr<Wire> openWire(u16 port, bool onlyThisComputer, std::string& error);
    // Two ends without a network, for tests: what the one sends the other receives.
    [[nodiscard]] std::pair<std::unique_ptr<Wire>, std::unique_ptr<Wire>> joinedWires();
    [[nodiscard]] std::vector<Address> ownAddresses();  // of this computer in its networks

    // A wire through bad weather.
    class Outbox
    {
    public:
        Weather weather;
        void send(Wire& wire, f64 now, const Address& to, std::vector<u8> packet);
        void flush(Wire& wire, f64 now);  // what is due

    private:
        struct Waiting { f64 due; Address to; std::vector<u8> packet; };
        std::vector<Waiting> m_waiting;
        std::minstd_rand m_random{ 4711 };
    };

    // ---- one other side -------------------------------------------------------------------------------------------------
    struct LinkStats
    {
        f32 pingMs{ 0.0f }, jitterMs{ 0.0f }, lossPercent{ 0.0f };  // there and back; of what this side sent
        f32 sentKBs{ 0.0f }, receivedKBs{ 0.0f };                    // per second
        u64 packetsSent{ 0 }, packetsReceived{ 0 }, bytesSent{ 0 }, bytesReceived{ 0 }, packetsLost{ 0 };
        usize waiting{ 0 };  // bytes of the stream that have not arrived yet
    };

    class Link
    {
    public:
        // What became of a packet: called once for each, by its number.
        std::function<void(u32 packet, bool arrived)> settled;

        // The stream: arrives once, whole and in order, however long it is.
        void say(std::vector<u8> message);
        [[nodiscard]] bool hear(std::vector<u8>& message);

        // Puts a packet together: head, a piece of the stream if there is one, then `body`. Its number is what settled() gets.
        [[nodiscard]] std::vector<u8> pack(f64 now, std::span<const u8> body, u32* number = nullptr);
        [[nodiscard]] usize room() const noexcept;  // bytes for a body beside what the stream needs now
        [[nodiscard]] bool wantsToSpeak(f64 now) const noexcept;  // the stream or an answer waits
        // False: it was no packet of this link, or one that came twice. `body`: what is left for the reader.
        bool unpack(f64 now, std::span<const u8> packet, std::vector<u8>& body);

        [[nodiscard]] f64 lastHeard() const noexcept { return m_lastHeard; }
        void start(f64 now) noexcept { m_lastHeard = m_rateFrom = now; }
        [[nodiscard]] f32 ping() const noexcept { return m_ping; }  // seconds
        [[nodiscard]] LinkStats stats() const;

    private:
        struct Sent { u32 number; f64 at; i64 chunk; };
        struct Chunk { u32 index; std::vector<u8> bytes; bool out; };
        void settle(const Sent& s, bool arrived);

        u32 m_next{ 1 }, m_newest{ 0 };   // numbers of packets; newest: of the other side
        u64 m_have{ 0 };                  // bit i: newest - 1 - i arrived
        std::deque<Sent> m_flying;
        std::deque<Chunk> m_chunks;       // of the stream, not yet there
        std::vector<u8> m_unsent;
        u32 m_nextChunk{ 0 }, m_wantChunk{ 0 };
        std::map<u32, std::vector<u8>> m_early;
        std::vector<u8> m_stream;         // received, up to the first message that is not complete
        usize m_read{ 0 };
        f64 m_lastHeard{ 0.0 }, m_lastSent{ -1.0 };
        bool m_owesAnswer{ false };
        f32 m_ping{ 0.1f }, m_pingSpread{ 0.0f }, m_loss{ 0.0f };
        bool m_pinged{ false };
        LinkStats m_stats;
        f64 m_rateFrom{ 0.0 };
        u64 m_rateSent{ 0 }, m_rateReceived{ 0 };
    };

    [[nodiscard]] std::string checkLinks(std::string& report);  // self-test, empty = fine
}
