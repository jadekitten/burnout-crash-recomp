// Autolog text. EA's online services are gone, so the game's text about Autolog, Recommends,
// Challenges and Friends is left out. The game reads its text from LANG\TEXT\<language>.LANG;
// Vfs::Resolve opens a patched copy instead (userdata\lang\<language>.LANG), made once per run:
// those texts become a single space (an empty text shows as "[en-us]"), and a few worth keeping lose their Autolog part (English only, matched on
// the original). Achievement descriptions and the credits are kept.
//
// A .LANG file is a list of entries, big-endian: u32 hash, u32 key length, key (UTF-16), u32 text
// length, text (UTF-16), u32, u32. The game expects exactly 1780 entries, so the copy keeps them all
// and is only shorter.
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "vfs.h"
#include "kernel.h"

namespace fs = std::filesystem;

namespace
{
    const char* const kBlankKeys[] = {
    "ALERT_BEAT_YOU", "ALERT_BEAT_YOU_SINGLE", "ALERT_CHALLENGE_RESULTS_WAITING",
    "ALERT_CHALLENGE_RESULT_WAITING", "ALERT_FIRST_GO_CHALLENGE_SCREEN", "ALERT_JUMP_TO_RECOMMENDS",
    "ALERT_JUMP_TO_RECOMMENDS_SINGLE", "AUTOLOG_ALERT_TITLE", "AUTOLOG_FRIEND_RECOMMENDATIONS",
    "AUTOLOG_RECOMMENDS_ID", "AU_BEAT", "AU_CHALLENGE", "AU_PE_RECOMMENDATION_BEATEN",
    "AU_PE_RECOMMENDATION_NOT_BEATEN", "AU_ST_ANY_SELECTED_EVENT", "AU_ST_CHALLENGE_FIRST_TURN",
    "AU_ST_NO_FRIENDS", "AU_ST_RECOMMENDED_EVENT", "AU_VH_BEING_CHALLENGED", "AU_VH_CHALLENGING",
    "AU_VH_NO_NO_RECOMMENDATION_NO_PB", "AU_VH_NO_RECOMMENDATIONS", "AU_VH_RECOMMENDED",
    "AU_YOU_BEAT", "BUTTONPROMPT_CONNECT", "BUYNOW_POPUP_CHALLENGE", "BUYNOW_POPUP_RECOMMEND",
    "CHALLENGE_YOUR_FRIENDS_CRASH_WALL", "EMPTY_RECOMMENDS", "FIND_MORE_FRIENDS_CRASH_WALL",
    "FRIENDS_REC_OPT_IN", "FRIEND_RECOMMENDATION_DESCRIPTION", "MAINMENU_CHALLENGES",
    "MAINMENU_RECOMMENDS", "MAINMENU_TOOL_TIP_CHALLENGES", "MAINMENU_TOOL_TIP_RECOMMENDS",
    "Make_New_Friends", "NO_FRIEND_RECS", "NO_RECS_SUGGEST", "POPUP_AUTOLOG_SERVER_NOT_AVAILABLE",
    "POPUP_NOT_CONNECTED_TO_AUTOLOG", "RECOMMENDS_GO_TO", "SENDING_CHALLENGE_FAILED",
    "SIGN_IN_CONNECT_CONNECTING_DOWNLOAD_LOGGING_IN_TITLE", "SIGN_IN_CONNECT_CONNECTING_TITLE",
    "SIGN_IN_CREATE_ACCOUNT_DESCRIPTION_TEXT", "SIGN_IN_SYNC_AUTOLOG_TITLE", "SPAM_TEXT",
    "SUBT_AUTOLOGCHALLENGES_PUREC_110307_2", "SUBT_AUTOLOGCHALLENGES_PUREC_110307_3",
    "SUBT_AUTOLOGRECO_PUREC_110307_1", "SUBT_AUTOLOGRECO_PUREC_110307_2",
    "SUBT_AUTOLOGRECO_PUREC_110307_3", "SUBT_AutologAlert_PUREC_110307_1",
    "SUBT_AutologAlert_PUREC_110307_10", "SUBT_AutologAlert_PUREC_110307_11",
    "SUBT_AutologAlert_PUREC_110307_2", "SUBT_AutologAlert_PUREC_110307_3",
    "SUBT_AutologAlert_PUREC_110307_4", "SUBT_AutologAlert_PUREC_110307_5",
    "SUBT_AutologAlert_PUREC_110307_6", "SUBT_AutologAlert_PUREC_110307_7",
    "SUBT_AutologAlert_PUREC_110307_8", "SUBT_AutologAlert_PUREC_110307_9",
    "SUBT_AutologChallenges_PUREC_110307_1", "SUBT_AutologChallenges_PUREC_110307_10",
    "SUBT_AutologChallenges_PUREC_110307_4", "SUBT_AutologChallenges_PUREC_110307_5",
    "SUBT_AutologChallenges_PUREC_110307_6", "SUBT_AutologChallenges_PUREC_110307_7",
    "SUBT_AutologChallenges_PUREC_110307_8", "SUBT_AutologChallenges_PUREC_110307_9",
    "SUBT_COMPETITIONRECO_PUREC_110307_2", "SUBT_COMPETITIONRECO_PUREC_110307_3",
    "SUBT_COMPETITIONRECO_PUREC_110307_4", "no_recs",
    };

    struct Shortened { const char* key; const char* original; const char* shortened; };
    const Shortened kShortened[] = {
        { "AU_PE_FIRST_ATTEMPT_ALONE",
          "<colour grey>You set the score to beat of <colour white>{0}<colour grey>. A new CrashWall has been created for you and your Friends and will automatically update when scores are posted.",
          "<colour grey>You set the score to beat of <colour white>{0}<colour grey>. A new CrashWall has been created for you." },
        { "AU_PE_NEW_PB_BO_CRASHWALL_FRIENDS",
          "<colour grey>You posted a new high score to the <colour white>{0}<colour grey> CrashWall! Add some Friends to compete against them!",
          "<colour grey>You posted a new high score to the <colour white>{0}<colour grey> CrashWall!" },
        { "AU_PE_NO_PLACE_CHANGE_NO_PB_NO_FRIENDS",
          "<colour grey>You stay top of the <colour white>{0}<colour grey> CrashWall with a score of <colour white>{1}<colour grey>.  No Friends have posted scores for this event yet.",
          "<colour grey>You stay top of the <colour white>{0}<colour grey> CrashWall with a score of <colour white>{1}<colour grey>." },
        { "EMPTY_CRASH_WALL",
          "Crashwall High Scores will appear here when you or your Friends have set a score for this event.\r\n\r\n",
          "Crashwall High Scores will appear here when you have set a score for this event.\r\n\r\n" },
        { "SELL_SCREEN_TEXT_SUBTITLE_2",
          "<colour grey>Set a High Score and Challenge your Friends via Autolog in <colour white>3<colour grey> exciting game modes.",
          "<colour grey>Set a High Score in <colour white>3<colour grey> exciting game modes." },
        { "SUBT_CRASHINTRO_PUREC_110307_5",
          "Collect stars, unlock bonus game modes and vehicles, and challenge your Friends using the power of Autolog!",
          "Collect stars and unlock bonus game modes and vehicles!" },
        { "SUBT_CrashIntro_PUREC_110307_2", "Welcome to Burnout CRASH! -  powered by Autolog!", "Welcome to Burnout CRASH!" },
    };

    using Text = std::u16string;

    Text Widen(const char* s) { Text t; while (*s) t += char16_t(uint8_t(*s++)); return t; }

    std::string Narrow(const Text& t)
    {
        std::string s;
        for (char16_t c : t) s += c < 128 ? char(c) : '?';
        while (!s.empty() && s.back() == ' ') s.pop_back();
        return s;
    }

    struct Entry { uint32_t hash; Text key, text; uint32_t a, b; };

    uint32_t Get32(const std::vector<uint8_t>& d, size_t o) { return uint32_t(d[o]) << 24 | d[o + 1] << 16 | d[o + 2] << 8 | d[o + 3]; }
    void Put32(std::vector<uint8_t>& d, uint32_t v) { for (int i = 3; i >= 0; i--) d.push_back(uint8_t(v >> (i * 8))); }

    bool ReadText(const std::vector<uint8_t>& d, size_t& o, Text& t)
    {
        if (o + 4 > d.size()) return false;
        uint32_t n = Get32(d, o);
        o += 4;
        if (n > (d.size() - o) / 2) return false;
        t.resize(n);
        for (uint32_t i = 0; i < n; i++) t[i] = char16_t(d[o + i * 2] << 8 | d[o + i * 2 + 1]);
        o += n * 2;
        return true;
    }

    void PutText(std::vector<uint8_t>& d, const Text& t)
    {
        Put32(d, uint32_t(t.size()));
        for (char16_t c : t) { d.push_back(uint8_t(c >> 8)); d.push_back(uint8_t(c)); }
    }

    // Returns the patched file, or an empty vector when the file doesn't parse as expected.
    std::vector<uint8_t> Patch(const std::vector<uint8_t>& d, int& changed)
    {
        std::vector<Entry> entries;
        for (size_t o = 0; o < d.size();)
        {
            Entry e;
            if (o + 4 > d.size()) return {};
            e.hash = Get32(d, o);
            o += 4;
            if (!ReadText(d, o, e.key) || !ReadText(d, o, e.text) || o + 8 > d.size()) return {};
            e.a = Get32(d, o);
            e.b = Get32(d, o + 4);
            o += 8;
            entries.push_back(std::move(e));
        }
        changed = 0;
        for (auto& e : entries)
        {
            std::string key = Narrow(e.key);
            for (auto k : kBlankKeys)
                if (key == k && e.text != u" ") { e.text = u" "; changed++; }
            for (auto& s : kShortened)
                if (key == s.key && e.text == Widen(s.original)) { e.text = Widen(s.shortened); changed++; }
        }
        std::vector<uint8_t> out;
        out.reserve(d.size());
        for (auto& e : entries)
        {
            Put32(out, e.hash);
            PutText(out, e.key);
            PutText(out, e.text);
            Put32(out, e.a);
            Put32(out, e.b);
        }
        return out;
    }

    bool EndsWithI(const std::string& s, const char* suffix)
    {
        size_t n = strlen(suffix);
        if (s.size() < n) return false;
        for (size_t i = 0; i < n; i++)
            if (tolower(uint8_t(s[s.size() - n + i])) != tolower(uint8_t(suffix[i]))) return false;
        return true;
    }
}

namespace LangPatch
{
    fs::path Redirect(const fs::path& host)
    {
        std::string name = host.filename().string();
        if (!EndsWithI(name, ".LANG")) return host;

        static std::mutex lock;
        static std::set<std::string> done, failed;
        std::lock_guard guard(lock);
        fs::path patched = Vfs::UserDir() / "lang" / host.filename();
        std::string id = host.string();
        if (failed.count(id)) return host;
        if (done.count(id)) return patched;

        std::ifstream in(host, std::ios::binary);
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        int changed = 0;
        std::vector<uint8_t> out = data.empty() ? std::vector<uint8_t>{} : Patch(data, changed);
        std::error_code ec;
        fs::create_directories(patched.parent_path(), ec);
        std::ofstream o(patched, std::ios::binary | std::ios::trunc);
        if (out.empty() || !o.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size())))
        {
            LOG("lang: %s left as it is (unexpected layout)\n", name.c_str());
            failed.insert(id);
            return host;
        }
        LOG("lang: %s without Autolog text (%d texts changed)\n", name.c_str(), changed);
        done.insert(id);
        return patched;
    }
}
