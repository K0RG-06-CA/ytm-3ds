import tempfile
import threading
import unittest
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from unittest import mock
from urllib.parse import parse_qs

from ytm3ds_companion.config import AppConfig, default_config_dir, load_config
from ytm3ds_companion.connect3ds import (
    _summarize_reply,
    build_login_body,
    normalize_proxy_url,
    send_connect,
)
from ytm3ds_companion.cookies import (
    MAX_COOKIE_HEADER_BYTES,
    Cookie,
    build_cookie_header,
    load_cookies_txt,
    parse_cookies_txt,
)
from ytm3ds_companion.theme.assets import (
    ICON_NAMES,
    app_icon_ico_path,
    app_icon_png_path,
    background_path,
    icon_png_path,
)


class ConfigTest(unittest.TestCase):
    def test_roundtrip_persists_token(self):
        with tempfile.TemporaryDirectory() as tmp:
            cfg = AppConfig(config_dir=Path(tmp))
            self.assertEqual(cfg.ui_theme, "win_vista")
            cfg.port = 9001
            cfg.last_3ds_ip = "192.168.1.42"
            cfg.cookie_source = "Chrome"
            cfg.download_folder = "D:/music"
            cfg.ui_theme = "metro"
            token = cfg.proxy_token
            cfg.save()
            loaded = load_config(Path(tmp))
            self.assertEqual(loaded.port, 9001)
            self.assertEqual(loaded.proxy_token, token)
            self.assertEqual(loaded.last_3ds_ip, "192.168.1.42")
            self.assertEqual(loaded.cookie_source, "Chrome")
            self.assertEqual(loaded.download_folder, "D:/music")
            self.assertEqual(loaded.ui_theme, "metro")
            self.assertEqual(loaded.cache_dir, Path(tmp) / "cache")

    def test_token_generated_and_regenerated(self):
        cfg = AppConfig(config_dir=Path("unused"))
        self.assertEqual(len(cfg.proxy_token), 22)  # token_urlsafe(16)
        old = cfg.proxy_token
        cfg.regenerate_token()
        self.assertNotEqual(cfg.proxy_token, old)

    def test_default_dir_never_repo_or_system32(self):
        path = default_config_dir()
        text = str(path).lower().replace("\\", "/")
        self.assertNotIn("system32", text)
        self.assertNotIn("ytm-3ds/", text)  # not inside this repo checkout
        self.assertTrue(path.is_absolute())


COOKIE_FILE = (
    "# Netscape HTTP Cookie File\n"
    ".youtube.com\tTRUE\t/\tTRUE\t1893456000\tSAPISID\tsapisid-value\n"
    ".youtube.com\tTRUE\t/\tTRUE\t1893456000\tSID\tsid-value\n"
    "music.youtube.com\tTRUE\t/\tTRUE\t1893456000\t__Secure-3PAPISID\tsecure-value\n"
    ".google.com\tTRUE\t/\tTRUE\t1893456000\tSID\tgoogle-sid\n"
    ".youtube.com\tTRUE\t/\tTRUE\t1893456000\tNOTALLOWED\tnope\n"
    ".example.com\tTRUE\t/\tTRUE\t1893456000\tLOGIN_INFO\tother\n"
)


class CookiesTest(unittest.TestCase):
    def test_parse_and_filter(self):
        cookies = parse_cookies_txt(COOKIE_FILE)
        self.assertEqual(len(cookies), 6)
        header = build_cookie_header(cookies)
        self.assertIn("SAPISID=sapisid-value", header)
        self.assertIn("SID=sid-value", header)
        self.assertIn("__Secure-3PAPISID=secure-value", header)
        self.assertNotIn("google-sid", header)
        self.assertNotIn("NOTALLOWED", header)
        self.assertNotIn("LOGIN_INFO", header)  # example.com only

    def test_header_under_64kb_and_ordered(self):
        cookies = [
            Cookie(".youtube.com", "CONSENT", "c" * (70 * 1024)),
            Cookie(".youtube.com", "SAPISID", "s" * 100),
        ]
        header = build_cookie_header(cookies)
        self.assertLessEqual(len(header.encode()), MAX_COOKIE_HEADER_BYTES)
        self.assertIn("SAPISID=", header)
        self.assertNotIn("CONSENT=", header)

    def test_load_cookies_txt(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "cookies.txt"
            path.write_text(COOKIE_FILE, encoding="utf-8")
            header = load_cookies_txt(path)
            self.assertTrue(header.startswith("SAPISID="))


class ConnectTest(unittest.TestCase):
    def test_body_fields_and_no_trailing_slash(self):
        body = build_login_body(
            "123456", "http://192.168.1.5:8787///", "tok", "SID=x",
        )
        fields = parse_qs(body.decode())
        self.assertEqual(fields["pin"], ["123456"])
        self.assertEqual(fields["proxy_url"], ["http://192.168.1.5:8787"])
        self.assertEqual(fields["proxy_token"], ["tok"])
        self.assertEqual(fields["cookies"], ["SID=x"])
        self.assertEqual(normalize_proxy_url("http://h:1/"), "http://h:1")

    def test_body_respects_checkboxes(self):
        body = build_login_body(
            "123456", "http://h:8787", "tok", "SID=x",
            include_proxy=False, include_cookies=False,
        )
        fields = parse_qs(body.decode())
        self.assertEqual(list(fields), ["pin"])

    def test_validation_errors_are_clean_results(self):
        result = send_connect("not-an-ip", "123456")
        self.assertFalse(result.ok)
        self.assertIsNone(result.status)
        result = send_connect("192.168.1.9", "12345")
        self.assertFalse(result.ok)
        self.assertIn("6 digits", result.message)

    def test_summarize_reply_strips_html(self):
        err_html = '<!doctype html><html><body><div class="err">Wrong PIN (3 left)</div></body></html>'
        self.assertEqual(_summarize_reply(err_html), "Wrong PIN (3 left)")
        ok_html = "<!doctype html><html><head><style>body{color:red}</style></head><body><h2>Connected!</h2><p>Saved settings.</p></body></html>"
        self.assertEqual(_summarize_reply(ok_html), "Saved settings.")
        generic_html = "<html><head><style>x{}</style></head><body><div>All done</div></body></html>"
        self.assertEqual(_summarize_reply(generic_html), "All done")

    def test_wire_format_host_header_and_statuses(self):
        captured = {}

        class Fake3DS(BaseHTTPRequestHandler):
            def do_POST(self):  # noqa: N802
                length = int(self.headers["Content-Length"])
                captured["host"] = self.headers.get("Host")
                captured["ctype"] = self.headers.get("Content-Type")
                captured["body"] = self.rfile.read(length).decode()
                pin = parse_qs(captured["body"])["pin"][0]
                status = 200 if pin == "123456" else 403
                self.send_response(status)
                self.send_header("Content-Length", "2")
                self.end_headers()
                self.wfile.write(b"ok")

            def log_message(self, *args):
                pass

        server = ThreadingHTTPServer(("127.0.0.1", 0), Fake3DS)
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        port = server.server_address[1]
        try:
            with mock.patch("ytm3ds_companion.connect3ds.LOGIN_PORT", port):
                ok = send_connect(
                    "127.0.0.1", "123456",
                    proxy_url="http://192.168.1.5:8787/",
                    proxy_token="tok", cookies="SID=x",
                )
                self.assertTrue(ok.ok)
                self.assertEqual(ok.status, 200)
                self.assertEqual(captured["host"], f"127.0.0.1:{port}")
                self.assertEqual(
                    captured["ctype"], "application/x-www-form-urlencoded"
                )
                fields = parse_qs(captured["body"])
                self.assertEqual(
                    fields["proxy_url"], ["http://192.168.1.5:8787"]
                )

                bad = send_connect(
                    "127.0.0.1", "000000",
                    proxy_url="http://192.168.1.5:8787",
                    proxy_token="tok", cookies="SID=x",
                )
                self.assertFalse(bad.ok)
                self.assertEqual(bad.status, 403)
        finally:
            server.shutdown()
            server.server_close()


class ThemeAssetsTest(unittest.TestCase):
    def test_frutiger_aero_assets_present(self):
        self.assertIsNotNone(app_icon_png_path())
        self.assertIsNotNone(app_icon_ico_path())
        self.assertIsNotNone(background_path("aurora_header"))
        for name in ICON_NAMES:
            self.assertIsNotNone(icon_png_path(name), f"missing {name}.png")


if __name__ == "__main__":
    unittest.main()
