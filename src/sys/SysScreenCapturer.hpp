#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <iostream>

#include "img/FrameData.hpp"

/*
 * ScreenCapturer - the picture of one monitor, for the model to see (DXGI Desktop Duplication).
 *
 *   ScreenCapturer capturer;
 *   FrameData      frame;
 *   if (capturer.Grab(frame)) {
 *       ... Img_EncodePNG(frame) to the model (img/Img.hpp) ...
 *       CursorCoordinator coordinator(capturer.MonitorRect());   // its answer, 0..1000, back to pixels
 *   }
 *
 * The picture is in the monitor's physical pixels, top row first. The GPU keeps the desktop; Grab copies it to
 * a texture the CPU can read, then to the frame.
 *
 * NOTE: the process must be per-monitor DPI aware (the window is: ImGui_ImplWin32_EnableDpiAwareness), or
 * Windows gives a scaled MonitorRect and cursor positions while the picture keeps its physical size, and the
 * clicks land off target.
 *
 * NOTE: the mouse pointer is not in the picture: Desktop Duplication hands it over apart.
 *
 * WARNING: a monitor turned to portrait comes sideways: the picture is in the panel's own orientation.
 *
 * Needs d3d11 and dxgi at link time.
 */
class ScreenCapturer {
public:
    // `monitor`: the one the first Grab starts on, when Init is not called (see Init).
    explicit ScreenCapturer(uint32_t monitor = 0) : monitor_(monitor) {}
    ScreenCapturer(const ScreenCapturer&)            = delete;
    ScreenCapturer& operator=(const ScreenCapturer&) = delete;

    /*
     * Starts duplicating monitor `monitor`, counted across every GPU in Windows' order (0 is usually the main
     * one). False when there is no such monitor or Windows refuses, the reason on stderr. Grab calls it when
     * needed, on the constructor's monitor: call it first only to change monitor or to know at once whether it
     * works.
     *
     * NOTE: the device goes on the GPU the monitor is plugged into: DuplicateOutput refuses a monitor of another
     * GPU (DXGI_ERROR_UNSUPPORTED), as on laptops with two.
     */
    bool Init(uint32_t monitor = 0) {
        Shutdown();
        monitor_ = monitor;

        ComPtr<IDXGIFactory1> factory;
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<IDXGIOutput>   output;
        HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.GetAddressOf()));
        if (FAILED(hr)) {
            return Fail("CreateDXGIFactory1", hr);
        }
        // `monitor` counts down over each GPU's monitors. A GPU that runs out of them leaves `output` empty.
        for (UINT a = 0; !output && factory->EnumAdapters1(a, &adapter) == S_OK; ++a) {
            for (UINT o = 0; adapter->EnumOutputs(o, &output) == S_OK; ++o) {
                if (monitor-- == 0) {
                    break;
                }
            }
        }
        if (!output) {
            std::cerr << "[ScreenCapturer] no monitor " << monitor_ << "\n";
            return false;
        }

        DXGI_OUTPUT_DESC desc;
        output->GetDesc(&desc);
        monitor_rect_ = desc.DesktopCoordinates;

        // D3D_DRIVER_TYPE_UNKNOWN: the adapter is given.
        hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                               &device_, nullptr, &context_);
        if (FAILED(hr)) {
            return Fail("D3D11CreateDevice", hr);
        }

        /*
         * E_ACCESSDENIED while Windows shows its secure desktop (UAC prompt, lock screen, Ctrl+Alt+Del) or when
         * the process has no desktop (a service). DXGI_ERROR_NOT_CURRENTLY_AVAILABLE when too many programs
         * already duplicate this monitor.
         */
        ComPtr<IDXGIOutput1> output1;
        if (FAILED(hr = output.As(&output1)) || FAILED(hr = output1->DuplicateOutput(device_.Get(), &duplication_))) {
            return Fail("DuplicateOutput", hr);
        }
        return true;
    }

    void Shutdown() {
        staging_.Reset();
        duplication_.Reset();
        context_.Reset();
        device_.Reset();
    }

    /*
     * What the monitor shows now, into `frame`. False when there is no picture to give, the reason on stderr.
     *
     * Desktop Duplication hands out a frame only when the screen or the mouse pointer changed: when neither did
     * within `wait_ms`, the last picture, still in staging_, is what the monitor shows.
     *
     * Windows ends the duplication on a desktop switch (UAC prompt, lock screen) and on a display change
     * (resolution, monitor unplugged): Grab starts it again, and fails until Windows lets it.
     */
    bool Grab(FrameData& frame, uint32_t wait_ms = 50) {
        if (!duplication_ && !Init(monitor_)) {
            return false;
        }

        /*
         * A frame with LastPresentTime 0 only moved the mouse pointer: its texture is no picture. The first one
         * after DuplicateOutput is such a frame, and black; the whole desktop follows it within a few ms. So
         * without a picture yet, take frames until it comes: a few, in case the pointer keeps moving.
         */
        D3D11_TEXTURE2D_DESC desc;
        for (int frames = 0; frames < 8; ++frames) {
            ComPtr<IDXGIResource>   resource;
            DXGI_OUTDUPL_FRAME_INFO info;
            HRESULT hr = duplication_->AcquireNextFrame(wait_ms, &info, &resource);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
                break;
            }
            if (hr == DXGI_ERROR_ACCESS_LOST) {
                if (!Init(monitor_)) {
                    return false;
                }
                continue;
            }
            if (FAILED(hr)) {
                return Fail("AcquireNextFrame", hr);
            }
            if (info.LastPresentTime.QuadPart != 0) {
                ComPtr<ID3D11Texture2D> texture;
                resource.As(&texture);
                // Made on the first picture, the size and format (B8G8R8A8) of the desktop's texture.
                if (!staging_) {
                    texture->GetDesc(&desc);
                    desc.Usage          = D3D11_USAGE_STAGING;
                    desc.BindFlags      = 0;
                    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    desc.MiscFlags      = 0;
                    if (FAILED(hr = device_->CreateTexture2D(&desc, nullptr, &staging_))) {
                        return Fail("CreateTexture2D", hr);
                    }
                }
                // NOTE: the frame goes back to Windows at once: the GPU runs the copy, queued first, before it.
                context_->CopyResource(staging_.Get(), texture.Get());
            }
            duplication_->ReleaseFrame();
            if (staging_) {
                break;
            }
        }

        // No staging_: the screen has not given its first picture yet.
        D3D11_MAPPED_SUBRESOURCE mapped;
        if (!staging_ || FAILED(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped))) {
            return false;
        }
        staging_->GetDesc(&desc);
        frame.width  = desc.Width;
        frame.height = desc.Height;
        frame.bgra_pixels.resize(static_cast<size_t>(desc.Width) * desc.Height * 4);
        // Row by row: the GPU pads each row to RowPitch bytes.
        for (UINT y = 0; y < desc.Height; ++y) {
            std::memcpy(&frame.bgra_pixels[static_cast<size_t>(y) * desc.Width * 4],
                        static_cast<const uint8_t*>(mapped.pData) + static_cast<size_t>(y) * mapped.RowPitch,
                        static_cast<size_t>(desc.Width) * 4);
        }
        context_->Unmap(staging_.Get(), 0);
        return true;
    }

    /*
     * Where the monitor sits on the virtual desktop, in physical pixels: what CursorCoordinator maps the model's
     * coordinates into.
     *
     * NOTE: it changes when Grab starts again after a display change: take it with each picture.
     */
    RECT MonitorRect() const { return monitor_rect_; }

private:
    template <class T>
    using ComPtr = Microsoft::WRL::ComPtr<T>;

    // Reports the step that failed and drops the duplication: the next Grab starts it again.
    bool Fail(const char* step, HRESULT hr) {
        std::cerr << "[ScreenCapturer] " << step << " failed (0x" << std::hex << static_cast<unsigned long>(hr)
                  << std::dec << ")\n";
        Shutdown();
        return false;
    }

    ComPtr<ID3D11Device>           device_;
    ComPtr<ID3D11DeviceContext>    context_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    ComPtr<ID3D11Texture2D>        staging_;       // the last picture, for the CPU; empty until the first
    RECT                           monitor_rect_{};
    uint32_t                       monitor_ = 0;
};
