#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <functional>
#include <future>
#include <thread>

/*
 * HotKey - one key of the keyboard that calls `on_press` while this lives, whatever window is in front: the
 * user's key to take the computer back from the agent.
 *
 *   const HotKey back(VK_PAUSE, [&] { agent.Cancel(); });
 *   if (!back.Held()) { ... another program has the key ... }
 *
 * The key is Windows' hot key (RegisterHotKey), on a thread of its own that waits for it. The window in front
 * never sees the key, and nothing else of the keyboard or the mouse counts.
 *
 * WARNING: `on_press` runs on that thread. A program's SendInput of the key is a press too: whatever types for
 * the user (KeyboardHandler) must never press it.
 *
 * WARNING: one holder of a key at a time in all of Windows: Held() is false while another program, or another
 * HotKey, has it.
 */
class HotKey {
public:
    HotKey(UINT vk, std::function<void()> on_press) {
        // NOTE: the promise is the thread's, so it outlives its own set_value; the constructor waits on the answer
        std::promise<bool> held;
        std::future<bool>  answer = held.get_future();
        thread_ = std::thread([this, vk, held = std::move(held), on_press = std::move(on_press)]() mutable {
            MSG msg;
            PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);  // the thread's queue, before WM_QUIT can come
            thread_id_ = GetCurrentThreadId();
            // NOTE: MOD_NOREPEAT: a key held down is one press, not one for each of its repeats
            if (!RegisterHotKey(nullptr, kId, MOD_NOREPEAT, vk)) {
                held.set_value(false);
                return;
            }
            held.set_value(true);
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                if (msg.message == WM_HOTKEY) {
                    on_press();
                }
            }
            UnregisterHotKey(nullptr, kId);
        });
        held_ = answer.get();
    }

    ~HotKey() {
        if (held_) {
            PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
        }
        thread_.join();
    }

    HotKey(const HotKey&)            = delete;
    HotKey& operator=(const HotKey&) = delete;

    // The key is this one's; false when another program has it, and then `on_press` never comes.
    bool Held() const { return held_; }

private:
    static constexpr int kId = 1;  // the thread's only hot key; ids are each thread's own

    std::thread thread_;
    DWORD       thread_id_ = 0;  // written by the thread before `held`, read after it
    bool        held_      = false;
};
