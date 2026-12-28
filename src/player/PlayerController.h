#pragma once

#include "IPlayerBackend.h"

#include <wx/app.h>
#include <wx/window.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <string>

enum class PlayerState { Stopped, Playing, Paused, FileLoaded, Error };

class PlayerController : public wxEvtHandler {
public:
  PlayerController(std::unique_ptr<IPlayerBackend> backend);
  ~PlayerController();

  bool GetPropertyInt(const std::string &name, int64_t &value) const;
  void SetPropertyString(const char *name, const std::string &value);
  bool GetPropertyString(const char *name, std::string &out);
  bool GetOptionDefault(const char *name, std::string &out);

  void SetStreamInfoCallback(IPlayerBackend::StreamInfoCallback cb) {
    m_streamInfoCallback = std::move(cb);
    if (m_backend)
      m_backend->SetStreamInfoCallback(m_streamInfoCallback);
  }

  using StateCallback = std::function<void(PlayerState)>;
  using InfoCallback = std::function<void(const std::string &)>;
  using ProgressCallback = std::function<void(const ProgressInfo &)>;

  bool AttachToWindow(wxWindow *window);
  void Detach();

  bool PlayFile(const std::string &path, double startPosition = 0.0);
  bool PlayUrl(const std::string &url, double startPosition = 0.0);

  void Play();
  void Pause();
  void Stop();

  void SetVolume(int volume);
  void SetMuted(bool muted);

  void SetStateCallback(StateCallback cb);
  void SetInfoCallback(InfoCallback cb);

  // Установить backend позже (после создания контроллера).
  // Переприменяет все накопленные колбэки к новому backend.
  void SetBackend(std::unique_ptr<IPlayerBackend> backend);

  void SetProgressCallback(std::function<void(const ProgressInfo &)> cb) {
    m_progressCallback = cb;

    if (m_backend) {
      // Оборачиваем в безопасный callback с маршалингом в главный поток
      m_backend->SetProgressCallback(
          [this](const ProgressInfo &info) { NotifyProgress(info); });
    }
  }

  void *GetMpvHandle() const;
  IPlayerBackend *GetBackend() const { return m_backend.get(); }
  std::string GetBackendName() const;

  void ResizeEmbeddedWindow(int width, int height);

  void ShowOsdText(const std::string &text, int durationMs = 0);

  PlayerState GetState() const { return m_state; }

  void Shutdown();
  void SeekRelative(int seconds);
  void SeekAbsolute(int percent);

  void AdjustSpeed(double delta);
  void ResetSpeed();

  void NextAudioTrack();
  void PrevAudioTrack();

  void ToggleSubtitles();
  void NextSubtitleTrack();
  void PrevSubtitleTrack();

  void SetVideoZoom(double zoom);
  void SetVideoAspect(const std::string &aspect);
  void SetVideoRotate(int degrees);
  void SetAudioDelay(double delay);
  double GetAudioDelay() const;
  double GetSubtitleDelay() const;
  double GetSubtitleScale() const;
  int GetSubtitlePos() const;
  void AdjustAudioDelay(double delta);
  void GetVideoZoom(double &zoom) const;
  void GetVideoRotate(int &degrees) const;
  void ToggleVideoMirror();
  void ToggleVideoFlipVertical();
  void ResetVideoFilters();
  void SendCommand(const std::string &cmd);
  void ToggleVideoDeinterlace();
  void ToggleVideoSharpen();
  std::vector<IPlayerBackend::AudioDevice> GetAudioDevices() const;
  std::vector<std::pair<int, wxString>> GetAudioTracks() const;
  int GetCurrentAudioTrack() const;
  void SetAudioTrack(int trackId);

  std::vector<std::pair<int, wxString>> GetSubtitleTracks() const;
  int GetCurrentSubtitleTrack() const;
  void SetSubtitleTrack(int trackId);

  // --- Запись ---
  void SetRecordStateCallback(IPlayerBackend::RecordStateCallback cb);
  void StartRecording(const std::string &filename);
  void StopRecording();
  bool IsRecording() const;

  void SetRetryPolicy(const RetryPolicy &policy);
  void SetNetworkTimeout(int sec);
  void SetErrorCallback(ErrorCallback cb);
  void SetYtdlEnabled(bool enabled);

private:
  // Debounce / reconciliation
  wxTimer m_reconcileTimer; // инициализируется в конструкторе
  std::atomic<bool> m_reconcilePending{false};
  std::chrono::steady_clock::time_point m_lastToggleTime =
      std::chrono::steady_clock::time_point::min();
  std::chrono::milliseconds m_debounceMs{200};  // можно настроить
  std::chrono::milliseconds m_reconcileMs{500}; // можно настроить

  // Запуск reconciliation
  void StartReconcileTimer();
  void OnReconcileTimer(wxTimerEvent &evt);
  void NotifyState(PlayerState st);
  void NotifyInfo(const std::string &info);
  void NotifyProgress(const ProgressInfo &info) {
    if (!m_progressCallback)
      return;

    // Маршалим в главный UI поток
    wxTheApp->CallAfter([this, info]() {
      if (m_progressCallback) {
        m_progressCallback(info);
      }
    });
  }

  std::unique_ptr<IPlayerBackend> m_backend;
  wxWindow *m_attachedWindow = nullptr;

  // Накопленные колбэки — хранятся, чтобы можно было переприменить их
  // при позднем SetBackend.
  IPlayerBackend::StreamInfoCallback m_streamInfoCallback;
  IPlayerBackend::RecordStateCallback m_recordStateCallback;

  RetryPolicy m_retryPolicy;
  int m_networkTimeout = 0;
  ErrorCallback m_errorCallback;
  bool m_ytdlEnabled = true;

  PlayerState m_state = PlayerState::Stopped;
  StateCallback m_onState;
  InfoCallback m_onInfo;
  ProgressCallback m_onProgress;
  std::function<void(const ProgressInfo &)> m_progressCallback;
};
