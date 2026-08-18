#!/usr/bin/env python3
"""Small Python reference for the YSTP01 image-resource upload format."""
from __future__ import annotations

from io import BytesIO
from pathlib import Path

from PIL import Image


def align(value: int, step: int) -> int:
    remainder = value % step
    return value if remainder == 0 else value + step - remainder


def div_ceil(value: int, divisor: int) -> int:
    return (value + divisor - 1) // divisor


def le(data: bytes | bytearray, offset: int, size: int) -> int:
    return sum(data[offset + idx] << (8 * idx) for idx in range(size))


def be3(data: bytes | bytearray, offset: int) -> int:
    return (data[offset] << 16) | (data[offset + 1] << 8) | data[offset + 2]


def write_le(out: bytearray, offset: int, value: int, size: int) -> None:
    for idx in range(size):
        out[offset + idx] = (value >> (8 * idx)) & 0xFF


def write_be3(out: bytearray, offset: int, value: int) -> None:
    out[offset] = (value >> 16) & 0xFF
    out[offset + 1] = (value >> 8) & 0xFF
    out[offset + 2] = value & 0xFF


def write_le3(out: bytearray, offset: int, value: int) -> None:
    out[offset] = value & 0xFF
    out[offset + 1] = (value >> 8) & 0xFF
    out[offset + 2] = (value >> 16) & 0xFF


def gamma_table(gamma: float) -> list[int]:
    table: list[int] = []
    for value in range(256):
        corrected = (((value + 0.5) / 256.0) ** gamma) * 256.0 - 0.5
        table.append(max(0, min(255, int(corrected))))
    return table


def image_to_bmp_bytes(image_path: Path, width: int, height: int) -> bytes:
    with Image.open(image_path) as image:
        converted = image.convert("RGB").resize((width, height), Image.Resampling.NEAREST)
        handle = BytesIO()
        converted.save(handle, format="BMP")
        return handle.getvalue()


def gamma_corrected_bmp_pixels(bmp: bytes, target_width: int, target_height: int, gamma: float) -> bytearray:
    if bmp[:2] != b"BM" or len(bmp) < 54:
        raise ValueError("expected 24-bit BMP data")
    width = le(bmp, 18, 4)
    height = le(bmp, 22, 4)
    if width != target_width or height != target_height:
        raise ValueError(f"expected {target_width}x{target_height} BMP, got {width}x{height}")

    row_stride = align(3 * width, 4)
    needed = 54 + row_stride * height
    if len(bmp) < needed:
        raise ValueError("truncated BMP pixel data")

    table = gamma_table(gamma)
    pixels = bytearray(row_stride * height)
    for row in range(height):
        row_offset = row_stride * row
        src = 54 + row_offset
        for col_byte in range(3 * width):
            pixels[row_offset + col_byte] = table[bmp[src + col_byte]]
    return pixels


def choose_bit_depth_and_palette(pixels: bytes | bytearray, width: int, height: int, row_stride: int) -> tuple[int, list[int]]:
    bit_depth = 1
    limit = 1 << bit_depth
    palette: list[int] = []
    palette_lookup: dict[int, int] = {}
    fallback_24 = False

    for row in range(height - 1, -1, -1):
        row_offset = row_stride * row
        for x in range(width):
            color = be3(pixels, row_offset + 3 * x)
            if color in palette_lookup:
                continue
            palette_lookup[color] = len(palette)
            palette.append(color)
            if len(palette) > limit:
                bit_depth <<= 1
                if bit_depth > 8:
                    fallback_24 = True
                    break
                limit = 1 << bit_depth
        if fallback_24:
            break

    if fallback_24:
        return 24, []
    return bit_depth, palette


def build_ystp01_resource(image_path: Path, width: int = 64, height: int = 64, gamma: float = 1.6, len_valid: int = 64) -> bytes:
    bmp = image_to_bmp_bytes(image_path, width, height)
    row_stride = align(3 * width, 4)
    pixels = gamma_corrected_bmp_pixels(bmp, width, height, gamma)
    bit_depth, palette = choose_bit_depth_and_palette(pixels, width, height, row_stride)

    row_bytes = div_ceil(width * bit_depth, 8)
    page_count = 1
    palette_len = 3 * (1 << bit_depth) if bit_depth <= 8 else 0
    resource = bytearray(15 + palette_len + row_bytes * height * page_count)
    resource[0:6] = b"YSTP01"
    write_le(resource, 6, width, 2)
    write_le(resource, 8, height, 2)
    write_le(resource, 10, page_count, 2)
    write_le(resource, 12, len_valid, 2)
    resource[14] = bit_depth

    for idx, color in enumerate(palette):
        write_le3(resource, 15 + 3 * idx, color)

    out = 15 + palette_len
    if bit_depth == 24:
        for row in range(height - 1, -1, -1):
            row_offset = row_stride * row
            for x in range(width):
                src = row_offset + 3 * x
                resource[out] = pixels[src + 2]
                resource[out + 1] = pixels[src + 1]
                resource[out + 2] = pixels[src]
                out += 3
        return bytes(resource)

    palette_lookup = {color: idx for idx, color in enumerate(palette)}
    for row in range(height - 1, -1, -1):
        row_offset = row_stride * row
        acc = 0
        used_bits = 0
        for x in range(width):
            color = be3(pixels, row_offset + 3 * x)
            index = palette_lookup[color]
            acc |= index << used_bits
            used_bits += bit_depth
            if used_bits == 8:
                resource[out] = acc
                out += 1
                acc = 0
                used_bits = 0
        if used_bits > 0:
            resource[out] = acc
            out += 1
    return bytes(resource)


def _read_protocol_var_len(data: bytes, offset: int) -> tuple[int, int]:
    marker = data[offset]
    if marker < 128:
        return marker, offset + 1
    if marker == 129:
        return data[offset + 1], offset + 2
    if marker == 130:
        return data[offset + 1] | (data[offset + 2] << 8), offset + 3
    raise ValueError(f"unsupported length marker 0x{marker:02x}")


def write_protocol_var_len(value: int) -> bytes:
    if value < 0:
        raise ValueError("length must be non-negative")
    if value < 128:
        return bytes([value])
    if value < 256:
        return bytes([129, value])
    if value < 65536:
        return bytes([130, value & 0xFF, value >> 8])
    raise ValueError("length too large")


def build_aa55_frame(seq: int, major: int, minor: int, payload: bytes) -> bytes:
    body = bytearray()
    body.extend(seq.to_bytes(2, "little"))
    body.extend([0xC1, major, minor])
    body.extend(payload)
    declared_len = len(body) + 2
    frame = bytearray(b"\xaa\x55\xff\xff")
    frame.extend(declared_len.to_bytes(2, "little"))
    frame.extend(body)
    checksum = sum(frame) & 0xFFFF
    frame.extend(checksum.to_bytes(2, "little"))
    return bytes(frame)


def _program_header_payload(bank0: int, width: int, height: int) -> bytes:
    return bytes([
        0x02, 0x00, 0x01,
        0x09, 0x01, 0x01,
        0x0C, 0x01, bank0,
        0x1C, 0x06, 0x00, 0x01, 0xFF, 0x7F, 0x03, 0x00,
        0x0D, 0x01, 0x00,
        0x1D, 0x09,
        0x00, 0x00, 0x00, 0x00,
        width & 0xFF, width >> 8,
        height & 0xFF, height >> 8,
        0x00,
    ])


def _combined_program_header_payload(bank0: int, width: int, height: int) -> bytes:
    return _program_header_payload(bank0, width, height)


def _graphic_item_payload(bank0: int) -> bytes:
    return bytes([
        0x01, 0x01,
        0x0C, 0x01, bank0,
        0x0D, 0x01, 0x00,
        0x0E, 0x01, 0x00,
        0x14, 0x03, 0x01, 0x0D, 0x00,
        0x11, 0x04, 0x00, 0x01, 0x00, 0x0A,
    ])


def _resource_chunk_payload(bank0: int, chunk_count: int, chunk_index: int, body: bytes) -> bytes:
    payload = bytearray([
        0x01, 0x01,
        0x0C, 0x01, bank0,
        0x0D, 0x01, 0x00,
        0x0E, 0x01, 0x00,
        0x12, 0x07,
    ])
    payload.extend(chunk_count.to_bytes(2, "little"))
    payload.extend(chunk_index.to_bytes(2, "little"))
    payload.extend((960).to_bytes(2, "little"))
    payload.extend([0x00, 0x13])
    payload.extend(write_protocol_var_len(len(body)))
    payload.extend(body)
    return bytes(payload)


def build_upload_frames(
    image_path: Path,
    bank: int,
    width: int = 64,
    height: int = 64,
    gamma: float = 1.6,
    len_valid: int = 64,
    seq_start: int = 1,
) -> list[bytes]:
    if bank < 1:
        raise ValueError("bank must be 1-based")
    bank0 = bank - 1
    resource = build_ystp01_resource(image_path, width=width, height=height, gamma=gamma, len_valid=len_valid)
    chunk_size = 960
    chunk_count = div_ceil(len(resource), chunk_size)

    payloads: list[tuple[int, bytes]] = [
        (0x08, _program_header_payload(bank0, width, height)),
        (0x09, _graphic_item_payload(bank0)),
    ]
    for chunk_index in range(chunk_count):
        start = chunk_index * chunk_size
        body = resource[start:start + chunk_size]
        payloads.append((0x09, _resource_chunk_payload(bank0, chunk_count, chunk_index, body)))

    if chunk_count == 1:
        payload = bytearray()
        payload.extend(_combined_program_header_payload(bank0, width, height))
        payload.append(0x09)
        payload.extend(_graphic_item_payload(bank0))
        payload.append(0x09)
        payload.extend(_resource_chunk_payload(bank0, chunk_count, 0, resource))
        return [build_aa55_frame(seq_start, 0x02, 0x08, bytes(payload))]

    return [
        build_aa55_frame(seq_start + idx, 0x02, minor, payload)
        for idx, (minor, payload) in enumerate(payloads)
    ]


def _ystp01_total_len(header: bytes) -> int:
    if len(header) < 15 or header[:6] != b"YSTP01":
        raise ValueError("missing YSTP01 header")
    width = le(header, 6, 2)
    height = le(header, 8, 2)
    pages = le(header, 10, 2)
    bit_depth = header[14]
    palette_len = 3 * (1 << bit_depth) if bit_depth <= 8 else 0
    return 15 + palette_len + div_ceil(width * bit_depth, 8) * height * pages


def _resource_chunk_marker_offsets(payload: bytes) -> list[int]:
    offsets: list[int] = []
    for start in range(0, max(0, len(payload) - 12)):
        if (
            payload[start:start + 2] == bytes([0x01, 0x01])
            and payload[start + 2:start + 4] == bytes([0x0C, 0x01])
            and payload[start + 5:start + 8] == bytes([0x0D, 0x01, 0x00])
            and payload[start + 8:start + 11] == bytes([0x0E, 0x01, 0x00])
            and payload[start + 11:start + 13] == bytes([0x12, 0x07])
        ):
            offsets.append(start + 11)
    return offsets


def extract_ystp01_resource_from_frames(frames: list[bytes]) -> bytes:
    chunks: list[bytes] = []
    for frame in frames:
        if len(frame) < 13 or frame[:2] != b"\xaa\x55":
            continue
        payload = frame[11:-2]
        for marker in _resource_chunk_marker_offsets(payload):
            if marker + 11 >= len(payload):
                continue
            if payload[marker + 9] != 19:
                continue
            chunk_len, body_offset = _read_protocol_var_len(payload, marker + 10)
            body = payload[body_offset:body_offset + chunk_len]
            if len(body) == chunk_len:
                chunks.append(body)

    data = b"".join(chunks)
    start = data.find(b"YSTP01")
    if start < 0:
        raise ValueError("YSTP01 resource not found in frames")
    total = _ystp01_total_len(data[start:start + 15])
    return data[start:start + total]
