# YTM-3DS Companion (Rust, Phase 1 skeleton)

Native Rust desktop companion for **[YTM-3DS](https://github.com/K0RG-06-CA/ytm-3ds)** (Nintendo 3DS / 2DS), matching the YTM-3DS v1.1.0 wire contracts on `main`.

Phase 1 is a working skeleton with clean module seams. The Win Vista (Frutiger Aero) visual styling and the GitHub Actions Windows `.exe` CI workflow land in Phase 2 — all colors, fonts, spacing, and asset paths stay isolated in `src/theme.rs` until then.

## Tabs

1. **Stream Proxy** — Local LAN audio proxy (`GET /health`, `GET /stream/<videoId>`, default port 8787) backed by `yt-dlp`, with `X-Proxy-Token` auth (constant-time compare), an on-disk cache, magic-byte audio validation (WebM/Ogg/MP3/WAV only, 64 MB cap), and `yt-dlp --version` / `-U` helpers.
2. **Connect 3DS** — `POST http://<3DS-IP>:8080/login` with the 6-digit PIN, proxy URL/token, and allowlisted YouTube auth cookies (from `cookies.txt` or `yt-dlp --cookies-from-browser`).
3. **SD Sync & Player** — Downloads tracks/playlists as `.webm` (Opus) or `.mp3` via `yt-dlp` into a chosen folder (e.g. `sdmc:/music/` on the SD card), FAT-sanitized filenames (max 80 chars, extension preserved), plus a `rodio` preview player (Play / Pause / Stop / Volume).

## Requirements

- Rust (edition 2021): `cargo build`
- `yt-dlp` on PATH for proxy extraction, downloads, and browser cookies: `winget install yt-dlp.yt-dlp`

## Run & test

```bash
cargo run
cargo test
```

Config persists in the OS user config dir as `config.json` (never the repo root or `System32`).

## Layout

```
Cargo.toml
src/
  main.rs       entry point
  app.rs        egui shell (3 tabs, worker threads + mpsc)
  proxy.rs      stream proxy server + extractor + cache
  connect3ds.rs 3DS login POST (ureq)
  cookies.rs    Netscape cookies.txt + browser extraction, 64 KB cap
  downloader.rs yt-dlp downloads + FAT filename sanitizer
  player.rs     rodio preview player + local file listing
  config.rs     persisted settings + CSPRNG proxy token
  network.rs    LAN IPv4 detection (UDP connect trick), IPv4 validation
  theme.rs      Phase 2 seam: palettes, fonts/spacing, asset paths
assets/         icons + background artwork (kept from the Python skeleton)
```

## License

MIT — see [LICENSE](LICENSE). Artwork and third-party credits are listed in [CREDITS.md](CREDITS.md).
