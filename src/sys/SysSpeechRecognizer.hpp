#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <wrl/client.h>
#include <windows.globalization.h>
#include <windows.media.speechrecognition.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <string>
#include <utility>

#include "common/Utils.hpp"  // Widen

/*
 * SpeechRecognizer - the person's voice as text, for those who cannot type or find it hard: what they say into the
 * microphone, one phrase at a time, through Windows' own dictation (Windows.Media.SpeechRecognition).
 *
 *   SpeechRecognizer speech;                     // Windows' speech language (Settings > Time & language > Speech)
 *   const std::string said = speech.Listen();    // blocks until they said a phrase, or nothing for 10 s
 *   if (said.empty()) puts(speech.Error().c_str());   // empty when they said nothing
 *
 * Free dictation: any words, punctuated, in the recognizer's language. A phrase ends where the person stops for
 * `end_ms`: Listen again for the next (AgentVoiceBridge::Hear joins them).
 *
 * WARNING: Windows does dictation online: what the person says goes to Microsoft, and Windows refuses it until
 * "Online speech recognition" is on (Settings > Privacy & security > Speech). Error() then says so. That choice is
 * the person's: nothing here turns it on.
 *
 * WARNING: Listen blocks for as long as the person talks: call it on a worker thread, not the window's. One Listen
 * at a time.
 *
 * Needs runtimeobject and ole32 at link time, and Windows 10 or later.
 */
class SpeechRecognizer {
public:
    // What the recognizer is doing, for the front end to show (Now): Listening is the moment to speak.
    enum Stage { Idle, Listening, Hearing, Working };

    /*
     * `language`: a BCP-47 tag ("pt-BR", "en-US"), empty for Windows' speech language. `end_ms`: the silence that
     * ends a phrase; longer for a person who speaks slowly or stops between words.
     */
    explicit SpeechRecognizer(std::string language = "", uint32_t end_ms = 800)
        : language_(std::move(language)), end_ms_(end_ms) {}
    ~SpeechRecognizer() { Shutdown(); }

    SpeechRecognizer(const SpeechRecognizer&)            = delete;
    SpeechRecognizer& operator=(const SpeechRecognizer&) = delete;

    /*
     * Makes the recognizer and has Windows prepare dictation. Listen does it when needed; call it ahead, at start
     * up, as it takes a moment and tells straight away when there is no dictation (false, Error() says why).
     *
     * NOTE: the WinRT objects live in the process's multithreaded apartment, kept up by CoIncrementMTAUsage while
     * they live: any thread can then use them, one that never called CoInitialize too.
     */
    bool Init() {
        Shutdown();
        error_.clear();
        cancel_ = false;  // an old Cancel: Wait would stop the preparing
        HRESULT hr = CoIncrementMTAUsage(&mta_);
        if (SUCCEEDED(hr) && language_.empty()) {
            Microsoft::WRL::ComPtr<IInspectable> made;
            if (SUCCEEDED(hr = RoActivateInstance(Name(RuntimeClass_Windows_Media_SpeechRecognition_SpeechRecognizer),
                                                  &made))) {
                hr = made.As(&recognizer_);
            }
        } else if (SUCCEEDED(hr)) {
            Microsoft::WRL::ComPtr<ABI::Windows::Globalization::ILanguageFactory>         languages;
            Microsoft::WRL::ComPtr<ABI::Windows::Globalization::ILanguage>                language;
            Microsoft::WRL::ComPtr<ABI::Windows::Media::SpeechRecognition::ISpeechRecognizerFactory> recognizers;
            const std::wstring                                                           tag = Widen(language_);
            if (SUCCEEDED(hr = RoGetActivationFactory(Name(RuntimeClass_Windows_Globalization_Language),
                                                      __uuidof(ABI::Windows::Globalization::ILanguageFactory),
                                                      reinterpret_cast<void**>(languages.GetAddressOf()))) &&
                SUCCEEDED(hr = languages->CreateLanguage(Name(tag.c_str()), &language)) &&
                SUCCEEDED(hr = RoGetActivationFactory(
                              Name(RuntimeClass_Windows_Media_SpeechRecognition_SpeechRecognizer),
                              __uuidof(ABI::Windows::Media::SpeechRecognition::ISpeechRecognizerFactory),
                              reinterpret_cast<void**>(recognizers.GetAddressOf())))) {
                hr = recognizers->Create(language.Get(), &recognizer_);
            }
        }
        if (FAILED(hr)) {
            return Fail(hr);
        }
        Microsoft::WRL::ComPtr<ABI::Windows::Media::SpeechRecognition::ISpeechRecognizerTimeouts> timeouts;
        if (SUCCEEDED(recognizer_->get_Timeouts(&timeouts))) {
            timeouts->put_EndSilenceTimeout(Ms(end_ms_));
        }

        // No constraints added: Windows compiles its dictation, for the recognizer's language.
        Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IAsyncOperation<
            ABI::Windows::Media::SpeechRecognition::SpeechRecognitionCompilationResult*>>
                                                                                                    compiling;
        Microsoft::WRL::ComPtr<ABI::Windows::Media::SpeechRecognition::ISpeechRecognitionCompilationResult> compiled;
        ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus status;
        if (FAILED(hr = recognizer_->CompileConstraintsAsync(&compiling)) || FAILED(hr = Wait(compiling.Get())) ||
            FAILED(hr = compiling->GetResults(&compiled)) || FAILED(hr = compiled->get_Status(&status))) {
            return Fail(hr);
        }
        error_ = Explain(status);
        if (!error_.empty()) {
            Shutdown();
        }
        return error_.empty();
    }

    void Shutdown() {
        recognizer_.Reset();
        if (mta_) {
            CoDecrementMTAUsage(mta_);
            mta_ = nullptr;
        }
    }

    /*
     * Listens for one phrase and returns it (UTF-8), waiting `wait_ms` for the person to start. Empty when they
     * said nothing in that time, when Cancel stopped it, or when it failed: Error() then says why.
     *
     * NOTE: the microphone is on only inside Listen (Windows shows its icon by the clock meanwhile).
     *
     * NOTE: a recognizer that has listened can later end every Listen at once with Unknown, while a new one
     * listens (seen after an Agent control run, the first phrase of the program heard fine): Unknown drops it, and
     * Listen listens once more with a new one before it gives up.
     */
    std::string Listen(uint32_t wait_ms = 10000) {
        cancel_ = false;
        for (bool first = true;; first = false) {
            if (!recognizer_ && !Init()) {
                return {};
            }
            error_.clear();
            Microsoft::WRL::ComPtr<ABI::Windows::Media::SpeechRecognition::ISpeechRecognizerTimeouts> timeouts;
            if (SUCCEEDED(recognizer_->get_Timeouts(&timeouts))) {
                timeouts->put_InitialSilenceTimeout(Ms(wait_ms));
            }
            Microsoft::WRL::ComPtr<ABI::Windows::Media::SpeechRecognition::ISpeechRecognizer2> state;
            recognizer_.As(&state);  // NOTE: for Now only; without it the stage stays Idle
            Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IAsyncOperation<
                ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResult*>>
                                                                                              listening;
            Microsoft::WRL::ComPtr<ABI::Windows::Media::SpeechRecognition::ISpeechRecognitionResult> result;
            HRESULT hr = recognizer_->RecognizeAsync(&listening);
            if (SUCCEEDED(hr) && SUCCEEDED(hr = Wait(listening.Get(), state.Get()))) {
                hr = listening->GetResults(&result);
            }
            stage_ = Idle;
            if (hr == E_ABORT || cancel_) {
                return {};  // Cancel, also one that came as the phrase ended
            }
            ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus status;
            ABI::Windows::Media::SpeechRecognition::SpeechRecognitionConfidence   confidence;
            HSTRING                                                               text = nullptr;
            if (FAILED(hr) || FAILED(hr = result->get_Status(&status)) ||
                FAILED(hr = result->get_Confidence(&confidence)) || FAILED(hr = result->get_Text(&text))) {
                Fail(hr);
                return {};
            }
            std::string said = Utf8(text);
            if (first && status == ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_Unknown) {
                Shutdown();  // stale: the next round makes a new one
                continue;
            }
            const bool heard = status == ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_Success &&
                               confidence != ABI::Windows::Media::SpeechRecognition::SpeechRecognitionConfidence_Rejected &&
                               !said.empty();
            error_ = status == ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_Success && !heard
                         ? "Windows heard sound but could not make out the words: say it again, nearer the microphone."
                         : Explain(status);
            return heard ? said : std::string();
        }
    }

    /*
     * Stops the Listen in progress, which returns empty with no error. Meant for a Stop button: safe from any
     * thread.
     *
     * NOTE: a Listen that starts after it is not stopped.
     */
    void Cancel() { cancel_ = true; }

    // Safe from any thread, as Listen runs.
    Stage Now() const { return static_cast<Stage>(stage_.load()); }

    // Why the last Init or Listen got no text, for the person to read; empty when it worked or they said nothing.
    const std::string& Error() const { return error_; }

    // The language listened in ("pt-BR"): the one asked for, or Windows' once the recognizer is made.
    std::string Language() const {
        Microsoft::WRL::ComPtr<ABI::Windows::Globalization::ILanguage> language;
        HSTRING                                                        tag = nullptr;
        return recognizer_ && SUCCEEDED(recognizer_->get_CurrentLanguage(&language)) &&
                       SUCCEEDED(language->get_LanguageTag(&tag))
                   ? Utf8(tag)
                   : language_;
    }

private:
    static constexpr DWORD kPollMs = 15;  // how often Wait looks at the operation: a phrase takes seconds

    Microsoft::WRL::ComPtr<ABI::Windows::Media::SpeechRecognition::ISpeechRecognizer> recognizer_;  // empty until Init
    CO_MTA_USAGE_COOKIE mta_ = nullptr;
    std::string         language_;
    uint32_t            end_ms_;
    std::string         error_;
    std::atomic<bool>   cancel_{false};
    std::atomic<int>    stage_{Idle};

    /*
     * Waits for a WinRT operation by looking at it every kPollMs, Cancel taken in between, and the recognizer's
     * `state` put into stage_ when given. S_OK when it completed, E_ABORT when cancelled, otherwise its error.
     *
     * NOTE: looking, not a completion handler: a handler is a COM object to write, and its call comes on another
     * thread anyway.
     *
     * WARNING: MinGW declares an ABI::IAsyncInfo it never defines; the interface is the global one.
     */
    template <class Operation>
    HRESULT Wait(Operation* operation, ABI::Windows::Media::SpeechRecognition::ISpeechRecognizer2* state = nullptr) {
        // Windows' SpeechRecognizerState as a Stage: Idle, Capturing, Processing, SoundStarted, SoundEnded,
        // SpeechDetected, Paused.
        static const Stage kStages[] = {Idle, Listening, Working, Listening, Listening, Hearing, Idle};
        Microsoft::WRL::ComPtr<::IAsyncInfo> info;
        HRESULT     hr     = operation->QueryInterface(__uuidof(::IAsyncInfo), reinterpret_cast<void**>(info.GetAddressOf()));
        AsyncStatus status = AsyncStatus::Started;
        for (bool asked = false; SUCCEEDED(hr) && SUCCEEDED(hr = info->get_Status(&status)) &&
                                 status == AsyncStatus::Started;
             Sleep(kPollMs)) {
            if (cancel_ && !asked) {
                asked = SUCCEEDED(info->Cancel());
            }
            ABI::Windows::Media::SpeechRecognition::SpeechRecognizerState now;
            if (state && SUCCEEDED(state->get_State(&now)) && now >= 0 && now < 7) {
                stage_ = kStages[now];
            }
        }
        if (FAILED(hr) || status == AsyncStatus::Completed) {
            return hr;
        }
        return status == AsyncStatus::Canceled || FAILED(info->get_ErrorCode(&hr)) ? E_ABORT : hr;
    }

    /*
     * Why a finished recognition gave no text, in words the person can act on; empty when that is no fault.
     *
     * NOTE: Windows gives no reason with Unknown. It came at once in a program opened before "Online speech
     * recognition" was turned on, and from a recognizer that had listened before; a new recognizer listened. Listen
     * tries a new one first, so Unknown here is the second in a row.
     */
    std::string Explain(ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus status) const {
        switch (status) {
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_Success:
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_TimeoutExceeded:  // silence
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_UserCanceled:
                return {};
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_TopicLanguageNotSupported:
                return "Windows has no dictation in " + Language() + ": add it in Settings > Time & language > "
                       "Language & region, the language's options, Speech.";
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_AudioQualityFailure:
                return "The microphone's sound was too poor to make out words: too quiet, too loud or too noisy.";
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_NetworkFailure:
                return "No internet connection: Windows' dictation works online.";
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_MicrophoneUnavailable:
                return "No microphone is available: plug one in, or turn it on in Settings > System > Sound.";
            case ABI::Windows::Media::SpeechRecognition::SpeechRecognitionResultStatus_Unknown:
                return "Windows' dictation failed twice without saying why: try again. If it keeps failing, check "
                       "the internet connection, then close this program and open it again.";
            default:
                return "Windows could not make out speech (status " + std::to_string(static_cast<int>(status)) + ").";
        }
    }

    /*
     * Why Windows refused, for the person to read, from its error code (none for E_ABORT: Cancel); drops the
     * recognizer, which the next Listen makes again. Returns false, for Init.
     *
     * NOTE: 0x80045509, 0x8004503A and 0x800455BC are the speech platform's own codes (SPERR_*); the last one
     * came for en-US and ja-JP on a pt-BR Windows without their speech packs.
     */
    bool Fail(HRESULT hr) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%08lX", static_cast<unsigned long>(hr));
        const std::string language = Language();
        error_ = hr == E_ABORT ? std::string()
                 : static_cast<unsigned long>(hr) == 0x80045509UL
                     ? "Online speech recognition is off, and Windows needs it for dictation: turn it on in Settings > "
                       "Privacy & security > Speech. What is said then goes to Microsoft to be made into text."
                 : static_cast<unsigned long>(hr) == 0x8004503AUL || static_cast<unsigned long>(hr) == 0x800455BCUL
                     ? "Windows has no speech recognizer for " + (language.empty() ? "its speech language" : language) +
                           ": add it in Settings > Time & language > Language & region, the language's options, Speech."
                 : hr == E_ACCESSDENIED
                     ? "Windows denies the microphone: allow it in Settings > Privacy & security > Microphone, for "
                       "desktop apps too."
                 : hr == E_INVALIDARG && !recognizer_
                     ? "\"" + language_ + "\" is not a language tag Windows knows, such as pt-BR or en-US."
                     : std::string("Windows' speech recognition failed (") + code + ").";
        Shutdown();
        return false;
    }

    /*
     * `s` as an HSTRING for the call it is passed to: Windows reads `s` itself (a "fast-pass" string), nothing to
     * free. The header must outlive the call, so it lives in the temporary the call's expression holds.
     */
    struct Name {
        HSTRING_HEADER header;
        HSTRING        string = nullptr;
        explicit Name(const wchar_t* s) { WindowsCreateStringReference(s, static_cast<UINT32>(wcslen(s)), &header, &string); }
        operator HSTRING() const { return string; }
    };

    // `s` as UTF-8, and frees it.
    static std::string Utf8(HSTRING s) {
        UINT32               length = 0;
        const wchar_t* const text   = WindowsGetStringRawBuffer(s, &length);
        std::string          utf8   = std::filesystem::path(std::wstring(text, length)).u8string();
        WindowsDeleteString(s);
        return utf8;
    }

    static ABI::Windows::Foundation::TimeSpan Ms(uint32_t ms) {
        return ABI::Windows::Foundation::TimeSpan{static_cast<INT64>(ms) * 10000};  // in 100 ns
    }
};
