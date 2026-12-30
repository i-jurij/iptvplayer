#pragma once
#include <string>
#include <wx/wx.h>

struct StreamInfo {
  int width = 0;
  int height = 0;
  int fps = 0;
  std::string videoCodec;
  std::string audioCodec;
};

struct ProgressInfo {
  double timePos = 0.0;        // текущая позиция (сек)
  double duration = 0.0;       // длительность (сек)
  double percentPos = 0.0;     // прогресс 0-100%
  double cacheDuration = 0.0;  // буфер в сек (для потоков)
  int cachePercent = 0;        // буфер 0-100% (для потоков)
  bool pausedForCache = false; // ждёт ли буфер
};

enum class PlaybackErrorSeverity { Retryable, Fatal };

using ErrorCallback = std::function<void(int code, const std::string &message,
                                          PlaybackErrorSeverity severity,
                                          int attempt, int maxRetries)>;

struct RetryPolicy {
  int maxRetries = 0;
  bool restartOnEof = false;
  int baseDelayMs = 500;
  int maxDelayMs = 8000;
  int stabilityResetSec = 10;
  int watchdogMs = 20000;
  int eofSlackSec = 5;
  // Эскалация stalled: 0 = только OSD, без retry.
  int stallTimeoutSec = 0;
};

class IPlayerBackend {
public:
  virtual ~IPlayerBackend() = default;

  using StreamInfoCallback = std::function<void(const StreamInfo &)>;
  using ProgressCallback = std::function<void(const ProgressInfo &)>;
  using StateCallback = std::function<void(int)>;

  // --- Новый колбэк для состояния записи ---
  using RecordStateCallback = std::function<void(
      bool isRecording, const std::string &filename, const std::string &error)>;

  virtual void SetStreamInfoCallback(StreamInfoCallback cb) = 0;
  virtual void SetProgressCallback(ProgressCallback cb) = 0;
  virtual void SetStateCallback(StateCallback cb) = 0;

  virtual bool AttachToWindow(wxWindow *window) = 0;
  virtual void Detach() = 0;
  virtual bool IsAttached() const = 0;

  virtual bool PlayFile(const std::string &path, double startPosition = 0.0) = 0;
  virtual bool PlayUrl(const std::string &url, double startPosition = 0.0) = 0;
  virtual void Play() = 0;
  virtual void Pause() = 0;
  virtual void Stop() = 0;

  virtual void SetVolume(int volume) = 0;
  virtual void SetMuted(bool muted) = 0;

  virtual void *GetBackendHandle() const = 0;
  virtual std::string GetBackendName() const = 0;
  virtual bool GetPropertyBool(const char *name, bool &out) = 0;

  // --- Обобщённый доступ к свойствам/опциям mpv (для рантайм-настроек) ---
  virtual void SetPropertyString(const char *name,
                                 const std::string &value) = 0;
  virtual bool GetPropertyString(const char *name, std::string &out) = 0;
  virtual bool GetOptionDefault(const char *name, std::string &out) = 0;

  virtual void ResizeEmbeddedWindow(int, int) {}

  virtual void SetFullscreen(bool fullscreen) = 0;

  virtual void ShowOsdText(const std::string &text, int durationMs) = 0;

  virtual void Shutdown() = 0;
  
  virtual void SeekRelative(int seconds) = 0;
  virtual void SeekAbsolute(int percent) = 0;

  virtual void AdjustSpeed(double delta) = 0;
  virtual void ResetSpeed() = 0;

  virtual void NextAudioTrack() = 0;
  virtual void PrevAudioTrack() = 0;

  virtual void ToggleSubtitles() = 0;
  virtual void NextSubtitleTrack() = 0;
  virtual void PrevSubtitleTrack() = 0;

  virtual void SetVideoZoom(double zoom) = 0;
  virtual void SetVideoAspect(const std::string &aspect) = 0;
  virtual void SetVideoRotate(int degrees) = 0;
  virtual void SetAudioDelay(double delay) = 0;
  virtual double GetAudioDelay() const = 0;
  virtual double GetSubtitleDelay() const = 0;
  virtual double GetSubtitleScale() const = 0;
  virtual int GetSubtitlePos() const = 0;

  // Audio tracks
  virtual std::vector<std::pair<int, wxString>> GetAudioTracks() const = 0;
  virtual int GetCurrentAudioTrack() const = 0;
  virtual void SetAudioTrack(int trackId) = 0;

  // Subtitle tracks
  virtual std::vector<std::pair<int, wxString>> GetSubtitleTracks() const = 0;
  virtual int GetCurrentSubtitleTrack() const = 0;
  virtual void SetSubtitleTrack(int trackId) = 0;
  virtual void GetVideoZoom(double &zoom) const = 0;
  virtual void GetVideoRotate(int &degrees) const = 0;
  virtual void AdjustAudioDelay(double delta) = 0;
  virtual void ToggleVideoMirror() = 0;
  virtual void ToggleVideoFlipVertical() = 0;
  virtual void ResetVideoFilters() = 0;

  // Универсальная команда в mpv (для equalizer, crop и пр.)
  virtual void SendCommand(const std::string &cmd) = 0;
  virtual void ToggleVideoDeinterlace() = 0;
  virtual void ToggleVideoSharpen() = 0;

  // Список аудиоустройств: <name, description>
  using AudioDevice = std::pair<std::string, std::string>;
  virtual std::vector<AudioDevice> GetAudioDevices() const = 0;

  // --- методы для записи ---
  virtual void SetRecordStateCallback(RecordStateCallback cb) = 0;
  virtual void StartRecording(const std::string &filename) = 0;
  virtual void StopRecording() = 0;
  virtual bool IsRecording() const = 0;

  virtual void SetErrorCallback(ErrorCallback) = 0;
  virtual void SetRetryPolicy(const RetryPolicy &) = 0;
  virtual void SetNetworkTimeout(int) = 0;
  virtual void SetYtdlEnabled(bool) = 0;
};
