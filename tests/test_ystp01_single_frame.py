import tempfile
import unittest
from pathlib import Path

from PIL import Image, ImageDraw

from ystp01_encoder import build_upload_frames, extract_ystp01_resource_from_frames


class Ystp01SingleFrameTests(unittest.TestCase):
    def test_python_encoder_builds_deterministic_single_frame_for_one_chunk_resource(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            image_path = tmp_path / "simple.png"
            image = Image.new("RGB", (64, 64), (0, 0, 0))
            draw = ImageDraw.Draw(image)
            draw.rectangle((8, 8, 55, 55), outline=(255, 255, 255), width=4)
            image.save(image_path)

            python = build_upload_frames(image_path, bank=17, seq_start=1)
            again = build_upload_frames(image_path, bank=17, seq_start=1)

            self.assertEqual(len(python), 1)
            self.assertEqual(python, again)
            self.assertEqual(len(python[0]), 625)
            self.assertEqual(python[0][:4], bytes.fromhex("aa55ffff"))
            self.assertEqual(python[0][8:11], bytes.fromhex("c10208"))
            self.assertIn(b"YSTP01", python[0])

    def test_single_frame_combined_header_keeps_type_field_and_sets_bank_field(self):
        with tempfile.TemporaryDirectory() as tmp:
            image_path = Path(tmp) / "simple.png"
            Image.new("RGB", (64, 64), (255, 0, 0)).save(image_path)

            frame = build_upload_frames(image_path, bank=3, seq_start=1)[0]
            payload = frame[11:-2]

            self.assertEqual(payload[0:3], bytes([0x02, 0x00, 0x01]))
            self.assertEqual(payload[6:9], bytes([0x0C, 0x01, 0x02]))

    def test_resource_extraction_uses_fixed_chunk_header_offset(self):
        with tempfile.TemporaryDirectory() as tmp:
            image_path = Path(tmp) / "marker.png"
            image = Image.new("RGB", (64, 64), (0, 0, 0))
            image.putpixel((0, 0), (18, 7, 19))
            image.save(image_path)

            frame = build_upload_frames(image_path, bank=3, seq_start=1)[0]
            resource = extract_ystp01_resource_from_frames([frame])

            self.assertEqual(resource[:6], b"YSTP01")
            self.assertGreater(len(resource), 15)

    def test_resource_extraction_ignores_bare_marker_bytes_outside_chunk_preamble(self):
        with tempfile.TemporaryDirectory() as tmp:
            image_path = Path(tmp) / "simple.png"
            Image.new("RGB", (64, 64), (0, 255, 0)).save(image_path)

            real_frame = build_upload_frames(image_path, bank=3, seq_start=2)[0]
            real_resource = extract_ystp01_resource_from_frames([real_frame])
            fake_payload = bytes([0x12, 0x07]) + bytes(7) + bytes([0x13, 6]) + b"YSTP01"
            fake_frame = b"\xaa\x55\xff\xff" + bytes(7) + fake_payload + bytes(2)

            resource = extract_ystp01_resource_from_frames([fake_frame, real_frame])

            self.assertEqual(resource, real_resource)


if __name__ == "__main__":
    unittest.main()
