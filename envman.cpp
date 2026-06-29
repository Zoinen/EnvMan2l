/**
 * envman.cpp — Environment Manager plugin for far2l
 *
 * C++ port of EnvMan (https://github.com/CyberShadow/EnvMan)
 * Original Delphi plugin by Vladimir Panteleev.
 *
 * Manages named sets of environment-variable assignments that can be
 * toggled on/off inside a running far2l session.  Changes affect the
 * far2l process and are inherited by every child (shell, compiler, …)
 * launched from it.
 *
 * Build:  see Makefile in this directory.
 * Install: copy envman/ folder to ~/.local/lib/far2l/Plugins/
 */

#include <string>
#include <vector>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <cerrno>
#include <cctype>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

// Basic Windows-compatible types provided by WinPort
#include "WinCompat.h"
// FAR2 multibyte plugin API (all types inside namespace oldfar)
#include "farplug-mb.h"
// FAR key constants (KEY_F4, KEY_INS, KEY_CTRL|…, etc.)
#include "farkeys.h"

using namespace oldfar;

// ─────────────────────────────────────────────────────────────────────────────
// Global plugin state
// ─────────────────────────────────────────────────────────────────────────────

static PluginStartupInfo g_info;

// Snapshot of the environment taken at plugin startup.
// "Update" restores this baseline then applies enabled entries.
static std::vector<std::string> g_initial_env;

// ─────────────────────────────────────────────────────────────────────────────
// Data types
// ─────────────────────────────────────────────────────────────────────────────

struct Entry {
    std::string              name;
    std::vector<std::string> vars;    // "NAME=VALUE" strings
    bool                     enabled = false;
};

// ─────────────────────────────────────────────────────────────────────────────
// Config-file helpers
// ─────────────────────────────────────────────────────────────────────────────

static std::string GetConfigPath()
{
    const char *home = getenv("HOME");
    if (!home) home = "/tmp";

    auto mkd = [](const std::string &p){ mkdir(p.c_str(), 0700); };
    std::string base(home);
    mkd(base + "/.config");
    mkd(base + "/.config/far2l");
    mkd(base + "/.config/far2l/Plugins");
    mkd(base + "/.config/far2l/Plugins/EnvMan");

    return base + "/.config/far2l/Plugins/EnvMan/entries.cfg";
}

static std::vector<Entry> LoadEntries()
{
    std::vector<Entry> entries;
    std::ifstream f(GetConfigPath());
    if (!f.is_open()) return entries;

    Entry cur;
    bool in_entry = false;

    auto flush = [&](){
        if (in_entry) {
            entries.push_back(cur);
            cur = Entry{};
            in_entry = false;
        }
    };

    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;

        if (line == "[entry]") {
            flush();
            in_entry = true;
        } else if (line.substr(0, 5) == "name=") {
            cur.name = line.substr(5);
        } else if (line.substr(0, 8) == "enabled=") {
            cur.enabled = (line.substr(8) == "1");
        } else if (line.substr(0, 4) == "var=") {
            cur.vars.push_back(line.substr(4));
        }
    }
    flush();
    return entries;
}

static void SaveEntries(const std::vector<Entry> &entries)
{
    std::ofstream f(GetConfigPath(), std::ios::trunc);
    if (!f.is_open()) return;
    f << "# EnvMan configuration\n";
    for (const auto &e : entries) {
        f << "[entry]\n";
        f << "name=" << e.name << "\n";
        f << "enabled=" << (e.enabled ? "1" : "0") << "\n";
        for (const auto &v : e.vars)
            f << "var=" << v << "\n";
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Environment helpers
// ─────────────────────────────────────────────────────────────────────────────

extern char **environ;

static std::vector<std::string> ReadEnv()
{
    std::vector<std::string> result;
    if (!environ) return result;
    for (char **e = environ; *e; ++e)
        if ((*e)[0] != '=')
            result.push_back(*e);
    return result;
}

// Apply a single "NAME=VALUE" string; "NAME=" means unset.
static void ApplyVar(const std::string &s)
{
    auto eq = s.find('=');
    if (eq == std::string::npos || eq == 0) return;
    std::string name  = s.substr(0, eq);
    std::string value = s.substr(eq + 1);
    if (value.empty())
        unsetenv(name.c_str());
    else
        setenv(name.c_str(), value.c_str(), 1);
}

static bool IsValidEnvName(const std::string &name)
{
    if (name.empty()) return false;
    unsigned char first = (unsigned char)name[0];
    if (!(std::isalpha(first) || name[0] == '_')) return false;
    for (char ch : name) {
        unsigned char c = (unsigned char)ch;
        if (!(std::isalnum(c) || ch == '_')) return false;
    }
    return true;
}

static std::string VarName(const std::string &s)
{
    auto eq = s.find('=');
    if (eq == std::string::npos || eq == 0) return std::string();
    std::string name = s.substr(0, eq);
    return IsValidEnvName(name) ? name : std::string();
}

static std::string ShellQuote(const std::string &s)
{
    std::string out("'");
    for (char ch : s) {
        if (ch == '\'')
            out += "'\\''";
        else
            out += ch;
    }
    out += "'";
    return out;
}

static bool IsPosixShell()
{
    const char *shell = getenv("SHELL");
    if (!shell || !*shell) return true;
    const char *base = strrchr(shell, '/');
    std::string name = base ? base + 1 : shell;
    return name != "fish" && name != "csh" && name != "tcsh";
}

static bool CmdLineIsEmpty()
{
    char cmd[1024] = {};
    if (!g_info.Control) return true;
    if (!g_info.Control(INVALID_HANDLE_VALUE, FCTL_GETCMDLINE, cmd))
        return true;
    return cmd[0] == '\0';
}

static void RunCmdLine(const std::string &cmd)
{
    if (!g_info.Control || !g_info.AdvControl || cmd.empty()) return;
    g_info.Control(INVALID_HANDLE_VALUE, FCTL_SETCMDLINE, (void *)cmd.c_str());
    DWORD seq[] = { KEY_ENTER };
    KeySequence ks = {};
    ks.Count = 1;
    ks.Sequence = seq;
    g_info.AdvControl(g_info.ModuleNumber, ACTL_POSTKEYSEQUENCE, &ks);
}

// Expand %VAR% references (same syntax as the original Windows plugin).
static std::string ExpandVars(const std::string &s)
{
    std::string result;
    result.reserve(s.size());
    size_t i = 0;
    while (i < s.size()) {
        if (s[i] == '%') {
            auto end = s.find('%', i + 1);
            if (end != std::string::npos) {
                std::string vname = s.substr(i + 1, end - i - 1);
                const char *val = getenv(vname.c_str());
                if (val) result += val;
                else { result += '%'; result += vname; result += '%'; }
                i = end + 1;
                continue;
            }
        }
        result += s[i++];
    }
    return result;
}

// Restore initial env snapshot then apply all enabled entries.
static void Update(const std::vector<Entry> &entries)
{
    // Collect current env var names
    std::vector<std::string> cur_names;
    if (environ)
        for (char **e = environ; *e; ++e) {
            std::string s(*e);
            auto eq = s.find('=');
            if (eq != std::string::npos && eq > 0)
                cur_names.push_back(s.substr(0, eq));
        }
    for (const auto &n : cur_names)
        unsetenv(n.c_str());

    // Restore initial snapshot
    for (const auto &s : g_initial_env)
        ApplyVar(s);

    // Apply enabled entries on top
    for (const auto &e : entries) {
        if (!e.enabled) continue;
        for (const auto &v : e.vars)
            ApplyVar(ExpandVars(v));
    }
}

static void SyncCurrentShell(const std::vector<Entry> &entries)
{
    if (!IsPosixShell() || !CmdLineIsEmpty()) return;

    std::vector<std::string> names;
    for (const auto &e : entries) {
        for (const auto &v : e.vars) {
            std::string name = VarName(v);
            if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end())
                names.push_back(name);
        }
    }

    std::string cmd;
    for (const auto &name : names) {
        if (!cmd.empty()) cmd += "; ";
        const char *value = getenv(name.c_str());
        if (value)
            cmd += "export " + name + "=" + ShellQuote(value);
        else
            cmd += "unset " + name;
    }

    RunCmdLine(cmd);
}

static void ApplyEntries(const std::vector<Entry> &entries, bool sync_shell = true)
{
    Update(entries);
    if (sync_shell)
        SyncCurrentShell(entries);
}

// ─────────────────────────────────────────────────────────────────────────────
// FAR UI helpers
// ─────────────────────────────────────────────────────────────────────────────

static void ShowMsg(const char *title, const char *text, bool warning = false)
{
    const char *lines[] = { title, text };
    g_info.Message(g_info.ModuleNumber,
                   FMSG_MB_OK | (warning ? (DWORD)FMSG_WARNING : 0u),
                   nullptr, lines, 2, 1);
}

static void SetItemText(FarDialogItem &item, const char *text)
{
    snprintf(item.Data, sizeof(item.Data), "%s", text ? text : "");
}

static void SetItemText(FarDialogItem &item, const std::string &text)
{
    SetItemText(item, text.c_str());
}

// ─────────────────────────────────────────────────────────────────────────────
// Entry editor dialog
// ─────────────────────────────────────────────────────────────────────────────

static const int MAX_VARS = 15;

static bool EditEntry(Entry &entry, const char *caption)
{
    const int W = 76;
    // rows: 1 top border + 1 name/enabled row + 1 separator +
    //       MAX_VARS var rows + 1 separator + 1 button row + 1 bottom border
    const int H = 2 + 1 + 1 + MAX_VARS + 1 + 1 + 1;

    // Items: box + namelbl + nameedit + enabledchk + sep1 +
    //        MAX_VARS variedits + sep2 + okbtn + cancelbtn
    const int NITEMS = 1 + 1 + 1 + 1 + 1 + MAX_VARS + 1 + 2;

    std::vector<FarDialogItem> it(NITEMS);
    int idx = 0;
    int row = 1;

    // Box
    it[idx].Type=DI_DOUBLEBOX; it[idx].X1=1; it[idx].Y1=row;
    it[idx].X2=W-2; it[idx].Y2=H-2;
    SetItemText(it[idx], caption); idx++;

    row++;
    // "Name:" label
    it[idx].Type=DI_TEXT; it[idx].X1=3; it[idx].Y1=row;
    it[idx].X2=8; it[idx].Y2=row;
    SetItemText(it[idx], "Name:"); idx++;

    // Name edit
    int iName = idx;
    it[idx].Type=DI_EDIT; it[idx].X1=9; it[idx].Y1=row;
    it[idx].X2=W-16; it[idx].Y2=row;
    SetItemText(it[idx], entry.name);
    if (entry.name.empty()) it[idx].Focus=1;
    idx++;

    // Enabled checkbox
    int iEnabled = idx;
    it[idx].Type=DI_CHECKBOX; it[idx].X1=W-14; it[idx].Y1=row;
    it[idx].X2=W-4; it[idx].Y2=row;
    it[idx].Selected = entry.enabled ? 1 : 0;
    SetItemText(it[idx], "Enabled"); idx++;

    // Separator
    row++;
    it[idx].Type=DI_TEXT; it[idx].X1=3; it[idx].Y1=row;
    it[idx].X2=0; it[idx].Y2=row;
    it[idx].Flags=DIF_BOXCOLOR | DIF_SEPARATOR; idx++;

    // Variable rows
    row++;
    std::vector<int> iVars;
    for (int i = 0; i < MAX_VARS; i++, row++) {
        int vi = idx;
        iVars.push_back(vi);
        it[idx].Type=DI_EDIT; it[idx].X1=3; it[idx].Y1=row;
        it[idx].X2=W-4; it[idx].Y2=row;
        if (i < (int)entry.vars.size())
            SetItemText(it[idx], entry.vars[i]);
        if (!entry.name.empty() && i == 0) it[idx].Focus=1;
        idx++;
    }

    // Separator
    it[idx].Type=DI_TEXT; it[idx].X1=3; it[idx].Y1=row;
    it[idx].X2=0; it[idx].Y2=row;
    it[idx].Flags=DIF_BOXCOLOR | DIF_SEPARATOR; idx++;

    // Buttons
    row++;
    int iOK = idx;
    it[idx].Type=DI_BUTTON; it[idx].X1=0; it[idx].Y1=row;
    it[idx].X2=0; it[idx].Y2=row;
    it[idx].Flags=DIF_CENTERGROUP; it[idx].DefaultButton=1;
    SetItemText(it[idx], "OK"); idx++;

    it[idx].Type=DI_BUTTON; it[idx].X1=0; it[idx].Y1=row;
    it[idx].X2=0; it[idx].Y2=row;
    it[idx].Flags=DIF_CENTERGROUP;
    SetItemText(it[idx], "Cancel"); idx++;

    int ret = g_info.Dialog(g_info.ModuleNumber, -1, -1, W, H,
                             nullptr, it.data(), NITEMS);
    if (ret != iOK) return false;

    entry.name    = it[iName].Data;
    entry.enabled = (it[iEnabled].Selected != 0);
    entry.vars.clear();
    for (int vi : iVars) {
        std::string v = it[vi].Data;
        if (!v.empty()) entry.vars.push_back(v);
    }
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// Main menu
// ─────────────────────────────────────────────────────────────────────────────

static void ShowEntryMenu()
{
    // Break-key indices
    enum {
        BK_INS=0, BK_NUMPAD0, BK_F7, BK_DEL, BK_F4, BK_F5, BK_SPACE,
        BK_PLUS, BK_MINUS, BK_CTRLUP, BK_CTRLDOWN, BK_F2
    };

    static const int break_keys[] = {
        VK_INSERT,
        VK_NUMPAD0,
        VK_F7,
        VK_DELETE,
        VK_F4,
        VK_F5,
        VK_SPACE,
        VK_ADD,
        VK_SUBTRACT,
        (int)((PKF_CONTROL << 16) | VK_UP),
        (int)((PKF_CONTROL << 16) | VK_DOWN),
        VK_F2,
        0
    };

    int current = 0;

    for (;;) {
        std::vector<Entry> entries = LoadEntries();

        // Build FAR menu items
        std::vector<FarMenuItem> mi(entries.empty() ? 1 : entries.size());
        if (entries.empty()) {
            memset(&mi[0], 0, sizeof(mi[0]));
            strncpy(mi[0].Text, "<empty - press Ins to add>", 127);
            mi[0].Selected = 1;
        }
        for (size_t i = 0; i < entries.size(); i++) {
            memset(&mi[i], 0, sizeof(mi[i]));
            if (entries[i].name == "-") {
                mi[i].Separator = 1;
            } else {
                strncpy(mi[i].Text, entries[i].name.c_str(), 127);
                mi[i].Checked  = entries[i].enabled ? 1 : 0;
            }
            if ((int)i == current) mi[i].Selected = 1;
        }

        int break_code = -1;
        int sel = g_info.Menu(
            g_info.ModuleNumber,
            -1, -1, 0,
            FMENU_WRAPMODE | FMENU_AUTOHIGHLIGHT,
            "Environment Manager",
            "Ins/F7=New  Del  F4=Edit  F5=Copy  Spc/+/-=Toggle  Ctrl\x18\x19=Move  F2=Apply",
            nullptr,
            break_keys,
            &break_code,
            mi.empty() ? nullptr : mi.data(),
            (int)mi.size()
        );

        // Esc with no break key → done
        if (sel == -1 && break_code == -1) {
            ApplyEntries(entries);
            break;
        }

        if (sel >= 0 && sel < (int)entries.size())
            current = sel;
        if (current < 0) current = 0;
        if (!entries.empty() && current >= (int)entries.size())
            current = (int)entries.size() - 1;

        if (break_code == -1) {
            // Enter pressed: toggle
            if (entries.empty() && sel == 0) {
                Entry ne; ne.enabled = true;
                if (EditEntry(ne, "New Entry")) {
                    entries.push_back(ne);
                    SaveEntries(entries);
                }
            } else if (sel >= 0 && sel < (int)entries.size() && entries[sel].name != "-") {
                entries[sel].enabled = !entries[sel].enabled;
                SaveEntries(entries);
            }
            continue;
        }

        switch (break_code) {
        case BK_INS:
        case BK_NUMPAD0:
        case BK_F7: {
            Entry ne; ne.enabled = true;
            if (EditEntry(ne, "New Entry")) {
                int at = (sel >= 0) ? sel : (int)entries.size();
                if (at > (int)entries.size()) at = (int)entries.size();
                entries.insert(entries.begin() + at, ne);
                SaveEntries(entries);
            }
            break;
        }
        case BK_DEL:
            if (sel >= 0 && sel < (int)entries.size()) {
                const char *lines[] = {
                    "Confirm Delete", "Delete entry?",
                    entries[sel].name.c_str()
                };
                if (g_info.Message(g_info.ModuleNumber,
                                   FMSG_WARNING | FMSG_MB_OKCANCEL,
                                   nullptr, lines, 3, 2) == 0) {
                    entries.erase(entries.begin() + sel);
                    SaveEntries(entries);
                    if (current >= (int)entries.size())
                        current = (int)entries.size() - 1;
                }
            }
            break;
        case BK_F4:
            if (sel >= 0 && sel < (int)entries.size()) {
                Entry e = entries[sel];
                if (EditEntry(e, "Edit Entry")) {
                    entries[sel] = e;
                    SaveEntries(entries);
                }
            }
            break;
        case BK_F5:
            if (sel >= 0 && sel < (int)entries.size()) {
                Entry e = entries[sel];
                e.name += " (copy)";
                if (EditEntry(e, "Copy Entry")) {
                    entries.insert(entries.begin() + sel + 1, e);
                    SaveEntries(entries);
                    current = sel + 1;
                }
            }
            break;
        case BK_PLUS:
            if (sel >= 0 && sel < (int)entries.size()) {
                entries[sel].enabled = true;
                SaveEntries(entries);
            }
            break;
        case BK_MINUS:
            if (sel >= 0 && sel < (int)entries.size()) {
                entries[sel].enabled = false;
                SaveEntries(entries);
                current = std::min(current + 1, (int)entries.size() - 1);
            }
            break;
        case BK_SPACE:
            if (sel >= 0 && sel < (int)entries.size() && entries[sel].name != "-") {
                entries[sel].enabled = !entries[sel].enabled;
                SaveEntries(entries);
                current = std::min(current + 1, (int)entries.size() - 1);
            }
            break;
        case BK_CTRLUP:
            if (sel > 0 && sel < (int)entries.size()) {
                std::swap(entries[sel], entries[sel - 1]);
                SaveEntries(entries);
                current = sel - 1;
            }
            break;
        case BK_CTRLDOWN:
            if (sel >= 0 && sel < (int)entries.size() - 1) {
                std::swap(entries[sel], entries[sel + 1]);
                SaveEntries(entries);
                current = sel + 1;
            }
            break;
        case BK_F2:
            ApplyEntries(entries);
            ShowMsg("Environment Manager", "Environment updated.");
            break;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// Command-line processing   (prefix: envman)
//
//   envman          — open menu
//   envman +Name    — enable entry "Name"
//   envman -Name    — disable entry "Name"
//   envman *Name    — toggle entry "Name"
// ─────────────────────────────────────────────────────────────────────────────

static void ProcessCommandLine(const char *cmdline)
{
    if (!cmdline || cmdline[0] == '\0') {
        ShowEntryMenu();
        return;
    }

    char op = cmdline[0];
    if (op != '+' && op != '-' && op != '*') {
        ShowMsg("EnvMan", "Usage: envman [+|-|*]EntryName", true);
        return;
    }
    std::string target(cmdline + 1);

    std::vector<Entry> entries = LoadEntries();
    bool found = false;
    for (auto &e : entries) {
        if (e.name == target) {
            found = true;
            if (op == '+') e.enabled = true;
            else if (op == '-') e.enabled = false;
            else e.enabled = !e.enabled;
        }
    }
    if (!found) {
        ShowMsg("EnvMan", ("Entry not found: " + target).c_str(), true);
        return;
    }
    SaveEntries(entries);
    ApplyEntries(entries);
}

// ─────────────────────────────────────────────────────────────────────────────
// Plugin API exports
// ─────────────────────────────────────────────────────────────────────────────

extern "C" {

void WINAPI SetStartupInfo(const PluginStartupInfo *psi)
{
    g_info = *psi;
    g_initial_env = ReadEnv();

    // Re-apply persisted enabled entries on startup
    std::vector<Entry> entries = LoadEntries();
    Update(entries);
}

void WINAPI GetPluginInfo(PluginInfo *info)
{
    info->StructSize = sizeof(*info);
    info->Flags = PF_PRELOAD;

    static const char *menu_strings[] = { "Environment Manager" };
    info->PluginMenuStrings       = menu_strings;
    info->PluginMenuStringsNumber = 1;

    static const char *cfg_strings[] = { "Environment Manager" };
    info->PluginConfigStrings       = cfg_strings;
    info->PluginConfigStringsNumber = 1;

    info->CommandPrefix = "envman";
}

HANDLE WINAPI OpenPlugin(int OpenFrom, INT_PTR Item)
{
    if (OpenFrom == OPEN_COMMANDLINE)
        ProcessCommandLine(reinterpret_cast<const char *>(Item));
    else
        ShowEntryMenu();
    return INVALID_HANDLE_VALUE;
}

int WINAPI Configure(int /*ItemNumber*/)
{
    ShowMsg("Environment Manager",
            ("Config: " + GetConfigPath()).c_str());
    return 0;
}

void WINAPI ExitFAR() {}

} // extern "C"
