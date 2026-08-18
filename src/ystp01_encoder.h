#pragma once

#include <Arduino.h>
#include <vector>

namespace ystp01 {

struct Rgb {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

std::vector<uint8_t> buildResource(const Rgb* pixels, uint16_t width, uint16_t height,
                                   float gamma = 1.6f, uint16_t lenValid = 64);

std::vector<std::vector<uint8_t>> buildUploadFrames(const Rgb* pixels, uint16_t width,
                                                    uint16_t height, uint8_t bank1,
                                                    uint16_t seqStart = 1,
                                                    float gamma = 1.6f,
                                                    uint16_t lenValid = 64);

}  // namespace ystp01
