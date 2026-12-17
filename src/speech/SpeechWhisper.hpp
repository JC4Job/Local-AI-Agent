#pragma once
#include "speech/SpeechMicrophone.hpp"  // windows.h first

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "whisper.h"
#include "speech/SpeechToText.hpp"

/*
 * WhisperSpeech - SpeechToText on this computer, with whisper.cpp: the microphone's phrase (Microphone), a voice
 * detector's check that it holds speech, then whisper makes out its words. Nothing said leaves the computer, and
 * no internet or Windows setting is needed.
 *
 *   WhisperSpeech speech("...\\ggml-small-q5_1.bin", "...\\ggml-silero-v6.2.0.bin", "");   // Windows' language
 *   const std::string said = speech.Listen(10000, 2000);
 *
 * The model is loaded once for the whole program, at the first Init, and shared: each WhisperSpeech has its own
 * whisper state on it, so tabs can listen at once. It is let go with the last one. The voice detector (Silero,
 * 1 MB) is each one's own.
 *
 * NOTE: ggml-small-q5_1.bin (190 MB) makes out Portuguese and English well, in a few seconds a phrase on a
 * 4-core laptop's CPU. ggml-base-q5_1.bin (60 MB) is about 3x faster and makes more mistakes; the large models
 * are better and too slow on a CPU. Models: https://huggingface.co/ggerganov/whisper.cpp; voice detectors:
 * https://huggingface.co/ggml-org/whisper-vad.
 *
 * WARNING: whisper makes words out of noise, and is sure of them: 3 s of a room's hiss came out as "e", at
 * p 0.87-0.95, with a no-speech probability of 0. The voice detector is what keeps such a phrase out (the
 * Microphone's own test is only loudness): without it (no `vad_model`), a door or a cough can write a word.
 */
class WhisperSpeech final : public SpeechToText {
public:
    /*
     * `model`: whisper's model file (ggml-*.bin). `vad_model`: the voice detector's (ggml-silero-*.bin), empty
     * for none. `language`: as Settings::language: "pt" or "pt-BR", "auto", empty for Windows' language.
     */
    WhisperSpeech(std::string model, std::string vad_model, std::string language)
        : path_(std::move(model)), vad_path_(std::move(vad_model)), asked_(std::move(language)) {}
    ~WhisperSpeech() override {
        if (state_) {
            whisper_free_state(state_);  // before model_ lets the model go
        }
        if (vad_) {
            whisper_vad_free(vad_);
        }
    }

    bool Init() override {
        error_.clear();
        if (!model_ && !(model_ = Load(path_, error_))) {
            return false;
        }
        if (!vad_ && !vad_path_.empty()) {
            whisper_vad_context_params params = whisper_vad_default_context_params();
            params.use_gpu                    = false;
            if (!(vad_ = Read(vad_path_, whisper_vad_init_with_params, params))) {
                error_ = Missing(vad_path_, "the voice detector", "speech_vad_model",
                                 "https://huggingface.co/ggml-org/whisper-vad");
                return false;
            }
        }
        language_ = Language(asked_);
        if (!state_ && !(state_ = whisper_init_state(model_.get()))) {
            error_ = "whisper could not get ready to listen: the computer may be short of memory.";
        }
        return state_ != nullptr;
    }

    std::string Listen(uint32_t wait_ms, uint32_t pause_ms) override {
        cancel_ = false;
        if (!state_ && !Init()) {
            return {};
        }
        error_.clear();
        std::vector<float> phrase;
        if (!microphone_.Record(phrase, wait_ms, pause_ms, cancel_, stage_)) {
            error_ = microphone_.Error();
        }
        std::string said;
        if (!phrase.empty() && !cancel_) {
            stage_ = Working;
            said   = Speech(phrase) ? Transcribe(phrase) : std::string();
        }
        stage_ = Idle;
        return said;
    }

    void Cancel() override { cancel_ = true; }
    Stage Now() const override { return static_cast<Stage>(stage_.load()); }
    const std::string& Error() const override { return error_; }

private:
    std::string                      path_;
    std::string                      vad_path_;
    std::string                      asked_;     // the language as the settings give it
    std::string                      language_;  // as whisper names it; see Language
    std::shared_ptr<whisper_context> model_;     // shared: see Load
    whisper_state*                   state_ = nullptr;
    whisper_vad_context*             vad_   = nullptr;  // none without vad_path_
    Microphone                       microphone_;
    std::string                      error_;
    std::atomic<bool>                cancel_{false};
    std::atomic<int>                 stage_{Idle};

    static constexpr const char* kNoWords = "Heard sound but could not make out words: say it again, nearer the microphone.";

    // The voice detector finds speech in `phrase`, or there is no detector; error_ says so when it does not.
    bool Speech(const std::vector<float>& phrase) {
        if (!vad_) {
            return true;
        }
        whisper_vad_segments* found = whisper_vad_segments_from_samples(vad_, whisper_vad_default_params(),
                                                                         phrase.data(), static_cast<int>(phrase.size()));
        const bool speech = !found || whisper_vad_segments_n_segments(found) > 0;  // a failed check lets it through
        if (found) {
            whisper_vad_free_segments(found);
        }
        if (!speech) {
            error_ = kNoWords;
        }
        return speech;
    }

    /*
     * The words of `phrase`, or empty with error_ saying why (nothing when Cancel stopped it): Cancel stops
     * whisper too, between two of its steps.
     *
     * NOTE: whisper hears 30 s at a time whatever the phrase's length: an 8 s phrase took 6-8 s on an i7-11390H.
     * audio_ctx cut to the phrase is 2-3x faster, but got a word of it wrong at every size tried (600, 768,
     * 1024; "arroz" heard as "armos"), so it stays whole. n_threads stays whisper's: 4, at most.
     */
    std::string Transcribe(const std::vector<float>& phrase) {
        whisper_full_params params      = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
        params.print_progress           = false;
        params.print_realtime           = false;
        params.print_timestamps         = false;
        params.no_context               = true;  // each phrase alone: the last one's words do not lead it
        params.no_timestamps            = true;
        params.language                 = language_.c_str();
        params.suppress_nst             = true;  // no "[Música]", "(risos)"
        params.abort_callback           = [](void* self) { return static_cast<WhisperSpeech*>(self)->cancel_.load(); };
        params.abort_callback_user_data = this;
        if (whisper_full_with_state(model_.get(), state_, params, phrase.data(), static_cast<int>(phrase.size())) != 0) {
            error_ = cancel_ ? std::string() : "whisper failed to make out the phrase: say it again.";
            return {};
        }
        std::string said;
        for (int i = 0, n = whisper_full_n_segments_from_state(state_); i < n; ++i) {
            said += whisper_full_get_segment_text_from_state(state_, i);
        }
        said.erase(0, said.find_first_not_of(" \t\r\n"));
        said.erase(said.find_last_not_of(" \t\r\n") + 1);
        if (said.empty() || (std::strchr("[(*", said.front()) && std::strchr("])*", said.back()))) {
            error_ = kNoWords;
            return {};
        }
        return said;
    }

    /*
     * whisper's model at `path`, loaded once for the program: the WhisperSpeech that hold it share it, and the
     * last to go lets it go. Empty, with `error` saying why, when it cannot be read.
     */
    static std::shared_ptr<whisper_context> Load(const std::string& path, std::string& error) {
        static std::mutex                                             mu;
        static std::map<std::string, std::weak_ptr<whisper_context>> loaded;
        std::lock_guard<std::mutex>      lock(mu);
        std::shared_ptr<whisper_context> model = loaded[path].lock();
        if (model) {
            return model;
        }
        whisper_log_set([](ggml_log_level, const char*, void*) {}, nullptr);  // no console in the window to log to
        whisper_context_params params = whisper_context_default_params();
        params.use_gpu                = false;
        if (whisper_context* context = Read(path, whisper_init_with_params_no_state, params)) {
            model.reset(context, whisper_free);
            loaded[path] = model;
        } else {
            error = Missing(path, "whisper's model", "speech_model", "https://huggingface.co/ggerganov/whisper.cpp");
        }
        return model;
    }

    /*
     * A model file read by whisper's `init` (whisper_init_with_params_no_state, whisper_vad_init_with_params);
     * nullptr when it is missing or not a model.
     *
     * NOTE: through a C++ stream: whisper would open the file with a char path, which Windows takes in the ANSI
     * code page, and a user folder can have letters outside it.
     */
    template <class Context, class Params>
    static Context* Read(const std::string& path, Context* (*init)(whisper_model_loader*, Params), Params params) {
        std::ifstream file(std::filesystem::u8path(path), std::ios::binary);
        if (!file) {
            return nullptr;
        }
        whisper_model_loader loader = {
            &file,
            [](void* in, void* out, size_t bytes) {
                return static_cast<size_t>(static_cast<std::ifstream*>(in)->read(static_cast<char*>(out), bytes).gcount());
            },
            [](void* in) { return static_cast<std::ifstream*>(in)->eof(); },
            [](void*) {}};  // the stream closes itself
        return init(&loader, params);
    }

    // Why the model file at `path`, `what` it is, could not be read; `setting` names it, `from` has them.
    static std::string Missing(const std::string& path, const char* what, const char* setting, const char* from) {
        std::error_code ec;
        return std::filesystem::exists(std::filesystem::u8path(path), ec)
                   ? path + " is not a model whisper can read (" + what + "): take one from " + from + "."
                   : std::string(what) + " is not at " + path + ": put the file there, or name another with " +
                         setting + " in config\\settings.txt.";
    }

    /*
     * `language` as whisper names it: "pt" for "pt-BR", Windows' own language when empty, "auto" (whisper finds
     * it out) when whisper does not know it.
     */
    static std::string Language(std::string language) {
        if (language.empty()) {
            wchar_t locale[LOCALE_NAME_MAX_LENGTH] = {};
            GetUserDefaultLocaleName(locale, LOCALE_NAME_MAX_LENGTH);
            for (const wchar_t* c = locale; *c > 0 && *c < 128; ++c) {
                language += static_cast<char>(*c);
            }
        }
        language = language.substr(0, language.find('-'));
        std::transform(language.begin(), language.end(), language.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return language != "auto" && whisper_lang_id(language.c_str()) >= 0 ? language : "auto";
    }
};
