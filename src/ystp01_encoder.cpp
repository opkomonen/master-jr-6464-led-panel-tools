#include "ystp01_encoder.h"

#include <math.h>

namespace ystp01 {
namespace {

uint8_t gammaTable[256];
float gammaCached = -1.0f;

uint16_t divCeil(uint16_t value, uint16_t divisor) {
    return (value + divisor - 1) / divisor;
}

void writeLe(std::vector<uint8_t>& out, uint32_t value, uint8_t size) {
    for (uint8_t idx = 0; idx < size; idx++) out.push_back((value >> (8 * idx)) & 0xFF);
}

void patchLe(std::vector<uint8_t>& out, size_t offset, uint32_t value, uint8_t size) {
    for (uint8_t idx = 0; idx < size; idx++) out[offset + idx] = (value >> (8 * idx)) & 0xFF;
}

void ensureGamma(float gamma) {
    if (fabsf(gamma - gammaCached) < 0.0001f) return;
    for (uint16_t value = 0; value < 256; value++) {
        float corrected = powf((value + 0.5f) / 256.0f, gamma) * 256.0f - 0.5f;
        if (corrected < 0) corrected = 0;
        if (corrected > 255) corrected = 255;
        gammaTable[value] = (uint8_t)corrected;
    }
    gammaCached = gamma;
}

uint32_t internalColor(const Rgb& pixel) {
    // Mirrors the APK BMP path: pixels are considered internally as B,G,R,
    // then palette entries are written little-endian back to R,G,B bytes.
    return ((uint32_t)gammaTable[pixel.b] << 16) |
           ((uint32_t)gammaTable[pixel.g] << 8) |
           (uint32_t)gammaTable[pixel.r];
}

int paletteIndex(const std::vector<uint32_t>& palette, uint32_t color) {
    for (size_t idx = 0; idx < palette.size(); idx++) {
        if (palette[idx] == color) return (int)idx;
    }
    return -1;
}

uint8_t chooseBitDepth(const Rgb* pixels, uint16_t width, uint16_t height,
                       std::vector<uint32_t>& palette) {
    uint8_t bitDepth = 1;
    uint16_t limit = 1 << bitDepth;
    palette.clear();

    for (uint16_t y = 0; y < height; y++) {
        for (uint16_t x = 0; x < width; x++) {
            uint32_t color = internalColor(pixels[y * width + x]);
            if (paletteIndex(palette, color) >= 0) continue;
            palette.push_back(color);
            if (palette.size() > limit) {
                bitDepth <<= 1;
                if (bitDepth > 8) {
                    palette.clear();
                    return 24;
                }
                limit = 1 << bitDepth;
            }
        }
    }
    return bitDepth;
}

void appendVendorLen(std::vector<uint8_t>& out, uint16_t len) {
    if (len < 128) {
        out.push_back((uint8_t)len);
    } else if (len < 256) {
        out.push_back(129);
        out.push_back((uint8_t)len);
    } else {
        out.push_back(130);
        writeLe(out, len, 2);
    }
}

std::vector<uint8_t> buildAa55Frame(uint16_t seq, uint8_t major, uint8_t minor,
                                    const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> frame;
    frame.reserve(payload.size() + 13);
    frame.push_back(0xAA);
    frame.push_back(0x55);
    frame.push_back(0xFF);
    frame.push_back(0xFF);
    uint16_t declaredLen = payload.size() + 2 + 1 + 1 + 1 + 2;
    writeLe(frame, declaredLen, 2);
    writeLe(frame, seq, 2);
    frame.push_back(0xC1);
    frame.push_back(major);
    frame.push_back(minor);
    frame.insert(frame.end(), payload.begin(), payload.end());

    uint16_t checksum = 0;
    for (uint8_t value : frame) checksum += value;
    writeLe(frame, checksum, 2);
    return frame;
}

std::vector<uint8_t> programHeaderPayload(uint8_t bank0, uint16_t width, uint16_t height) {
    std::vector<uint8_t> out = {
        0x02, 0x00, 0x01,
        0x09, 0x01, 0x01,
        0x0C, 0x01, bank0,
        0x1C, 0x06, 0x00, 0x01, 0xFF, 0x7F, 0x03, 0x00,
        0x0D, 0x01, 0x00,
        0x1D, 0x09,
        0x00, 0x00, 0x00, 0x00,
    };
    writeLe(out, width, 2);
    writeLe(out, height, 2);
    out.push_back(0x00);
    return out;
}

std::vector<uint8_t> combinedProgramHeaderPayload(uint8_t bank0, uint16_t width, uint16_t height) {
    std::vector<uint8_t> out = programHeaderPayload(bank0, width, height);
    out[2] = bank0;
    return out;
}

std::vector<uint8_t> graphicItemPayload(uint8_t bank0) {
    return {
        0x01, 0x01,
        0x0C, 0x01, bank0,
        0x0D, 0x01, 0x00,
        0x0E, 0x01, 0x00,
        0x14, 0x03, 0x01, 0x0D, 0x00,
        0x11, 0x04, 0x00, 0x01, 0x00, 0x0A,
    };
}

std::vector<uint8_t> resourceChunkPayload(uint8_t bank0, uint16_t count, uint16_t index,
                                          const uint8_t* body, uint16_t bodyLen) {
    std::vector<uint8_t> out = {
        0x01, 0x01,
        0x0C, 0x01, bank0,
        0x0D, 0x01, 0x00,
        0x0E, 0x01, 0x00,
        0x12, 0x07,
    };
    writeLe(out, count, 2);
    writeLe(out, index, 2);
    writeLe(out, 960, 2);
    out.push_back(0x00);
    out.push_back(0x13);
    appendVendorLen(out, bodyLen);
    out.insert(out.end(), body, body + bodyLen);
    return out;
}

}  // namespace

std::vector<uint8_t> buildResource(const Rgb* pixels, uint16_t width, uint16_t height,
                                   float gamma, uint16_t lenValid) {
    ensureGamma(gamma);

    std::vector<uint32_t> palette;
    uint8_t bitDepth = chooseBitDepth(pixels, width, height, palette);
    uint16_t rowBytes = divCeil(width * bitDepth, 8);
    uint16_t paletteLen = bitDepth <= 8 ? 3 * (1 << bitDepth) : 0;

    std::vector<uint8_t> resource;
    resource.resize(15 + paletteLen + rowBytes * height);
    resource[0] = 'Y';
    resource[1] = 'S';
    resource[2] = 'T';
    resource[3] = 'P';
    resource[4] = '0';
    resource[5] = '1';
    patchLe(resource, 6, width, 2);
    patchLe(resource, 8, height, 2);
    patchLe(resource, 10, 1, 2);
    patchLe(resource, 12, lenValid, 2);
    resource[14] = bitDepth;

    for (size_t idx = 0; idx < palette.size(); idx++) {
        uint32_t color = palette[idx];
        size_t offset = 15 + 3 * idx;
        resource[offset] = color & 0xFF;
        resource[offset + 1] = (color >> 8) & 0xFF;
        resource[offset + 2] = (color >> 16) & 0xFF;
    }

    size_t out = 15 + paletteLen;
    if (bitDepth == 24) {
        for (uint16_t y = 0; y < height; y++) {
            for (uint16_t x = 0; x < width; x++) {
                const Rgb& pixel = pixels[y * width + x];
                resource[out++] = gammaTable[pixel.r];
                resource[out++] = gammaTable[pixel.g];
                resource[out++] = gammaTable[pixel.b];
            }
        }
        return resource;
    }

    for (uint16_t y = 0; y < height; y++) {
        uint8_t acc = 0;
        uint8_t usedBits = 0;
        for (uint16_t x = 0; x < width; x++) {
            uint32_t color = internalColor(pixels[y * width + x]);
            int idx = paletteIndex(palette, color);
            acc |= ((uint8_t)idx) << usedBits;
            usedBits += bitDepth;
            if (usedBits == 8) {
                resource[out++] = acc;
                acc = 0;
                usedBits = 0;
            }
        }
        if (usedBits > 0) resource[out++] = acc;
    }
    return resource;
}

std::vector<std::vector<uint8_t>> buildUploadFrames(const Rgb* pixels, uint16_t width,
                                                    uint16_t height, uint8_t bank1,
                                                    uint16_t seqStart, float gamma,
                                                    uint16_t lenValid) {
    std::vector<std::vector<uint8_t>> frames;
    if (bank1 < 1) return frames;
    uint8_t bank0 = bank1 - 1;
    std::vector<uint8_t> resource = buildResource(pixels, width, height, gamma, lenValid);
    uint16_t chunkCount = divCeil(resource.size(), 960);

    if (chunkCount == 1) {
        std::vector<uint8_t> payload = combinedProgramHeaderPayload(bank0, width, height);
        std::vector<uint8_t> item = graphicItemPayload(bank0);
        std::vector<uint8_t> chunk = resourceChunkPayload(bank0, chunkCount, 0, resource.data(), resource.size());
        payload.push_back(0x09);
        payload.insert(payload.end(), item.begin(), item.end());
        payload.push_back(0x09);
        payload.insert(payload.end(), chunk.begin(), chunk.end());
        frames.push_back(buildAa55Frame(seqStart, 0x02, 0x08, payload));
        return frames;
    }

    frames.push_back(buildAa55Frame(seqStart, 0x02, 0x08, programHeaderPayload(bank0, width, height)));
    frames.push_back(buildAa55Frame(seqStart + 1, 0x02, 0x09, graphicItemPayload(bank0)));
    for (uint16_t index = 0; index < chunkCount; index++) {
        size_t start = (size_t)index * 960;
        uint16_t bodyLen = (uint16_t)min((size_t)960, resource.size() - start);
        frames.push_back(buildAa55Frame(
            seqStart + 2 + index,
            0x02,
            0x09,
            resourceChunkPayload(bank0, chunkCount, index, resource.data() + start, bodyLen)
        ));
    }
    return frames;
}

}  // namespace ystp01
