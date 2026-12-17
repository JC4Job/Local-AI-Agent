#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "common/Utils.hpp"  // Widen

/*
 * KeyboardHandler - the model's hand on the keyboard: text typed as it is written, and keys pressed by name, alone
 * or held together.
 *
 *   KeyboardHandler::Type("Olá, ação!\n");   // any language, whatever the keyboard layout
 *   KeyboardHandler::Press("ctrl+s");
 *   KeyboardHandler::Press("down", 3);
 *
 * The keys go where the user's would: to the foreground window (Receiver), into its focused field, so click the
 * field first (ClickHandler). Each call returns false when Windows refuses the input (another desktop shows: lock
 * screen, UAC prompt), and Press when a key's name is unknown.
 *
 * WARNING: as for ClickHandler, Windows drops input to a program run as administrator without a word. Ctrl+Alt+Del
 * cannot be sent at all: Windows takes it from the keyboard only.
 */
class KeyboardHandler {
public:
    /*
     * Types `text` (UTF-8). A line break ("\n" or "\r\n") is Enter and a tab is Tab; every other character goes
     * as itself (KEYEVENTF_UNICODE), not as the keys that make it on a layout: the layout, Caps Lock and dead keys
     * (ABNT2's ´ ~ ^) change nothing, and "ação" comes out as it is written.
     *
     * NOTE: all in one SendInput: the user's own keys cannot land in the middle of it.
     *
     * WARNING: a few programs read the keyboard themselves (games, some remote desktops) and miss characters sent
     * this way. Press reaches them.
     */
    static bool Type(const std::string& text) {
        std::vector<INPUT> inputs;
        for (const wchar_t c : Widen(text)) {
            if (c == L'\n' || c == L'\t') {
                inputs.push_back(Key(c == L'\n' ? VK_RETURN : VK_TAB, false));
                inputs.push_back(Key(c == L'\n' ? VK_RETURN : VK_TAB, true));
            } else if (c != L'\r') {
                // NOTE: a character past U+FFFF goes as its two UTF-16 halves; the program puts them back together
                INPUT input{};
                input.type       = INPUT_KEYBOARD;
                input.ki.wScan   = c;
                input.ki.dwFlags = KEYEVENTF_UNICODE;
                inputs.push_back(input);
                input.ki.dwFlags |= KEYEVENTF_KEYUP;
                inputs.push_back(input);
            }
        }
        return Send(inputs);
    }

    /*
     * Presses `keys` `count` times (1 to 100). One key, or several joined by "+": all but the last are held down,
     * in order, while the last is pressed, then let go in reverse: "ctrl+shift+esc". "ctrl++" is Ctrl and the +
     * key. Names as KeyCode takes them. False, with nothing pressed, when a name is unknown (see Parse).
     */
    static bool Press(const std::string& keys, int count = 1) {
        std::vector<WORD> held;
        WORD              key;
        if (!Parse(keys, held, key)) {
            return false;
        }
        std::vector<INPUT> inputs;
        for (const WORD vk : held) {
            inputs.push_back(Key(vk, false));
        }
        for (int n = std::clamp(count, 1, 100); n > 0; --n) {
            inputs.push_back(Key(key, false));
            inputs.push_back(Key(key, true));
        }
        for (auto vk = held.rbegin(); vk != held.rend(); ++vk) {
            inputs.push_back(Key(*vk, true));
        }
        return Send(inputs);
    }

    /*
     * `keys` as Press reads them: `held`, the virtual-key codes held down in order, and `key`, the one pressed. The
     * keys the last one's character needs on the layout ("?" is Shift+/ on US) are held too, unless named. False
     * when a name is unknown, or there is none: to tell that apart from Windows refusing the input.
     */
    static bool Parse(const std::string& keys, std::vector<WORD>& held, WORD& key) {
        held.clear();
        key = 0;
        // From i + 1: a '+' where a name starts is the + key itself.
        for (size_t i = 0; i < keys.size();) {
            const size_t plus = std::min(keys.find('+', i + 1), keys.size());
            const WORD   code = KeyCode(keys.substr(i, plus - i));
            if (code == 0) {
                return false;
            }
            if (key) {
                held.push_back(key & 0xFF);
            }
            key = code;
            i   = plus + 1;
        }
        static const WORD kNeeds[] = {VK_SHIFT, VK_CONTROL, VK_MENU};  // KeyCode's bits 8, 9, 10
        for (int bit = 0; bit < 3; ++bit) {
            if ((key >> (8 + bit) & 1) && std::find(held.begin(), held.end(), kNeeds[bit]) == held.end()) {
                held.push_back(kNeeds[bit]);
            }
        }
        key &= 0xFF;
        return key != 0;
    }

    /*
     * The key `name` stands for, as people and models write it; case, spaces, '_' and '-' do not matter
     * ("Page Down", "page_down", "PAGEDOWN"):
     *
     *   ctrl, shift, alt, win; enter, tab, esc, space, backspace, delete, insert, home, end, pageup, pagedown,
     *   up, down, left, right (arrowup...), f1 to f24, capslock, numlock, scrolllock, printscreen, pause, menu,
     *   volumeup, volumedown, mute, playpause, nexttrack, prevtrack; plus and minus;
     *   and any one character on the keyboard layout: "a", "7", "/", "ç".
     *
     * Given as VkKeyScan gives it: the virtual-key code in the low byte, and in the high one the keys the
     * character needs held: 1 Shift, 2 Ctrl, 4 Alt (Ctrl+Alt is AltGr). 0 when there is no such key.
     *
     * NOTE: a character's key is looked up on the foreground window's layout, as that window gets the keys and
     * each window can have its own.
     */
    static WORD KeyCode(const std::string& name) {
        std::string key;
        for (const unsigned char c : name) {
            if (!std::isspace(c) && c != '_' && (c != '-' || name.find_first_not_of(" -") == std::string::npos)) {
                key += static_cast<char>(std::tolower(c));
            }
        }
        key = key == "plus" ? "+" : key == "minus" ? "-" : key;

        // One character: its key on the layout. In lower case: "A" is the A key, not Shift+A ("Ç" too).
        std::wstring wide = Widen(key);
        if (wide.size() == 1) {
            CharLowerBuffW(&wide[0], 1);
            const SHORT code = VkKeyScanExW(wide[0], GetKeyboardLayout(GetWindowThreadProcessId(GetForegroundWindow(),
                                                                                                nullptr)));
            return code == -1 ? 0 : static_cast<WORD>(code);
        }
        if (key.size() >= 2 && key.size() <= 3 && key[0] == 'f' && std::isdigit(static_cast<unsigned char>(key[1]))) {
            const int n = std::atoi(key.c_str() + 1);
            return n >= 1 && n <= 24 && key.find_first_not_of("0123456789", 1) == std::string::npos
                       ? static_cast<WORD>(VK_F1 + n - 1) : 0;
        }
        static const struct {
            const char* name;
            WORD        vk;
        } kNames[] = {
            {"ctrl", VK_CONTROL},      {"control", VK_CONTROL},  {"shift", VK_SHIFT},          {"alt", VK_MENU},
            {"win", VK_LWIN},          {"windows", VK_LWIN},     {"super", VK_LWIN},           {"meta", VK_LWIN},
            {"enter", VK_RETURN},      {"return", VK_RETURN},    {"tab", VK_TAB},              {"esc", VK_ESCAPE},
            {"escape", VK_ESCAPE},     {"space", VK_SPACE},      {"backspace", VK_BACK},       {"delete", VK_DELETE},
            {"del", VK_DELETE},        {"insert", VK_INSERT},    {"ins", VK_INSERT},           {"home", VK_HOME},
            {"end", VK_END},           {"pageup", VK_PRIOR},     {"pgup", VK_PRIOR},           {"pagedown", VK_NEXT},
            {"pgdn", VK_NEXT},         {"up", VK_UP},            {"down", VK_DOWN},            {"left", VK_LEFT},
            {"right", VK_RIGHT},       {"arrowup", VK_UP},       {"arrowdown", VK_DOWN},       {"arrowleft", VK_LEFT},
            {"arrowright", VK_RIGHT},  {"capslock", VK_CAPITAL}, {"numlock", VK_NUMLOCK},      {"scrolllock", VK_SCROLL},
            {"printscreen", VK_SNAPSHOT}, {"prtsc", VK_SNAPSHOT}, {"pause", VK_PAUSE},         {"menu", VK_APPS},
            {"apps", VK_APPS},         {"volumeup", VK_VOLUME_UP}, {"volumedown", VK_VOLUME_DOWN},
            {"mute", VK_VOLUME_MUTE},  {"volumemute", VK_VOLUME_MUTE}, {"playpause", VK_MEDIA_PLAY_PAUSE},
            {"nexttrack", VK_MEDIA_NEXT_TRACK}, {"prevtrack", VK_MEDIA_PREV_TRACK},
            {"previoustrack", VK_MEDIA_PREV_TRACK},
        };
        for (const auto& entry : kNames) {
            if (key == entry.name) {
                return entry.vk;
            }
        }
        return 0;
    }

    /*
     * The window the keys go to, the foreground one, by its title (UTF-8); empty when there is none. For the
     * model to know where its typing lands before it types.
     */
    static std::string Receiver() {
        wchar_t   title[256];
        const int len = GetWindowTextW(GetForegroundWindow(), title, 256);
        return std::filesystem::path(std::wstring(title, len > 0 ? len : 0)).u8string();
    }

private:
    /*
     * `vk` going down or up, with its scan code: some programs read that instead (games, Chrome's
     * KeyboardEvent.code).
     *
     * WARNING: the extended flag (E0 in front of the scan code) is what tells the navigation keys from the numeric
     * keypad's, which have the same scan codes. MapVirtualKey gives E0 for the Windows and media keys but not for
     * arrows, Home, End, Page Up/Down, Insert and Delete (Left: 0x4B, not 0xE04B): those are named here. Without
     * the flag, an arrow arrives as the keypad's, and with NumLock on "down" types a 2.
     */
    static INPUT Key(WORD vk, bool up) {
        const UINT scan = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        // VK_PRIOR..VK_DOWN: Page Up, Page Down, End, Home and the four arrows.
        const bool nav  = (vk >= VK_PRIOR && vk <= VK_DOWN) || vk == VK_INSERT || vk == VK_DELETE;
        INPUT      input{};
        input.type       = INPUT_KEYBOARD;
        input.ki.wVk     = vk;
        input.ki.wScan   = static_cast<WORD>(scan & 0xFF);
        input.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | ((nav || (scan & 0xFF00)) ? KEYEVENTF_EXTENDEDKEY : 0);
        return input;
    }

    static bool Send(std::vector<INPUT>& inputs) {
        return inputs.empty() ||
               SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT)) == inputs.size();
    }
};
