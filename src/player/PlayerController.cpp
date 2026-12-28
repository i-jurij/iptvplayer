#include "PlayerController.h"
#include "../LogControl.h"
#include "MpvBackend.h"

PlayerController::PlayerController(std::unique_ptr<IPlayerBackend> backend)
    : m_reconcileTimer(this), m_reconcilePending(false),
      m_lastToggleTime(std::chrono::steady_clock::time_point::min()),
      m_backend(std::move(backend)) {
  // Привязываем обработчик таймера
  m_reconcileTimer.Bind(wxEVT_TIMER, &PlayerController::OnReconcileTimer, this);
  m_reconcilePending.store(false);
}

PlayerController::~PlayerController() {
  if (m_reconcileTimer.IsRunning())
    m_reconcileTimer.Stop();
  m_reconcileTimer.Unbind(wxEVT_TIMER, &PlayerController::OnReconcileTimer,
                          this);
}

bool PlayerController::GetPropertyInt(const std::string &name,
                                      int64_t &value) const {
  mpv_handle *mpv = static_cast<mpv_handle *>(GetMpvHandle());
  if (!mpv)
    return false;
  return mpv_get_property(mpv, name.c_str(), MPV_FORMAT_INT64, &value) == 0;
}

void PlayerController::SetPropertyString(const char *name,
                                         const std::string &value) {
  if (m_backend)
    m_backend->SetPropertyString(name, value);
}

bool PlayerController::GetPropertyString(const char *name, std::string &out) {
  return m_backend ? m_backend->GetPropertyString(name, out) : false;
}

bool PlayerController::GetOptionDefault(const char *name, std::string &out) {
  return m_backend ? m_backend->GetOptionDefault(name, out) : false;
}

bool PlayerController::AttachToWindow(wxWindow *window) {
  if (!window) {
    LOG_ERROR("PlayerController: window is null");
    return false;
  }

  //LOG_DEBUG("PlayerController: attaching to window");

  m_attachedWindow = window;

  if (!m_backend)
    return false;

  return m_backend->AttachToWindow(window);
}

void PlayerController::Detach() {
  m_attachedWindow = nullptr;
  if (m_backend)
    m_backend->Detach();
}

bool PlayerController::PlayFile(const std::string &path, double startPosition) {
  if (!m_backend)
    return false;

  // Проверяем, прикреплен ли backend к окну
  if (!m_backend->IsAttached() && m_attachedWindow) {
    LOG_DEBUG("PlayerController: backend not attached, attaching now");
    if (!m_backend->AttachToWindow(m_attachedWindow)) {
      LOG_ERROR("PlayerController: failed to attach backend to window");
      return false;
    }
  }

  bool ok = m_backend->PlayFile(path, startPosition);

  if (!ok) {
    LOG_ERROR("PlayerController: backend player failed play");
  }

  // НЕ нотифицируем Playing здесь синхронно.
  // Подтверждение Playing будет приходить от backend через SetStateCallback
  // (код 1).

  return ok;
}

bool PlayerController::PlayUrl(const std::string &url, double startPosition) {
  if (!m_backend)
    return false;

  if (!m_backend->IsAttached() && m_attachedWindow) {
    LOG_DEBUG("PlayerController: backend not attached, attaching now");
    if (!m_backend->AttachToWindow(m_attachedWindow)) {
      LOG_ERROR("PlayerController: failed to attach backend to window");
      return false;
    }
  }

  bool ok = m_backend->PlayUrl(url, startPosition);

  if (!ok) {
    LOG_ERROR("PlayerController: backend player failed play url");
  }

  return ok;
}

void PlayerController::Play() {
  if (!m_backend)
    return;

  auto now = std::chrono::steady_clock::now();
  if (m_lastToggleTime != std::chrono::steady_clock::time_point::min() &&
      now - m_lastToggleTime < m_debounceMs) {
    //LOG_DEBUG("PlayerController::Play debounced");
    return;
  }
  m_lastToggleTime = now;

  m_backend->Play();

  // Optimistic update — только если файл реально загружен (не idle).
  // При старте нового потока/файла Playing придёт от backend по
  // FILE_LOADED / PLAYBACK_RESTART. Зеркалит idle-guard в MpvBackend
  // (обработчик свойства "pause").
  bool idle = false;
  if (!m_backend->GetPropertyBool("idle-active", idle) || !idle) {
    NotifyState(PlayerState::Playing);
  }

  // Запускаем reconciliation
  StartReconcileTimer();
}

// Pause с debounce и optimistic update
void PlayerController::Pause() {
  if (!m_backend)
    return;

  auto now = std::chrono::steady_clock::now();
  if (m_lastToggleTime != std::chrono::steady_clock::time_point::min() &&
      now - m_lastToggleTime < m_debounceMs) {
    LOG_DEBUG("PlayerController::Pause debounced");
    return;
  }
  m_lastToggleTime = now;

  m_backend->Pause();

  // Optimistic update
  NotifyState(PlayerState::Paused);

  StartReconcileTimer();
}

void PlayerController::Stop() {
  if (!m_backend)
    return;

  // Останавливаем таймер сверки, иначе он через 500 мс
  // решит, что видео играет (т.к. pause=false), и вернет статус "Playing".
  if (m_reconcileTimer.IsRunning())
    m_reconcileTimer.Stop();
  m_reconcilePending.store(false);

  m_backend->Stop();
  //NotifyState(PlayerState::Stopped);
}

void PlayerController::SetVolume(int volume) {
  if (!m_backend)
    return;
  m_backend->SetVolume(volume);
}

void PlayerController::SetMuted(bool muted) {
  if (!m_backend)
    return;
  m_backend->SetMuted(muted);
}

void PlayerController::SetStateCallback(StateCallback cb) {
  m_onState = std::move(cb);

  if (m_backend) {
    // Проксируем коды от backend в понятные контроллеру события.
    // 0 -> Stopped (как было)
    // 1 -> Playing (если backend решит посылать)
    // 2 -> FILE_LOADED -> преобразуем в PlayerState::FileLoaded
    m_backend->SetStateCallback([this](int code) {
      if (code == 0) {
        NotifyState(PlayerState::Stopped);
      } else if (code == 1) {
        NotifyState(PlayerState::Playing);
      } else if (code == 2) {
        NotifyState(PlayerState::FileLoaded);
      } else if (code == 3) {
        NotifyState(PlayerState::Paused);
      } else if (code == 4) {
        NotifyState(PlayerState::Error);
      } else {
        LOG_DEBUG("PlayerController: backend state code %d (unhandled)", code);
      }
    });
  }
}

void PlayerController::SetBackend(std::unique_ptr<IPlayerBackend> backend) {
  m_backend = std::move(backend);

  if (!m_backend)
    return;

  // Переприменяем накопленные колбэки к новому backend.
  if (m_onState) {
    m_backend->SetStateCallback([this](int code) {
      if (code == 0) {
        NotifyState(PlayerState::Stopped);
      } else if (code == 1) {
        NotifyState(PlayerState::Playing);
      } else if (code == 2) {
        NotifyState(PlayerState::FileLoaded);
      } else if (code == 3) {
        NotifyState(PlayerState::Paused);
      } else if (code == 4) {
        NotifyState(PlayerState::Error);
      } else {
        LOG_DEBUG("PlayerController: backend state code %d (unhandled)", code);
      }
    });
  }

  if (m_streamInfoCallback)
    m_backend->SetStreamInfoCallback(m_streamInfoCallback);

  if (m_progressCallback)
    m_backend->SetProgressCallback(
        [this](const ProgressInfo &info) { NotifyProgress(info); });

  if (m_recordStateCallback)
    m_backend->SetRecordStateCallback(m_recordStateCallback);

  if (m_backend) {
    m_backend->SetRetryPolicy(m_retryPolicy);
    m_backend->SetNetworkTimeout(m_networkTimeout);
    if (m_errorCallback)
      m_backend->SetErrorCallback(m_errorCallback);
    m_backend->SetYtdlEnabled(m_ytdlEnabled);
  }
}

void PlayerController::SetInfoCallback(InfoCallback cb) {
  m_onInfo = std::move(cb);
}

void PlayerController::NotifyState(PlayerState st) {
  m_state = st;
  if (m_onState)
    m_onState(st);
}

void PlayerController::NotifyInfo(const std::string &info) {
  if (m_onInfo)
    m_onInfo(info);
}

void *PlayerController::GetMpvHandle() const {
  return m_backend ? m_backend->GetBackendHandle() : nullptr;
}

void PlayerController::ResizeEmbeddedWindow(int width, int height) {
  if (m_backend)
    m_backend->ResizeEmbeddedWindow(width, height);
}

void PlayerController::ShowOsdText(const std::string &text, int durationMs) {
  if (m_backend)
    m_backend->ShowOsdText(text, durationMs);
}

std::string PlayerController::GetBackendName() const {
  if (!m_backend)
    return "none";
  return m_backend->GetBackendName();
}

void PlayerController::Shutdown() {
  if (m_backend)
    m_backend->Shutdown();
}

void PlayerController::SeekRelative(int seconds) {
  if (m_backend)
    m_backend->SeekRelative(seconds);
}

void PlayerController::SeekAbsolute(int percent) {
  if (m_backend)
    m_backend->SeekAbsolute(percent);
}

void PlayerController::AdjustSpeed(double delta) {
  if (m_backend)
    m_backend->AdjustSpeed(delta);
}

void PlayerController::ResetSpeed() {
  if (m_backend)
    m_backend->ResetSpeed();
}

void PlayerController::NextAudioTrack() {
  if (m_backend)
    m_backend->NextAudioTrack();
}

void PlayerController::PrevAudioTrack() {
  if (m_backend)
    m_backend->PrevAudioTrack();
}

void PlayerController::ToggleSubtitles() {
  if (m_backend)
    m_backend->ToggleSubtitles();
}

void PlayerController::NextSubtitleTrack() {
  if (m_backend)
    m_backend->NextSubtitleTrack();
}

void PlayerController::PrevSubtitleTrack() {
  if (m_backend)
    m_backend->PrevSubtitleTrack();
}

// Запуск reconciliation таймера
void PlayerController::StartReconcileTimer() {
  m_reconcilePending.store(true);
  if (m_reconcileTimer.IsRunning())
    m_reconcileTimer.Stop();
  m_reconcileTimer.Start(static_cast<int>(m_reconcileMs.count()),
                         wxTIMER_ONE_SHOT);
}

// Обработчик таймера: опрашиваем backend и корректируем состояние
void PlayerController::OnReconcileTimer([[maybe_unused]] wxTimerEvent &evt) {
  m_reconcilePending.store(false);

  if (!m_backend)
    return;

  // В idle файла нет: pause=false не означает Playing (например, после
  // ошибки загрузки). Без этой проверки таймер шлёт ложный Playing
  // после Error.
  bool idle = false;
  if (m_backend->GetPropertyBool("idle-active", idle) && idle)
    return;

  bool paused = false;
  bool ok = m_backend->GetPropertyBool("pause", paused);
  if (!ok) {
    //LOG_DEBUG("PlayerController::OnReconcileTimer: GetPropertyBool failed");
    return;
  }

  if (paused) {
    if (m_state != PlayerState::Paused) {
      NotifyState(PlayerState::Paused);
      //LOG_DEBUG("PlayerController::OnReconcileTimer: reconciled -> Paused");
    }
  } else {
    if (m_state != PlayerState::Playing) {
      NotifyState(PlayerState::Playing);
      //LOG_DEBUG("PlayerController::OnReconcileTimer: reconciled -> Playing");
    }
  }
}

void PlayerController::SetVideoZoom(double zoom) {
  if (m_backend)
    m_backend->SetVideoZoom(zoom);
}
void PlayerController::SetVideoAspect(const std::string &aspect) {
  if (m_backend)
    m_backend->SetVideoAspect(aspect);
}
void PlayerController::SetVideoRotate(int degrees) {
  if (m_backend)
    m_backend->SetVideoRotate(degrees);
}

void PlayerController::SetAudioDelay(double delay) {
  if (m_backend)
    m_backend->SetAudioDelay(delay);
}

void PlayerController::AdjustAudioDelay(double delta) {
  if (m_backend)
    m_backend->AdjustAudioDelay(delta);
}

void PlayerController::GetVideoZoom(double &zoom) const {
  if (m_backend)
    m_backend->GetVideoZoom(zoom);
}
void PlayerController::GetVideoRotate(int &degrees) const {
  if (m_backend)
    m_backend->GetVideoRotate(degrees);
}

void PlayerController::ToggleVideoMirror() {
  if (m_backend)
    m_backend->ToggleVideoMirror();
}

void PlayerController::ToggleVideoFlipVertical() {
  if (m_backend)
    m_backend->ToggleVideoFlipVertical();
}

void PlayerController::ResetVideoFilters() {
  if (m_backend)
    m_backend->ResetVideoFilters();
}

void PlayerController::SendCommand(const std::string &cmd) {
  if (m_backend)
    m_backend->SendCommand(cmd);
}

void PlayerController::ToggleVideoDeinterlace() {
  if (m_backend)
    m_backend->ToggleVideoDeinterlace();
}

void PlayerController::ToggleVideoSharpen() {
  if (m_backend)
    m_backend->ToggleVideoSharpen();
}

std::vector<IPlayerBackend::AudioDevice>
PlayerController::GetAudioDevices() const {
  return m_backend ? m_backend->GetAudioDevices()
                   : std::vector<IPlayerBackend::AudioDevice>{};
}

double PlayerController::GetAudioDelay() const {
  if (m_backend)
    return m_backend->GetAudioDelay();
  return 0.0;
}

double PlayerController::GetSubtitleDelay() const {
  return m_backend ? m_backend->GetSubtitleDelay() : 0.0;
}

double PlayerController::GetSubtitleScale() const {
  return m_backend ? m_backend->GetSubtitleScale() : 1.0;
}

int PlayerController::GetSubtitlePos() const {
  return m_backend ? m_backend->GetSubtitlePos() : 100;
}

std::vector<std::pair<int, wxString>> PlayerController::GetAudioTracks() const {
  if (m_backend)
    return m_backend->GetAudioTracks();
  return {};
}

int PlayerController::GetCurrentAudioTrack() const {
  if (m_backend)
    return m_backend->GetCurrentAudioTrack();
  return -1;
}

void PlayerController::SetAudioTrack(int trackId) {
  if (m_backend)
    m_backend->SetAudioTrack(trackId);
}

std::vector<std::pair<int, wxString>>
PlayerController::GetSubtitleTracks() const {
  if (m_backend)
    return m_backend->GetSubtitleTracks();
  return {};
}

int PlayerController::GetCurrentSubtitleTrack() const {
  if (m_backend)
    return m_backend->GetCurrentSubtitleTrack();
  return -1;
}

void PlayerController::SetSubtitleTrack(int trackId) {
  if (m_backend)
    m_backend->SetSubtitleTrack(trackId);
}

// ============================================================================
// Record
// ============================================================================

void PlayerController::SetRecordStateCallback(
    IPlayerBackend::RecordStateCallback cb) {
  m_recordStateCallback = std::move(cb);
  if (m_backend)
    m_backend->SetRecordStateCallback(m_recordStateCallback);
}

void PlayerController::StartRecording(const std::string &filename) {
  if (m_backend)
    m_backend->StartRecording(filename);
}

void PlayerController::StopRecording() {
  if (m_backend)
    m_backend->StopRecording();
}

bool PlayerController::IsRecording() const {
  return m_backend ? m_backend->IsRecording() : false;
}

void PlayerController::SetRetryPolicy(const RetryPolicy &policy) {
  m_retryPolicy = policy;
  if (m_backend)
    m_backend->SetRetryPolicy(policy);
}
void PlayerController::SetNetworkTimeout(int sec) {
  m_networkTimeout = sec;
  if (m_backend)
    m_backend->SetNetworkTimeout(sec);
}
void PlayerController::SetErrorCallback(ErrorCallback cb) {
  m_errorCallback = std::move(cb);
  if (m_backend)
    m_backend->SetErrorCallback(m_errorCallback);
}
void PlayerController::SetYtdlEnabled(bool enabled) {
  m_ytdlEnabled = enabled;
  if (m_backend)
    m_backend->SetYtdlEnabled(enabled);
}
