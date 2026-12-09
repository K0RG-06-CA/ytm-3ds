"""Mini PC preview player for cached/downloaded tracks (Tab 3).

Real playback uses ``pygame.mixer`` when installed (``pip install pygame``).
Without it the player still tracks the playlist and positions, and every
playback call raises :class:`PlayerUnavailableError` with a fix-up hint —
the rest of the app (proxy, sync) is unaffected.
"""

from __future__ import annotations

import contextlib
import time
import wave
from pathlib import Path
from typing import Optional

AUDIO_SUFFIXES = {".webm", ".opus", ".ogg", ".mp3", ".wav", ".m4a"}


class PlayerUnavailableError(RuntimeError):
    """Preview playback backend (pygame) is not installed."""


def list_audio_files(folder: Path | str) -> list[Path]:
    folder = Path(folder)
    if not folder.is_dir():
        return []
    return sorted(
        p for p in folder.iterdir()
        if p.is_file() and p.suffix.lower() in AUDIO_SUFFIXES
    )


def wav_duration_seconds(path: Path) -> Optional[float]:
    """Duration for WAV files via the stdlib ``wave`` module; else None."""
    try:
        with contextlib.closing(wave.open(str(path), "rb")) as wf:
            frames = wf.getnframes()
            rate = wf.getframerate()
            return frames / rate if rate else None
    except (wave.Error, EOFError, OSError):
        return None


class PreviewPlayer:
    """Playlist + play/pause/seek/volume over an optional pygame backend."""

    def __init__(self) -> None:
        self.tracks: list[Path] = []
        self.index: int = -1
        self.volume: float = 0.8
        self._pygame = None
        self._started_at: Optional[float] = None  # monotonic, when playing
        self._offset: float = 0.0                # seek offset (seconds)
        self._paused_at: Optional[float] = None  # accumulated position
        self._backend_error: Optional[str] = None
        self._init_backend()

    # -- backend --------------------------------------------------------

    def _init_backend(self) -> None:
        try:
            import pygame  # type: ignore[import-not-found]
        except ImportError:
            self._backend_error = (
                "preview playback needs pygame: pip install pygame"
            )
            return
        try:
            pygame.mixer.init()
        except Exception as exc:  # no audio device (headless CI etc.)
            self._backend_error = f"audio device unavailable: {exc}"
            return
        self._pygame = pygame

    @property
    def backend_available(self) -> bool:
        return self._pygame is not None

    @property
    def backend_error(self) -> Optional[str]:
        return self._backend_error

    def _require_backend(self) -> None:
        if self._pygame is None:
            raise PlayerUnavailableError(
                self._backend_error or "preview playback unavailable"
            )

    # -- playlist -------------------------------------------------------

    @property
    def current(self) -> Optional[Path]:
        if 0 <= self.index < len(self.tracks):
            return self.tracks[self.index]
        return None

    def set_tracks(self, tracks: list[Path], index: int = 0) -> None:
        self.tracks = list(tracks)
        self.index = index if tracks else -1
        self._reset_position()

    def _reset_position(self) -> None:
        self._started_at = None
        self._offset = 0.0
        self._paused_at = None

    # -- transport ------------------------------------------------------

    def load(self, path: Path) -> None:
        self._require_backend()
        if not Path(path).is_file():
            raise PlayerUnavailableError(f"track not found: {path}")
        self._pygame.mixer.music.load(str(path))
        self._pygame.mixer.music.set_volume(self.volume)
        self._reset_position()

    def play(self, index: Optional[int] = None) -> None:
        self._require_backend()
        if index is not None:
            if not (0 <= index < len(self.tracks)):
                raise IndexError(f"track index out of range: {index}")
            self.index = index
            self.load(self.tracks[index])
        elif self.current is None:
            raise PlayerUnavailableError("no track selected")
        elif self._started_at is None and self._paused_at is None:
            self.load(self.current)
        # Resume from pause offset via fresh start (pygame has no resume-seek).
        start = self._paused_at or 0.0
        self._pygame.mixer.music.play(start=start) if start else self._pygame.mixer.music.play()
        self._offset = start
        self._started_at = time.monotonic()
        self._paused_at = None

    def pause(self) -> None:
        if self._pygame is None:
            return
        self._paused_at = self.position()
        self._pygame.mixer.music.pause()
        self._started_at = None

    def stop(self) -> None:
        if self._pygame is None:
            return
        self._pygame.mixer.music.stop()
        self._reset_position()

    def seek(self, seconds: float) -> None:
        """Seek within the current track (restarts playback at offset)."""
        self._require_backend()
        if self.current is None:
            return
        seconds = max(0.0, float(seconds))
        was_playing = self._started_at is not None
        self._pygame.mixer.music.stop()
        self._pygame.mixer.music.play(start=seconds)
        self._offset = seconds
        self._paused_at = None
        self._started_at = time.monotonic() if was_playing else None
        if not was_playing:
            self._pygame.mixer.music.pause()
            self._paused_at = seconds
            self._started_at = None

    def set_volume(self, volume: float) -> None:
        self.volume = min(1.0, max(0.0, float(volume)))
        if self._pygame is not None:
            self._pygame.mixer.music.set_volume(self.volume)

    # -- state ----------------------------------------------------------

    @property
    def is_playing(self) -> bool:
        return self._started_at is not None

    def position(self) -> float:
        """Current position in seconds (0.0 when stopped/unavailable)."""
        if self._started_at is not None:
            return self._offset + (time.monotonic() - self._started_at)
        if self._paused_at is not None:
            return self._paused_at
        return 0.0

    def duration(self) -> Optional[float]:
        current = self.current
        return wav_duration_seconds(current) if current else None
