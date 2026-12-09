# YTM-3DS Companion

Desktop companion app for **[YTM-3DS](https://github.com/K0RG-06-CA/ytm-3ds)** (Nintendo 3DS / 2DS).

Styled with the same **Win Vista (Frutiger Aero)** Aurora glass look as YTM-3DS, with a one-click live toggle to **Metro**.

## What it does

1. **Stream Proxy** — Runs a local LAN audio proxy (`GET /health`, `GET /stream/<videoId>`) backed by `yt-dlp` so your 3DS can stream YouTube Music over Wi-Fi without PO-token / `signatureCipher` / SABR failures. Includes a token-authenticated endpoint, on-disk audio cache, and one-click `yt-dlp` updates.
2. **Connect 3DS** — Sends your proxy URL, proxy token, and YouTube-only auth cookies (`SAPISID`, `__Secure-3PAPISID`, etc.) straight to the 3DS Wi-Fi Sign-In screen (`POST http://<3DS-IP>:8080/login`) using the 6-digit PIN shown on your console. Supports Firefox, Chrome, Edge, Brave, or a local `cookies.txt` file.
3. **SD Sync & Player** — Downloads individual tracks or full YouTube Music playlists as 3DS-compatible `.webm` (Opus) or `.mp3` files straight into your 3DS SD card's `sdmc:/music/` folder (or any local folder), with a built-in PC preview player (play, pause, stop, seek, volume).

## Quick start

### Option A: Windows standalone `.exe` (easiest)

1. Download **`YTM-3DS-Companion-windows.exe`** from the [GitHub Actions artifacts](https://github.com/K0RG-06-CA/ytm-3ds/actions/workflows/build-companion.yml) or [Releases](https://github.com/K0RG-06-CA/ytm-3ds/releases).
2. Double-click to launch — no Python install required.
3. For **Stream Proxy** and **SD Sync** downloads, make sure `yt-dlp` is installed on your PATH (e.g. `winget install yt-dlp.yt-dlp`).

### Option B: Run from Python source (Windows / macOS / Linux)

```bash
git clone -b companion https://github.com/K0RG-06-CA/ytm-3ds.git ytm3ds-companion
cd ytm3ds-companion
pip install yt-dlp pygame
python -m ytm3ds_companion
```

> `pygame` is optional — it only powers the built-in PC preview player in the **SD Sync & Player** tab.

## Connecting to YTM-3DS (`v1.1.0+`)

1. Open **YTM-3DS Companion** on your PC and click **Start Proxy** on the **Stream Proxy** tab.
2. On your Nintendo 3DS / 2DS, open **YTM-3DS** → **Settings** → **Wi-Fi Sign-In** (note the IP address and 6-digit PIN).
3. In the companion app's **Connect 3DS** tab, enter the 3DS IP and 6-digit PIN, pick your browser (or `cookies.txt`), and click **Connect 3DS**.
4. Done! Your 3DS saves the proxy URL, token, and YouTube cookies automatically.

## Offline playlists (no proxy needed)

1. Plug your 3DS SD card into your PC (or download to a local folder and copy later).
2. Open the **SD Sync & Player** tab, point **Save to folder** to `sdmc:/music/` on your SD card, paste any YouTube Music track or playlist URL, and click **Download**.
3. Put the SD card back in your 3DS — all downloaded tracks appear under **Local SD** in YTM-3DS and play completely offline.

## Security & privacy

- **LAN-only proxy with token auth:** Every `/stream/<videoId>` request requires your randomly generated `X-Proxy-Token` (compared in constant time).
- **YouTube-only cookie filter:** Only `youtube.com` / `music.youtube.com` auth cookies (`SAPISID`, `__Secure-3PAPISID`, `SID`, etc.) are extracted and sent — cookies from other websites are never read or transmitted.
- **No telemetry:** The app only talks to YouTube (via `yt-dlp`) and your 3DS on your local network.

## Running tests

```bash
python -m unittest discover -s tests -v
```

## License

MIT — see [LICENSE](LICENSE). Artwork and third-party credits are listed in [CREDITS.md](CREDITS.md).
