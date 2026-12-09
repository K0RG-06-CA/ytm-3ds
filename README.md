# YTM-3DS

A native YouTube Music and offline MP3 player for the Nintendo 3DS and 2DS (including New 3DS / New 2DS XL). It uses a Win Vista UI built with POV-Ray 3.7, Inkscape, and ImageMagick alongside the 3DS system font (Rodin) and hardware button glyphs. A Metro theme toggle is available in Settings.

## Download

- **SD-ready zip (recommended):** [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) — unzip straight to the root of your SD card.
- **Direct `.3dsx` (for Homebrew Launcher or FBI Remote Install):** [ytm-3ds.3dsx](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds.3dsx)
- **All releases:** [Releases page](https://github.com/K0RG-06-CA/ytm-3ds/releases)

## Features

- New 3DS / New 2DS XL 804 MHz CPU and L2 cache speedup (`osSetSpeedupEnable(true)`) with 60 FPS `citro2d` rendering.
- Lid-closed Pocket MP3 Mode:
  - Disables sleep while playing (`aptSetSleepAllowed(false)`).
  - Reads lid state via `PTMU_GetShellState`, turns off both LCD backlights via `GSPLCD_PowerOffBacklight`, and pauses GPU rendering to save battery.
  - Locks face buttons and touch input while keeping `L`/`R` track skip, `START` play/pause, and the volume slider active.
- Dual-screen Win Vista layout (`400x240` top, `320x240` bottom):
  - Top screen (`400x240`): status bar, album art (with a KDE Oxygen disc fallback when no cover is embedded), track metadata, 7-band equalizer, progress bar, and toggleable synced lyrics (`Y`).
  - Bottom screen (`320x240`): 6 touch tabs (`Queue`, `Home`, `Library`, `SD Card`, `Search`, `Settings`), scrollable track list, 3DS software keyboard (`swkbd`) search, and transport bar (`Prev`, `Play/Pause`, `Next`, `Pocket Sleep`).
  - Selectable wallpapers in `Settings -> Win Vista Wallpaper`: raytraced Aurora (default) plus two CC BY 4.0 Asadal backdrops (`Water Buds` and `Eco Park`). See [CREDITS.md](CREDITS.md) for asset licenses.
- Online and offline audio:
  - Streams, caches, and downloads (`X`) YouTube Music WebM/Opus tracks via InnerTube HTTPS (`libcurl` + `mbedtls`) and fetches synced lyrics from LRCLib.
  - Plays local `.mp3` (`libmpg123`), `.opus`/`.ogg` (`libopusfile`), `.webm` (`libopus`), and `.wav` files directly from your SD card with matching `.lrc` lyrics offline.

## Installation on 3DS / 2DS

1. Download [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) and extract it to the root of your SD card (this creates `sdmc:/3ds/ytm-3ds/ytm-3ds.3dsx` and `ytm-3ds.smdh`).
   - Alternatively, in **FBI** on your 3DS/2DS, go to `Remote Install -> Manually Enter URL` and enter `https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds.3dsx`.
2. *(Optional for offline music)* Copy `.mp3`, `.opus`, `.ogg`, `.webm`, or `.wav` files (and optional matching `.lrc` files) into `sdmc:/3ds/ytm-3ds/music/` or `sdmc:/music/`.
3. *(Optional for Google playlists and Liked Songs)* Sign in to `music.youtube.com` on a PC or phone, export your cookies as Netscape `cookies.txt` (or paste your `Cookie:` header), and save to `sdmc:/3ds/ytm-3ds/cookies.txt`.
4. Open **Homebrew Launcher** and start **YTM-3DS**.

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
