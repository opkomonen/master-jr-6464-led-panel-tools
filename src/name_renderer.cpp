#include "name_renderer.h"

#include <ctype.h>

namespace {

static const uint8_t GLYPH_SPACE[7] = {0, 0, 0, 0, 0, 0, 0};
static const uint8_t GLYPH_A[7] = {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
static const uint8_t GLYPH_B[7] = {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E};
static const uint8_t GLYPH_C[7] = {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
static const uint8_t GLYPH_D[7] = {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E};
static const uint8_t GLYPH_E[7] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
static const uint8_t GLYPH_F[7] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10};
static const uint8_t GLYPH_G[7] = {0x0E, 0x11, 0x10, 0x13, 0x11, 0x11, 0x0F};
static const uint8_t GLYPH_H[7] = {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
static const uint8_t GLYPH_I[7] = {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E};
static const uint8_t GLYPH_J[7] = {0x01, 0x01, 0x01, 0x01, 0x11, 0x11, 0x0E};
static const uint8_t GLYPH_K[7] = {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11};
static const uint8_t GLYPH_L[7] = {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
static const uint8_t GLYPH_M[7] = {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11};
static const uint8_t GLYPH_N[7] = {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
static const uint8_t GLYPH_O[7] = {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
static const uint8_t GLYPH_P[7] = {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10};
static const uint8_t GLYPH_Q[7] = {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D};
static const uint8_t GLYPH_R[7] = {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
static const uint8_t GLYPH_S[7] = {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E};
static const uint8_t GLYPH_T[7] = {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
static const uint8_t GLYPH_U[7] = {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
static const uint8_t GLYPH_V[7] = {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04};
static const uint8_t GLYPH_W[7] = {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A};
static const uint8_t GLYPH_X[7] = {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11};
static const uint8_t GLYPH_Y[7] = {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04};
static const uint8_t GLYPH_Z[7] = {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F};

const uint8_t* glyph(char c) {
    switch (c) {
        case 'A': return GLYPH_A;
        case 'B': return GLYPH_B;
        case 'C': return GLYPH_C;
        case 'D': return GLYPH_D;
        case 'E': return GLYPH_E;
        case 'F': return GLYPH_F;
        case 'G': return GLYPH_G;
        case 'H': return GLYPH_H;
        case 'I': return GLYPH_I;
        case 'J': return GLYPH_J;
        case 'K': return GLYPH_K;
        case 'L': return GLYPH_L;
        case 'M': return GLYPH_M;
        case 'N': return GLYPH_N;
        case 'O': return GLYPH_O;
        case 'P': return GLYPH_P;
        case 'Q': return GLYPH_Q;
        case 'R': return GLYPH_R;
        case 'S': return GLYPH_S;
        case 'T': return GLYPH_T;
        case 'U': return GLYPH_U;
        case 'V': return GLYPH_V;
        case 'W': return GLYPH_W;
        case 'X': return GLYPH_X;
        case 'Y': return GLYPH_Y;
        case 'Z': return GLYPH_Z;
        default: return GLYPH_SPACE;
    }
}

String asciiUpper(const char* text) {
    String out;
    const uint8_t* p = reinterpret_cast<const uint8_t*>(text);
    while (*p) {
        uint8_t c = *p++;
        if (c == 0xC3 && *p) {
            uint8_t next = *p++;
            if (next == 0x84 || next == 0xA4) c = 'A';      // Ä ä
            else if (next == 0x96 || next == 0xB6) c = 'O'; // Ö ö
            else c = ' ';
        }
        if (c >= 'a' && c <= 'z') c -= 32;
        if ((c >= 'A' && c <= 'Z') || c == ' ') out += (char)c;
    }
    out.trim();
    return out;
}

void clear(ystp01::Rgb* pixels) {
    for (size_t idx = 0; idx < 64 * 64; idx++) pixels[idx] = {0, 0, 0};
}

void setPixel(ystp01::Rgb* pixels, int x, int y, ystp01::Rgb color) {
    if (x < 0 || x >= 64 || y < 0 || y >= 64) return;
    pixels[y * 64 + x] = color;
}

int lineWidth(const String& text, int scale, int spacing) {
    if (text.length() == 0) return 0;
    return (int)text.length() * 5 * scale + ((int)text.length() - 1) * spacing;
}

void fitScaleAndSpacing(const String* lines, int count, int& scaleOut, int& spacingOut) {
    for (int scale = 8; scale >= 1; scale--) {
        for (int spacing = scale; spacing >= 0; spacing--) {
            int maxWidth = 0;
            for (int idx = 0; idx < count; idx++) maxWidth = max(maxWidth, lineWidth(lines[idx], scale, spacing));
            int totalHeight = count * 7 * scale + (count - 1) * scale;
            if (maxWidth <= 64 && totalHeight <= 64) {
                scaleOut = scale;
                spacingOut = spacing;
                return;
            }
        }
    }
    scaleOut = 1;
    spacingOut = 0;
}

void drawGlyph(ystp01::Rgb* pixels, char c, int x, int y, int scale, ystp01::Rgb color) {
    const uint8_t* rows = glyph(c);
    for (int gy = 0; gy < 7; gy++) {
        for (int gx = 0; gx < 5; gx++) {
            if (!(rows[gy] & (1 << (4 - gx)))) continue;
            for (int sy = 0; sy < scale; sy++) {
                for (int sx = 0; sx < scale; sx++) setPixel(pixels, x + gx * scale + sx, y + gy * scale + sy, color);
            }
        }
    }
}

void drawLine(ystp01::Rgb* pixels, const String& text, int y, int scale, int spacing, ystp01::Rgb color) {
    int x = (64 - lineWidth(text, scale, spacing)) / 2;
    for (uint16_t idx = 0; idx < text.length(); idx++) {
        drawGlyph(pixels, text[idx], x, y, scale, color);
        x += 5 * scale + spacing;
    }
}

void drawCenteredLines(ystp01::Rgb* pixels, const String* lines, int count, ystp01::Rgb color) {
    int scale;
    int spacing;
    fitScaleAndSpacing(lines, count, scale, spacing);
    int totalHeight = count * 7 * scale + (count - 1) * scale;
    int y = (64 - totalHeight) / 2;
    for (int idx = 0; idx < count; idx++) {
        drawLine(pixels, lines[idx], y, scale, spacing, color);
        y += 8 * scale;
    }
}

void splitLastName(const String& last, String& top, String& bottom) {
    int midpoint = (last.length() + 1) / 2;
    top = last.substring(0, midpoint);
    bottom = last.substring(midpoint);
}

}  // namespace

void renderLastNameImage(const PersonName& person, ystp01::Rgb* pixels) {
    clear(pixels);
    String top;
    String bottom;
    splitLastName(asciiUpper(person.last), top, bottom);
    String lines[2] = {top, bottom};
    drawCenteredLines(pixels, lines, bottom.length() ? 2 : 1, {255, 255, 255});
}

void renderFullNameImage(const PersonName& person, ystp01::Rgb* pixels) {
    clear(pixels);
    String lines[2] = {asciiUpper(person.first), asciiUpper(person.last)};
    drawCenteredLines(pixels, lines, 2, {255, 230, 0});
}

String displayName(const PersonName& person) {
    return String(person.first) + " " + person.last;
}
