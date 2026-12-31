#pragma once
#include "IPlayerBackend.h"

#include <mpv/client.h>

#include <atomic>
#include <deque>
#include <string>

// Пользовательские опции mpv, читаемые из конфига при создании бэкенда.
// Пустая строка / 0 = не переопределять, использовать дефолт mpv.
struct MpvInitOptions {
  std::string hwdec;
  std::string framedrop;
  std::string videoSync;
  std::string interpolation;
  std::string deband;
  std::string scale;
  std::string pitchCorrection;
  int cacheMB = 0;
  // Глобальные предпочтения (категория A, в конфиг)
  std::string speed;
  std::string audioChannels;
  std::string audioDevice;
  std::string subScale;
  std::string subPos;
  std::string audioSpdif;
  // HTTP User-Agent для mpv. Пусто = дефолт mpv (`mpv/<ver>`).
  std::string userAgent;
};

class MpvBackend : public wxEvtHandler, public IPlayerBackend {
public:
  explicit MpvBackend(wxWindow *parentWindow, const MpvInitOptions &opts = {});
  ~MpvBackend() override;

  bool AttachToWindow(wxWindow *window) override;
  void Detach() override;
  bool IsAttached() const override { return m_window != nullptr; }

  bool PlayFile(const std::string &path, double startPosition) override;
  bool PlayUrl(const std::string &url, double startPosition = 0.0) override;
  void Play() override;
  void Pause() override;
  void Stop() override;

  void SetVolume(int volume) override;
  void SetMuted(bool muted) override;

  void SetStreamInfoCallback(StreamInfoCallback cb) override {
    m_streamInfoCallback = std::move(cb);
  }

  void SetProgressCallback(ProgressCallback cb) override {
    m_progressCallback = std::move(cb);
  }

  void SetStateCallback(StateCallback cb) override { m_stateCallback = cb; }

  void *GetBackendHandle() const override;
  std::string GetBackendName() const override;
  bool GetPropertyBool(const char *name, bool &out) override;

  void SetPropertyString(const char *name, const std::string &value) override;
  bool GetPropertyString(const char *name, std::string &out) override;
  bool GetOptionDefault(const char *name, std::string &out) override;

  void ResizeEmbeddedWindow(int width, int height) override;
  void SetFullscreen(bool fullscreen) override;

  void ShowOsdText(const std::string &text, int durationMs) override;

  void Shutdown() override;
  void SeekRelative(int seconds) override;
  void SeekAbsolute(int percent) override;

  void AdjustSpeed(double delta) override;
  void ResetSpeed() override;

  void NextAudioTrack() override;
  void PrevAudioTrack() override;

  void ToggleSubtitles() override;
  void NextSubtitleTrack() override;
  void PrevSubtitleTrack() override;

  void SetVideoZoom(double zoom) override;
  void SetVideoAspect(const std::string &aspect) override;
  void SetVideoRotate(int degrees) override;
  void SetAudioDelay(double delay) override;
  double GetAudioDelay() const override;
  double GetSubtitleDelay() const override;
  double GetSubtitleScale() const override;
  int GetSubtitlePos() const override;
  void AdjustAudioDelay(double delta) override;
  void GetVideoZoom(double &zoom) const override;
  void GetVideoRotate(int &degrees) const override;
  void ToggleVideoMirror() override;
  void ToggleVideoFlipVertical() override;
  void ResetVideoFilters() override;
  void SendCommand(const std::string &cmd) override;
  void ToggleVideoDeinterlace() override;
  void ToggleVideoSharpen() override;
  std::vector<AudioDevice> GetAudioDevices() const override;
  std::vector<std::pair<int, wxString>> GetAudioTracks() const override;
  int GetCurrentAudioTrack() const override;
  void SetAudioTrack(int trackId) override;
  std::vector<std::pair<int, wxString>> GetSubtitleTracks() const override;
  int GetCurrentSubtitleTrack() const override;
  void SetSubtitleTrack(int trackId) override;

  // --- методы записи ---
  void SetRecordStateCallback(RecordStateCallback cb) override {
    m_recordStateCb = std::move(cb);
  }
  void StartRecording(const std::string &filename) override;
  void StopRecording() override;
  bool IsRecording() const override { return m_isRecording; }

  void SetErrorCallback(ErrorCallback cb) override {
    m_errorCallback = std::move(cb);
  }
  void SetRetryPolicy(const RetryPolicy &policy) override {
    m_retryPolicy = policy;
  }
  void SetNetworkTimeout(int seconds) override {
    m_networkTimeoutSec = seconds;
  }
   void SetYtdlEnabled(bool enabled) override {
     m_ytdlEnabled = enabled;
     if (m_mpv && m_initialized)
       TrySetProp("ytdl", enabled ? "yes" : "no", m_ytdlAvailable);
   }

private:
  // --- retry engine (stage 1) ---
  RetryPolicy m_retryPolicy;
  int m_retryCount = 0;
  double m_retryLoopStart = 0.0;
  int m_playEpoch = 0;
  int m_retryEpoch = -1;
  double m_retryStartPos = 0.0;
  bool m_recordWasActive = false;
  bool m_loadConfirmed = false;
  bool m_watchdogArmed = false;
  int64_t m_watchdogArmedAt = 0;
  double m_lastPlayingSince = 0.0;
   bool m_loadfile5Args = false;
   int m_networkTimeoutSec = 0;
   bool m_initialized = false;
   bool m_ytdlAvailable = true;
   bool m_ytdlEnabled = true;
   bool TrySetProp(const char *name, const std::string &value, bool &available);
  wxTimer m_retryTimer;
  wxTimer m_healthTimer;
  ErrorCallback m_errorCallback;
  // m_everPlayed removed: only read in RetryOrFail (1286), written in PlayFile/PlayUrl/FILE_LOADED — all removed by fix 1.
  std::deque<std::string> m_logRing; // mpv log ring for current load attempt
  double m_lastKnownPos = 0.0;
  double m_lastKnownDur = 0.0;
  bool m_echoPending = false; // stop sent, waiting for END_FILE echo

  bool m_isRecording = false;
  RecordStateCallback m_recordStateCb;

  mpv_handle *m_mpv = nullptr;
  wxWindow *m_parentWindow = nullptr;

  std::string m_lastUrl;
  wxWindow *m_window = nullptr;

  ProgressCallback m_progressCallback;
  StreamInfoCallback m_streamInfoCallback;
  StateCallback m_stateCallback;

  bool Loadfile(const std::string &path, const std::string &opts);
  std::string BuildLoadfileOpts(double startPos) const;
  void ScheduleRetry(int errorCode, const std::string &reasonText);
  void MaybeResetRetryCount();
  void RetryOrFail(int errorCode, const std::string &reasonText,
                   const std::string &finalMessage);
  bool ClassifyEndFileError(int code) const;
  std::string BuildErrorDescription(int code) const;
  bool IsFatalNetworkError(std::string &detail) const;
  void EmitFatal(int errorCode, const std::string &msg);
  void OnRetryTimer(wxTimerEvent &);
  void OnHealthTimer(wxTimerEvent &);

  static void WakeupCallback(void *ctx);
  void ProcessMpvEvents();
  void HandleEvent(mpv_event *ev);
  void EmitStreamInfo();
  void EmitProgress();
  std::atomic<bool> m_wakeupPending{false};
  bool m_processingEvents = false;

   // Вспомогательные для получения данных
   double GetTimePos() const;
   double GetDuration() const;
   double GetPercentPos() const;
   double GetCacheDuration() const;
   int GetCachePercent() const;
   bool IsPausedForCache() const;

   // --- stalled detection (v3+) ---
   bool m_aborting = false;
   double m_stallProbePos = 0.0;
   int64_t m_stallProbeMs = 0;
   int64_t m_stallSinceMs = 0;
   int64_t m_lastOsdUpdateMs = 0;
   bool m_bufferingOsdShown = false;
   void AbortLoad();
   void ClearStallOsd();
   static bool ReadPropAsBool(mpv_handle *mpv, const char *name, bool &out);
};
