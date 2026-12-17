#pragma once
#include <cstdint>
#include <memory>
#include <string>

/*
 * SpeechToText - the person's voice as text, for those who cannot type or find it hard: the program's one door to
 * a speech engine. The program includes this header and nothing else of src/speech/: the engines and their
 * headers (whisper.h, Windows' speech and wave input) stay behind it, in their own object (build.ps1).
 *
 *   SpeechToText::Settings settings;                        // whisper, its model files, Windows' language
 *   settings.model     = "C:\\...\\data\\whisper\\ggml-small-q5_1.bin";
 *   settings.vad_model = "C:\\...\\data\\whisper\\ggml-silero-v6.2.0.bin";
 *   const std::unique_ptr<SpeechToText> speech = SpeechToText::Make(settings);
 *   const std::string said = speech->Listen(10000, 2000);   // on a worker thread: blocks while they talk
 *   if (said.empty()) puts(speech->Error().c_str());        // empty Error(): they said nothing
 *
 * The engines (Settings::engine):
 *   whisper  whisper.cpp, on this computer (SpeechWhisper.hpp): nothing said leaves it and no internet is needed.
 *            Needs its model file. The words are made out once the person stops, in a few seconds of CPU.
 *   windows  Windows' own dictation (SpeechWindows.hpp): online, what is said goes to Microsoft, and Windows
 *            refuses it until "Online speech recognition" is on.
 *
 * Now() tells the front end when to speak (Listening): show it, and for a person who cannot see the screen,
 * play a sound.
 *
 * WARNING: Listen blocks while the person talks, and whisper then works for seconds: call it on a worker thread,
 * not the window's. One Listen at a time per object; different objects can listen at once.
 */
class SpeechToText {
public:
    // What the engine is doing: Listening is the moment to speak, Working is the words being made out.
    enum Stage { Idle, Listening, Hearing, Working };

    struct Settings {
        std::string engine = "whisper";  // "whisper" or "windows"
        std::string model;               // whisper's model file (ggml-*.bin); not used by windows
        std::string vad_model;           // whisper's voice detector (ggml-silero-*.bin), empty for none
        /*
         * Empty: Windows' language. whisper takes "pt", "en" (a "pt-BR" is taken as "pt") or "auto", to find out
         * the language from what is said (slower, and short phrases can be taken for another language); windows
         * takes a tag ("pt-BR", "en-US") of a language with its speech pack.
         */
        std::string language;
    };

    // The engine `settings` names, whisper for any other name. Nothing is loaded yet: see Init.
    static std::unique_ptr<SpeechToText> Make(const Settings& settings);

    virtual ~SpeechToText() = default;

    /*
     * Prepares the engine: whisper loads its model, Windows prepares dictation. Listen does it when needed; call it
     * ahead, as it takes a moment and tells straight away when the engine cannot work (false, Error() says why).
     */
    virtual bool Init() = 0;

    /*
     * All the person says, until they stop for `pause_ms`, as UTF-8 text, waiting `wait_ms` for them to start.
     * Empty when they said nothing in that time, when Cancel stopped it, or when it failed: Error() then says why.
     *
     * NOTE: the microphone is on only inside Listen (Windows shows its icon by the clock meanwhile).
     */
    virtual std::string Listen(uint32_t wait_ms, uint32_t pause_ms) = 0;

    /*
     * Stops the Listen in progress, which returns with no error: empty, or with what Windows made out before it.
     * Meant for a Stop button: safe from any thread.
     *
     * NOTE: a Listen that starts after it is not stopped.
     */
    virtual void Cancel() = 0;

    // Safe from any thread, as Listen runs.
    virtual Stage Now() const = 0;

    // Why the last Init or Listen got no text, for the person to read; empty when it worked or they said nothing.
    virtual const std::string& Error() const = 0;
};
