#!/usr/bin/env python3
from __future__ import annotations

from PIL import Image


GLYPHS = {
    " ": [0, 0, 0, 0, 0, 0, 0],
    "A": [0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11],
    "B": [0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E],
    "C": [0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E],
    "D": [0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E],
    "E": [0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F],
    "F": [0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10],
    "G": [0x0E, 0x11, 0x10, 0x13, 0x11, 0x11, 0x0F],
    "H": [0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11],
    "I": [0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E],
    "J": [0x01, 0x01, 0x01, 0x01, 0x11, 0x11, 0x0E],
    "K": [0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11],
    "L": [0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F],
    "M": [0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11],
    "N": [0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11],
    "O": [0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E],
    "P": [0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10],
    "Q": [0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D],
    "R": [0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11],
    "S": [0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E],
    "T": [0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04],
    "U": [0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E],
    "V": [0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04],
    "W": [0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A],
    "X": [0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11],
    "Y": [0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04],
    "Z": [0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F],
}


def ascii_upper(text: str) -> str:
    return "".join(ch for ch in text.upper().replace("Ä", "A").replace("Ö", "O") if "A" <= ch <= "Z" or ch == " ").strip()


def line_width(text: str, scale: int, spacing: int) -> int:
    return 0 if not text else len(text) * 5 * scale + (len(text) - 1) * spacing


def fit_scale_and_spacing(lines: list[str]) -> tuple[int, int]:
    for scale in range(8, 0, -1):
        for spacing in range(scale, -1, -1):
            max_width = max((line_width(line, scale, spacing) for line in lines), default=0)
            total_height = len(lines) * 7 * scale + (len(lines) - 1) * scale
            if max_width <= 64 and total_height <= 64:
                return scale, spacing
    return 1, 0


def draw_glyph(image: Image.Image, ch: str, x: int, y: int, scale: int, color: tuple[int, int, int]) -> None:
    rows = GLYPHS.get(ch, GLYPHS[" "])
    for gy, row in enumerate(rows):
        for gx in range(5):
            if not (row & (1 << (4 - gx))):
                continue
            for sy in range(scale):
                for sx in range(scale):
                    px = x + gx * scale + sx
                    py = y + gy * scale + sy
                    if 0 <= px < 64 and 0 <= py < 64:
                        image.putpixel((px, py), color)


def draw_line(image: Image.Image, text: str, y: int, scale: int, spacing: int, color: tuple[int, int, int]) -> None:
    x = (64 - line_width(text, scale, spacing)) // 2
    for ch in text:
        draw_glyph(image, ch, x, y, scale, color)
        x += 5 * scale + spacing


def render_native_name_image(first: str, last: str, label: str) -> Image.Image:
    image = Image.new("RGB", (64, 64), (0, 0, 0))
    if label == "last":
        text = ascii_upper(last)
        midpoint = (len(text) + 1) // 2
        lines = [text[:midpoint], text[midpoint:]]
        lines = [line for line in lines if line]
        color = (255, 255, 255)
    elif label == "full":
        lines = [ascii_upper(first), ascii_upper(last)]
        color = (255, 230, 0)
    else:
        raise ValueError("label must be last or full")
    scale, spacing = fit_scale_and_spacing(lines)
    total_height = len(lines) * 7 * scale + (len(lines) - 1) * scale
    y = (64 - total_height) // 2
    for line in lines:
        draw_line(image, line, y, scale, spacing, color)
        y += 8 * scale
    return image


def parse_native_dump_lines(lines: list[str]) -> list[bytes]:
    frames: list[bytes] = []
    current = bytearray()
    expected_len: int | None = None
    for line in lines:
        if line.startswith("[nativeframe] "):
            if expected_len is not None and len(current) == expected_len:
                frames.append(bytes(current))
            current = bytearray()
            expected_len = None
            for part in line.split():
                if part.startswith("len="):
                    expected_len = int(part.split("=", 1)[1])
                    break
        elif line.startswith("[nativechunk] "):
            current.extend(bytes.fromhex(line.split(" ", 1)[1].strip()))
    if expected_len is not None and len(current) == expected_len:
        frames.append(bytes(current))
    return frames
