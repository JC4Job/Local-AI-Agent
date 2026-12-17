#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <thread>

/*
 * CursorCoordinator - where the model points, as a pixel, and the mouse pointer moved there.
 *
 *   CursorCoordinator cursor(capturer.MonitorRect());
 *   cursor.MoveSmooth(cursor.NormalizedToPixel(500, 500));   // the middle of the monitor the model sees
 *
 * The model answers in 0..1000 on the picture it saw (ScreenCapturer, Img_EncodePNG): fractions of the monitor,
 * whatever size the picture was shrunk to. NormalizedToPixel turns them into a pixel of the virtual desktop
 * (every monitor, the main one's top left at 0,0), the coordinates the rest of Windows uses.
 *
 * NOTE: the process must be per-monitor DPI aware, as for ScreenCapturer: otherwise Windows scales these
 * pixels, and they no longer match the picture's.
 */
class CursorCoordinator {
public:
    explicit CursorCoordinator(RECT monitor_rect) : monitor_rect_(monitor_rect) {}

    // The monitor the model sees: ScreenCapturer::MonitorRect with each picture, as it changes with the display.
    void SetMonitorRect(RECT monitor_rect) { monitor_rect_ = monitor_rect; }

    /*
     * The pixel at the model's (x, y), 0..1000 across the monitor. 1000 is the monitor's last pixel, not the
     * first of the one next to it, and values out of range are clamped: a model asked for 0..1000 still
     * answers 1003 now and then.
     */
    POINT NormalizedToPixel(int x, int y) const {
        return {monitor_rect_.left + std::clamp(x, 0, 1000) * (monitor_rect_.right - monitor_rect_.left - 1) / 1000,
                monitor_rect_.top + std::clamp(y, 0, 1000) * (monitor_rect_.bottom - monitor_rect_.top - 1) / 1000};
    }

    /*
     * The model's (x, y) at `pixel`, NormalizedToPixel backwards: to tell the model where the pointer is, as the
     * picture does not show it. Out of 0..1000 when the pixel is on another monitor.
     */
    POINT PixelToNormalized(POINT pixel) const {
        return {(pixel.x - monitor_rect_.left) * 1000 / std::max(1L, monitor_rect_.right - monitor_rect_.left - 1),
                (pixel.y - monitor_rect_.top) * 1000 / std::max(1L, monitor_rect_.bottom - monitor_rect_.top - 1)};
    }

    // Where the mouse pointer is now.
    POINT Position() const {
        POINT pixel{};
        GetCursorPos(&pixel);
        return pixel;
    }

    /*
     * Puts the pointer on `pixel` at once. False when Windows refuses the input: another desktop shows (lock
     * screen, UAC prompt).
     *
     * NOTE: SendInput rather than SetCursorPos: a real move, which windows see the way they see the user's.
     */
    bool MoveTo(POINT pixel) const {
        INPUT input{};
        input.type       = INPUT_MOUSE;
        input.mi.dx      = Absolute(pixel.x - GetSystemMetrics(SM_XVIRTUALSCREEN), GetSystemMetrics(SM_CXVIRTUALSCREEN));
        input.mi.dy      = Absolute(pixel.y - GetSystemMetrics(SM_YVIRTUALSCREEN), GetSystemMetrics(SM_CYVIRTUALSCREEN));
        input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        return SendInput(1, &input, sizeof(INPUT)) == 1;
    }

    /*
     * Glides the pointer from where it is to `pixel`, in `steps` moves over `duration_ms`: for what reacts to
     * the way there and not only to the arrival, as menus that open on hover and drags.
     */
    bool MoveSmooth(POINT pixel, int steps = 15, int duration_ms = 120) const {
        const POINT from = Position();
        for (int i = 1; i <= steps; ++i) {
            if (!MoveTo({from.x + (pixel.x - from.x) * i / steps, from.y + (pixel.y - from.y) * i / steps})) {
                return false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(duration_ms / steps));
        }
        return steps > 0 || MoveTo(pixel);
    }

private:
    /*
     * `offset` pixels into the virtual desktop, `size` wide, in SendInput's 0..65535. Windows turns that back
     * into the pixel absolute * size / 65536, rounded down: round up here, or the pointer lands one pixel
     * short. (Dividing by size - 1 instead missed 1 pixel in 25 on a 1920x1080 screen.)
     */
    static LONG Absolute(int offset, int size) {
        return static_cast<LONG>((static_cast<long long>(offset) * 65536 + size - 1) / size);
    }

    RECT monitor_rect_;
};
