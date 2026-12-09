import tempfile
import unittest
from pathlib import Path
from unittest import mock

from ytm3ds_companion.downloader import (
    default_sd_music_dir,
    fetch_lrclib,
    sanitize_filename,
    sanitize_path,
)
from ytm3ds_companion.player import PreviewPlayer, list_audio_files


class SanitizeTest(unittest.TestCase):
    def test_illegal_chars_and_whitespace(self):
        self.assertEqual(
            sanitize_filename('a/b:c*d?e"f<g>h|i'), "a b c d e f g h i"
        )
        self.assertEqual(sanitize_filename("  spaced   out  "), "spaced out")
        self.assertEqual(sanitize_filename(""), "track")
        self.assertEqual(sanitize_filename("..."), "track")

    def test_max_80_chars(self):
        cleaned = sanitize_filename("x" * 200)
        self.assertEqual(len(cleaned), 80)

    def test_sanitize_path_keeps_extension(self):
        path = sanitize_path(Path("some") / 'bad:name?.webm')
        self.assertEqual(path.name, "bad name.webm")

    def test_default_sd_dir(self):
        self.assertEqual(
            default_sd_music_dir("E:/"),
            Path("E:/") / "3ds" / "ytm-3ds" / "music",
        )


class LyricsTest(unittest.TestCase):
    def test_lrclib_parses_synced(self):
        fake = mock.MagicMock()
        fake.__enter__ = mock.Mock(return_value=fake)
        fake.__exit__ = mock.Mock(return_value=False)
        fake.read.return_value = (
            b'{"syncedLyrics": "[00:01.00] hi", "plainLyrics": "hi"}'
        )
        with mock.patch(
            "ytm3ds_companion.downloader.urllib.request.urlopen",
            return_value=fake,
        ) as opener:
            result = fetch_lrclib("Song", "Artist", 200)
            self.assertEqual(result, "[00:01.00] hi")
            called_url = opener.call_args[0][0].full_url
            self.assertIn("track_name=Song", called_url)
            self.assertIn("artist_name=Artist", called_url)


class PlayerTest(unittest.TestCase):
    def test_list_and_unavailable_backend(self):
        player = PreviewPlayer()
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "b.mp3").write_bytes(b"x")
            (folder / "a.webm").write_bytes(b"x")
            (folder / "notes.txt").write_text("no")
            tracks = list_audio_files(folder)
            self.assertEqual([t.name for t in tracks], ["a.webm", "b.mp3"])
            player.set_tracks(tracks)
            self.assertEqual(player.current.name, "a.webm")
            player.set_volume(2.0)
            self.assertEqual(player.volume, 1.0)
            if not player.backend_available:
                with self.assertRaises(Exception):
                    player.play(0)


if __name__ == "__main__":
    unittest.main()
