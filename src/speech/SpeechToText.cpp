/*
 * src/speech/ as one object of its own (build.ps1): the engines, and the only code that includes whisper.h and
 * Windows' speech and wave input headers. The rest of the program sees SpeechToText.hpp alone, so none of it
 * leaks out.
 */
#include "speech/SpeechToText.hpp"
#include "speech/SpeechWhisper.hpp"
#include "speech/SpeechWindows.hpp"

std::unique_ptr<SpeechToText> SpeechToText::Make(const Settings& settings) {
    if (settings.engine == "windows") {
        return std::make_unique<WindowsSpeech>(settings.language == "auto" ? std::string() : settings.language);
    }
    return std::make_unique<WhisperSpeech>(settings.model, settings.vad_model, settings.language);
}
