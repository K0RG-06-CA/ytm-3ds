# YTM-3DS Companion (Rust)

Native Rust desktop companion app for **[YTM-3DS](https://github.com/K0RG-06-CA/ytm-3ds)** (Nintendo 3DS / 2DS).

Styled with the **Win Vista (Frutiger Aero)** Aurora glass look matching YTM-3DS, with a one-click live toggle to **Metro**. All artwork and icons are embedded directly into the single executable.

## What it does

1. **Stream Proxy** — Runs a local LAN audio proxy (`GET /health`, `GET /stream/<videoId>`) backed by `yt-dlp` so your 3DS can stream YouTube Music over Wi-Fi without PO-token / `signatureCipher` / SABR failures. Includes constant-time `X-Proxy-Token` auth, on-disk caching, magic-byte validation, live request log, and one-click `yt-dlp -U` updates.
2. **Connect 3DS** — Sends your proxy URL, proxy token, and YouTube-only auth cookies straight to the 3DS Wi-Fi Sign-In screen (`POST http://<3DS-IP>:8080/login`) using the 6-digit PIN shown on your console.
3. **SD Sync & Player** — Downloads individual tracks or full YouTube Music playlists as 3DS-compatible `.webm` (Opus) or `.mp3` files straight into `sdmc:/music/` on your SD card, with a built-in `rodio` PC preview player.

## Quick start

### Option A: Windows standalone `.exe` (easiest)

1. Download **`YTM-3DS-Companion-windows.exe`** from the [GitHub Actions artifacts](https://github.com/K0RG-06-CA/ytm-3ds/actions/workflows/build-companion-rs.yml) or [Releases](https://github.com/K0RG-06-CA/ytm-3ds/releases).
2. Double-click to launch — single native binary, no Python or external assets folder required.
3. For **Stream Proxy** and **SD Sync** downloads, install `yt-dlp` on your PATH (e.g. `winget install yt-dlp.yt-dlp`).

### Option B: Build from source

```bash
git clone -b companion-rs https://github.com/K0RG-06-CA/ytm-3ds.git ytm3ds-companion-rs
cd ytm3ds-companion-rs
cargo run --release
```

On Linux, install ALSA & OpenSSL dev headers first: `sudo apt-get install libasound2-dev pkg-config libssl-dev`.

## Running tests

```bash
cargo test
```

## License

MIT — see [LICENSE](LICENSE). Artwork and third-party credits are listed in [CREDITS.md](CREDITS.md).
