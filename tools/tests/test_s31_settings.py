import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import s31_settings as cfg


class CardSettings(unittest.TestCase):
    def test_round_trip(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            file = root / "config/settings.txt"
            file.parent.mkdir()
            file.write_bytes("music_volume=34\nlast_music=/sdcard/中文=a.mp3\n".encode())
            dest = root / "backup.json"

            def run(*args):
                subprocess.run([sys.executable, "-B", cfg.__file__, *args], check=True)

            run("export", root, dest)
            saved = json.loads(dest.read_text(encoding="utf8"))["settings"]
            self.assertEqual(saved["volume"], 34)
            run("reset", root)
            self.assertEqual(cfg.parse(file.read_bytes()), cfg.DEFAULTS)
            run("import", root, dest)
            self.assertEqual(cfg.parse(file.read_bytes()), saved)
            self.assertEqual(len(list(file.parent.glob("settings-before-*.bak"))), 2)
            self.assertRaises(ValueError, cfg.save, file, saved | {"brightness": 101})
            self.assertEqual(cfg.parse(file.read_bytes()), saved)
            file.write_bytes(b"#APP_CFG v2\n")
            self.assertRaises(ValueError, cfg.save, file, saved)
            self.assertEqual(file.read_bytes(), b"#APP_CFG v2\n")

    def test_crc(self):
        raw = cfg.encode(cfg.DEFAULTS)
        self.assertTrue(raw.endswith(b"#CRC32=A16EF3B9\n"))
        self.assertRaises(ValueError, cfg.parse, raw.replace(b"brightness=80", b"brightness=90"))
        full = cfg.DEFAULTS | {"video_history": "adeffed12345678900000010000002" * 24}
        self.assertEqual(cfg.parse(cfg.encode(full)), full)


if __name__ == "__main__":
    unittest.main()
