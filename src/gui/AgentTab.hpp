#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "imgui.h"
#include "misc/cpp/imgui_stdlib.h"
#include "agent/AgentControl.hpp"
#include "agent/AgentVoiceBridge.hpp"
#include "agent/AutonomousAgent.hpp"
#include "agent/ChatAgent.hpp"
#include "bio/EndocrineSystem.hpp"
#include "gui/AvatarPanel.hpp"
#include "gui/LifePanel.hpp"
#include "gui/UiCommon.hpp"

/*
 * AgentTab - one agent in the window, drawn in its own tab: a ChatAgent for the chat and an AutonomousAgent for
 * Run task, with their conversation, the message being typed and a worker thread. ChatWindow holds one per agent
 * and draws what is no one agent's: the tab bar, Settings, New agent and the code confirmation.
 *
 * ChatAgent::Ask() blocks until the model answers, so each prompt runs on the tab's worker thread and the
 * window keeps repainting meanwhile. Every tab has its own worker, so agents work at the same time.
 *
 * Run task sends the message to the AutonomousAgent instead, as a goal it works on alone, step by step, until
 * it calls finish (AutonomousAgent.hpp). Each step's note is kept as the step ends, and the result comes last.
 * The task agent is a second ChatAgent with its own conversation: the chat does not see the tasks, and a task
 * does not see the chat.
 *
 * Control sends the message to Agent control instead (agent/AgentControl.hpp), a third one: the goal is worked
 * on the screen, the agent looking, clicking and typing with control_model, which has vision. With the box
 * empty, the user says the goal first. The window is minimized meanwhile, and comes back when the agent asks
 * the user something (shown as a step, answered aloud) and when the run ends.
 *
 * Speak writes what the user says into the box (agent/AgentVoiceBridge.hpp), on a thread of its own, so it
 * works while the agent does; with "Send what I say" it is sent at once. The tab has one microphone, which
 * Agent control's listen uses too, so Speak waits while Agent control runs.
 *
 * WARNING: the worker never touches UI state. It posts events (tool activity, pieces of the reply as the model
 * writes them, step notes, the final reply) to an inbox, and Poll() applies them on the UI thread every frame,
 * for every tab, so a tab in the background still shows when its agent is done.
 *
 * WARNING: code that CLISecurityChecking flags waits for the user: the worker blocks in Session::Confirm until
 * ChatWindow's popup calls Answer(). Stop and closing the window answer no, or the worker would wait forever.
 *
 * Each agent has a body (bio/EndocrineSystem.hpp), shared by its chat and its tasks: both feel what happens as
 * they work and send each message in the mood the body is in. It lives as the window runs (Live, every frame),
 * its feeling is shown above the conversation and its life under a header there (gui/LifePanel.hpp), and it is
 * saved in data\life\<agent name>.txt every half minute, after each turn and when the tab closes, so the next
 * start goes on with the same life.
 *
 * WARNING: the body is the one thing both threads touch directly: it is under the session's mutex. The worker
 * feels and reads the mood there; the UI thread makes it live and draws a copy taken each frame (body_view_).
 *
 * Beside the conversation, the agent's avatar (data\avatar\<agent name>\) plays the animation of its life state
 * (gui/AvatarPanel.hpp).
 */
class AgentTab {
public:
    // The code confirmation the worker waits on, copied for ChatWindow's popup.
    struct Question {
        int                         id = 0;  // counts the tab's questions, so the popup sees a new one
        std::string                 language;
        std::string                 code;
        CLISecurityChecking::Report report;
    };

    // What the user asked for in the tab that ChatWindow carries out.
    enum class Action { None, Delete };

    /*
     * `config`: ChatAgentConfig::Load(), of the default agent or of one made in the window. `id`: unique in the
     * window, for the tab's ImGui ID.
     */
    AgentTab(ChatAgentConfig config, int id)
        : id_(id), session_(std::make_shared<Session>()), avatar_(config.AvatarFolder()) {
        Session* session = session_.get();  // the agents live inside the session, so this never dangles
        const ChatAgent::ActivityHandler on_activity = [session](const std::string& line) {
            session->Post(Event::Activity, line);
        };
        const ChatAgent::StreamHandler on_stream = [session](const std::string& piece, bool first) {
            session->Post(Event::Delta, piece, first);
        };
        const ChatAgent::ConfirmHandler on_confirm =
            [session](const std::string& language, const std::string& code, const CLISecurityChecking::Report& report) {
                return session->Confirm(language, code, report);
            };
        const ChatAgent::FeelingHandler on_feeling = [session](Feeling feeling) { session->Feel(feeling); };
        const ChatAgent::MoodSource     mood       = [session] { return session->CurrentMood(); };
        const AutonomousAgent::StepHandler on_step = [session, name = config.agent_name](int step,
                                                                                         const std::string& note) {
            Event e{Event::StepNote, note};
            e.title = name + " (step " + std::to_string(step) + ")";
            session->Post(std::move(e));
        };

        name_           = config.agent_name;
        task_max_steps_ = config.autonomous_max_steps;
        session_->voice.Use(SpeechSettings(config));
        // No worker yet, so no lock: the life it lived before, rested for the time the program was closed.
        life_file_  = config.LifeFile();
        life_found_ = session_->body.Load(life_file_);
        body_view_  = session_->body;
        // The task agent's copy has no notes: the chat agent shows them already.
        ChatAgent::Config task_config = config;
        task_config.notes.clear();
        config.notes.push_back((life_found_ ? "Life of " + name_ + " from " : "A new life for " + name_ + ", kept in ") +
                               life_file_.u8string());

        session_->agent = std::make_unique<ChatAgent>(on_activity, std::move(config));
        session_->agent->SetStreamHandler(on_stream);
        session_->agent->SetConfirmHandler(on_confirm);
        session_->agent->SetFeelingHandler(on_feeling);
        session_->agent->SetMoodSource(mood);

        // No confirmation for Agent control: it has no code tool, and its window is minimized as it works.
        session_->control = std::make_unique<AgentControl>(
            on_activity, task_config, session_->voice,
            [session](const std::string& question) { session->Post(Event::Question, question); });
        session_->control->SetOwnWindow(static_cast<HWND>(ImGui::GetMainViewport()->PlatformHandleRaw));
        session_->control->SetStreamHandler(on_stream);
        session_->control->SetFeelingHandler(on_feeling);
        session_->control->SetMoodSource(mood);
        session_->control->SetStepHandler(on_step);

        session_->task = std::make_unique<AutonomousAgent>(on_activity, std::move(task_config));
        session_->task->SetStreamHandler(on_stream);
        session_->task->SetConfirmHandler(on_confirm);
        session_->task->SetFeelingHandler(on_feeling);
        session_->task->SetMoodSource(mood);
        session_->task->SetStepHandler(on_step);
    }

    ~AgentTab() {
        SaveLife();  // as it is now: a worker still busy is let go below, and what it feels after is lost
        session_->Answer(false);  // WARNING: a worker waiting for a confirmation would otherwise wait forever
        session_->control->Cancel();  // WARNING: let go, it would go on working the screen with no window left
        session_->voice.Cancel();
        if (listener_.joinable()) {
            listener_.join();  // the microphone stops within a few hundredths of a second
        }
        if (!worker_.joinable()) {
            return;
        }
        /*
         * NOTE: a worker still waiting on the model can take minutes to return. It holds its own reference to
         * the session, so let it finish on its own; the process is exiting anyway.
         */
        if (busy_) {
            worker_.detach();
        } else {
            worker_.join();
        }
    }

    AgentTab(const AgentTab&)             = delete;
    AgentTab& operator=(const AgentTab&)  = delete;

    int                    Id()       const { return id_; }
    const std::string&     Name()     const { return name_; }
    // The name and the version, for the window's title.
    std::string            Title()    const { return session_->agent->Name(); }
    const ChatAgentConfig& Settings() const { return session_->agent->Settings(); }
    bool                   Busy()     const { return busy_; }
    // Made in the window, with a file of its own; the default agent has none.
    bool                   Made()     const { return !Settings().agent_file.empty(); }
    // Where the agent's life is saved; see ChatAgentConfig::LifeFile.
    const std::filesystem::path& LifeFile() const { return life_file_; }

    // What the agent is doing, for the window's header.
    std::string Status() const {
        if (!busy_) {
            return listening_ ? "Listening" : "Ready";
        }
        if (WaitingQuestion()) {
            return "Waiting for your answer";
        }
        const std::string seconds = std::to_string(BusySeconds()) + " s";
        if (stopping_) {
            return "Stopping... " + seconds;
        }
        return (control_ ? "Working the computer... " : task_ ? "Working on the task... " : "Thinking... ") + seconds;
    }

    /*
     * Forgets the conversation (New chat).
     *
     * WARNING: not while Busy(): the worker is using the agent.
     */
    void NewConversation() {
        messages_.clear();
        draft_.clear();
        session_->agent->NewConversation();
        focus_input_ = true;
    }

    /*
     * Gives the chat and Run task the settings the Settings window saved; see ChatAgent::ApplySettings.
     *
     * WARNING: not while Busy(): the worker is using the agents.
     */
    void ApplySettings(const ChatAgentConfig& config) {
        session_->agent->ApplySettings(config);
        session_->task->ApplySettings(config);
        session_->control->ApplySettings(config);
        session_->voice.Use(SpeechSettings(config));  // NOTE: a Speak in progress ends with the engine it has
        task_max_steps_ = config.autonomous_max_steps;
    }

    // Adds a line to the tab's activity log, e.g. that the settings were saved.
    void Note(std::string text) {
        AddActivity(std::move(text));
        scroll_to_bottom_ = true;
    }

    /*
     * Applies what the worker posted, and the agent lives on by the time since the last frame (Live).
     *
     * WARNING: call it every frame, for every tab, shown or not, or a tab in the background never shows that
     * its agent is done, and its agent does not live.
     */
    void Poll() {
        DrainInbox();
        Live();
    }

    // The id of the question the worker waits on, 0 when it waits on none.
    int WaitingQuestion() const {
        std::lock_guard<std::mutex> lock(session_->mu);
        return session_->confirm_waiting ? session_->confirm_id : 0;
    }

    Question CopyQuestion() const {
        std::lock_guard<std::mutex> lock(session_->mu);
        return {session_->confirm_id, session_->confirm_language, session_->confirm_code, session_->confirm_report};
    }

    // Answers the question the worker waits on. Does nothing when it waits on none.
    void Answer(bool allow) { session_->Answer(allow); }

    /*
     * Draws the tab's content: which agent it is, the conversation with the avatar at its right (left out when
     * the window is too small for it), and the input. Inside the tab item.
     */
    Action DrawBody() {
        const ImGuiStyle& style   = ImGui::GetStyle();
        const float       line    = ImGui::GetTextLineHeight();
        const float       input_h = line * 3.0f + style.FramePadding.y * 2.0f;
        const float       below   = input_h + ImGui::GetFrameHeight() + style.ItemSpacing.y * 2.0f;  // the input and its hint

        const Action action = DrawAbout();
        ui::DrawLife(body_view_, name_);
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float  side  = ui::AvatarPanel::Side(avail.x, avail.y - below);
        DrawHistory(-below, side > 0.0f ? -(side + style.ItemSpacing.x) : 0.0f);
        if (side > 0.0f) {
            ImGui::SameLine();
            avatar_.Draw(side, body_view_.State());
        }
        DrawInput(input_h);
        return action;
    }

private:
    using Clock = std::chrono::steady_clock;

    struct Event {
        // Heard: what Speak heard. Question: what Agent control's model asks the user, who answers aloud.
        enum Kind { Activity, Delta, Reply, StepNote, TaskEnd, Heard, Question };
        Kind        kind;
        std::string text;
        bool        first = false;  // Delta: the first piece of a call to the model; it replaces the draft
        std::string title;          // StepNote, TaskEnd: the line shown above the text; Heard: why nothing was
        bool        ok    = false;  // TaskEnd: the model called finish
    };

    enum class Turn { Chat, Task, Control };  // what Send does with the message: see Send

    // Shared between the UI thread and the worker.
    struct Session {
        std::mutex                       mu;
        std::vector<Event>               inbox;
        std::unique_ptr<ChatAgent>       agent;
        std::unique_ptr<AutonomousAgent> task;     // Run task; see RunTask
        AgentVoiceBridge                 voice;    // the microphone: Speak, and Agent control's goal and listen
        std::unique_ptr<AgentControl>    control;  // Agent control; after voice, which it holds

        void Post(Event event) {
            std::lock_guard<std::mutex> lock(mu);
            inbox.push_back(std::move(event));
        }

        void Post(Event::Kind kind, std::string text, bool first = false) {
            Post(Event{kind, std::move(text), first});
        }

        /*
         * The code confirmation the worker is waiting for. The worker fills it in and waits; the UI thread shows
         * it and answers.
         *
         * WARNING: guarded by `mu`.
         */
        std::condition_variable     confirm_cv;
        int                         confirm_id      = 0;      // counts the questions, so the UI sees a new one
        bool                        confirm_waiting = false;  // a question is waiting for its answer
        bool                        confirm_allowed = false;
        std::string                 confirm_language;
        std::string                 confirm_code;
        CLISecurityChecking::Report confirm_report;

        // Worker thread: blocks until the user answers, Stop is pressed or the window closes (both answer no).
        bool Confirm(const std::string& language, const std::string& code, const CLISecurityChecking::Report& report) {
            std::unique_lock<std::mutex> lock(mu);
            ++confirm_id;
            confirm_waiting  = true;
            confirm_allowed  = false;
            confirm_language = language;
            confirm_code     = code;
            confirm_report   = report;
            confirm_cv.wait(lock, [this] { return !confirm_waiting; });
            return confirm_allowed;
        }

        // Any thread. Does nothing when no question is waiting.
        void Answer(bool allow) {
            {
                std::lock_guard<std::mutex> lock(mu);
                if (!confirm_waiting) {
                    return;
                }
                confirm_waiting = false;
                confirm_allowed = allow;
            }
            confirm_cv.notify_all();
        }

        /*
         * The agent's body: the worker feels what happens as it works and reads the mood of each message; the
         * UI thread makes it live and copies it to draw.
         *
         * WARNING: guarded by `mu`.
         */
        EndocrineSystem body;

        // Worker thread: something happened to the agent.
        void Feel(Feeling feeling) {
            std::lock_guard<std::mutex> lock(mu);
            body.Feel(feeling);
        }

        // Worker thread: the mood the next message goes to the model in.
        Mood CurrentMood() {
            std::lock_guard<std::mutex> lock(mu);
            return body.CurrentMood();
        }
    };

    enum class Role { User, Agent, Step, Activity, Error };
    struct Message {
        Role               role;
        std::string        text;
        std::string        title;      // the line above the text, when it is not the role's usual one
        bool               ok = true;  // Agent: false draws the title as a warning (a task that ended without finish)
        ui::SelectableText view;       // draws `text` so it can be selected and copied
    };

    // WARNING: UI thread only.
    int                      id_;
    std::string              name_;
    std::shared_ptr<Session> session_;
    std::thread              worker_;
    std::vector<Message>     messages_;
    std::string              draft_;  // the reply being written, shown until the final reply arrives
    std::string              input_;
    bool                     busy_             = false;
    bool                     stopping_         = false;  // Stop pressed; waiting for the agent to return
    bool                     task_             = false;  // the turn under way is a task (Run task), not a chat reply
    bool                     control_          = false;  // it is Agent control's (task_ too)
    std::thread              listener_;                  // hears the user for Speak; see Listen
    bool                     listening_        = false;
    bool                     control_heard_    = false;  // what is heard is Agent control's goal (Control, box empty)
    bool                     send_heard_       = false;  // "Send what I say": what is heard is sent at once
    int                      task_max_steps_   = 0;      // autonomous_max_steps, for the Run task tooltip
    Clock::time_point        busy_since_;
    bool                     scroll_to_bottom_ = false;
    bool                     focus_input_      = true;
    std::filesystem::path    life_file_;                    // see ChatAgentConfig::LifeFile
    bool                     life_found_       = false;     // it was there when the tab opened
    EndocrineSystem          body_view_;                    // the body as of this frame, to draw; see Live
    Clock::time_point        lived_until_      = Clock::now();
    Clock::time_point        life_saved_at_    = Clock::now();
    bool                     save_life_        = true;      // save at the next frame: a turn ended, or a newborn
    bool                     life_save_failed_ = false;     // reported once, not every half minute
    ui::AvatarPanel          avatar_;                       // the avatar beside the conversation; see AvatarFolder

    /*
     * The longest time one frame lives. The window draws nothing while it is minimized, so the frame after
     * lives all of that time; past this, it is a clock jump, not time the agent lived.
     */
    static constexpr double               kMaxLiveSeconds = 12.0 * 3600.0;
    static constexpr std::chrono::seconds kSaveLifeEvery{30};

    ChatAgent& Agent() { return *session_->agent; }

    // The speech engine the settings name, for Speak and Agent control (speech/SpeechToText.hpp).
    static SpeechToText::Settings SpeechSettings(const ChatAgentConfig& config) {
        return {config.speech_engine, config.speech_model, config.speech_vad_model, config.speech_language};
    }

    /*
     * The time since the last frame goes by for the agent's body (EndocrineSystem::Live), and body_view_ takes
     * a copy to draw. The life is saved every kSaveLifeEvery, and at the frame after a turn ends.
     */
    void Live() {
        const Clock::time_point now     = Clock::now();
        const double            seconds = std::min(std::chrono::duration<double>(now - lived_until_).count(),
                                                   kMaxLiveSeconds);
        lived_until_ = now;
        {
            std::lock_guard<std::mutex> lock(session_->mu);
            session_->body.Live(seconds, busy_);
            body_view_ = session_->body;
        }
        if (save_life_ || now - life_saved_at_ >= kSaveLifeEvery) {
            SaveLife();
        }
    }

    // Writes the agent's life to its file, as the body is now. A failure is shown once in the activity log.
    void SaveLife() {
        EndocrineSystem body;
        {
            std::lock_guard<std::mutex> lock(session_->mu);
            body = session_->body;
        }
        save_life_     = false;
        life_saved_at_ = Clock::now();
        if (body.Save(life_file_, name_)) {
            life_save_failed_ = false;
        } else if (!life_save_failed_) {
            life_save_failed_ = true;
            Note("[Could not save the life of " + name_ + " in " + life_file_.u8string() + ": it goes on in "
                 "memory, and the program tries again every half minute]");
        }
    }

    int BusySeconds() const {
        return static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - busy_since_).count());
    }

    // Consecutive activity lines of one turn share a single collapsible block.
    void AddActivity(std::string text) {
        if (messages_.empty() || messages_.back().role != Role::Activity) {
            messages_.push_back({Role::Activity, std::move(text)});
        } else {
            messages_.back().text += "\n" + text;
        }
    }

    void DrainInbox() {
        std::vector<Event> events;
        {
            std::lock_guard<std::mutex> lock(session_->mu);
            events.swap(session_->inbox);
        }
        for (Event& e : events) {
            if (e.kind == Event::Activity) {
                AddActivity(std::move(e.text));
            } else if (e.kind == Event::Delta) {
                if (e.first) {
                    draft_ = std::move(e.text);
                } else {
                    draft_ += e.text;
                }
            } else if (e.kind == Event::StepNote) {
                // A step of the task ended: its note replaces the draft it was streamed into.
                draft_.clear();
                if (!ui::IsBlank(e.text)) {
                    messages_.push_back({Role::Step, std::move(e.text), std::move(e.title)});
                }
            } else if (e.kind == Event::Question) {
                messages_.push_back({Role::Step, std::move(e.text), name_ + " asks you: say your answer"});
            } else if (e.kind == Event::Heard) {
                Heard(ui::Trim(e.text), e.title);
            } else {
                const std::string model = control_ ? Settings().control_model : Agent().Model();
                busy_ = false;
                stopping_ = false;
                task_ = false;
                control_ = false;
                save_life_ = true;  // what the turn made it feel
                draft_.clear();
                if (e.kind == Event::TaskEnd) {
                    messages_.push_back({Role::Agent, ui::IsBlank(e.text) ? "(The task ended without a result.)"
                                                                          : std::move(e.text),
                                         std::move(e.title), e.ok});
                } else if (e.text.rfind("Error:", 0) == 0) {
                    if (e.text.find("Empty or invalid response") != std::string::npos) {
                        e.text += Agent().Name() + "Agent it's running LLM Model" """\nIs Ollama running at " + Agent().Endpoint() + ", and is the model '" +
                                  model + "' pulled (ollama pull " + model + ")?";
                    }
                    messages_.push_back({Role::Error, std::move(e.text)});
                } else {
                    messages_.push_back({Role::Agent, e.text.empty() ? "(The model returned an empty reply.)"
                                                                     : std::move(e.text)});
                }
            }
            scroll_to_bottom_ = true;
        }
    }

    // Sends the input as a chat message, as the goal of a task (Run task) or as Agent control's goal.
    void Send(Turn turn) {
        static const char* const kTitles[] = {"", "You (task)", "You (agent control)"};
        std::string prompt = ui::Trim(input_);
        input_.clear();
        messages_.push_back({Role::User, prompt, kTitles[static_cast<int>(turn)]});
        scroll_to_bottom_ = true;
        busy_ = true;
        task_ = turn != Turn::Chat;
        control_ = turn == Turn::Control;
        busy_since_ = Clock::now();

        if (worker_.joinable()) {
            worker_.join();  // the previous turn already posted its reply
        }
        if (task_) {
            worker_ = std::thread([session = session_, goal = std::move(prompt), control = control_] {
                RunTask(*session, goal, control);
            });
            return;
        }
        worker_ = std::thread([session = session_, prompt = std::move(prompt)] {
            std::string reply;
            try {
                reply = session->agent->Ask(prompt);
            } catch (const std::exception& e) {
                reply = std::string("Error: ") + e.what();
            } catch (...) {
                reply = "Error: the agent failed with an unknown exception.";
            }
            session->Post(Event::Reply, std::move(reply));
        });
    }

    /*
     * Worker thread: works on `goal` with the task agent, or with `control` Agent control, then posts the
     * result. A run that failed because the model did not reply is posted as a chat reply's error is, with the
     * same hint about Ollama.
     */
    static void RunTask(Session& session, const std::string& goal, bool control) {
        AutonomousAgent::Result result;
        try {
            result = control ? session.control->Run(goal) : session.task->Run(goal);
        } catch (const std::exception& e) {
            session.Post(Event::Reply, std::string("Error: ") + e.what());
            return;
        } catch (...) {
            session.Post(Event::Reply, "Error: the task failed with an unknown exception.");
            return;
        }
        if (result.outcome == AutonomousAgent::Outcome::Failed) {
            session.Post(Event::Reply, std::move(result.summary));  // the harness's "Error: ..."
            return;
        }
        Event e{Event::TaskEnd, std::move(result.summary)};
        e.title = std::string(control ? "Agent control: " : "Task: ") + AutonomousAgent::Describe(result.outcome) +
                  " after " + std::to_string(result.steps) + " step(s)";
        e.ok    = result.outcome == AutonomousAgent::Outcome::Finished;
        session.Post(std::move(e));
    }

    // Stops the reply or the task in progress. The agent returns what was written so far, which arrives as the reply.
    void Stop() {
        if (!busy_ || stopping_) {
            return;
        }
        if (control_) {
            session_->control->Cancel();
        } else if (task_) {
            session_->task->Cancel();
        } else {
            Agent().Cancel();
        }
        session_->Answer(false);
        stopping_ = true;
    }

    /*
     * Listens to the user on the listener thread (AgentVoiceBridge::Hear): what they said comes back as a Heard
     * event, for Heard.
     */
    void Listen() {
        if (listener_.joinable()) {
            listener_.join();  // the last one posted already
        }
        listening_ = true;
        listener_  = std::thread([session = session_] {
            Event e{Event::Heard, session->voice.Hear()};
            e.title = session->voice.Error();
            session->Post(std::move(e));
        });
    }

    /*
     * What the user said (`said`) goes in the box; sent at once when it is Agent control's goal or "Send what I
     * say" is on, unless the agent is busy. `error`: why nothing was heard, shown as an error.
     *
     * NOTE: the box is not being typed in, so ImGui takes the new text: Speak took the focus from it.
     */
    void Heard(const std::string& said, const std::string& error) {
        listening_ = false;
        if (!error.empty()) {
            messages_.push_back({Role::Error, "Speak: " + error});
        }
        if (!said.empty()) {
            input_       = ui::IsBlank(input_) ? said : input_ + " " + said;
            focus_input_ = true;
            if (!busy_ && (control_heard_ || send_heard_)) {
                Send(control_heard_ ? Turn::Control : Turn::Chat);
            }
        }
        control_heard_ = false;
    }

    /*
     * The line above the conversation: the agent's model and where it comes from, with its instructions on
     * hover, and its feeling. An agent made in the window also has Delete agent there.
     */
    Action DrawAbout() {
        const ChatAgentConfig& config = Settings();
        const std::string      from   = Made() ? ui::ShortPath(config.agent_file)
                                               : std::string("the default agent, config\\settings.txt");
        ImGui::TextDisabled("Model: %s  |  %s", config.model.c_str(), from.c_str());
        if (Made() && ImGui::IsItemHovered()) {
            ImGui::BeginTooltip();
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 35.0f);
            ImGui::TextUnformatted("Instructions:");
            const std::string own = ui::Trim(config.instructions);
            ImGui::TextUnformatted(own.empty() ? "(none)" : own.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
        ui::DrawFeeling(body_view_);
        if (!Made()) {
            return Action::None;
        }

        Action action = Action::None;
        ImGui::SameLine();
        ImGui::BeginDisabled(busy_);
        if (ImGui::SmallButton("Delete agent")) {
            action = Action::Delete;
        }
        ImGui::EndDisabled();
        if (busy_ && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Wait for the agent to finish first.");
        }
        return action;
    }

    // `width` and `height` as ImGui takes a child's size: 0 is all there is, below 0 all but that much.
    void DrawHistory(float height, float width = 0.0f) {
        ImGui::BeginChild("##history", ImVec2(width, height), ImGuiChildFlags_Borders);

        if (messages_.empty() && !busy_) {
            ui::Dim("Ask anything. " + name_ + " can search your knowledge base and the internet, and run code on "
                    "this machine. Run task gives it a goal to work on alone, step by step, until it is done. "
                    "Control has it work this computer's screen for you, clicking and typing. Speak writes what "
                    "you say.");
        }

        for (size_t i = 0; i < messages_.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            DrawMessage(messages_[i]);
            ImGui::PopID();
        }

        if (busy_ && !draft_.empty()) {
            ImGui::TextColored(ui::kAgentColor, "%s", name_.c_str());
            ui::Wrapped(draft_);
            ImGui::TextColored(ui::kBusyColor, "%s is writing... %d s", name_.c_str(), BusySeconds());
        } else if (busy_) {
            ImGui::TextColored(ui::kBusyColor,
                               control_ ? "%s is working the computer... %d s"
                               : task_  ? "%s is working on the task... %d s"
                                        : "%s is thinking... %d s",
                               name_.c_str(), BusySeconds());
        }

        if (scroll_to_bottom_) {
            ImGui::SetScrollHereY(1.0f);
            scroll_to_bottom_ = false;
        }
        ImGui::EndChild();
    }

    // The text of every message can be selected with the mouse and copied with Ctrl+C (ui::SelectableText).
    void DrawMessage(Message& m) {
        switch (m.role) {
        case Role::User:
            ImGui::TextColored(ui::kUserColor, "%s", m.title.empty() ? "You" : m.title.c_str());
            m.view.Draw(m.text);
            break;
        case Role::Agent:
            ImGui::TextColored(m.ok ? ui::kAgentColor : ui::kBusyColor, "%s",
                               m.title.empty() ? name_.c_str() : m.title.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy")) {
                ImGui::SetClipboardText(m.text.c_str());
            }
            m.view.Draw(m.text);
            break;
        case Role::Step:
            ImGui::TextColored(ui::kAgentColor, "%s", m.title.c_str());
            m.view.Draw(m.text);
            break;
        case Role::Activity:
            if (ImGui::TreeNodeEx("Tool activity", ImGuiTreeNodeFlags_DefaultOpen)) {
                const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
                m.view.Draw(m.text, &dim);
                ImGui::TreePop();
            }
            break;
        case Role::Error:
            ImGui::TextColored(ui::kErrorColor, "Error");
            m.view.Draw(m.text, &ui::kErrorColor);
            break;
        }
        ImGui::Spacing();
    }

    /*
     * The box, and two columns of buttons sharing its height: Send over Run task (Stop while the agent works),
     * and Control over Speak. Under them "Send what I say" and a hint.
     */
    void DrawInput(float height) {
        const ImGuiStyle& style = ImGui::GetStyle();
        // Wide enough for the longest label the buttons show.
        float button_w = 0.0f;
        for (const char* label : {"Stopping", "Run task", "Control", "Speak now", "Hearing...", "Writing..."}) {
            button_w = std::max(button_w, ImGui::CalcTextSize(label).x);
        }
        button_w += style.FramePadding.x * 4.0f;
        const ImVec2 half(button_w, (height - style.ItemSpacing.y) * 0.5f);

        // Enter sends; Ctrl+Enter inserts a new line. Typing stays possible while the agent works.
        const ImGuiInputTextFlags flags =
            ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine;
        bool submit = ImGui::InputTextMultiline("##prompt", &input_,
                                                ImVec2(-(button_w + style.ItemSpacing.x) * 2.0f, height), flags);
        // Enter takes the focus away from the box; give it back so the next message can be typed at once.
        if (submit || focus_input_) {
            ImGui::SetKeyboardFocusHere(-1);
            focus_input_ = false;
        }

        const bool can_send = !busy_ && !ui::IsBlank(input_);
        bool run_task = false;
        ImGui::SameLine();
        ImGui::BeginGroup();
        if (busy_) {
            // While the agent works, the button stops it.
            ImGui::BeginDisabled(stopping_);
            // NOTE: no Esc shortcut: in the focused input box, Esc reverts what is being typed.
            if (ImGui::Button(stopping_ ? "Stopping" : "Stop", ImVec2(button_w, height))) {
                Stop();
            }
            ImGui::EndDisabled();
        } else {
            ImGui::BeginDisabled(!can_send);
            if (ImGui::Button("Send", half)) {
                submit = true;
                focus_input_ = true;
            }
            if (ImGui::Button("Run task", half)) {
                run_task = true;
                focus_input_ = true;
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                ImGui::SetTooltip("The agent works on this message as a goal, alone, step by step with its tools,\n"
                                  "until it calls finish (at most %d steps). Code that changes this computer still\n"
                                  "asks you first. The chat does not see the task or its result.",
                                  task_max_steps_);
            }
        }
        ImGui::EndGroup();

        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::BeginDisabled(busy_ || listening_);
        if (ImGui::Button("Control", half)) {
            if (ui::IsBlank(input_)) {
                control_heard_ = true;  // the goal is said
                Listen();
            } else {
                Send(Turn::Control);
            }
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("Agent control: the agent works this computer for you on the goal in the box, on the\n"
                              "screen: it looks, clicks and types, step by step, until it is done (at most %d steps).\n"
                              "With the box empty, say the goal. This window gets out of the way meanwhile, and\n"
                              "comes back when the agent asks you something or ends. Move the mouse or press a key\n"
                              "to take the computer back. Model: %s, which needs vision.",
                              task_max_steps_, Settings().control_model.c_str());
        }
        DrawSpeak(half);
        ImGui::EndGroup();

        ImGui::Checkbox("Send what I say", &send_heard_);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Speak sends the message as soon as you stop talking, without Enter or a click.");
        }
        ImGui::SameLine();
        const SpeechToText::Stage stage = session_->voice.Now();
        ImGui::TextDisabled("%s", stage == SpeechToText::Listening ? "Listening: speak now."
                                  : stage == SpeechToText::Working ? "Writing what you said..."
                                  : stage != SpeechToText::Idle    ? "Listening..."
                                  : stopping_ ? "Stopping: a running tool finishes first (at most a few seconds)."
                                  : control_  ? "The agent is working the computer. Move the mouse or press a key "
                                                "to take it back."
                                  : task_     ? "The agent is working on the task alone. Stop ends it; you can type "
                                                "your next message, or use the other agents, meanwhile."
                                  : busy_     ? "The agent is working. Stop interrupts it; you can type your next "
                                                "message, or use the other agents, meanwhile."
                                              : "Enter to send  |  Ctrl+Enter for a new line  |  Run task: the "
                                                "agent works on it alone until it is done");

        if ((submit || run_task) && can_send) {
            Send(run_task ? Turn::Task : Turn::Chat);
        }
    }

    /*
     * Speak: what the user says goes in the box (Listen). While the microphone is on, for Speak or for Agent
     * control's listen, the button says what it does, lit when it is time to speak; clicking it then stops
     * Speak.
     */
    void DrawSpeak(const ImVec2& size) {
        static const char* const kStages[] = {"Wait...", "Speak now", "Hearing...", "Writing..."};
        const SpeechToText::Stage stage = session_->voice.Now();
        const bool        on    = listening_ || stage != SpeechToText::Idle;
        const std::string label = std::string(on ? kStages[stage] : "Speak") + "###speak";
        const bool        lit   = stage == SpeechToText::Listening;
        if (lit) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.15f, 0.55f, 0.25f, 1.0f));
        }
        ImGui::BeginDisabled(control_);  // Agent control's listen has the microphone
        if (ImGui::Button(label.c_str(), size)) {
            if (listening_) {
                session_->voice.Cancel();
            } else {
                Listen();
            }
        }
        ImGui::EndDisabled();
        if (lit) {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", listening_ ? "Click to stop listening."
                                    : control_ ? "Agent control is using the microphone."
                                    : Settings().speech_engine == "windows"
                                        ? "Say your message: it is written in the box. Windows' dictation,\n"
                                          "which needs Online speech recognition on (Settings > Privacy &\n"
                                          "security > Speech): what you say goes to Microsoft."
                                        : "Say your message: it is written in the box once you stop. whisper\n"
                                          "makes out the words on this computer: nothing you say leaves it.");
        }
    }
};
