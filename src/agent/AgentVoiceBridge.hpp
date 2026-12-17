#pragma once
#include <cstdint>
#include <functional>
#include <string>
#include <utility>

#include "agent/AgentHarness.hpp"
#include "agent/AgentToolDescriptions.hpp"
#include "sys/SysSpeechRecognizer.hpp"

/*
 * AgentVoiceBridge - the user's voice to the model, for those who cannot use the keyboard or find it hard: what
 * they say becomes their message (Hear), and the model can ask them something and hear the answer (the listen
 * tool).
 *
 *   AgentVoiceBridge voice;                  // Windows' speech language
 *   voice.Init();                            // at start up: false, and Error says why, when there is no dictation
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
 *
 * Needs runtimeobject and ole32 at link time, and Windows' "Online speech recognition" on (see SpeechRecognizer).
 */
class AgentVoiceBridge {
public:
    using ToolResult = AgentHarness::ToolResult;
    using Show       = std::function<void(const std::string&)>;

    /*
     * `language`: a tag as SpeechRecognizer takes it, empty for Windows' speech language. `wait_ms`: how long the
     * user has to start talking. `pause_ms`: the silence that ends what they say; longer for a user who speaks
     * slowly or stops to think.
     */
    explicit AgentVoiceBridge(const std::string& language = "", uint32_t wait_ms = 10000, uint32_t pause_ms = 2000)
        : speech_(language), wait_ms_(wait_ms), pause_ms_(pause_ms) {}

    // Prepares dictation ahead (SpeechRecognizer::Init): Hear does it when needed.
    bool Init() { return speech_.Init(); }

    /*
     * All the user says, phrase after phrase, until they stop for pause_ms: their message, for Ask(). Empty when
     * they said nothing in wait_ms, when it failed (Error says why), or when Cancel came first; after a Cancel in
     * the middle, what they said before it.
     *
     * NOTE: SpeechRecognizer ends a phrase at each short pause; listening again at once, for pause_ms, keeps a
     * slow speaker's message whole.
     */
    std::string Hear() {
        std::string said = speech_.Listen(wait_ms_);
        for (std::string more; !said.empty() && !(more = speech_.Listen(pause_ms_)).empty();) {
            said += " " + more;
        }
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
    void Cancel() { speech_.Cancel(); }

    // What the microphone side is doing, for the front end to show; safe from any thread.
    SpeechRecognizer::Stage Now() const { return speech_.Now(); }

    // Why the last Init or Hear got no text, for the user to read; empty when it worked or they said nothing.
    const std::string& Error() const { return speech_.Error(); }

private:
    SpeechRecognizer speech_;
    uint32_t         wait_ms_;
    uint32_t         pause_ms_;

    ToolResult Listen(const json& args, const Show& show) {
        const auto question = args.find("question");
        if (question == args.end() || !question->is_string() || question->get_ref<const std::string&>().empty()) {
            return "Not done: question is needed: what to ask the user.";
        }
        if (show) {
            show(question->get<std::string>());
        }
        const std::string said = Hear();
        return !said.empty()      ? "The user said: \"" + said + "\""
               : Error().empty() ? "The user said nothing in " + std::to_string(wait_ms_ / 1000) + " seconds."
                                 : "Could not listen: " + Error();
    }
};
