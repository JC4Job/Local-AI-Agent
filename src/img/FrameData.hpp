#pragma once
#include <cstdint>
#include <vector>

// A picture of the screen: width * height pixels, 4 bytes each (B, G, R, A), top row first, no padding between rows.
struct FrameData {
    uint32_t width  = 0;
    uint32_t height = 0;
    std::vector<uint8_t> bgra_pixels;
};
