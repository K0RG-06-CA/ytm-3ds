# YTM-3DS Self-Hosted Audio Proxy

YouTube now requires Proof-of-Origin (PO) tokens and SABR/JS challenge solving for most playback clients, which a Nintendo 3DS / 2DS cannot run natively.

This lightweight Python proxy runs on your **PC, Raspberry Pi, or VPS** and uses `yt-dlp` to fetch WebM/Opus audio and stream it directly to your 3DS / 2DS over LAN (or HTTPS behind a reverse proxy).

## Requirements

- Python 3.10+
- Up-to-date `yt-dlp` (`yt-dlp -U` or `pip install -U yt-dlp`)
- Recommended: [Deno](https://deno.com/) (used automatically by `yt-dlp` for YouTube JS challenges)

## Quick Start (Windows PowerShell / macOS / Linux)

```bash
python3 proxy/ytm_proxy.py
```

Or with browser cookies / `cookies.txt` (helps with bot checks and age-restricted tracks):

```bash
python3 proxy/ytm_proxy.py --cookies-from-browser firefox
# or:
python3 proxy/ytm_proxy.py --cookies ~/Desktop/cookies.txt
```

To use a fixed token instead of a random one each run:

```bash
python3 proxy/ytm_proxy.py --port 8787 --token my-secret-token
```

## Connect Your 3DS / 2DS

1. Start `ytm_proxy.py` on your PC / Pi / VPS. Note the **Proxy URL** (e.g. `http://192.168.1.50:8787`) and **Proxy Token** printed in the terminal.
2. On your 3DS / 2DS, open **YTM-3DS → Library** (or **Settings → Google Auth**) and start **Wi-Fi Sign-In**.
3. Open the 3DS portal URL in your browser, enter the **6-digit PIN**, fill in **Stream Proxy URL** and **Stream Proxy Token** (and optionally your YouTube cookies), and click **Connect**.

## Security Notes

- Always keep a strong `--token` (`X-Proxy-Token`)—never expose an unauthenticated proxy to the public internet.
- On your home LAN, `http://<LAN-IP>:8787` is allowed by YTM-3DS; for public VPS hosting, put the proxy behind HTTPS (e.g. Caddy or Nginx with TLS) and enter `https://your-domain.example` as the Proxy URL.
- Your Google cookies are **not** sent to the proxy by YTM-3DS; only the video ID and `X-Proxy-Token` are sent.
