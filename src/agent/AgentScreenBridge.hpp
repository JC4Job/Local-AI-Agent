#pragma once
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "agent/AgentHarness.hpp"
#include "agent/AgentToolDescriptions.hpp"
#include "img/Img.hpp"
#include "sys/SysClickHandler.hpp"
#include "sys/SysKeyboardHandler.hpp"
#include "sys/SysScreenCapturer.hpp"

/*
 * AgentScreenBridge - the model's eyes and hands on the computer. Through seven tools it sees the screen as a
 * picture (ScreenCapturer, Img_EncodePNG), moves, clicks, drags and scrolls on it (CursorCoordinator,
 * ClickHandler), and types and presses keys (KeyboardHandler):
 *
 *   AgentScreenBridge screen;      // monitor 0
 *   screen.RegisterTools(agent);   // a ChatAgent or an AgentHarness, before its first Ask()
 *
 * The model looks first (screenshot), then gives positions as 0..1000 across that picture, which
 * CursorCoordinator maps onto the monitor's pixels. Every action answers with the screen after it, so one round
 * of tool calls is a step and a look: max_tool_rounds bounds the steps of one message.
 *
 * NOTE: the model needs vision and tools (qwen2.5vl, qwen3-vl, mistral-small3.1...). A text-only one (llama3.2)
 * gets the pictures and cannot see them.
 *
 * WARNING: the model acts on the user's real screen with the user's rights, and the keyboard reaches what
 * execute_code's checks guard (CLISecurityChecking): Win+R or a terminal runs any command typed. Register the
 * tools only when the user asked the agent to work the computer. Two guards: no action before a screenshot (its
 * positions would be guesses), and none when the user used the mouse or keyboard since the last tool (they are
 * using the computer, and the keys would go to their window).
 *
 * Needs d3d11, dxgi, windowscodecs and ole32 at link time.
 */
class AgentScreenBridge {
public:
    using ToolResult = AgentHarness::ToolResult;

    // `max_side`: the longest side of the pictures sent, in pixels (see Img_EncodePNG).
    explicit AgentScreenBridge(uint32_t monitor = 0, uint32_t max_side = 1280)
        : capturer_(monitor), cursor_(RECT{}), mouse_(cursor_), max_side_(max_side) {}

    AgentScreenBridge(const AgentScreenBridge&)            = delete;
    AgentScreenBridge& operator=(const AgentScreenBridge&) = delete;

    /*
     * Registers screenshot, move_mouse, click, drag, scroll, type_text and press_keys on `agent`: anything with
     * AgentHarness's RegisterTool, as ChatAgent.
     *
     * WARNING: the tools keep `this`: the bridge must outlive the agent's last Ask().
     */
    template <class Agent>
    void RegisterTools(Agent& agent) {
        const auto add = [this, &agent](const char* name, const char* description, json properties, json required,
                                        ToolResult (AgentScreenBridge::*action)(const json&)) {
            json parameters = {{"type", "object"}, {"properties", std::move(properties)}, {"required", std::move(required)}};
            agent.RegisterTool(name, description, std::move(parameters), [this, action](const json& args) {
                const DpiAware aware;
                return (this->*action)(args);
            });
        };
        const json x = {{"type", "integer"}, {"description", "0 (left edge) to 1000 (right edge) on the last screenshot."}};
        const json y = {{"type", "integer"}, {"description", "0 (top edge) to 1000 (bottom edge) on the last screenshot."}};

        add("screenshot", AgentToolDescriptions::AgScreenshot, json::object(), json::array(),
            &AgentScreenBridge::Screenshot);
        add("move_mouse", AgentToolDescriptions::AgMoveMouse, {{"x", x}, {"y", y}}, json::array({"x", "y"}),
            &AgentScreenBridge::MoveMouse);
        add("click", AgentToolDescriptions::AgClick,
            {{"x", x}, {"y", y},
             {"button", {{"type", "string"}, {"enum", json::array({"left", "right", "middle"})}}},
             {"clicks", {{"type", "integer"}, {"description", "1 (the default), 2 or 3."}}}},
            json::array({"x", "y"}), &AgentScreenBridge::Click);
        add("drag", AgentToolDescriptions::AgDrag, {{"x", x}, {"y", y}, {"to_x", x}, {"to_y", y}},
            json::array({"x", "y", "to_x", "to_y"}), &AgentScreenBridge::Drag);
        add("scroll", AgentToolDescriptions::AgScroll,
            {{"x", x}, {"y", y},
             {"direction", {{"type", "string"}, {"enum", json::array({"up", "down"})}}},
             {"amount", {{"type", "integer"}, {"description", "Wheel notches, 3 by default."}}}},
            json::array({"x", "y", "direction"}), &AgentScreenBridge::Scroll);
        add("type_text", AgentToolDescriptions::AgTypeText,
            {{"text", {{"type", "string"}, {"description", "The text, as it should appear."}}}},
            json::array({"text"}), &AgentScreenBridge::TypeText);
        add("press_keys", AgentToolDescriptions::AgPressKeys,
            {{"keys", {{"type", "string"}, {"description", "Key names joined by +, such as ctrl+s or enter."}}},
             {"count", {{"type", "integer"}, {"description", "How many times, 1 by default."}}}},
            json::array({"keys"}), &AgentScreenBridge::PressKeys);
    }

    /*
     * The last tool was refused because the user used the mouse or the keyboard (Ready): they took the
     * computer back. AgentControl ends its run on it. False again after the next screenshot.
     */
    bool UserActed() const { return user_acted_; }

private:
    /*
     * After an action, the wait before the picture, for the screen to answer it: a menu opening, a button
     * lighting up. Slower answers (a program starting) the model sees with another screenshot.
     */
    static constexpr DWORD kSettleMs = 500;

    ScreenCapturer    capturer_;
    CursorCoordinator cursor_;
    ClickHandler      mouse_;           // after cursor_, which it holds
    FrameData         frame_;           // the last picture, its buffer reused; width 0 until the model first looks
    DWORD             last_input_ = 0;  // Windows' last input time when the last tool ended (see Ready)
    bool              user_acted_ = false;  // see UserActed
    uint32_t          max_side_;

    /*
     * Per-monitor DPI awareness for this thread while it lives, whatever the process has (the console front end
     * has none). Otherwise, on a scaled display, Windows scales the monitor's rect (DXGI gave 1536x864 for a
     * 1920x1080 picture at 125%) and the clicks land off target.
     *
     * NOTE: looked up at run time: MinGW declares SetThreadDpiAwarenessContext only when building for Windows 10
     * (WINVER 0x0605), and the build targets 8.1. Before Windows 10 1607 it changes nothing.
     */
    struct DpiAware {
        using Set = HANDLE(WINAPI*)(HANDLE);
        const Set    set    = reinterpret_cast<Set>(reinterpret_cast<void (*)()>(
                                  GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext")));
        // -4: DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        const HANDLE before = set ? set(reinterpret_cast<HANDLE>(static_cast<intptr_t>(-4))) : nullptr;
        ~DpiAware() {
            if (before) {
                set(before);
            }
        }
    };

    ToolResult Screenshot(const json&) { return Look(""); }

    ToolResult MoveMouse(const json& args) {
        POINT at;
        const std::string refused = Check(args, "x", "y", at);
        return refused.empty() ? Act(cursor_.MoveSmooth(at), "Moved the pointer.") : refused;
    }

    ToolResult Click(const json& args) {
        static const char* const kButtons[] = {"left", "right", "middle"};
        POINT at;
        const std::string refused = Check(args, "x", "y", at);
        if (!refused.empty()) {
            return refused;
        }
        const std::string asked  = Text(args, "button");
        const auto        button = asked == "right" ? ClickHandler::Right : asked == "middle" ? ClickHandler::Middle
                                                                                              : ClickHandler::Left;
        const int clicks = std::clamp(Number(args, "clicks", 1), 1, 3);
        return Act(mouse_.Click(at, button, clicks, /*smooth=*/true),
                   std::string("Clicked the ") + kButtons[button] + " button" +
                       (clicks > 1 ? " " + std::to_string(clicks) + " times." : "."));
    }

    ToolResult Drag(const json& args) {
        POINT from, to;
        std::string refused = Check(args, "x", "y", from);
        if (refused.empty()) {
            refused = Check(args, "to_x", "to_y", to);
        }
        return refused.empty() ? Act(mouse_.Drag(from, to), "Dragged.") : refused;
    }

    ToolResult Scroll(const json& args) {
        POINT at;
        const std::string refused = Check(args, "x", "y", at);
        if (!refused.empty()) {
            return refused;
        }
        // abs: "down" with amount -3 means down too
        const int  notches = std::clamp(std::abs(Number(args, "amount", 3)), 1, 25);
        const bool up      = Text(args, "direction") == "up";
        return Act(mouse_.Scroll(at, up ? notches : -notches),
                   std::string("Scrolled ") + (up ? "up " : "down ") + std::to_string(notches) + " notches.");
    }

    // The result names the window the keys went to: a click that missed the field shows there.
    ToolResult TypeText(const json& args) {
        const auto text = args.find("text");
        if (text == args.end() || !text->is_string() || text->get_ref<const std::string&>().empty()) {
            return "Not done: text is needed: the characters to type.";
        }
        const std::string refused = Ready();
        if (!refused.empty()) {
            return refused;
        }
        const std::string into = KeyboardHandler::Receiver();
        return Act(KeyboardHandler::Type(text->get<std::string>()), "Typed it into \"" + into + "\".");
    }

    ToolResult PressKeys(const json& args) {
        const auto keys = args.find("keys");
        std::vector<WORD> held;
        WORD              key;
        if (keys == args.end() || !keys->is_string() || !KeyboardHandler::Parse(keys->get<std::string>(), held, key)) {
            return "Not done: keys must be key names joined by +, such as enter, tab, esc, backspace, delete, up, "
                   "down, pagedown, home, end, f5, ctrl+c, alt+tab, shift+tab, win, or one character.";
        }
        const std::string refused = Ready();
        if (!refused.empty()) {
            return refused;
        }
        const std::string into  = KeyboardHandler::Receiver();
        const int         count = std::clamp(Number(args, "count", 1), 1, 100);
        return Act(KeyboardHandler::Press(keys->get<std::string>(), count),
                   "Pressed " + keys->get<std::string>() + (count > 1 ? " " + std::to_string(count) + " times" : "") +
                       " in \"" + into + "\".");
    }

    /*
     * Why no action can go ahead now, empty when one can.
     *
     * NOTE: the tools' own input is over before a tool ends (kSettleMs), so input after it came from the user.
     * Windows' last input time catches their clicks and keys too, where the pointer's position caught only moves.
     */
    std::string Ready() {
        if (frame_.width == 0) {
            return "Not done: call screenshot first, to see the screen you act on.";
        }
        if (LastInput() != last_input_) {
            last_input_ = LastInput();
            user_acted_ = true;
            return "Not done: the user used the mouse or the keyboard since your last tool, so they are using the "
                   "computer. Call screenshot, then try again.";
        }
        return {};
    }

    /*
     * Ready, and then `pixel`: where the model's position (`kx`, `ky` in its arguments) is on the monitor. Why the
     * action cannot go ahead, empty when it can.
     */
    std::string Check(const json& args, const char* kx, const char* ky, POINT& pixel) {
        const int x = Number(args, kx, -1);
        const int y = Number(args, ky, -1);
        if (x < 0 || x > 1000 || y < 0 || y > 1000) {
            return std::string("Not done: ") + kx + " and " + ky + " must be whole numbers from 0 to 1000 on the last "
                   "screenshot: 0, 0 is its top left corner and 1000, 1000 its bottom right.";
        }
        pixel = cursor_.NormalizedToPixel(x, y);
        return Ready();
    }

    // The screen after an action that `worked`, with `done` in front; or why it did not work.
    ToolResult Act(bool worked, const std::string& done) {
        if (!worked) {
            last_input_ = LastInput();  // part of it may have gone through
            return "Not done: Windows refused the input. The screen is locked, or a UAC prompt shows.";
        }
        Sleep(kSettleMs);
        return Look(done + " ");
    }

    /*
     * `done`, then the screen now: the picture, and where the pointer is, as the picture does not show it. Ends
     * every tool that ran: takes note of Windows' last input time, for Ready.
     */
    ToolResult Look(const std::string& done) {
        const bool seen = capturer_.Grab(frame_);
        last_input_ = LastInput();
        user_acted_ = false;
        if (!seen) {
            return done + "No picture of the screen: Windows refuses it now (it is locked, or a UAC prompt shows). "
                          "Call screenshot again in a moment.";
        }
        cursor_.SetMonitorRect(capturer_.MonitorRect());
        const std::vector<uint8_t> png = Img_EncodePNG(frame_, max_side_);
        if (png.empty()) {
            return done + "The picture of the screen could not be made.";
        }
        const POINT at = cursor_.PixelToNormalized(cursor_.Position());
        ToolResult result(done + "The picture is the screen now (x 0 to 1000 left to right, y 0 to 1000 top to "
                          "bottom). " + (at.x >= 0 && at.x <= 1000 && at.y >= 0 && at.y <= 1000
                                             ? "The mouse pointer is at x " + std::to_string(at.x) + ", y " +
                                                   std::to_string(at.y) + "."
                                             : std::string("The mouse pointer is on another monitor.")));
        result.images.push_back(Img_Base64(png));
        return result;
    }

    // When Windows last got input, from the user or from a program (SendInput counts; SetCursorPos does not).
    static DWORD LastInput() {
        LASTINPUTINFO info{sizeof(info), 0};
        GetLastInputInfo(&info);
        return info.dwTime;
    }

    // The whole number `key` of the model's arguments; `fallback` when there is none. Small models quote numbers ("500").
    static int Number(const json& args, const char* key, int fallback) {
        const auto it = args.find(key);
        if (it != args.end() && it->is_number()) {
            return static_cast<int>(std::lround(std::clamp(it->get<double>(), -1e6, 1e6)));
        }
        if (it != args.end() && it->is_string()) {
            const std::string& s   = it->get_ref<const std::string&>();
            char*              end = nullptr;
            const double       n   = std::strtod(s.c_str(), &end);
            if (end != s.c_str() && *end == '\0') {
                return static_cast<int>(std::lround(std::clamp(n, -1e6, 1e6)));
            }
        }
        return fallback;
    }

    // The text `key` of the model's arguments, in lower case ("Right" is right); empty when there is none.
    static std::string Text(const json& args, const char* key) {
        const auto  it = args.find(key);
        std::string s  = it != args.end() && it->is_string() ? it->get<std::string>() : std::string();
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }
};
