#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "speech/SpeechToText.hpp"  // Stage

/*
 * Microphone - one phrase from the default microphone, as whisper takes it: 16 kHz mono, -1..1. The phrase runs
 * from where the sound rises over the room's level to where it has stayed back down for the pause asked for.
 *
 *   Microphone         microphone;
 *   std::vector<float> phrase;                 // empty after: nothing said in 10 s, or `cancel`
 *   std::atomic<bool>  cancel{false};
 *   std::atomic<int>   stage{SpeechToText::Idle};
 *   if (!microphone.Record(phrase, 10000, 2000, cancel, stage)) puts(microphone.Error().c_str());
 *
 * The room's level (the floor) is measured in the first 200 ms, then followed while nobody speaks: down at once to
 * a quieter room, up slowly to a louder one. Speech is 80 ms at 10 dB over the floor, and goes on while the sound
 * stays 6 dB over it. A noisy office raises the floor; a voice near the microphone still rises above it.
 *
 * NOTE: Windows' wave input (winmm), on the device chosen in Settings > System > Sound > Input. Windows converts
 * the device's own format to 16 kHz mono.
 *
 * WARNING: anyone talking near the microphone is speech too: the phrase then holds their words.
 */
class Microphone {
public:
    static constexpr int kRate = 16000;  // samples a second, whisper's

    /*
     * Records one phrase into `phrase`, waiting `wait_ms` for it to start and ending it at `pause_ms` of quiet, or
     * at kMaxSeconds. `stage` becomes Listening once the room's level is known, then Hearing as the phrase starts.
     * `cancel` stops it, with `phrase` empty. False when the microphone could not be opened or gave no sound at
     * all: Error() says why.
     */
    bool Record(std::vector<float>& phrase, uint32_t wait_ms, uint32_t pause_ms, const std::atomic<bool>& cancel,
                std::atomic<int>& stage) {
        phrase.clear();
        error_.clear();
        WAVEFORMATEX   format = {WAVE_FORMAT_PCM, 1, kRate, kRate * 2, 2, 16, 0};
        const HANDLE   ready  = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // set by Windows as a buffer fills
        HWAVEIN        in     = nullptr;
        const MMRESULT opened = ready ? waveInOpen(&in, WAVE_MAPPER, &format, reinterpret_cast<DWORD_PTR>(ready), 0,
                                                   CALLBACK_EVENT)
                                      : MMSYSERR_NOMEM;
        if (opened != MMSYSERR_NOERROR) {
            if (ready) {
                CloseHandle(ready);
            }
            error_ = Explain(opened);
            return false;
        }

        // kBuffers frames queued: Windows fills them in turn, and each goes back in the queue once read.
        std::vector<int16_t> samples(kBuffers * kFrame);
        WAVEHDR              headers[kBuffers] = {};
        for (int i = 0; i < kBuffers; ++i) {
            headers[i].lpData         = reinterpret_cast<LPSTR>(&samples[i * kFrame]);
            headers[i].dwBufferLength = kFrame * sizeof(int16_t);
            waveInPrepareHeader(in, &headers[i], sizeof(WAVEHDR));
            waveInAddBuffer(in, &headers[i], sizeof(WAVEHDR));
        }
        Start(wait_ms, pause_ms);
        waveInStart(in);
        for (int next = 0; !over_ && !cancel; WaitForSingleObject(ready, kFrameMs * 2)) {
            for (; !over_ && (headers[next].dwFlags & WHDR_DONE); next = (next + 1) % kBuffers) {
                Add(&samples[next * kFrame], headers[next].dwBytesRecorded / sizeof(int16_t), phrase, stage);
                headers[next].dwFlags &= ~WHDR_DONE;
                waveInAddBuffer(in, &headers[next], sizeof(WAVEHDR));
            }
        }
        waveInReset(in);  // hands every buffer back, so they can be let go
        for (WAVEHDR& header : headers) {
            waveInUnprepareHeader(in, &header, sizeof(WAVEHDR));
        }
        waveInClose(in);
        CloseHandle(ready);

        if (cancel || !speaking_) {
            phrase.clear();
        } else if (quiet_ > kTailFrames) {
            phrase.resize(phrase.size() - static_cast<size_t>(quiet_ - kTailFrames) * kFrame);  // the pause, mostly
        }
        if (!sound_ && frames_ > kCalibrationFrames) {
            // WARNING: Windows gives digital silence, not an error, to a desktop app it denies the microphone
            error_ = "The microphone gives no sound at all: it may be muted, or Windows may deny it to desktop apps "
                     "(Settings > Privacy & security > Microphone, \"Let desktop apps access your microphone\").";
            return false;
        }
        return true;
    }

    // Why the last Record failed, for the person to read.
    const std::string& Error() const { return error_; }

private:
    static constexpr int   kFrameMs           = 20;                      // one buffer
    static constexpr int   kFrame             = kRate * kFrameMs / 1000; // samples in one
    static constexpr int   kBuffers           = 25;                      // 0.5 s queued: no gap while one is read
    static constexpr int   kCalibrationFrames = 10;                      // 200 ms to measure the room
    static constexpr int   kStartFrames       = 4;                       // 80 ms over kStartOver starts the phrase
    static constexpr int   kPreRollFrames     = 15;                      // 300 ms kept before that: the first syllable
    static constexpr int   kTailFrames        = 15;                      // 300 ms kept after the last sound
    static constexpr int   kMaxSeconds        = 28;                      // whisper hears 30 s at a time
    static constexpr float kStartOver         = 3.16f;                   // 10 dB over the floor, in amplitude
    static constexpr float kStayOver          = 2.0f;                    // 6 dB
    static constexpr float kMinLevel          = 100.0f;                  // -50 dBFS: quieter is never speech

    std::string error_;
    // The phrase being found, for Add; Start sets them.
    uint32_t wait_frames_  = 0;      // no start by then: nothing said
    uint32_t pause_frames_ = 0;      // this much quiet ends the phrase
    uint32_t frames_       = 0;      // frames read
    float    floor_        = 0.0f;   // the room's level, as RMS of 16-bit samples
    int      loud_         = 0;      // frames in a row over kStartOver, before the phrase starts
    int      quiet_        = 0;      // frames in a row under kStayOver, in the phrase
    bool     speaking_     = false;  // the phrase started
    bool     sound_        = false;  // a sample was not 0
    bool     over_         = false;  // the phrase ended, or nothing was said in time

    void Start(uint32_t wait_ms, uint32_t pause_ms) {
        wait_frames_  = kCalibrationFrames + wait_ms / kFrameMs;
        pause_frames_ = std::max<uint32_t>(pause_ms / kFrameMs, 1);
        frames_ = 0, floor_ = 0.0f, loud_ = 0, quiet_ = 0;
        speaking_ = sound_ = over_ = false;
    }

    // One frame read: the room's level and the phrase follow it, and `phrase` keeps it.
    void Add(const int16_t* frame, size_t count, std::vector<float>& phrase, std::atomic<int>& stage) {
        double sum = 0.0;
        for (size_t i = 0; i < count; ++i) {
            sum += static_cast<double>(frame[i]) * frame[i];
            sound_ |= frame[i] != 0;
            phrase.push_back(frame[i] / 32768.0f);
        }
        const float level = count ? static_cast<float>(std::sqrt(sum / count)) : 0.0f;
        ++frames_;

        if (speaking_) {
            quiet_ = level < std::max(floor_ * kStayOver, kMinLevel) ? quiet_ + 1 : 0;
            over_  = quiet_ >= static_cast<int>(pause_frames_) || phrase.size() >= static_cast<size_t>(kMaxSeconds) * kRate;
            return;
        }
        if (frames_ <= kCalibrationFrames) {
            floor_ += (level - floor_) / frames_;  // the mean of the first frames
            if (frames_ == kCalibrationFrames) {
                stage = SpeechToText::Listening;  // the moment to speak
            }
        } else if (level > std::max(floor_ * kStartOver, kMinLevel)) {
            speaking_ = ++loud_ >= kStartFrames;
            if (speaking_) {
                stage = SpeechToText::Hearing;
            }
        } else {
            loud_ = 0;
            floor_ += (level - floor_) * (level < floor_ ? 0.3f : 0.01f);  // down in ~60 ms, up in ~2 s
        }
        // Before the phrase only the pre-roll is kept.
        const size_t keep = static_cast<size_t>(kPreRollFrames + kStartFrames) * kFrame;
        if (!speaking_ && phrase.size() > keep) {
            phrase.erase(phrase.begin(), phrase.end() - keep);
        }
        over_ = !speaking_ && frames_ >= wait_frames_;
    }

    static std::string Explain(MMRESULT result) {
        switch (result) {
            case MMSYSERR_BADDEVICEID:
            case MMSYSERR_NODRIVER:
                return "No microphone is available: plug one in, or turn it on in Settings > System > Sound.";
            case MMSYSERR_ALLOCATED:
                return "Another program holds the microphone: close it, or end the call it is in, and try again.";
            default:
                return "Windows could not open the microphone (wave input error " + std::to_string(result) + ").";
        }
    }
};
