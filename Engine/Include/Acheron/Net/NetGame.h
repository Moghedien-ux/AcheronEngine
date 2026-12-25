#pragma once
// A game on several computers (T25.8). Docs/Gameplay/Phase25.md, section T25.8.
//   * One program is the server; it plays, too. It decides everything: the logic of shared classes runs only there. The others show what it
//     says: they get each change of a component, each action of a script that is seen or heard, and the messages a class lets through.
//   * A player's own character does not wait for the server: it moves at once, and when the server disagrees it is put right and walks the
//     same steps again. Everybody else is shown a little in the past, between two things the server said, so that they move evenly.
//   * What nobody near a player can see is not sent to that player.
#include <filesystem>
#include <fstream>
#include <functional>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Net/Link.h>
#include <Acheron/Net/NetServices.h>
#include <Acheron/Platform/AppWindow.h>
#include <memory>

namespace acheron::net
{
    enum class Role : u8 { Alone, Server, Client };
    enum class Stage : u8 { Off, Asking, Loading, Playing };  // of a client; a server plays

    struct NetOptions
    {
        u16 port{ kStandardPort };
        bool onlyThisComputer{ false };  // of a server: nobody in the network can reach it
        u32 mostPlayers{ 8 };            // with the one at the server; at most platform::kMostPlayers
        std::string name;                // of the player here
        f32 sendRate{ 30.0f };           // times per second the server tells what changed
        f32 showLateMs{ 0.0f };          // how far in the past the others are shown; 0 = as little as this connection allows
        Weather weather;                 // makes this side's connection a bad one, to try the game with
        bool predict{ true };            // off: the own character waits for the server, to compare
    };

    // What a program is told at its start: --host, --join address, --net-port, --net-name, --net-players, --net-rate, --net-local, --net-delay and
    // --net-jitter (ms), --net-loss (%), --no-net-prediction, --net-log file. True: `arg` was one of them.
    struct NetStart { bool host{ false }; std::string join, log; NetOptions options; };
    bool netArgument(std::string_view arg, const std::function<std::string()>& next, NetStart& out);

    struct NetPlayer { i32 number{ 0 }; std::string name; f32 pingMs{ 0.0f }; };
    struct FoundGame { Address address; std::string game, level, name; u32 players{ 0 }, most{ 0 }; f32 pingMs{ 0.0f }; };

    struct NetStats
    {
        u32 players{ 0 };
        u32 shared{ 0 }, sentNow{ 0 };     // entities; of them in the last round
        LinkStats link;                    // of a client; of a server: all of them together, the worst ping and loss
        f32 lateMs{ 0.0f };                // how far in the past the others are shown
        u32 corrected{ 0 };                // how often the own character was put right
        f32 correctedBy{ 0.0f }, worstCorrection{ 0.0f };  // m on average, and at most
        u32 commandsLate{ 0 };             // frames of a server without news from a player
        f64 milliseconds{ 0.0 };           // of this frame
        u32 events{ 0 }, messages{ 0 };    // sent or received so far
    };

    class NetGame final : public NetServices, NonCopyable
    {
    public:
        NetGame(const game::GameSystems& systems, game::GameSession& session);
        ~NetGame() override;

        // The game goes on as it is, and others may come. False with the reason.
        bool host(const NetOptions& options, std::string& error);
        // The game here ends as soon as the server answers, and its level opens.
        bool join(const std::string& address, const NetOptions& options, std::string& error);
        void leave(const std::string& why = "left the game");
        // For tests: these wires instead of the network's.
        void hostOn(std::unique_ptr<Wire> wire, const NetOptions& options);
        void joinOn(std::unique_ptr<Wire> wire, const Address& server, const NetOptions& options);

        [[nodiscard]] Role role() const noexcept { return m_role; }
        [[nodiscard]] bool active() const noexcept { return m_role != Role::Alone; }
        [[nodiscard]] Stage stage() const noexcept { return m_stage; }
        [[nodiscard]] bool waiting() const noexcept { return m_role == Role::Client && m_stage != Stage::Playing; }  // the world here stands still
        [[nodiscard]] const std::string& lastError() const noexcept { return m_error; }  // why it ended
        [[nodiscard]] std::vector<NetPlayer> players() const;
        [[nodiscard]] const NetStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] const Weather& weather() const noexcept { return m_out.weather; }
        void setWeather(const Weather& w) { m_out.weather = m_options.weather = w; }
        void setPrediction(bool on) { m_options.predict = on; }
        [[nodiscard]] std::string address() const;  // where others find this server

        // Games in this network. The answers come in the next second.
        void search(u16 port = kStandardPort);
        [[nodiscard]] const std::vector<FoundGame>& found() const noexcept { return m_found; }

        // Each frame, before anything moves. `dt`: seconds of the game; `real`: of the clock. `given`: what the players here do, `ahead`: where
        // the first of them looks. The input to use from here on, with that of the others.
        const platform::InputState* begin(f32 dt, f32 real, const platform::InputState* given, const Vec3& ahead);
        void end();            // when everything has moved: what changed is sent
        void levelOpened(bool fresh);  // GameSession has opened one; fresh: as it was made
        void addViewers(std::vector<entity::Viewer>& viewers) const;  // what is near a player elsewhere is awake at the server

        // What scripts and menus want, between two frames.
        void askHost() { m_ask = Ask::Host; }
        void askJoin(std::string address) { m_ask = Ask::Join; m_askAddress = std::move(address); }
        void askLeave() { m_ask = Ask::Leave; }
        NetOptions defaults;  // for these

        // For tests: every second of the game where the shared entities are, one line each. The files of two computers can be compared.
        std::filesystem::path logFile;
        void report() const;  // the numbers of this run, into the log

        std::function<f64()> clock;                 // seconds; the computer's if it is empty
        std::function<void(const std::string&)> tell;  // "Anna has joined"
        std::string playerClass;                    // of who joins; empty: the same as the character of the player at the server

        // NetServices
        [[nodiscard]] bool isServer() const noexcept override { return m_role != Role::Client; }
        [[nodiscard]] i32 myPlayer() const noexcept override { return m_me; }
        [[nodiscard]] bool runsHere(ecs::EntityId e) const override;
        bool passOn(const entity::Message& message) override;
        bool called(u32 native, ecs::EntityId speaker, ecs::EntityId about, std::span<const script::Value> args) override;
        void returned() override;
        void changed(ecs::EntityId e) override;
        void spawned(ecs::EntityId e, u64 classId) override;
        void destroyed(ecs::EntityId e) override;
        [[nodiscard]] bool maySpawn(u64 classId) const override;

    private:
        struct Server;
        struct Client;
        void receive(f64 now);
        void searching(f64 now);
        void writeLog();
        [[nodiscard]] f64 now() const;
        [[nodiscard]] u64 gameHash() const;
        void say(const std::string& what);
        void sendData(const Address& to, u32 token, Link& link, std::span<const u8> body, u32* number);

        game::GameSystems m_s;
        game::GameSession& m_session;
        Role m_role{ Role::Alone };
        Stage m_stage{ Stage::Off };
        i32 m_me{ 0 };
        NetOptions m_options;
        std::unique_ptr<Wire> m_wire, m_searchWire;
        Outbox m_out;
        std::unique_ptr<Server> m_server;
        std::unique_ptr<Client> m_client;
        std::string m_error;
        std::vector<FoundGame> m_found;
        f64 m_searchFrom{ -1.0 };
        NetStats m_stats;
        platform::InputState m_all;
        platform::PlayerInputs m_inputs;
        std::vector<ecs::EntityId> m_speakers;  // whose scripts are calling something right now
        enum class Ask : u8 { Nothing, Host, Join, Leave };
        Ask m_ask{ Ask::Nothing };
        std::string m_askAddress;
        std::ofstream m_log;
        i64 m_logged{ -1 };
        f64 m_msSum{ 0.0 }, m_msMost{ 0.0 };
        u64 m_frames{ 0 };
        bool m_delivering{ false };             // a message of the server goes to the entity here
    };

    [[nodiscard]] std::string checkNet(content::AssetDatabase& assets, JobSystem& jobs, std::string& report);  // self-test, empty = fine
}
