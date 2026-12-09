# YTM-3DS Companion — Phase 1 skeleton

Goal: runnable native desktop skeleton (3 tabs) with theme/assets seam.
Proxy matches YTM-3DS v1.1.0 contract exactly.

## Done

- [x] `ytm3ds_companion/config.py` — OS app-data config, persistent
      `secrets.token_urlsafe(16)` proxy token, port/cookie/IP/folder.
- [x] `ytm3ds_companion/theme/` + `assets/icons/*.svg` — all colors,
      fonts, styles, and asset paths in one layer (hex codes verified
      only there).
- [x] `proxy.py` — `/health`, `/stream/<id>` (regex, constant-time
      token, 200-only never redirect, exact Content-Length), yt-dlp
      format string, per-id lock, disk cache, WebM/Ogg/MP3/WAV sniff,
      64 MB cap, M4A reject (415).
- [x] `cookies.py` — allowlist (10 names, youtube/music domains,
      <64 KB ordered); cookies.txt parse, Firefox sqlite, Chrome/Edge
      via yt-dlp.
- [x] `connect3ds.py` — POST :8080/login, exact Host header, form
      fields, no trailing slash, clean 200/403/400 handling.
- [x] `downloader.py` — song/playlist download, sanitized ≤80-char
      names, `<SD>/3ds/ytm-3ds/music`, LRCLIB `.lrc` sidecars.
- [x] `player.py` — playlist + play/pause/seek/volume (pygame
      optional; clean unavailable message without it).
- [x] `app.py` — Tkinter 3-tab shell wired to all of the above.
- [x] 25 unittest tests pass; GUI smoke (tabs, proxy start/health/stop)
      verified on screen.

## Open (next phases)

- Frutiger Aero visual pass: POV-Ray/Inkscape/ImageMagick art into
  `assets/` + values in `theme/` only.
- Security/CI pass: installer, signed releases, CI matrix.
- Real-device test of proxy + login against a 3DS.
- Chrome/Edge cookie read depends on yt-dlp (by design).

START HERE: `pip install yt-dlp pygame` then `python -m ytm3ds_companion`
