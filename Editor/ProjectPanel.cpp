// Projects (T25.10): the window for a new one with its starting points, opening another one, and what is kept of a scene that was
// not saved when the Studio ends by a fault. Game/NewProject.h.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Game/NewProject.h>
#include <ShlObj.h>
#include <fstream>

namespace acheron::editor
{
    using ui::Rect;
    namespace fs = std::filesystem;

    namespace
    {
        fs::path exePath()
        {
            wchar_t exe[MAX_PATH]{};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            return exe;
        }
        std::string utf8(const fs::path& p) { const std::u8string s = p.generic_u8string(); return { s.begin(), s.end() }; }
        fs::path fromUtf8(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

        bool runs(u32 process)
        {
            const HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, process);
            if (!h) return false;
            const bool alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
            CloseHandle(h);
            return alive;
        }
        fs::path autosaveFolder(const game::GameSession& game) { return game.folder / "Autosave"; }
    }

    // Another Studio with that project; this one stays as it is.
    void EditorApp::openProject(const std::string& folder)
    {
        const fs::path exe = exePath();
        std::wstring line = std::format(L"\"{}\" --project \"{}\"", exe.wstring(), fromUtf8(folder).wstring());
        STARTUPINFOW si{ sizeof(si) };
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) { notify("The Studio for this project did not start"); return; }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        notify("The project opens in a window of its own");
    }

    void EditorApp::askForProject()
    {
        const auto p = m_window->openFileDialog(L"Acheron project (Game.achgame)\0*.achgame\0");
        if (!p) return;
        const fs::path folder = fromUtf8(*p).parent_path().parent_path();
        if (!game::isProject(folder)) { notify("A project is a folder with Content/Game.achgame"); return; }
        openProject(utf8(folder));
    }

    void EditorApp::drawProjectWindows()
    {
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale;
        NewProject& n = m_newProject;
        if (n.open)
        {
            n.open  = false;
            n.from  = game::startingPoints(exePath().parent_path().parent_path());
            n.which = 0;
            n.error = n.from.empty() ? "There is no folder Templates next to the engine." : "";
            if (n.parent.empty())
                if (PWSTR documents = nullptr; SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &documents))) { n.parent = utf8(fs::path(documents) / "Acheron Projects"); CoTaskMemFree(documents); }
            m_ui.openPopup("##newProject");
        }
        if (m_ui.beginPopup("##newProject", 460.0f * s))
        {
            m_ui.text("New Project");
            m_ui.textDim("Starting point");
            for (usize i = 0; i < n.from.size(); ++i)
                if (m_ui.selectable(n.from[i].name + "##start" + std::to_string(i), n.which == i)) n.which = i;
            if (n.which < n.from.size()) m_ui.textWrapped(n.from[n.which].description, st.textDim);
            m_ui.spacing();
            (void)m_ui.inputText("Name", n.name);
            (void)m_ui.inputText("In Folder", n.parent);
            if (m_ui.button("Choose Folder..."))
                if (auto p = m_window->folderDialog()) n.parent = *p;
            if (!n.error.empty()) m_ui.textWrapped(n.error, ui::rgba(240, 130, 90));
            m_ui.spacing();
            if (m_ui.button("Create Project", { 140 * s, 0 }) && n.which < n.from.size())
            {
                const fs::path made = game::createProject(exePath().parent_path().parent_path(), n.from[n.which], fromUtf8(n.parent), n.name, n.error);
                if (!made.empty()) { m_ui.closeCurrentPopup(); openProject(utf8(made)); }
            }
            m_ui.endPopup();
        }

        if (m_recover.ask) { m_recover.ask = false; m_ui.openPopup("##recover"); }
        if (!m_recover.file.empty())
        {
            if (m_ui.beginPopup("##recover", 440.0f * s))
            {
                m_ui.text("The Studio did not end as it should");
                m_ui.textWrapped(std::format("'{}' had changes that were not saved. A copy from {} is here. The file itself stays as it is until you save.", m_recover.scene.empty() ? "An untitled scene" : utf8(fromUtf8(m_recover.scene).filename()), m_recover.time), st.textDim);
                if (m_ui.button("Open the Copy", { 130 * s, 0 })) { recover(true); m_ui.closeCurrentPopup(); }
                m_ui.sameLine();
                if (m_ui.button("Throw It Away", { 130 * s, 0 })) { recover(false); m_ui.closeCurrentPopup(); }
                m_ui.endPopup();
            }
        }
    }

    bool EditorApp::mayEnd()
    {
        if (m_options.frames == 0 && m_dirty && !m_stage)
        {
            const std::wstring text = std::format(L"'{}' has changes that are not saved. Save them?", m_scenePath.empty() ? std::wstring(L"The scene") : fromUtf8(m_scenePath).filename().wstring());
            const int answer = MessageBoxW(m_window->handle(), text.c_str(), L"Acheron Studio", MB_YESNOCANCEL | MB_ICONQUESTION);
            bool stay = answer == IDCANCEL;
            if (answer == IDYES)
            {
                std::string path = m_scenePath;
                if (path.empty()) path = m_window->saveFileDialog(L"Acheron Scene (*.achscene)\0*.achscene\0", L"achscene").value_or("");
                stay = path.empty() || !saveScene(path);
            }
            if (stay) { m_quit = false; m_window->stayOpen(); return false; }
        }
        forgetAutosave();
        return true;
    }

    // ---- what was not saved ------------------------------------------------------------------------------------------------
    void EditorApp::autosave()
    {
        const f64 every = m_options.autosave >= 0.0f ? m_options.autosave : (m_options.frames > 0 ? 0.0f : 180.0f);
        if (every <= 0.0) return;
        const auto now = std::chrono::steady_clock::now();
        if (m_autosavedAt.time_since_epoch().count() == 0) m_autosavedAt = now;
        const bool busy = m_playing || m_stage || m_transactionOpen || m_ui.anyItemActive() || m_flying;
        if (busy || std::chrono::duration<f64>(now - m_autosavedAt).count() < every) return;
        m_autosavedAt = now;
        if (!m_dirty) { forgetAutosave(); return; }  // saved by hand since
        if (m_autosaving.valid() && m_autosaving.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
        std::string text = serializeDocument(false);
        const usize hash = std::hash<std::string>{}(text);
        if (hash == m_autosaved) return;
        m_autosaved = hash;
        SYSTEMTIME t{};
        GetLocalTime(&t);
        const std::string note = json::write(JsonValue(JsonValue::Object{ { "format", "AcheronAutosave" }, { "scene", m_scenePath }, { "time", std::format("{:02}:{:02}", t.wHour, t.wMinute) }, { "process", static_cast<f64>(GetCurrentProcessId()) } }), true);
        const fs::path base = autosaveFolder(*m_game) / std::to_string(GetCurrentProcessId());
        m_autosaving = std::async(std::launch::async, [base, note, text = std::move(text)] {
            std::error_code ec;
            fs::create_directories(base.parent_path(), ec);
            if (!graphWriteFileAtomic(base.string() + ".achscene", text) || !graphWriteFileAtomic(base.string() + ".json", note)) ACH_LOG_WARN("Studio", "The copy of the scene cannot be written to {}", base.string());
        });
        ACH_LOG_INFO("Studio", "Kept a copy of the scene ({} entities)", m_scene.entityCount());
    }

    void EditorApp::forgetAutosave()
    {
        if (!m_autosaved) return;
        if (m_autosaving.valid()) m_autosaving.wait();
        m_autosaved = 0;
        std::error_code ec;
        const std::string base = (autosaveFolder(*m_game) / std::to_string(GetCurrentProcessId())).string();
        fs::remove(base + ".json", ec);
        fs::remove(base + ".achscene", ec);
    }

    // At the start: the copy of a Studio that is gone. The newest one is offered, older ones wait for the next start.
    void EditorApp::lookForAutosave()
    {
        std::error_code ec;
        fs::file_time_type newest{};
        for (auto it = fs::directory_iterator(autosaveFolder(*m_game), ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        {
            if (it->path().extension() != ".json") continue;
            std::ifstream f(it->path(), std::ios::binary);
            const auto j = JsonValue::parse(std::string{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() });
            fs::path copy = it->path();
            copy.replace_extension(".achscene");
            std::error_code wrong;
            const auto when = fs::last_write_time(it->path(), wrong);
            if (!j || (*j)["format"].asString() != "AcheronAutosave" || !fs::exists(copy, wrong) || runs((*j)["process"].asUint()) || when <= newest) continue;
            newest    = when;
            m_recover = { copy.string(), (*j)["scene"].asString(), (*j)["time"].asString(), true };
        }
        if (!m_recover.file.empty()) ACH_LOG_WARN("Studio", "A copy of '{}' from {} was not saved: {}", m_recover.scene, m_recover.time, m_recover.file);
    }

    void EditorApp::recover(bool open)
    {
        const Recover r = std::exchange(m_recover, {});
        if (open)
        {
            std::error_code ec;
            if (!loadScene(r.file)) return;  // the files stay
            if (!r.scene.empty() && fs::exists(fromUtf8(r.scene), ec)) { world::loadTerrainEdits(m_scene, r.scene); m_clean = takeSnapshot("Load"); }
            m_scenePath = r.scene;
            m_dirty     = true;
            notify("This is the copy. Save the scene to keep it.");
        }
        std::error_code ec;
        fs::remove(r.file, ec);
        fs::remove(fs::path(r.file).replace_extension(".json"), ec);
    }
}
