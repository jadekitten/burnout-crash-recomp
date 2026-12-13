// User-definable keyboard bindings.
//
// userdata/keys.ini holds one line per action: "name = key, key, ...". It is written with
// the defaults when missing and read again whenever it changes, so edits apply while the
// game runs. Key names are listed in the file's header; 0x41-style virtual-key codes work
// too. An empty value leaves the action unbound.
#include "keymap.h"
#include "kernel.h"
#include "vfs.h"
#include <windows.h>
#include <array>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <sstream>

namespace Keymap
{
    namespace
    {
        struct ActionInfo { const char* name; const char* defaults; const char* help; const wchar_t* title; };
        const ActionInfo kActions[Count] = {
            { "accelerate", "Up, W", "right trigger: accelerate (also left stick up: menus, aftertouch)", L"Accelerate" },
            { "brake", "Down, S", "left trigger: brake / reverse (also left stick down: menus, aftertouch)", L"Brake / reverse" },
            { "steer_left", "Left, A", "left stick left: steer", L"Steer left" },
            { "steer_right", "Right, D", "left stick right: steer", L"Steer right" },
            { "a", "Space", "A: confirm; detonate the Crashbreaker", L"A  (confirm, Crashbreaker)" },
            { "b", "Backspace", "B: back", L"B  (back)" },
            { "x", "X", "X", L"X" },
            { "y", "Y", "Y", L"Y" },
            { "start", "Enter", "Start: pause", L"Start  (pause)" },
            { "back", "Escape", "Back", L"Back" },
            { "left_bumper", "Q", "LB", L"Left bumper" },
            { "right_bumper", "E", "RB", L"Right bumper" },
            { "dpad_up", "I", "d-pad up", L"D-pad up" },
            { "dpad_down", "K", "d-pad down", L"D-pad down" },
            { "dpad_left", "J", "d-pad left", L"D-pad left" },
            { "dpad_right", "L", "d-pad right", L"D-pad right" },
            { "fullscreen", "F11", "window: toggle fullscreen (Alt+Enter always works too)", L"Toggle fullscreen" },
            { "achievements", "F9", "window: open or close the achievement list", L"Achievement list" },
            { "capture", "F12", "window: debug frame capture to userdata\\capture", L"Debug frame capture" },
            { "controls", "F10", "window: open or close the Controls screen (rebind these keys in the game)", L"Controls screen" },
            { "audio_device", "F8", "window: play the sound on the next output device (saved in settings.ini)", L"Next sound device" },
            { "list_up", "Up, W", "achievement list: scroll up", L"Achievement list: up" },
            { "list_down", "Down, S", "achievement list: scroll down", L"Achievement list: down" },
            { "list_page_up", "PageUp", "achievement list: page up", L"Achievement list: page up" },
            { "list_page_down", "PageDown", "achievement list: page down", L"Achievement list: page down" },
            { "list_close", "Escape, Backspace", "achievement list: close", L"Achievement list: close" },
        };

        struct KeyName { const char* name; int vk; };
        const KeyName kNames[] = {
            { "Up", VK_UP }, { "Down", VK_DOWN }, { "Left", VK_LEFT }, { "Right", VK_RIGHT },
            { "Space", VK_SPACE }, { "Enter", VK_RETURN }, { "Escape", VK_ESCAPE }, { "Esc", VK_ESCAPE },
            { "Backspace", VK_BACK }, { "Tab", VK_TAB }, { "Shift", VK_SHIFT }, { "Ctrl", VK_CONTROL },
            { "Alt", VK_MENU }, { "CapsLock", VK_CAPITAL }, { "Home", VK_HOME }, { "End", VK_END },
            { "PageUp", VK_PRIOR }, { "PageDown", VK_NEXT }, { "Insert", VK_INSERT }, { "Delete", VK_DELETE },
            { "NumpadAdd", VK_ADD }, { "NumpadSubtract", VK_SUBTRACT }, { "NumpadMultiply", VK_MULTIPLY },
            { "NumpadDivide", VK_DIVIDE }, { "NumpadDecimal", VK_DECIMAL },
            { "Semicolon", VK_OEM_1 }, { "Equals", VK_OEM_PLUS }, { "Comma", VK_OEM_COMMA },
            { "Minus", VK_OEM_MINUS }, { "Period", VK_OEM_PERIOD }, { "Slash", VK_OEM_2 },
            { "Backquote", VK_OEM_3 }, { "LeftBracket", VK_OEM_4 }, { "Backslash", VK_OEM_5 },
            { "RightBracket", VK_OEM_6 }, { "Quote", VK_OEM_7 },
        };

        std::mutex g_lock;
        std::array<std::vector<int>, Count> g_keys;
        bool g_loaded = false;
        std::filesystem::file_time_type g_stamp{};
        ULONGLONG g_lastCheck = 0;

        std::string Lower(std::string s)
        {
            for (auto& c : s) c = char(std::tolower((unsigned char)c));
            return s;
        }

        std::string Trim(const std::string& s)
        {
            size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
            return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
        }

        int ParseKey(const std::string& raw)
        {
            std::string k = Trim(raw), l = Lower(k);
            if (l.empty()) return 0;
            if (l.size() == 1 && std::isalnum((unsigned char)l[0])) return std::toupper((unsigned char)l[0]);
            if (l.size() > 2 && l[0] == '0' && l[1] == 'x')
            {
                int v = int(strtol(l.c_str() + 2, nullptr, 16));
                return v > 0 && v < 256 ? v : -1;
            }
            if (l[0] == 'f' && l.size() <= 3 && std::isdigit((unsigned char)l[1]))
            {
                int n = atoi(l.c_str() + 1);
                return n >= 1 && n <= 24 ? VK_F1 + n - 1 : -1;
            }
            if (l.rfind("numpad", 0) == 0 && l.size() == 7 && std::isdigit((unsigned char)l[6])) return VK_NUMPAD0 + (l[6] - '0');
            for (auto& n : kNames)
                if (Lower(n.name) == l) return n.vk;
            return -1;
        }

        std::wstring KeyLabel(int vk)
        {
            if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::wstring(1, wchar_t(vk));
            if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
            if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return L"Numpad" + std::to_wstring(vk - VK_NUMPAD0);
            switch (vk)
            {
            case VK_UP: return L"↑";
            case VK_DOWN: return L"↓";
            case VK_LEFT: return L"←";
            case VK_RIGHT: return L"→";
            case VK_ESCAPE: return L"Esc";
            }
            for (auto& n : kNames)
                if (n.vk == vk) return std::wstring(n.name, n.name + strlen(n.name));
            wchar_t b[8];
            swprintf(b, 8, L"0x%02X", vk);
            return b;
        }

        // The name keys.ini uses for a key (ParseKey reads it back).
        std::string IniName(int vk)
        {
            if ((vk >= 'A' && vk <= 'Z') || (vk >= '0' && vk <= '9')) return std::string(1, char(vk));
            if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
            if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "Numpad" + std::to_string(vk - VK_NUMPAD0);
            for (auto& n : kNames)
                if (n.vk == vk) return n.name;
            char b[8];
            snprintf(b, sizeof(b), "0x%02X", vk);
            return b;
        }

        std::filesystem::path File() { return Vfs::UserDir() / "keys.ini"; }

        // Writes keys.ini: the defaults, or (current) the bindings in use.
        void Write(const std::filesystem::path& p, bool current)
        {
            std::ofstream f(p);
            if (!f) return;
            f << "# Burnout CRASH! keyboard bindings. The keyboard acts as controller 1 (merged with a pad\n"
                 "# if one is connected).\n"
                 "#\n"
                 "# One action per line:  name = key, key, ...   (an empty value unbinds it)\n"
                 "# Changes apply while the game runs. Delete this file to get the defaults back.\n"
                 "# The Controls screen (F10 in the game) changes these too.\n"
                 "#\n"
                 "# Key names: A-Z, 0-9, F1-F24, Up, Down, Left, Right, Space, Enter, Escape,\n"
                 "# Backspace, Tab, Shift, Ctrl, Alt, CapsLock, Home, End, PageUp, PageDown, Insert,\n"
                 "# Delete, Numpad0-Numpad9, NumpadAdd, NumpadSubtract, NumpadMultiply, NumpadDivide,\n"
                 "# NumpadDecimal, Semicolon, Equals, Comma, Minus, Period, Slash, Backquote,\n"
                 "# LeftBracket, Backslash, RightBracket, Quote, or a virtual-key code such as 0x41.\n"
                 "# A key may be bound to several actions.\n\n";
            for (int i = 0; i < Count; i++)
            {
                if (i == Fullscreen) f << "\n";
                if (i == ListUp) f << "\n";
                f << "# " << kActions[i].help << "\n" << kActions[i].name << " = ";
                if (!current) f << kActions[i].defaults;
                else
                    for (size_t k = 0; k < g_keys[i].size(); k++) f << (k ? ", " : "") << IniName(g_keys[i][k]);
                f << "\n";
            }
        }

        void SetDefaults()
        {
            for (int i = 0; i < Count; i++)
            {
                g_keys[i].clear();
                std::stringstream ss(kActions[i].defaults);
                std::string k;
                while (std::getline(ss, k, ','))
                    if (int vk = ParseKey(k); vk > 0) g_keys[i].push_back(vk);
            }
        }

        void Load(const std::filesystem::path& p)
        {
            SetDefaults();
            std::ifstream f(p);
            if (!f) return;
            std::string line;
            int lineNo = 0;
            while (std::getline(f, line))
            {
                lineNo++;
                line = Trim(line);
                if (line.empty() || line[0] == '#' || line[0] == ';') continue;
                size_t eq = line.find('=');
                if (eq == std::string::npos) { LOG("keys: line %d has no '=': %s\n", lineNo, line.c_str()); continue; }
                std::string name = Lower(Trim(line.substr(0, eq)));
                int a = -1;
                for (int i = 0; i < Count; i++)
                    if (name == kActions[i].name) a = i;
                if (a < 0) { LOG("keys: line %d: unknown action '%s'\n", lineNo, name.c_str()); continue; }
                std::vector<int> keys;
                std::stringstream ss(line.substr(eq + 1));
                std::string k;
                while (std::getline(ss, k, ','))
                {
                    int vk = ParseKey(k);
                    if (vk < 0) LOG("keys: line %d: unknown key '%s'\n", lineNo, Trim(k).c_str());
                    else if (vk > 0) keys.push_back(vk);
                }
                g_keys[a] = keys;
            }
            LOG("keys: loaded %ls\n", p.c_str());
        }

        // Loads on first use and again when the file changes (checked at most once a second).
        void Refresh()
        {
            ULONGLONG now = GetTickCount64();
            if (g_loaded && now - g_lastCheck < 1000) return;
            g_lastCheck = now;
            auto p = File();
            std::error_code ec;
            if (!std::filesystem::exists(p, ec))
            {
                if (!g_loaded) Write(p, false);
                else return;
            }
            else if (!g_loaded)
            {
                // A keys.ini with the Trials HD action names this port started from: keep it as
                // keys.trials.ini and write Burnout's (its W/A/S/D d-pad would clash with steering).
                std::ifstream in(p);
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                in.close();
                if (text.find("\nthrottle") != std::string::npos || text.find("\nlean_back") != std::string::npos)
                {
                    auto old = p;
                    old.replace_filename("keys.trials.ini");
                    std::filesystem::rename(p, old, ec);
                    Write(p, false);
                    LOG("keys: replaced the Trials-style bindings (kept as %ls)\n", old.c_str());
                }
            }
            auto stamp = std::filesystem::last_write_time(p, ec);
            if (g_loaded && !ec && stamp == g_stamp) return;
            g_stamp = stamp;
            Load(p);
            g_loaded = true;
        }

        void Save()
        {
            auto p = File();
            Write(p, true);
            std::error_code ec;
            g_stamp = std::filesystem::last_write_time(p, ec);
            LOG("keys: saved %ls\n", p.c_str());
        }
    }

    std::vector<int> Keys(Action a)
    {
        std::lock_guard<std::mutex> l(g_lock);
        Refresh();
        return g_keys[a];
    }

    bool Down(Action a, bool (*keyDown)(int vk))
    {
        for (int vk : Keys(a))
            if (keyDown(vk)) return true;
        return false;
    }

    bool Is(Action a, int vk)
    {
        for (int k : Keys(a))
            if (k == vk) return true;
        return false;
    }

    std::vector<int> AllKeys()
    {
        std::lock_guard<std::mutex> l(g_lock);
        Refresh();
        std::vector<int> all;
        for (auto& k : g_keys) all.insert(all.end(), k.begin(), k.end());
        return all;
    }

    std::wstring KeyName(int vk) { return KeyLabel(vk); }

    const wchar_t* Title(Action a) { return kActions[a].title; }

    void Set(Action a, const std::vector<int>& keys)
    {
        std::lock_guard<std::mutex> l(g_lock);
        Refresh();
        g_keys[a] = keys;
        Save();
    }

    void ResetAll()
    {
        std::lock_guard<std::mutex> l(g_lock);
        Refresh();
        SetDefaults();
        Save();
    }

    std::wstring Names(Action a)
    {
        std::wstring s;
        for (int vk : Keys(a)) s += (s.empty() ? L"" : L" / ") + KeyLabel(vk);
        return s.empty() ? L"(unbound)" : s;
    }
}
