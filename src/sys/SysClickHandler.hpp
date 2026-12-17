#pragma once
#include <algorithm>

#include "sys/SysCursorCoordinator.hpp"

/*
 * ClickHandler - the model's hand on the mouse: clicks, drags and the wheel, at a pixel of the virtual desktop.
 *
 *   ClickHandler mouse(cursor);
 *   mouse.Click(cursor.NormalizedToPixel(x, y));                         // the model's (x, y), 0..1000
 *   mouse.Click(cursor.NormalizedToPixel(x, y), ClickHandler::Left, 2);  // a double click
 *
 * Each action moves the pointer first and then acts: the window under the pointer is the one that gets it.
 * Each returns false when Windows refuses the input: another desktop shows (lock screen, UAC prompt).
 *
 * WARNING: Windows drops, without a word, input to a window of a process with more rights (one run as
 * administrator): the action returns true and nothing happens. Only an agent run as administrator drives those.
 */
class ClickHandler {
public:
    enum Button { Left, Right, Middle };

    explicit ClickHandler(const CursorCoordinator& cursor) : cursor_(cursor) {}

    /*
     * Clicks `button` at `pixel`, `count` times (1 to 3: 2 is a double click, 3 selects a paragraph). `smooth`
     * glides the pointer there.
     *
     * NOTE: the presses go in one SendInput: nothing comes between them, and they fall within the double-click
     * time however short the user set it.
     */
    bool Click(POINT pixel, Button button = Left, int count = 1, bool smooth = false) const {
        if (!(smooth ? cursor_.MoveSmooth(pixel) : cursor_.MoveTo(pixel))) {
            return false;
        }
        count = std::clamp(count, 1, 3);
        INPUT inputs[6] = {};
        for (int i = 0; i < 2 * count; ++i) {
            inputs[i].type       = INPUT_MOUSE;
            inputs[i].mi.dwFlags = Press(button) << (i & 1);   // press, release, press, release...
        }
        return SendInput(2 * count, inputs, sizeof(INPUT)) == static_cast<UINT>(2 * count);
    }

    /*
     * Presses the left button at `from`, glides to `to` and lets go: selecting text, moving a window, a file, a
     * slider.
     *
     * NOTE: a glide, never a jump: a drag starts only once the pointer has moved a few pixels with the button
     * down (SM_CXDRAG), and a jump arrives as a single move.
     */
    bool Drag(POINT from, POINT to, int steps = 20, int duration_ms = 200) const {
        if (!cursor_.MoveTo(from) || !Send(Press(Left))) {
            return false;
        }
        // WARNING: let go even when the glide failed: a button left down turns the next move into a drag.
        const bool moved = cursor_.MoveSmooth(to, steps, duration_ms);
        return Send(Press(Left) << 1) && moved;
    }

    /*
     * Turns the wheel `notches` at `pixel`: positive scrolls up (away from the user), negative down.
     *
     * NOTE: the wheel goes to the window under the pointer (Windows' default since 10: "Scroll inactive windows
     * when I hover over them"), hence the move first. With that setting off it goes to the focused window.
     */
    bool Scroll(POINT pixel, int notches) const {
        return cursor_.MoveTo(pixel) && Send(MOUSEEVENTF_WHEEL, static_cast<DWORD>(notches * WHEEL_DELTA));
    }

private:
    /*
     * The MOUSEEVENTF_ flag that presses `button`. Each release is the next bit up (press << 1): LEFTDOWN 0x02,
     * LEFTUP 0x04, RIGHTDOWN 0x08, RIGHTUP 0x10, MIDDLEDOWN 0x20, MIDDLEUP 0x40.
     *
     * NOTE: SendInput presses the physical button. When the user swapped them (left-handed), the physical
     * right one is the one that does what Left means.
     */
    static DWORD Press(Button button) {
        if (button != Middle && GetSystemMetrics(SM_SWAPBUTTON)) {
            button = button == Left ? Right : Left;
        }
        return MOUSEEVENTF_LEFTDOWN << (2 * button);
    }

    static bool Send(DWORD flags, DWORD data = 0) {
        INPUT input{};
        input.type         = INPUT_MOUSE;
        input.mi.dwFlags   = flags;
        input.mi.mouseData = data;
        return SendInput(1, &input, sizeof(INPUT)) == 1;
    }

    const CursorCoordinator& cursor_;
};
