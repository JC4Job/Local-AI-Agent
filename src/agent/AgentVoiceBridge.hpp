#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include "agent/AgentHarness.hpp"
#include "agent/AgentToolDescriptions.hpp"
#include "speech/SpeechToText.hpp"

/*
 * AgentVoiceBridge - the user's voice to the model, for those who cannot use the keyboard or find it hard: what
 * they say becomes their message (Hear), and the model can ask them something and hear the answer (the listen
 * tool). The words come from a speech engine behind SpeechToText (src/speech/): whisper on this computer, or
 * Windows' dictation, as the settings say (Use).
 *
 *   AgentVoiceBridge voice;                  // whisper with no model until Use
 *   voice.Use(settings);                     // the engine, its model and language (SpeechToText::Settings)
 *   const std::string said = voice.Hear();   // on a worker thread: blocks while they talk
 *   if (!said.empty()) agent.Ask(said);
 *
 *   voice.RegisterTools(agent, show);        // listen: `show` puts the model's question in front of the user
 *
 * Now() tells when to speak (Listening): show it, a microphone lighting up, and for a user who cannot see the
 * screen, play a sound. Cancel() stops listening: a Stop button calls it with the agent's Cancel(), as listen
 * holds Ask() for up to `wait_ms`.
 *
 * WARNING: whatever the microphone hears is taken as the user's words, a television or someone else in the room
 * included. Register listen only when the user wants the model to turn the microphone on by itself.
 */
class AgentVoiceBridge {
public:
    using ToolResult = AgentHarness::ToolResult;
    using Show       = std::function<void(const std::string&)>;

    /*
     * `wait_ms`: how long the user has to start talking. `pause_ms`: the silence that ends what they say; longer
     * for a user who speaks slowly or stops to think.
     */
    explicit AgentVoiceBridge(uint32_t wait_ms = 10000, uint32_t pause_ms = 2000)
        : speech_(SpeechToText::Make(settings_)), wait_ms_(wait_ms), pause_ms_(pause_ms) {}

    /*
     * The engine Hear uses from now on: at start up and when the settings change; the same settings again keep
     * the engine, and its loaded model. Safe from any thread: a Hear in progress goes on with the engine it has.
     */
    void Use(const SpeechToText::Settings& settings) {
        std::lock_guard<std::mutex> lock(mu_);
        if (settings.engine != settings_.engine || settings.model != settings_.model ||
            settings.vad_model != settings_.vad_model || settings.language != settings_.language) {
            settings_ = settings;
            speech_   = SpeechToText::Make(settings_);
        }
    }

    // Prepares the engine ahead (SpeechToText::Init): Hear does it when needed.
    bool Init() {
        const std::shared_ptr<SpeechToText> speech = Current();
        const bool                          ready  = speech->Init();
        std::lock_guard<std::mutex>         lock(mu_);
        error_ = speech->Error();
        return ready;
    }

    /*
     * All the user says, until they stop for pause_ms: their message, for Ask(). Empty when they said nothing in
     * wait_ms, when it failed (Error says why), or when Cancel came first; with Windows' dictation, what it made
     * out before a Cancel or a failure.
     */
    std::string Hear() {
        const std::shared_ptr<SpeechToText> speech = Current();
        {
            std::lock_guard<std::mutex> lock(mu_);
            hearing_ = speech;
        }
        const std::string           said = speech->Listen(wait_ms_, pause_ms_);
        std::lock_guard<std::mutex> lock(mu_);
        hearing_.reset();
        error_ = speech->Error();
        return said;
    }

    /*
     * Registers listen on `agent`: anything with AgentHarness's RegisterTool, as ChatAgent. `show` puts the
     * model's question in front of the user before the microphone turns on: the chat window, the console; for a
     * user who cannot read the screen it should say it aloud.
     *
     * WARNING: the tool keeps `this`: the bridge must outlive the agent's last Ask().
     */
    template <class Agent>
    void RegisterTools(Agent& agent, Show show) {
        json parameters = {
            {"type", "object"},
            {"properties", {{"question", {{"type", "string"}, {"description", "What to ask the user."}}}}},
            {"required", json::array({"question"})}};
        agent.RegisterTool("listen", AgentToolDescriptions::AgListen, std::move(parameters),
                           [this, show = std::move(show)](const json& args) { return Listen(args, show); });
    }

    // Stops Hear, or the listen tool, in progress. Safe from any thread.
    void Cancel() {
        std::lock_guard<std::mutex> lock(mu_);
        if (hearing_) {
            hearing_->Cancel();
        }
    }

    // What the microphone side is doing, for the front end to show; safe from any thread.
    SpeechToText::Stage Now() const {
        std::lock_guard<std::mutex> lock(mu_);
        return hearing_ ? hearing_->Now() : SpeechToText::Idle;
    }

    // Why the last Init or Hear got no text, for the user to read; empty when it worked or they said nothing.
    std::string Error() const {
        std::lock_guard<std::mutex> lock(mu_);
        return error_;
    }

private:
    /*
     * WARNING: guarded by `mu_`. A Hear holds its own reference to the engine (hearing_ too, for Cancel and Now),
     * so Use can replace speech_ while it listens.
     */
    mutable std::mutex            mu_;
    SpeechToText::Settings        settings_;
    std::shared_ptr<SpeechToText> speech_;   // what the next Hear uses
    std::shared_ptr<SpeechToText> hearing_;  // what the Hear in progress uses, if one is
    std::string                   error_;
    uint32_t                      wait_ms_;
    uint32_t                      pause_ms_;

    std::shared_ptr<SpeechToText> Current() const {
        std::lock_guard<std::mutex> lock(mu_);
        return speech_;
    }

    ToolResult Listen(const json& args, const Show& show) {
        const auto question = args.find("question");
        if (question == args.end() || !question->is_string() || question->get_ref<const std::string&>().empty()) {
            return "Not done: question is needed: what to ask the user.";
        }
        if (show) {
            show(question->get<std::string>());
        }
        const std::string said  = Hear();
        const std::string error = Error();
        return !said.empty()   ? "The user said: \"" + said + "\""
               : error.empty() ? "The user said nothing in " + std::to_string(wait_ms_ / 1000) + " seconds."
                               : "Could not listen: " + error;
    }
};
