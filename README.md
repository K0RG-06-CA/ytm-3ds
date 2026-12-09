# YTM-3DS

A native YouTube Music and offline MP3 player for the Nintendo 3DS and 2DS (including New 3DS / New 2DS XL). It uses a Win Vista UI built with POV-Ray 3.7, Inkscape, and ImageMagick alongside the 3DS system font (Rodin) and hardware button glyphs. A Metro theme toggle is available in Settings.

## Download

- **HOME Menu `.cia` (FBI install):** [ytm-3ds.cia](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds.cia)
- **SD-ready zip (includes both `.cia` and `.3dsx`):** [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) — unzip straight to the root of your SD card.
- **Direct `.3dsx` (Homebrew Launcher):** [ytm-3ds.3dsx](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds.3dsx)
- **All releases:** [Releases page](https://github.com/K0RG-06-CA/ytm-3ds/releases)

### FBI QR Codes

Open **FBI** on your 3DS / 2DS, select `Remote Install -> Scan QR Code`, and scan either code below:

| HOME Menu (`.cia`) | Homebrew Launcher (`.3dsx`) |
| :---: | :---: |
| ![FBI QR code for ytm-3ds.cia](meta/qr_cia.png) | ![FBI QR code for ytm-3ds.3dsx](meta/qr_3dsx.png) |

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
  - Background network worker keeps the UI responsive while searching, loading feeds, buffering, or downloading (`B` cancels active downloads).
  - Streams, caches, and downloads (`X`) YouTube Music WebM/Opus tracks via InnerTube HTTPS (`libcurl` + `mbedtls`) and fetches synced lyrics from LRCLib.
  - Plays local `.mp3` (`libmpg123`), `.opus`/`.ogg` (`libopusfile`), `.webm` (`libopus`), and `.wav` files directly from your SD card with matching `.lrc` lyrics offline.
  - 3-buffer NDSP stereo audio output with a 7-band frequency equalizer.

## Installation on 3DS / 2DS

### Option A: HOME Menu (`.cia`)
1. Scan the `.cia` QR code above in **FBI** (`Remote Install -> Scan QR Code`), or extract [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) to the root of your SD card and install `sdmc:/cias/ytm-3ds.cia` in **FBI**.
2. Open **YTM-3DS** from the HOME Menu.

### Option B: Homebrew Launcher (`.3dsx`)
1. Extract [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) to the root of your SD card (this creates `sdmc:/3ds/ytm-3ds/ytm-3ds.3dsx` and `ytm-3ds.smdh`), or scan the `.3dsx` QR code above in **FBI**.
2. Open **Homebrew Launcher** and start **YTM-3DS**.

### Sign In to YouTube Music (Wi-Fi Portal)

#### Step 1: Get your YouTube Music cookies (choose one method)

**Option 1 — Browser DevTools (recommended, no extensions or extra tools):**
1. Open [music.youtube.com](https://music.youtube.com) in Firefox, Chrome, or Edge and make sure you are signed in.
2. Open DevTools (`F12`), switch to the **Network** tab, and click **Library** or refresh the page.
3. Click any request to `music.youtube.com` (for example `browse` or `next`).
4. Right-click that request → **Copy → Copy as cURL** (or copy the `Cookie:` header from **Request Headers**).

**Option 2 — `Get cookies.txt LOCALLY` browser extension:**
1. Open [music.youtube.com](https://music.youtube.com) while signed in.
2. Click the extension icon and export cookies for the **current site only** as `cookies.txt`.

**Option 3 — `yt-dlp` (PowerShell / Terminal):**
Make sure you save to a writable folder like your Desktop (not `C:\WINDOWS\system32`) and filter to YouTube cookies so the file stays small (under YTM-3DS's 64 KB limit) and doesn't include other websites:

```powershell
# PowerShell (Windows) — replace "firefox" with "chrome" or "edge" if needed
yt-dlp --cookies-from-browser firefox --cookies "$HOME\Desktop\all_cookies.txt" --skip-download "https://music.youtube.com/watch?v=dQw4w9WgXcQ"
Select-String -Path "$HOME\Desktop\all_cookies.txt" -Pattern "^(#|.*youtube\.com\t)" | ForEach-Object { $_.Line } | Set-Content "$HOME\Desktop\cookies.txt"
Remove-Item "$HOME\Desktop\all_cookies.txt"
```

```bash
# macOS / Linux — replace "firefox" with "chrome" if needed
yt-dlp --cookies-from-browser firefox --cookies ~/Desktop/all_cookies.txt --skip-download "https://music.youtube.com/watch?v=dQw4w9WgXcQ"
grep -E '^(#|.*youtube\.com\t)' ~/Desktop/all_cookies.txt > ~/Desktop/cookies.txt
rm ~/Desktop/all_cookies.txt
```

#### Step 2: Send cookies & proxy settings to your 3DS / 2DS
1. Open the **Library** tab (or `Settings -> Stream Proxy` / `Google Auth`) on your 3DS / 2DS and press `A` or tap to start **Wi-Fi Setup**.
2. On a phone or PC on the **same Wi-Fi**, open the local URL shown on your 3DS / 2DS (for example `http://192.168.1.42:8080`).
3. Enter the **6-digit PIN** shown on your 3DS / 2DS screen, enter your **Stream Proxy URL & Token** (optional if offline-only) and/or upload `cookies.txt` (or paste `Copy as cURL`), and click **Save & Connect**.
4. *(Alternative without Wi-Fi Portal)* Copy `cookies.txt` directly to `sdmc:/3ds/ytm-3ds/cookies.txt` on your SD card and press `X` on the Library tab.

#### Self-Hosted Audio Proxy (Recommended for Online Streaming)
YouTube now enforces Proof-of-Origin (PO) tokens and SABR streaming on most playback clients, which cannot run natively on a 3DS. Run the included lightweight proxy on your PC, Raspberry Pi, or VPS:

```bash
python3 proxy/ytm_proxy.py --cookies-from-browser firefox
```

It prints a **Proxy URL** and **Proxy Token** that you paste into the YTM-3DS Wi-Fi Setup page. See [proxy/README.md](proxy/README.md) for full details.

#### How Sign-In Works & Safety
- **Stays on your local network:** Wi-Fi Setup runs a temporary local HTTP server on your 3DS / 2DS protected by a 6-digit PIN, 5-attempt lockout, 3-minute auto-expiry, and strict `Host` header check, shutting down immediately once you connect (or press `B`). Use only on a trusted home Wi-Fi network.
- **Direct HTTPS to YouTube Music:** YTM-3DS uses `SAPISID` / `__Secure-3PAPISID` to generate standard `SAPISIDHASH` headers and connects directly to `music.youtube.com` over TLS 1.2+ using bundled CA certificates (`romfs/certs/cacert.pem`). If you use a Brand Account or secondary Google account, adjust `Settings -> AuthUser Idx` (`0..3`).
- **YouTube-only cookie filtering:** YTM-3DS persists only YouTube auth cookies (ignoring unrelated sites) and rejects files larger than 64 KB.
- **Clean sign-out:** Choosing `Settings -> Google Auth -> Sign Out` securely zeroes your session from RAM (`mbedtls_platform_zeroize`), overwrites `sdmc:/3ds/ytm-3ds/cookies.txt` with zeros, and deletes it.
- **Keep cookies private:** Treat `cookies.txt` like a password—never share it or upload it publicly. If you ever think it was exposed, signing out of YouTube Music in your browser (or revoking the session in your Google Account security settings) invalidates it.

### Offline Music
Copy `.mp3`, `.opus`, `.ogg`, `.webm`, or `.wav` files (and optional matching `.lrc` files) into `sdmc:/3ds/ytm-3ds/music/` or `sdmc:/music/`.

## Controls

| Input | Action |
| :--- | :--- |
| **D-Pad / Circle Pad Up & Down** | Navigate list (hold for fast scroll) |
| **ZL / ZR** or **D-Pad Left / Right** | Switch tabs |
| **A** or **Touch** | Play track / toggle setting / start Wi-Fi Sign-In |
| **B** | Cancel active download or Wi-Fi Sign-In / exit playlist |
| **X** | Search (Search tab) / Download track or playlist / Rescan SD (SD tab) |
| **Y** | Toggle Top Screen between Now Playing and Synced Lyrics |
| **L / R** | Previous / Next track *(also works with lid closed in Pocket Mode)* |
| **C-Stick Left / Right** | Seek -10s / +10s |
| **START** | Play / Pause *(also works in Pocket Mode)* |
| **SELECT** | Toggle manual LCD backlight off |
| **START + SELECT** | Exit to HOME Menu / Homebrew Launcher |

## Building from Source

Using Docker (`devkitpro/devkitarm`):

```bash
docker run --rm -v "$(pwd)":/work -w /work devkitpro/devkitarm:latest make -j$(nproc)
```

Or with a local `devkitPro` / `devkitARM` installation (`3ds-dev`, `citro2d`, `3ds-curl`, `3ds-mbedtls`, `3ds-jansson`, `3ds-opusfile`, `3ds-mpg123`), plus `bannertool` and `makerom` for `.cia`:

```bash
make -j$(nproc)
make cia
```
