import unittest

from esp32_native_frame_lab import (
    parse_native_dump_lines,
    render_native_name_image,
)


class Esp32NativeFrameLabTests(unittest.TestCase):
    def test_parse_native_dump_lines_reassembles_chunked_frames(self):
        lines = [
            "[native] begin label=last bank=15 count=2",
            "[nativeframe] index=1 len=3",
            "[nativechunk] aa55ff",
            "[nativeframe] index=2 len=4",
            "[nativechunk] 0102",
            "[nativechunk] 0304",
            "[native] end",
        ]

        frames = parse_native_dump_lines(lines)

        self.assertEqual(frames, [bytes.fromhex("aa55ff"), bytes.fromhex("01020304")])

    def test_render_native_name_image_matches_expected_split_shape(self):
        image = render_native_name_image("Ada", "Lovelace", "last")

        self.assertEqual(image.size, (64, 64))
        self.assertGreater(len({image.getpixel((x, y)) for y in range(64) for x in range(64)}), 1)
        self.assertEqual(image.getpixel((0, 0)), (0, 0, 0))

    def test_render_native_last_name_uses_tightest_readable_spacing(self):
        image = render_native_name_image("Ada", "Lovelace", "last")
        bbox = image.getbbox()

        self.assertIsNotNone(bbox)
        assert bbox is not None
        self.assertGreaterEqual(bbox[2] - bbox[0], 62)


if __name__ == "__main__":
    unittest.main()
