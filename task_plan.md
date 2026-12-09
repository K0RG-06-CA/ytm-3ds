# YTM-3DS Companion — Rust Phase 1 skeleton (`companion-rs`)

Goal: working native Rust desktop skeleton (3 tabs) from `companion`.
Python skeleton removed. `assets/` kept. `main` untouched.
Win Vista styling + Windows `.exe` CI stay Phase 2 (`src/theme.rs` seam).

## Done

- [x] `src/config.rs` — OS user config dir (`directories`), `config.json`
      round-trip, CSPRNG 22-char token (`rand`, 16 bytes) + regenerate.
- [x] `src/network.rs` — LAN IPv4 via UDP connect trick, IPv4 validation.
- [x] `src/theme.rs` — `win_vista`/`metro` palettes, font/spacing
      constants, `assets/` path resolution (Phase 2 seam).
- [x] `src/cookies.rs` — Netscape parse, 13-name spec allowlist,
      `.youtube.com`/`music.youtube.com` only, 64 KB cap whole-cookie
      drops, browser via `yt-dlp --cookies-from-browser`.
- [x] `src/connect3ds.rs` — `POST :8080/login` via `ureq` (native-tls),
      exact `Host` + form contract, PIN/IP validation, HTML strip.
- [x] `src/proxy.rs` — `/health`, `/stream/<11-char id>` (400/401/415),
      constant-time token (`subtle`), magic sniff (WebM/Ogg/MP3/WAV),
      64 MB cap, disk cache + per-id lock, `yt-dlp` extraction, cache
      helpers, `--version`/`-U` helpers. `Connection: close` responses.
- [x] `src/downloader.rs` — `yt-dlp` track/playlist to chosen folder,
      FAT sanitizer (illegal chars, 80 chars incl. extension).
- [x] `src/player.rs` — local audio listing (5 suffixes), `rodio`
      Play/Pause/Stop/Volume, graceful unsupported-format errors.
- [x] `src/app.rs` + `src/main.rs` — egui 3-tab shell, worker threads
      + `mpsc`, palette applied from `theme.rs`.
- [x] 31 `cargo test` tests pass; `cargo build` produces the binary.

## Open (Phase 2)

- Win Vista (Frutiger Aero) visual styling in `src/theme.rs` + `app.rs`.
- GitHub Actions Windows `.exe` workflow (removed Python one in Phase 1).
- Real-device test of proxy + login against a 3DS.
- LRCLIB `.lrc` sidecars (Python had them; Rust Phase 1 omits).

START HERE: `cargo test` then `cargo run` (needs `yt-dlp` on PATH).
