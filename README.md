# YTM-3DS

A native YouTube Music and offline MP3 player for the Nintendo 3DS and 2DS (including New 3DS / New 2DS XL). It uses a Win Vista UI built with POV-Ray 3.7, Inkscape, and ImageMagick alongside the 3DS system font (Rodin) and hardware button glyphs. A Metro theme toggle is available in Settings.

## Download

### Nintendo 3DS / 2DS (`v1.2.0`)
- **HOME Menu `.cia` (FBI install):** [ytm-3ds.cia](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds.cia)
- **SD-ready zip (includes both `.cia` and `.3dsx`):** [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) — unzip straight to the root of your SD card.
- **Direct `.3dsx` (Homebrew Launcher):** [ytm-3ds.3dsx](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds.3dsx)

### PC Companion App (`companion-v1.0.0`, Recommended)
- **Windows standalone `.exe` (native Rust, no Python required):** [YTM-3DS-Companion-windows.exe](https://github.com/K0RG-06-CA/ytm-3ds/releases/download/companion-v1.0.0/YTM-3DS-Companion-windows.exe)
- **Source / Linux / macOS:** See the [`companion-rs`](https://github.com/K0RG-06-CA/ytm-3ds/tree/companion-rs) branch.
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
- Dual-screen **Win Vista (Frutiger Aero)** layout (`400x240` top, `320x240` bottom) with live **Metro** theme toggle:
  - Top screen (`400x240`): glossy Vista glass status bar, frosted glass Now Playing stage, album art (decoded off the main thread with a KDE Oxygen disc fallback), track metadata, 7-band equalizer, progress bar, and toggleable synced lyrics (`Y`).
  - Bottom screen (`320x240`): 6 touch tabs (`Queue`, `Home`, `Library`, `SD Card`, `Search`, `Settings`), scrollable track list, 3DS software keyboard (`swkbd`) search, and WMP 11/12 3D glass transport orbs (`Prev`, `Play/Pause`, `Next`, `Pocket Sleep`).
  - Lazy-loaded wallpapers in `Settings -> Win Vista Wallpaper`: raytraced Aurora (default) plus two CC BY 4.0 Asadal backdrops (`Water Buds` and `Eco Park`). See [CREDITS.md](CREDITS.md) for asset licenses.
- Online and offline audio:
  - Background network & SD workers keep the UI responsive while scanning SD libraries, decoding cover art, searching, loading feeds, buffering, or downloading (`B` cancels active downloads).
  - Streams, caches, and downloads (`X`) YouTube Music audio via the self-hosted companion proxy or InnerTube HTTPS (`libcurl` + `mbedtls`), and fetches synced lyrics from LRCLib.
  - Plays local `.mp3` (`libmpg123`), `.opus`/`.ogg` (`libopusfile`), `.webm` (`libopus`), and `.wav` files directly from your SD card with matching `.lrc` lyrics completely offline.
  - 3-buffer NDSP stereo audio output with a 7-band frequency equalizer.

## YTM-3DS Companion (Easiest Setup & Offline Playlists)

**[YTM-3DS Companion](https://github.com/K0RG-06-CA/ytm-3ds/releases/tag/companion-v1.0.0)** is a lightweight native Rust desktop app styled with matching **Win Vista (Frutiger Aero)** & **Metro** themes. It replaces all manual terminal/cookie steps:

1. **Stream Proxy tab:** Click **Start Proxy** to run a token-authenticated LAN audio proxy backed by `yt-dlp` (handles YouTube's PO tokens and SABR streaming automatically, with on-disk caching and 1-click `yt-dlp` updates).
2. **Connect 3DS tab:** Open **Wi-Fi Setup** on your 3DS / 2DS, type the IP and 6-digit PIN into the companion app, pick your browser (or `cookies.txt`), and click **Connect 3DS** — it sends your proxy URL, token, and YouTube-only auth cookies in one click.
3. **SD Sync & Player tab:** Point **Save to folder** at your 3DS SD card (`sdmc:/music/` or `sdmc:/3ds/ytm-3ds/music/`), paste any YouTube Music track or playlist URL, and click **Download** to sync full playlists for **100% offline listening** on the go (with a built-in PC preview player).

> Make sure `yt-dlp` is installed on your PATH on Windows (`winget install yt-dlp.yt-dlp`) for streaming and playlist downloads.

## Installation on 3DS / 2DS

### Option A: HOME Menu (`.cia`)
1. Scan the `.cia` QR code above in **FBI** (`Remote Install -> Scan QR Code`), or extract [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) to the root of your SD card and install `sdmc:/cias/ytm-3ds.cia` in **FBI**.
2. Open **YTM-3DS** from the HOME Menu.

### Option B: Homebrew Launcher (`.3dsx`)
1. Extract [ytm-3ds-sd.zip](https://github.com/K0RG-06-CA/ytm-3ds/releases/latest/download/ytm-3ds-sd.zip) to the root of your SD card (this creates `sdmc:/3ds/ytm-3ds/ytm-3ds.3dsx` and `ytm-3ds.smdh`), or scan the `.3dsx` QR code above in **FBI**.
2. Open **Homebrew Launcher** and start **YTM-3DS**.

### Manual Sign-In & Headless Proxy (Without the Companion App)

If you prefer not to use the desktop companion app (for example, on a Raspberry Pi, VPS, or phone), you can still configure cookies and the CLI proxy manually:

#### Step 1: Get your YouTube Music cookies (choose one method)

**Option 1 — Browser DevTools (no extensions or extra tools):**
1. Open [music.youtube.com](https://music.youtube.com) in Firefox, Chrome, or Edge and make sure you are signed in.
2. Open DevTools (`F12`), switch to the **Network** tab, and click **Library** or refresh the page.
3. Click any request to `music.youtube.com` (for example `browse` or `next`).
4. Right-click that request → **Copy → Copy as cURL** (or copy the `Cookie:` header from **Request Headers**).

**Option 2 — `Get cookies.txt LOCALLY` browser extension:**
1. Open [music.youtube.com](https://music.youtube.com) while signed in.
2. Click the extension icon and export cookies for the **current site only** as `cookies.txt`.

**Option 3 — `yt-dlp` (PowerShell / Terminal):**
Save to a writable folder like your Desktop (not `C:\WINDOWS\system32`) and filter to YouTube cookies so the file stays under YTM-3DS's 64 KB limit:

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

#### Headless CLI Audio Proxy (Raspberry Pi / VPS / Linux)
You can also run the standalone Python CLI proxy on a headless server:

```bash
python3 proxy/ytm_proxy.py --cookies-from-browser firefox
```

It prints a **Proxy URL** and **Proxy Token** that you paste into the YTM-3DS Wi-Fi Setup page. See [proxy/README.md](proxy/README.md) for full details.

#### How Sign-In Works & Safety
- **Stays on your local network:** Wi-Fi Setup runs a temporary local HTTP server on your 3DS / 2DS protected by a CSPRNG 6-digit PIN, 5-attempt lockout, 3-minute auto-expiry countdown, and strict `Host` header check, shutting down immediately once you connect (or press `B`). Use only on a trusted home Wi-Fi network.
- **Direct HTTPS to YouTube Music:** YTM-3DS uses `SAPISID` / `__Secure-3PAPISID` to generate standard `SAPISIDHASH` headers and connects directly to `music.youtube.com` over TLS 1.2+ using bundled CA certificates (`romfs/certs/cacert.pem`). If you use a Brand Account or secondary Google account, adjust `Settings -> AuthUser Idx` (`0..3`).
- **YouTube-only cookie filtering:** Both YTM-3DS and YTM-3DS Companion persist only YouTube auth cookies (ignoring unrelated sites) and reject files larger than 64 KB.
- **Clean sign-out:** Choosing `Settings -> Google Auth -> Sign Out` securely zeroes your session from RAM (`mbedtls_platform_zeroize`), overwrites `sdmc:/3ds/ytm-3ds/cookies.txt` with zeros, and deletes it.
- **Keep cookies private:** Treat `cookies.txt` like a password—never share it or upload it publicly. If you ever think it was exposed, signing out of YouTube Music in your browser (or revoking the session in your Google Account security settings) invalidates it.

### Offline Music
Use the **SD Sync & Player** tab in **YTM-3DS Companion**, or manually copy `.mp3`, `.opus`, `.ogg`, `.webm`, or `.wav` files (and optional matching `.lrc` files) into `sdmc:/3ds/ytm-3ds/music/` or `sdmc:/music/`.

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
