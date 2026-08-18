from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
MAIN_CPP = ROOT / "src" / "main.cpp"


class Esp32StandaloneModeTests(unittest.TestCase):
    def test_firmware_boots_as_standalone_name_display(self):
        source = MAIN_CPP.read_text(encoding="utf-8")

        self.assertRegex(source, r"static bool g_buttonsEnabled = true;")
        self.assertRegex(source, r"static bool g_alternationEnabled = true;")
        self.assertRegex(source, r"static bool g_bleEnabled = true;")

    def test_setup_queues_initial_roster_upload(self):
        source = MAIN_CPP.read_text(encoding="utf-8")
        setup_body = re.search(r"void setup\(\) \{(?P<body>.*?)\n\}", source, re.S)

        self.assertIsNotNone(setup_body)
        assert setup_body is not None
        self.assertIn("queueRosterUpload();", setup_body.group("body"))

    def test_indication_ack_parser_is_stream_based(self):
        source = MAIN_CPP.read_text(encoding="utf-8")

        self.assertIn("processAckBytes(data, len);", source)
        self.assertRegex(source, r"static uint8_t\s+g_ackStream")
        self.assertIn("processAckFrame", source)


if __name__ == "__main__":
    unittest.main()
