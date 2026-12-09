# YTM-3DS

Fast, native **YouTube Music & Pocket MP3 Player** for the **Nintendo New 2DS XL / New 3DS**, designed after the **Windows Phone 7 / Metro (2010)** style guide using the authentic **Nintendo 3DS System Font (Rodin)** and native Nintendo button glyphs.

## Highlights

- **Built for New 2DS XL / New 3DS:** Enables 804 MHz CPU + L2 cache speedup (`osSetSpeedupEnable(true)`) and hardware-accelerated 60 FPS `citro2d` dual-screen rendering.
- **Lid-Closed Pocket MP3 Player Mode:**
  - Disables hardware sleep while playing (`aptSetSleepAllowed(false)`).
  - Detects lid close/open via `PTMU_GetShellState` and powers off both LCD backlights via `GSPLCD_PowerOffBacklight`, pausing GPU rendering for battery savings.
  - Locks face buttons and touchscreen in your pocket while keeping `L`/`R` track skip, `START` play/pause, and the physical volume slider active.
- **Dual-Screen Metro Layout (400×240 + 320×240):**
  - **Top Screen:** Now Playing tile, metadata, live 7-band PCM audio visualizer, thin Metro accent progress bar, and toggleable **synced karaoke lyrics** (`Y`).
  - **Bottom Screen:** Touch-friendly Metro Pivot tabs (`queue`, `home`, `sd card`, `search`, `settings`), native 3DS software keyboard (`swkbd`) search, and circular Metro Application Bar.
- **Online + Offline Audio:**
  - Streams and caches YouTube Music tracks via InnerTube HTTPS (`libcurl` + `mbedtls`) and fetches synced lyrics from LRCLib.
  - Plays local `.mp3` (`libmpg123`), `.opus`/`.ogg` (`libopusfile`), and `.wav` files directly from your SD card with matching `.lrc` lyrics — 100% offline with Wi-Fi off.

## Installation on New 2DS XL / 3DS

1. Copy `ytm-3ds.3dsx` to `sdmc:/3ds/ytm-3ds/ytm-3ds.3dsx`.
2. *(Optional for offline music)* Copy `.mp3`, `.opus`, `.ogg`, or `.wav` files (and optional matching `.lrc` files) into `sdmc:/3ds/ytm-3ds/music/` or `sdmc:/music/`.
3. *(Optional for Google Playlists & Liked Songs)* Sign in to `music.youtube.com` on your PC or phone, export your cookies as Netscape `cookies.txt` (or paste your `Cookie:` request header) into `sdmc:/3ds/ytm-3ds/cookies.txt`.
   - Unlocks the **Library** tab (**Liked Songs** + all your playlists), **personalized Home feed**, and **one-button playlist download to SD (`X`)** for offline lid-closed pocket playback.
4. Launch **YTM-3DS** from the Homebrew Launcher.

## Controls

| Input | Action |
| :--- | :--- |
| **D-Pad / Circle Pad Up & Down** | Navigate list |
| **ZL / ZR** or **D-Pad Left / Right** | Switch Metro Pivot tabs |
| **A** or **Touch** | Play track / toggle setting |
| **X** | Search keyboard (Search tab) / Download track to SD (Home/Queue) / Rescan SD (SD Card tab) |
| **Y** | Toggle Top Screen between Now Playing and Synced Lyrics |
| **L / R** | Previous / Next track *(also works with lid closed in Pocket Mode)* |
| **C-Stick Left / Right** | Seek -10s / +10s |
| **START** | Play / Pause *(also works in Pocket Mode)* |
| **SELECT** | Toggle manual LCD backlight off |
| **START + SELECT** | Exit to Homebrew Launcher |

## Building from Source

Using Docker (`devkitpro/devkitarm`):

```bash
docker run --rm -v "$(pwd)":/work -w /work devkitpro/devkitarm:latest make -j$(nproc)
```

Or with a local `devkitPro` / `devkitARM` installation (`3ds-dev`, `citro2d`, `3ds-curl`, `3ds-mbedtls`, `3ds-jansson`, `3ds-opusfile`, `3ds-mpg123`):

```bash
make -j$(nproc)
```
