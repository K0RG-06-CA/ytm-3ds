//! Mini PC preview player for downloaded tracks (Tab 3).
//!
//! Real playback uses `rodio`. The audio output is initialized lazily on
//! first play; without an audio device (or for an unsupported format such
//! as WebM/Opus on some builds) playback calls return a clean
//! [`PlayerError`] and the rest of the app is unaffected.

use std::fmt;
use std::fs::File;
use std::io::BufReader;
use std::path::{Path, PathBuf};

use rodio::{Decoder, OutputStream, Sink};

pub const AUDIO_SUFFIXES: [&str; 5] = [".webm", ".opus", ".ogg", ".mp3", ".wav"];

#[derive(Debug, Clone, PartialEq)]
pub struct PlayerError(pub String);

impl fmt::Display for PlayerError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{}", self.0)
    }
}
impl std::error::Error for PlayerError {}

pub fn list_audio_files(folder: &Path) -> Vec<PathBuf> {
    let mut out = Vec::new();
    if let Ok(entries) = std::fs::read_dir(folder) {
        for e in entries.flatten() {
            let p = e.path();
            if !p.is_file() {
                continue;
            }
            let ext = p
                .extension()
                .map(|x| x.to_string_lossy().to_lowercase())
                .unwrap_or_default();
            if AUDIO_SUFFIXES.contains(&format!(".{ext}").as_str()) {
                out.push(p);
            }
        }
    }
    out.sort();
    out
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PlaybackState {
    Stopped,
    Playing,
    Paused,
}

/// Playlist + play/pause/stop/volume over a lazy `rodio` backend.
pub struct PreviewPlayer {
    pub tracks: Vec<PathBuf>,
    pub index: Option<usize>,
    pub volume: f32,
    pub state: PlaybackState,
    // Kept alive while playing; dropping the stream stops output.
    _stream: Option<OutputStream>,
    handle: Option<rodio::OutputStreamHandle>,
    sink: Option<Sink>,
    /// Path loaded in the current sink (identity for pause/resume checks).
    current_path: Option<PathBuf>,
    backend_error: Option<String>,
}

impl Default for PreviewPlayer {
    fn default() -> Self {
        Self::new()
    }
}

impl PreviewPlayer {
    pub fn new() -> Self {
        Self {
            tracks: Vec::new(),
            index: None,
            volume: 0.8,
            state: PlaybackState::Stopped,
            _stream: None,
            handle: None,
            sink: None,
            current_path: None,
            backend_error: None,
        }
    }

    pub fn backend_error(&self) -> Option<&str> {
        self.backend_error.as_deref()
    }

    pub fn current(&self) -> Option<&Path> {
        self.index.and_then(|i| self.tracks.get(i)).map(|p| p.as_path())
    }

    pub fn set_tracks(&mut self, tracks: Vec<PathBuf>, index: usize) {
        self.stop_internal();
        self.tracks = tracks;
        self.index = if self.tracks.is_empty() {
            None
        } else {
            Some(index.min(self.tracks.len() - 1))
        };
    }

    /// Play track `index` (or the current track when `None`).
    ///
    /// Transactional: the new file is opened and decoded before the index,
    /// sink, or state change. On failure the previous track keeps its
    /// consistent index/state and the error is returned.
    pub fn play(&mut self, index: Option<usize>) -> Result<(), PlayerError> {
        let target = index.or(self.index);
        let Some(target) = target else {
            return Err(PlayerError("no track selected".into()));
        };
        if target >= self.tracks.len() {
            return Err(PlayerError(format!("track index out of range: {target}")));
        }
        let path = self.tracks[target].clone();
        if !path.is_file() {
            return Err(PlayerError(format!("track not found: {}", path.display())));
        }
        if self.state == PlaybackState::Paused
            && self.current_path.as_deref() == Some(path.as_path())
        {
            if let Some(sink) = &self.sink {
                sink.play();
                self.state = PlaybackState::Playing;
                self.index = Some(target);
                return Ok(());
            }
        }
        // Fresh start: (re)create output if needed, decode, play.
        if self._stream.is_none() {
            match OutputStream::try_default() {
                Ok((stream, handle)) => {
                    self._stream = Some(stream);
                    self.handle = Some(handle);
                    self.backend_error = None;
                }
                Err(e) => {
                    let msg = format!("audio device unavailable: {e}");
                    self.backend_error = Some(msg.clone());
                    return Err(PlayerError(msg));
                }
            }
        }
        let handle = self
            .handle
            .as_ref()
            .ok_or_else(|| PlayerError("audio device unavailable".into()))?
            .clone();
        let file = File::open(&path)
            .map_err(|e| PlayerError(format!("could not open {}: {e}", path.display())))?;
        let source = Decoder::new(BufReader::new(file)).map_err(|e| {
            PlayerError(format!(
                "unsupported or corrupt audio format in {}: {e}",
                path.display()
            ))
        })?;
        let sink = match Sink::try_new(&handle) {
            Ok(s) => s,
            Err(e) => {
                self._stream = None;
                self.handle = None;
                if let Some(old) = self.sink.take() {
                    old.stop();
                }
                self.current_path = None;
                self.state = PlaybackState::Stopped;
                let msg = format!("audio device unavailable: {e}");
                self.backend_error = Some(msg.clone());
                return Err(PlayerError(msg));
            }
        };
        if let Some(old) = self.sink.take() {
            old.stop();
        }
        sink.set_volume(self.volume);
        sink.append(source);
        sink.play();
        self.sink = Some(sink);
        self.current_path = Some(path);
        self.index = Some(target);
        self.state = PlaybackState::Playing;
        Ok(())
    }

    pub fn pause(&mut self) {
        if let Some(sink) = &self.sink {
            sink.pause();
            self.state = PlaybackState::Paused;
        }
    }

    pub fn stop(&mut self) {
        self.stop_internal();
    }

    fn stop_internal(&mut self) {
        if let Some(sink) = self.sink.take() {
            sink.stop();
        }
        self.current_path = None;
        self.state = PlaybackState::Stopped;
    }

    /// Observe sink completion (natural end of track). Call every UI frame:
    /// a finished track transitions to Stopped instead of reporting
    /// Playing/Paused forever.
    pub fn poll(&mut self) {
        if self.state == PlaybackState::Stopped {
            return;
        }
        let finished = self.sink.as_ref().is_none_or(|s| s.empty());
        if finished {
            self.sink = None;
            self.current_path = None;
            self.state = PlaybackState::Stopped;
        }
    }

    pub fn set_volume(&mut self, volume: f32) {
        let volume = if volume.is_nan() { 0.0 } else { volume };
        self.volume = volume.clamp(0.0, 1.0);
        if let Some(sink) = &self.sink {
            sink.set_volume(self.volume);
        }
    }

    pub fn is_playing(&self) -> bool {
        self.state == PlaybackState::Playing
            && self.sink.as_ref().is_none_or(|s| !s.empty())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp_dir(tag: &str) -> PathBuf {
        let stamp = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!(
            "ytm3ds-player-test-{tag}-{}-{stamp}",
            std::process::id()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn list_audio_files_sorted_and_filtered() {
        let dir = tmp_dir("list");
        for name in ["b.mp3", "a.webm", "c.opus", "d.ogg", "e.wav"] {
            std::fs::write(dir.join(name), b"x").unwrap();
        }
        std::fs::write(dir.join("notes.txt"), b"no").unwrap();
        std::fs::write(dir.join("cover.m4a"), b"no").unwrap();
        let tracks = list_audio_files(&dir);
        let names: Vec<String> = tracks
            .iter()
            .map(|p| p.file_name().unwrap().to_string_lossy().to_string())
            .collect();
        assert_eq!(names, vec!["a.webm", "b.mp3", "c.opus", "d.ogg", "e.wav"]);
        assert!(list_audio_files(Path::new("does-not-exist-ytm3ds")).is_empty());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn player_state_volume_and_errors() {
        let dir = tmp_dir("state");
        let wav = dir.join("tone.wav");
        std::fs::write(&wav, b"not a real wav at all").unwrap();
        let mut player = PreviewPlayer::new();
        player.set_tracks(list_audio_files(&dir), 0);
        assert_eq!(player.current(), Some(wav.as_path()));
        player.set_volume(2.0);
        assert_eq!(player.volume, 1.0);
        player.set_volume(-1.0);
        assert_eq!(player.volume, 0.0);
        player.set_volume(0.5);
        assert_eq!(player.volume, 0.5);

        // Garbage audio: graceful error (no audio device, or decode error).
        // Either outcome is acceptable; it must never panic.
        let _ = player.play(Some(0));
        player.pause();
        player.stop();
        assert_eq!(player.state, PlaybackState::Stopped);

        // Failed switch leaves the previous index/state consistent.
        let mut psw = PreviewPlayer::new();
        psw.set_tracks(vec![dir.join("missing.mp3"), wav.clone()], 0);
        let played = psw.play(Some(1)); // garbage wav: decode or device error
        if played.is_err() {
            assert_eq!(psw.index, Some(0), "failed play must not move the index");
        }
        assert_eq!(psw.state, PlaybackState::Stopped);
        psw.poll(); // no sink: must not panic or change state
        assert_eq!(psw.state, PlaybackState::Stopped);

        // Missing file: deterministic error before any backend use.
        let mut p2 = PreviewPlayer::new();
        p2.set_tracks(vec![dir.join("missing.mp3")], 0);
        assert!(p2.play(Some(0)).is_err());
        assert!(p2.play(Some(9)).is_err());

        let mut p3 = PreviewPlayer::new();
        assert!(p3.play(None).is_err());
        p3.set_volume(2.0);
        assert_eq!(p3.volume, 1.0);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
