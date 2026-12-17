#pragma once
// Pictures for the model: a screen frame made small and encoded the way a vision model's API takes it.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

#include "img/FrameData.hpp"

/*
 * `frame` as a PNG file, shrunk to fit `max_side` pixels on its longest side (0: full size). Empty when WIC
 * cannot make it.
 *
 * The shape stays the same, so the model's 0..1000 coordinates on the small picture are the same fractions of
 * the monitor, and CursorCoordinator maps them back to full-size pixels. PNG rather than JPEG: lossless keeps
 * small text sharp, and the model has to read it.
 *
 * NOTE: alpha is dropped (32bppBGR): Desktop Duplication leaves it undefined, and a PNG would keep it as holes.
 *
 * NOTE: WIC is COM. COM is started on this thread for the call and stopped after, unless the thread already had
 * it, in any apartment (RPC_E_CHANGED_MODE serves as well): the agent's worker threads have none.
 *
 * Needs windowscodecs and ole32 at link time.
 */
inline std::vector<uint8_t> Img_EncodePNG(const FrameData& frame, uint32_t max_side = 1280) {
    using Microsoft::WRL::ComPtr;
    if (frame.width == 0 || frame.height == 0 ||
        frame.bgra_pixels.size() != static_cast<size_t>(frame.width) * frame.height * 4) {
        return {};
    }
    const double scale = max_side ? std::min(1.0, static_cast<double>(max_side) / std::max(frame.width, frame.height))
                                  : 1.0;

    std::vector<uint8_t> png;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {   // the COM objects go before CoUninitialize
        ComPtr<IWICImagingFactory>    wic;
        ComPtr<IWICBitmap>            bitmap;
        ComPtr<IWICBitmapScaler>      scaler;
        ComPtr<IStream>               stream;
        ComPtr<IWICBitmapEncoder>     encoder;
        ComPtr<IWICBitmapFrameEncode> page;
        // 24bppBGR: what the PNG encoder writes; the frame takes the encoder's pick when it would not.
        WICPixelFormatGUID            format = GUID_WICPixelFormat24bppBGR;
        STATSTG                       stat;
        /*
         * Fant averages every pixel a small one covers: text and 1-pixel lines stay legible when the picture
         * shrinks, where bilinear skips pixels and breaks them.
         */
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       __uuidof(IWICImagingFactory), reinterpret_cast<void**>(wic.GetAddressOf()))) &&
            SUCCEEDED(wic->CreateBitmapFromMemory(frame.width, frame.height, GUID_WICPixelFormat32bppBGR,
                                                  frame.width * 4, static_cast<UINT>(frame.bgra_pixels.size()),
                                                  const_cast<BYTE*>(frame.bgra_pixels.data()), &bitmap)) &&
            SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(bitmap.Get(),
                                         std::max(1u, static_cast<UINT>(frame.width * scale + 0.5)),
                                         std::max(1u, static_cast<UINT>(frame.height * scale + 0.5)),
                                         WICBitmapInterpolationModeFant)) &&
            SUCCEEDED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) &&
            SUCCEEDED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
            SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(encoder->CreateNewFrame(&page, nullptr)) &&
            SUCCEEDED(page->Initialize(nullptr)) &&
            SUCCEEDED(page->SetPixelFormat(&format)) &&
            SUCCEEDED(page->WriteSource(scaler.Get(), nullptr)) &&
            SUCCEEDED(page->Commit()) &&
            SUCCEEDED(encoder->Commit()) &&
            SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME)) &&
            SUCCEEDED(stream->Seek(LARGE_INTEGER{}, STREAM_SEEK_SET, nullptr))) {
            png.resize(static_cast<size_t>(stat.cbSize.QuadPart));
            if (FAILED(stream->Read(png.data(), static_cast<ULONG>(png.size()), nullptr))) {
                png.clear();
            }
        }
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    return png;
}

/*
 * `bytes` in base64 (RFC 4648, '=' padded): how JSON carries a picture. Ollama takes it in a message's "images":
 *
 *   {"role": "user", "content": "The screen now.", "images": [Img_Base64(Img_EncodePNG(frame))]}
 */
inline std::string Img_Base64(const std::vector<uint8_t>& bytes) {
    static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    // Three bytes are 24 bits, four digits of 6. Past the end the bits are zero and the digits '='.
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const uint32_t n = bytes[i] << 16 | (i + 1 < bytes.size() ? bytes[i + 1] << 8 : 0) |
                           (i + 2 < bytes.size() ? bytes[i + 2] : 0);
        out += digits[n >> 18];
        out += digits[n >> 12 & 63];
        out += i + 1 < bytes.size() ? digits[n >> 6 & 63] : '=';
        out += i + 2 < bytes.size() ? digits[n & 63] : '=';
    }
    return out;
}
