#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <string>
#include <utility>

#include "agent/AgentScreenBridge.hpp"
#include "agent/AgentVoiceBridge.hpp"
#include "agent/AutonomousAgent.hpp"
#include "sys/SysHotKey.hpp"

/*
 * AgentControl - the agent works the computer for the user, on a goal: it looks at the screen, clicks, types and
 * looks again, step by step, until the goal is done. Run task's loop (AutonomousAgent) with the screen's tools
 * (AgentScreenBridge) and the user's voice (AgentVoiceBridge): the goal can be said, and the model can ask the
 * user something and hear the answer (listen). For a user who cannot work the mouse and keyboard, or finds it
 * hard.
 *
 *   AgentVoiceBridge voice;
 *   AgentControl     control(on_activity, ChatAgentConfig::Load(), voice, show);
 *   control.SetOwnWindow(hwnd);                            // the front end's window, kept out of the way
 *   AutonomousAgent::Result result = control.Run(goal);    // on a worker thread; the goal typed, or voice.Hear()
 *
 * The model is control_model, which needs vision and tools. Its system prompt is control_prompt alone, and the
 * file, code and search tools are left out, so a small model works the screen only. The steps are Run task's
 * (autonomous_max_steps, each up to max_tool_rounds), and each action done goes in the steps' list of what is
 * done (ChatAgent::LogAction), which the next step's message repeats.
 *
 * The front end's own window is minimized while the agent works, so the model neither sees it nor clicks it,
 * and comes back when the model asks the user something (listen) and when the run ends.
 *
 * WARNING: the user takes the computer back with Pause/Break (AgentScreenBridge::kTakeBackKey), held for the
 * run (HotKey): the run ends at once, Stopped, as Cancel() ends it. The mouse and the other keys do not: Windows
 * cannot tell the user's from the agent's own. No run starts while another program has the key.
 *
 * WARNING: the agent acts with the user's rights (see AgentScreenBridge): start a run only when the user asked.
 */
class AgentControl {
public:
    using Result = AutonomousAgent::Result;

    /*
     * `config`: ChatAgentConfig::Load(). `voice`: the user's microphone, shared with the front end's own use of
     * it (one Hear at a time). `show`: puts a question the model asks in front of the user (see
     * AgentVoiceBridge::RegisterTools).
     *
     * WARNING: `voice` must outlive this.
     */
    AgentControl(ChatAgent::ActivityHandler on_activity, ChatAgentConfig config, AgentVoiceBridge& voice,
                 AgentVoiceBridge::Show show)
        : voice_(voice), task_(std::move(on_activity), ForControl(std::move(config))) {
        task_.Chat().HideTools({"write_file", "delete_file", "execute_code", "search_knowledge_base",
                                "search_internet"});
        Tools tools{*this};
        screen_.RegisterTools(tools);
        voice_.RegisterTools(tools, std::move(show));
    }

    // WARNING: not copyable: the tools capture `this`.
    AgentControl(const AgentControl&)            = delete;
    AgentControl& operator=(const AgentControl&) = delete;

    // The front end's window, minimized while the agent works; none by default.
    void SetOwnWindow(HWND window) { window_ = window; }

    // As AutonomousAgent's. WARNING: not while Run() is running.
    void SetStreamHandler(AutonomousAgent::StreamHandler handler) { task_.SetStreamHandler(std::move(handler)); }
    void SetStepHandler(AutonomousAgent::StepHandler handler) { task_.SetStepHandler(std::move(handler)); }
    void SetFeelingHandler(ChatAgent::FeelingHandler handler) { task_.SetFeelingHandler(std::move(handler)); }
    void SetMoodSource(ChatAgent::MoodSource source) { task_.SetMoodSource(std::move(source)); }

    // The settings the Settings window saved: control_model, the steps and the sizes. Not while Run() runs.
    void ApplySettings(ChatAgentConfig config) { task_.ApplySettings(ForControl(std::move(config))); }

    /*
     * Works the computer on `goal` until the model calls finish, a stopping rule of Run task ends it, Cancel()
     * comes or the user takes over. The front end's window is out of the way meanwhile.
     *
     * WARNING: blocks for the whole run: call it off the UI thread.
     */
    Result Run(const std::string& goal) {
        taken_over_ = false;
        Result result;
        {
            // Only around the work: a press after it would mark a finished run as taken over
            const HotKey back(AgentScreenBridge::kTakeBackKey, [this] {
                taken_over_ = true;
                Cancel();
            });
            if (!back.Held()) {
                result.summary = "Error: Agent control did not start. Another program, or Agent control in another "
                                 "tab, holds the Pause/Break key, the key that takes the computer back.";
                return result;  // Failed, which the front end shows as an error
            }
            Hide();
            result = task_.Run(goal);
        }
        Show();
        if (taken_over_) {
            result.summary = "You pressed Pause/Break, so the agent let go of the computer." +
                             (result.summary.empty() ? std::string() : "\n\n" + result.summary);
        }
        return result;
    }

    // Stops a Run() in progress, and its listening. Safe from any thread.
    void Cancel() {
        voice_.Cancel();
        task_.Cancel();
    }

private:
    static constexpr DWORD  kAnimationMs  = 400;  // Windows' minimize animation, which the next picture must not catch
    static constexpr size_t kLogArgsBytes = 120;  // the arguments as TaskLog shows them: type_text's can be long

    // Registers the bridges' tools on the task's agent, each call going through Call.
    struct Tools {
        AgentControl& control;
        void RegisterTool(const std::string& name, const std::string& description, json parameters,
                          AgentHarness::ToolHandler handler, bool ends_prompt = false) {
            AgentControl& c = control;
            c.task_.Chat().RegisterTool(
                name, description, std::move(parameters),
                [&c, name, handler = std::move(handler)](const json& args) { return c.Call(name, handler, args); },
                ends_prompt);
        }
    };

    AgentScreenBridge screen_;
    AgentVoiceBridge& voice_;
    AutonomousAgent   task_;                // after screen_, whose tools it holds
    HWND              window_     = nullptr;
    std::atomic<bool> taken_over_{false};  // the user pressed kTakeBackKey in this run, on HotKey's thread

    /*
     * One call of a screen or voice tool: the window back while listen asks the user, and what the call did put
     * in TaskLog, so the next steps do not do it again. None after the user took the computer back.
     */
    AgentHarness::ToolResult Call(const std::string& name, const AgentHarness::ToolHandler& tool, const json& args) {
        if (taken_over_) {
            // again: a press before the run's first step is forgotten when the run starts (AutonomousAgent::Work)
            task_.Cancel();
            return "Not done: the user took the computer back.";
        }
        const bool asks = name == "listen";
        if (asks) {
            Show();
        }
        AgentHarness::ToolResult result = tool(args);
        if (asks) {
            Hide();
        }
        if (name != "screenshot" && result.text.rfind("Not done", 0) != 0) {
            // listen's whole answer; a screen tool's first sentence ("Clicked the left button."), not the picture's
            const size_t end = asks ? std::string::npos : result.text.find(". ");
            task_.Chat().LogAction(name + " " + Clip(args.dump(), kLogArgsBytes) + ": " +
                                   Clip(result.text.substr(0, end == std::string::npos ? end : end + 1), 300));
        }
        return result;
    }

    /*
     * The front end's window out of the way, minimized, so no picture shows it and no click lands on it; and
     * back, above the other windows.
     *
     * NOTE: ShowWindowAsync, as the window's own thread draws it. SetWindowPos waits for that thread, which never
     * waits for this one.
     */
    void Hide() const {
        if (window_ && !IsIconic(window_)) {
            ShowWindowAsync(window_, SW_MINIMIZE);
            Sleep(kAnimationMs);
        }
    }

    void Show() const {
        if (window_ && IsIconic(window_)) {
            ShowWindowAsync(window_, SW_RESTORE);
            Sleep(kAnimationMs);
            // Topmost and back: above the window the agent left in front, without stealing it the keyboard
            SetWindowPos(window_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            SetWindowPos(window_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }

    // At most `bytes` of `text`, not cutting a UTF-8 character, "..." when cut.
    static std::string Clip(const std::string& text, size_t bytes) {
        if (text.size() <= bytes) {
            return text;
        }
        while (bytes > 0 && (static_cast<unsigned char>(text[bytes]) & 0xC0) == 0x80) {
            --bytes;
        }
        return text.substr(0, bytes) + "...";
    }

    static ChatAgentConfig ForControl(ChatAgentConfig config) {
        config.model            = config.control_model;
        config.system_prompt    = config.control_prompt;
        config.autonomous_prompt.clear();   // AutonomousAgent adds it to the system prompt: the control prompt says it all
        config.use_model_crutch = false;    // the word lists steer the files and searches, which are left out
        config.notes.clear();               // the chat's activity log shows them already
        return config;
    }
};
