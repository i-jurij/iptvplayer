#include "MpvBackend.h"
#include "../LogControl.h"
#include "MpvGLCanvas.h"
#include "../Utils.h"

#include <wx/log.h>

#include <cstring>
#include <iomanip>   // std::setprecision (fix 8)
#include <locale>    // std::locale::classic() (fix 8)
#include <locale.h>
#include <sstream>   // std::ostringstream (fix 8)

template <typename T>
static bool SafeGetProperty(mpv_handle *mpv, const char *prop, mpv_format fmt,
                            T *out) {
  if (!mpv || !prop || !out)
    return false;
  int ret = mpv_get_property(mpv, prop, fmt, out);
  return ret >= 0;
}

double MpvBackend::GetTimePos() const {
  if (!m_mpv)
    return 0.0;
  double pos = 0.0;
  SafeGetProperty(m_mpv, "playback-time", MPV_FORMAT_DOUBLE, &pos);
  return pos < 0 ? 0.0 : pos;
}

double MpvBackend::GetDuration() const {
  if (!m_mpv)
    return 0.0;
  double dur = 0.0;
  SafeGetProperty(m_mpv, "duration", MPV_FORMAT_DOUBLE, &dur);
  return dur < 0 ? 0.0 : dur;
}

double MpvBackend::GetPercentPos() const {
  if (!m_mpv)
    return 0.0;
  double percent = 0.0;
  SafeGetProperty(m_mpv, "percent-pos", MPV_FORMAT_DOUBLE, &percent);
  return std::clamp(percent, 0.0, 100.0);
}

double MpvBackend::GetCacheDuration() const {
  if (!m_mpv)
    return 0.0;
  double cache_sec = 0.0;
  SafeGetProperty(m_mpv, "demuxer-cache-duration", MPV_FORMAT_DOUBLE,
                  &cache_sec);
  return cache_sec < 0 ? 0.0 : cache_sec;
}

int MpvBackend::GetCachePercent() const {
  if (!m_mpv)
    return 0;
  int64_t cache_pct = 0;
  SafeGetProperty(m_mpv, "cache-buffering-state", MPV_FORMAT_INT64, &cache_pct);
  return std::clamp(static_cast<int>(cache_pct), 0, 100);
}

bool MpvBackend::IsPausedForCache() const {
  if (!m_mpv)
    return false;
  int64_t paused = 0;
  SafeGetProperty(m_mpv, "paused-for-cache", MPV_FORMAT_INT64, &paused);
  return paused != 0;
}

bool MpvBackend::TrySetProp(const char *name, const std::string &value,
                            bool &available) {
  if (!m_mpv || !available)
    return false;
  const int r = mpv_set_property_string(m_mpv, name, value.c_str());
  if (r >= 0)
    return true;
  if (r == MPV_ERROR_PROPERTY_NOT_FOUND || r == MPV_ERROR_OPTION_NOT_FOUND) {
    available = false;
    LOG_WARN("MpvBackend: '%s' absent in this mpv build (%s); disabled", name,
             mpv_error_string(r));
    return false;
  }
  LOG_WARN("MpvBackend: set '%s' failed: %s", name, mpv_error_string(r));
  return false;
}

MpvBackend::MpvBackend(wxWindow *parentWindow, const MpvInitOptions &opts)
    : m_parentWindow(parentWindow) {
  //LOG_DEBUG("MpvBackend::MpvBackend()");

  setlocale(LC_NUMERIC, "C");
#if !defined(_WIN32)
  // На Linux WINDOWID может утечь от wxWidgets/GTK в дочерние процессы
  // и заставить mpv создать собственное окно. На Windows переменной нет.
  unsetenv("WINDOWID");
#endif

  m_mpv = mpv_create();
  if (!m_mpv) {
    wxLogError("mpv_create failed");
    return;
  }

  // Базовые опции
  mpv_set_option_string(m_mpv, "config", "no");
  mpv_set_option_string(m_mpv, "terminal", "no");
  mpv_set_option_string(m_mpv, "cache-pause", "yes");
  mpv_set_option_string(m_mpv, "msg-level", "warn");
  mpv_set_option_string(m_mpv, "osd-level", "1");
  mpv_set_option_string(m_mpv, "osd-msg1", "${?pause==yes:${osd-sym-cc}}");
  // Политика приложения: сброс per-file свойств при загрузке нового файла.
  mpv_set_option_string(m_mpv, "reset-on-next-file",
                        "video-zoom,video-aspect-override,video-rotate,"
                        "audio-delay,sub-delay,panscan,"
                        "brightness,contrast,saturation,gamma,hue");

  // !!! Don`t change! Критично для render API: vo=libmpv, без собственного окна
  mpv_set_option_string(m_mpv, "vo", "libmpv");
  mpv_set_option_string(m_mpv, "force-window", "no");
  mpv_set_option_string(m_mpv, "keep-open", "no");
  mpv_set_option_string(m_mpv, "idle", "yes");

  // gpu-context
  if (IsWaylandSession()) {
    mpv_set_option_string(m_mpv, "gpu-context", "wayland");
    //LOG_DEBUG("MpvBackend: gpu-context set to 'wayland'");
  } else if (IsX11Session()) {
    mpv_set_option_string(m_mpv, "gpu-context", "x11egl");
    //LOG_DEBUG("MpvBackend: gpu-context set to 'x11egl'");
  } else {
    mpv_set_option_string(m_mpv, "gpu-context", "auto");
    // LOG_DEBUG("MpvBackend: gpu-context set to 'auto'");
  }

  // Пользовательские опции: ставим только непустые.
  auto setOptIfSet = [this](const char *name, const std::string &v) {
    if (!v.empty())
      mpv_set_option_string(m_mpv, name, v.c_str());
  };

  setOptIfSet("hwdec", opts.hwdec);
  setOptIfSet("framedrop", opts.framedrop);
  setOptIfSet("video-sync", opts.videoSync);
  setOptIfSet("interpolation", opts.interpolation);
  setOptIfSet("deband", opts.deband);
  setOptIfSet("scale", opts.scale);
  setOptIfSet("audio-pitch-correction", opts.pitchCorrection);

  setOptIfSet("speed", opts.speed);
  setOptIfSet("audio-channels", opts.audioChannels);
  setOptIfSet("audio-device", opts.audioDevice);
  setOptIfSet("sub-scale", opts.subScale);
  setOptIfSet("sub-pos", opts.subPos);
  setOptIfSet("audio-spdif", opts.audioSpdif);
  setOptIfSet("user-agent", opts.userAgent);

  if (opts.cacheMB > 0) {
    std::string bytes = std::to_string((long long)opts.cacheMB * 1024 * 1024);
    mpv_set_option_string(m_mpv, "demuxer-max-bytes", bytes.c_str());
  }

  int st = mpv_initialize(m_mpv);
  m_initialized = (st >= 0);
  if (!m_initialized)
    LOG_ERROR("MpvBackend: mpv_initialize failed: %s", mpv_error_string(st));
  // LOG_DEBUG("mpv_initialize returned %d", st);

  mpv_request_log_messages(m_mpv, "warn");

  mpv_observe_property(m_mpv, 0, "pause", MPV_FORMAT_FLAG);

  mpv_observe_property(m_mpv, 1, "playback-time", MPV_FORMAT_DOUBLE);
  mpv_observe_property(m_mpv, 2, "demuxer-cache-duration", MPV_FORMAT_DOUBLE);
  mpv_observe_property(m_mpv, 3, "cache-buffering-state", MPV_FORMAT_INT64);
  mpv_observe_property(m_mpv, 4, "paused-for-cache", MPV_FORMAT_FLAG);

  // ВАЖНО: вместо отдельного потока — wakeup callback
  mpv_set_wakeup_callback(m_mpv, &MpvBackend::WakeupCallback, this);

  // У1: таймерам нужны РАЗНЫЕ id. С дефолтным wxID_ANY Bind(wxEVT_TIMER, ..., id=wxID_ANY)
  // матчит события любого таймера: каждый тик health-таймера звал бы и OnRetryTimer —
  // retry стрелял бы через 500 мс вместо baseDelayMs.
  m_retryTimer.SetOwner(this, wxID_HIGHEST + 1001);
  m_healthTimer.SetOwner(this, wxID_HIGHEST + 1002);
  Bind(wxEVT_TIMER, &MpvBackend::OnRetryTimer, this, wxID_HIGHEST + 1001);
  Bind(wxEVT_TIMER, &MpvBackend::OnHealthTimer, this, wxID_HIGHEST + 1002);
  m_healthTimer.Start(500, wxTIMER_CONTINUOUS);
  m_loadfile5Args = mpv_client_api_version() >= MPV_MAKE_VERSION(2, 3);
}

MpvBackend::~MpvBackend() { Shutdown(); }

bool MpvBackend::AttachToWindow(wxWindow *window) {
  // For GL canvas rendering we do not set WID here.
  // Keep pointer to window for potential UI-related queries (focus/fullscreen).
  if (!window) {
    LOG_ERROR("MpvBackend: AttachToWindow called with null window");
    return false;
  }

  m_window = window;
  //LOG_DEBUG("MpvBackend: AttachToWindow stored wxWindow pointer (no WID)");

  // Если mpv уже инициализирован и окно — MpvGLCanvas, передаём mpv_handle
  if (m_mpv) {
    MpvGLCanvas *canvas = dynamic_cast<MpvGLCanvas *>(window);
    if (canvas) {
      canvas->SetMpvHandle(m_mpv);
      //LOG_DEBUG("MpvBackend: passed mpv_handle to MpvGLCanvas (%p)",
        //        (void *)canvas);
    }
  }

  return true;
}

void MpvBackend::Detach() { m_window = nullptr; }

void MpvBackend::Shutdown() {
  if (!m_mpv)
    return;

  m_retryTimer.Stop();
  m_healthTimer.Stop();

  if (m_isRecording) {
    StopRecording();
  }

  //LOG_DEBUG("MpvBackend::Shutdown()");

  ShowOsdText("", 0);
  
  // 0. Сначала отцепляем canvas и уничтожаем render_context
  if (m_window) {
    MpvGLCanvas *canvas = dynamic_cast<MpvGLCanvas *>(m_window);
    if (canvas) {
      canvas->SetMpvHandle(nullptr); // внутри DestroyRenderContext()
      //LOG_DEBUG(
        //  "MpvBackend::Shutdown: cleared mpv_handle from MpvGLCanvas (%p)",
          //(void *)canvas);
    }
  }

  // 1. Сбрасываем wakeup callback
  mpv_set_wakeup_callback(m_mpv, nullptr, nullptr);

  // 2. Мягкий выход
  mpv_command_string(m_mpv, "quit");

  // 3. Гарантированное уничтожение
  mpv_terminate_destroy(m_mpv);
  m_mpv = nullptr;
}

bool MpvBackend::PlayFile(const std::string &path, double startPosition) {
  if (!m_mpv)
    return false;
  m_retryCount = 0;
  m_retryStartPos = 0.0;
  m_lastPlayingSince = 0.0;
  if (m_isRecording) {
    StopRecording(); // смена канала: stream-record глобальна, иначе
                     // новый канал молча пишет в файл старого
  }
  m_recordWasActive = false;

  m_lastUrl = path;      // цель для OnRetryTimer: локаль тоже ретраится
  m_aborting = false;    // AbortLoad without retry left flag hanging
  m_lastKnownPos = 0.0;  // previous session cache must not leak into new file
  m_lastKnownDur = 0.0;
  // m_echoPending NOT reset: stop echo may arrive after new file start —
  // flag cleared only by its own echo or next stop.
  return Loadfile(path, BuildLoadfileOpts(startPosition));
}

void MpvBackend::WakeupCallback(void *ctx) {
  MpvBackend *self = static_cast<MpvBackend *>(ctx);
  if (!self || !self->m_mpv)
    return;

  // Коалесцируем вызовы: пока один ProcessMpvEvents уже запланирован/идёт —
  // новые не ставим.
  bool expected = false;
  if (!self->m_wakeupPending.compare_exchange_strong(expected, true)) {
    // уже есть запланированный вызов
    return;
  }

  wxTheApp->CallAfter([self]() { self->ProcessMpvEvents(); });
}

void MpvBackend::ProcessMpvEvents() {
  if (!m_mpv)
    return;

  m_wakeupPending.store(false, std::memory_order_relaxed);

  if (m_processingEvents)
    return;

  m_processingEvents = true;

  //LOG_DEBUG("ProcessMpvEvents: enter (thread=%p)", (void *)wxThread::This());

  while (true) {
    mpv_event *ev = mpv_wait_event(m_mpv, 0);
    if (!ev || ev->event_id == MPV_EVENT_NONE)
      break;

    //LOG_DEBUG("ProcessMpvEvents: event_id=%d", ev->event_id);
    HandleEvent(ev);
  }

  //LOG_DEBUG("ProcessMpvEvents: leave");
  m_processingEvents = false;
}

void MpvBackend::HandleEvent(mpv_event *ev) {
  if (!ev)
    return;

  if (ev->event_id == MPV_EVENT_SHUTDOWN) {
    if (m_isRecording) {
      StopRecording();
    }
    return;
  }

  switch (ev->event_id) {
  case MPV_EVENT_START_FILE:
    m_loadConfirmed = true;
    m_watchdogArmed = false;
    break;
  case MPV_EVENT_FILE_LOADED: {
    //LOG_DEBUG("MpvBackend: FILE_LOADED");
    EmitStreamInfo();
    EmitProgress();

    // ЯВНО снимаем паузу на всякий случай
    mpv_set_property_string(m_mpv, "pause", "no");
    //LOG_DEBUG("MpvBackend: pause=no after FILE_LOADED");

    if (m_stateCallback) {
      m_stateCallback(2); // 2 = FILE_LOADED
    }
    m_loadConfirmed = true;
    m_watchdogArmed = false;
    m_lastPlayingSince = wxGetUTCTimeMillis().GetValue() / 1000.0;
    break;
  }
  case MPV_EVENT_PLAYBACK_RESTART: {
    EmitStreamInfo();
    EmitProgress();
    // Playing — только после подтверждённой загрузки (FILE_LOADED ставит
    // m_loadConfirmed, Д3). PLAYBACK_RESTART при застрявшем TLS приходит
    // до FILE_LOADED: без гейта статус показывает «Воспроизведение»,
    // которого не было. Сиквы не задет: loadConfirmed к ним уже true.
    if (m_stateCallback && m_loadConfirmed) {
      m_stateCallback(1); // 1 = Playing
    }
    break;
  }
  case MPV_EVENT_PROPERTY_CHANGE: {
    auto *prop = static_cast<mpv_event_property *>(ev->data);
    if (!prop || !prop->name)
      break;

    std::string name(prop->name);

    if (name == "pause") {
      // Игнорируем изменение pause, если плеер в idle-состоянии
      // (файл еще не загружен). Иначе mpv при инициализации пришлет
      // pause=false, и мы ложно сообщим о состоянии Playing.
      int idle = 0;
      if (mpv_get_property(m_mpv, "idle-active", MPV_FORMAT_FLAG, &idle) >= 0 &&
          idle) {
        break;
      }
      
      int64_t val = 0;
      if (prop->data) {
        val = *static_cast<int64_t *>(prop->data);
      }
      bool paused = (val != 0);
      // pause=false до FILE_LOADED — init-шум: ложный Playing снимет
      // Loading в UI. Пауза (paused=true) легитимна в любой момент.
      if (m_stateCallback && (paused || m_loadConfirmed)) {
        m_stateCallback(paused ? 3 : 1);
      }
      EmitProgress();
      break;
    }

    if (name == "video-params") {
      EmitStreamInfo();
      break;
    }

    if (name == "playback-time" || name == "demuxer-cache-duration" ||
        name == "cache-buffering-state" || name == "paused-for-cache") {
      if (prop->format == MPV_FORMAT_NONE)
        break;
      EmitProgress();
      break;
    }

    break;
  }
  case MPV_EVENT_LOG_MESSAGE: {
    auto *msg = static_cast<mpv_event_log_message *>(ev->data);
    if (!msg || !msg->text)
      break;
    // Log file: as before.
    std::string logLine = std::string("[mpv/") +
                          (msg->prefix ? msg->prefix : "?") + "] " + msg->text;
    LOG_ERROR("%s", logLine.c_str());
    // Ring buffer for HTTP 4xx detection: no prefix, no \n.
    std::string ringLine(msg->prefix ? msg->prefix : "");
    ringLine += ": ";
    ringLine += msg->text;
    while (!ringLine.empty() &&
           (ringLine.back() == '\n' || ringLine.back() == '\r'))
      ringLine.pop_back();
    m_logRing.push_back(std::move(ringLine));
    if (m_logRing.size() > 32)
      m_logRing.pop_front();
    break;
  }
  case MPV_EVENT_END_FILE: {
    mpv_event_end_file *end = (mpv_event_end_file *)ev->data;
    if (!end)
      break;

    // Echo-guard: echo of our own stop from AbortLoad — session already
    // closed by fatal, no END_FILE processing needed. Before m_aborting check:
    // otherwise STOP/QUIT echo would consume m_aborting branch before guard sees it,
    // and echoPending would remain hanging. m_aborting cleared —
    // otherwise it stays true until next PlayUrl (fix 9).
    if (m_echoPending &&
        (end->reason == MPV_END_FILE_REASON_STOP ||
         end->reason == MPV_END_FILE_REASON_QUIT)) {
      m_echoPending = false;
      m_aborting = false;
      break;
    }
    // Error file whose session was already closed: retry scheduled,
    // this END_FILE is echo of dying load, not a new source. Without guard
    // stall-escalation would count the attempt twice.
    if (m_aborting && m_retryTimer.IsRunning()) {
      m_aborting = false;
      break;
    }

    m_watchdogArmed = false;
    bool handledEarly = false;

    if (end->reason == MPV_END_FILE_REASON_REDIRECT) {
      handledEarly = true;
    } else if (end->reason == MPV_END_FILE_REASON_STOP ||
               end->reason == MPV_END_FILE_REASON_QUIT) {
      if (end->reason == MPV_END_FILE_REASON_STOP && m_stateCallback)
        m_stateCallback(0);
      handledEarly = true;
    }

    if (!handledEarly) {
      const int code = end->error;
      if (code == MPV_ERROR_SUCCESS) {
        if (m_retryPolicy.restartOnEof) {
          RetryOrFail(0, "live stream ended", "stream ended after retries");
        } else {
          const double pos = m_lastKnownPos; // properties unavailable after END_FILE
          const double dur = m_lastKnownDur;
          if (m_retryPolicy.eofSlackSec > 0 && dur > 0.0 && pos > 0.5 &&
              (dur - pos) > static_cast<double>(m_retryPolicy.eofSlackSec))
            RetryOrFail(0, "truncated stream", "truncated stream");
          else if (m_stateCallback)
            m_stateCallback(0);
        }
      } else if (!ClassifyEndFileError(code)) {
        EmitFatal(code, BuildErrorDescription(code));
      } else {
        RetryOrFail(code, "load error", std::string());
      }
    }

    EmitProgress();
    if (m_isRecording) StopRecording();
    break;
  }
   default:
     break;
   }
 }

bool MpvBackend::PlayUrl(const std::string &url, double startPosition) {
  if (!m_mpv)
    return false;
  m_retryCount = 0;
  m_retryStartPos = 0.0;
  m_lastPlayingSince = 0.0;
  if (m_isRecording) {
    StopRecording(); // смена канала: stream-record глобальна, иначе
                     // новый канал молча пишет в файл старого
  }
  m_recordWasActive = false;
  m_lastUrl = url;
  m_aborting = false;
  m_lastKnownPos = 0.0;
  m_lastKnownDur = 0.0;
  return Loadfile(url, BuildLoadfileOpts(startPosition));
}

void MpvBackend::Play() {
  if (!m_mpv)
    return;
  mpv_set_property_string(m_mpv, "pause", "no");
}

void MpvBackend::Pause() {
  if (!m_mpv)
    return;
  mpv_set_property_string(m_mpv, "pause", "yes");
}

void MpvBackend::Stop() {
  if (!m_mpv)
    return;
  m_retryTimer.Stop();
  m_watchdogArmed = false;
  ++m_playEpoch;
  m_retryCount = 0;
  m_lastPlayingSince = 0.0;
  m_loadConfirmed = false;
  m_echoPending = false;   // user-initiated stop: echo-guard must not swallow
                           // END_FILE from this stop — otherwise UI won't get
                           // state 0 (Stopped) after EmitFatal + AbortLoad
  ShowOsdText("", 0);
  const char *cmd[] = {"stop", nullptr};
  mpv_command(m_mpv, cmd);
}

void MpvBackend::SetVolume(int volume) {
  if (!m_mpv)
    return;
  int64_t v = volume;
  mpv_set_property(m_mpv, "volume", MPV_FORMAT_INT64, &v);
}

void MpvBackend::SetMuted(bool muted) {
  if (!m_mpv)
    return;
  mpv_set_property_string(m_mpv, "mute", muted ? "yes" : "no");
}

void MpvBackend::SetFullscreen(bool) {
  // fullscreen делает wxWidgets
}

std::string MpvBackend::GetBackendName() const { return "mpv"; }

void *MpvBackend::GetBackendHandle() const { return m_mpv; }

void MpvBackend::ResizeEmbeddedWindow(int width, int height) {
  // No-op for GL canvas renderer; canvas handles viewport and FBO sizes.
}

void MpvBackend::SeekRelative(int seconds) {
  if (!m_mpv)
    return;
  std::string cmd = "seek " + std::to_string(seconds) + " relative";
  mpv_command_string(m_mpv, cmd.c_str());
}

void MpvBackend::SeekAbsolute(int percent) {
  if (!m_mpv)
    return;
  std::string cmd = "seek " + std::to_string(percent) + " absolute-percent";
  mpv_command_string(m_mpv, cmd.c_str());
}

void MpvBackend::AdjustSpeed(double delta) {
  if (!m_mpv)
    return;
  std::string cmd = "add speed " + std::to_string(delta);
  mpv_command_string(m_mpv, cmd.c_str());
}

void MpvBackend::ResetSpeed() {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv, "set speed 1.0");
}

void MpvBackend::NextAudioTrack() {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv, "cycle audio");
}

void MpvBackend::PrevAudioTrack() {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv, "cycle audio down");
}

void MpvBackend::ToggleSubtitles() {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv, "cycle sub");
}

void MpvBackend::NextSubtitleTrack() {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv, "cycle sub");
}

void MpvBackend::PrevSubtitleTrack() {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv, "cycle sub down");
}

void MpvBackend::EmitProgress() {
  // Cache before early return: retry needs position even without callback.
  // Guard prevents END_FILE call from overwriting cache with zero.
  double p = 0.0, d = 0.0;
  if (SafeGetProperty(m_mpv, "playback-time", MPV_FORMAT_DOUBLE, &p) && p >= 0.0)
    m_lastKnownPos = p;
  if (SafeGetProperty(m_mpv, "duration", MPV_FORMAT_DOUBLE, &d) && d > 0.0)
    m_lastKnownDur = d;

  if (!m_progressCallback) {
    return;
  }

  ProgressInfo info;
  info.timePos = GetTimePos();
  info.duration = GetDuration();
  info.percentPos = GetPercentPos();
  info.cacheDuration = GetCacheDuration();
  info.cachePercent = GetCachePercent();
  info.pausedForCache = IsPausedForCache();

  //LOG_DEBUG("EmitProgress: t=%.2f dur=%.2f %%=%.1f cache=%.1fs %d%% "
    //        "pausedForCache=%d",
      //      info.timePos, info.duration, info.percentPos, info.cacheDuration,
        //    info.cachePercent, info.pausedForCache ? 1 : 0);

  m_progressCallback(info);
}

void MpvBackend::EmitStreamInfo() {
  if (!m_streamInfoCallback) {
    LOG_DEBUG("MpvBackend: m_streamInfoCallback is NULL");
    return;
  }
  
    StreamInfo info;

    int64_t w = 0, h = 0;
    mpv_get_property(m_mpv, "video-params/w", MPV_FORMAT_INT64, &w);
    mpv_get_property(m_mpv, "video-params/h", MPV_FORMAT_INT64, &h);
    info.width = static_cast<int>(w);
    info.height = static_cast<int>(h);

    double fps = 0.0;
    mpv_get_property(m_mpv, "container-fps", MPV_FORMAT_DOUBLE, &fps);
    info.fps = static_cast<int>(fps);

    char *vcodec = nullptr;
    mpv_get_property(m_mpv, "video-codec", MPV_FORMAT_STRING, &vcodec);
    if (vcodec) {
      info.videoCodec = std::string(vcodec);
      mpv_free(vcodec);
    }

    char *acodec = nullptr;
    mpv_get_property(m_mpv, "audio-codec-name", MPV_FORMAT_STRING, &acodec);
    if (acodec) {
      info.audioCodec = std::string(acodec);
      mpv_free(acodec);
    }

    //LOG_DEBUG("MpvBackend: StreamInfo %dx%d@%dfps | %s/%s", info.width,
      //        info.height, info.fps, info.videoCodec.c_str(),
        //      info.audioCodec.c_str());

    m_streamInfoCallback(info);
}

bool MpvBackend::GetPropertyBool(const char *name, bool &out) {
  if (!m_mpv || !name)
    return false;

  int64_t val = 0;
  int ret = mpv_get_property(m_mpv, name, MPV_FORMAT_INT64, &val);
  if (ret < 0)
    return false;

  out = (val != 0);
  return true;
}

void MpvBackend::SetPropertyString(const char *name, const std::string &value) {
  if (!m_mpv || !name)
    return;
  mpv_set_property_string(m_mpv, name, value.c_str());
}

bool MpvBackend::GetPropertyString(const char *name, std::string &out) {
  if (!m_mpv || !name)
    return false;
  char *val = nullptr;
  if (mpv_get_property(m_mpv, name, MPV_FORMAT_STRING, &val) < 0)
    return false;
  out = val ? val : "";
  mpv_free(val);
  return true;
}

bool MpvBackend::GetOptionDefault(const char *name, std::string &out) {
  if (!m_mpv || !name)
    return false;
  std::string path = std::string("option-info/") + name + "/default-value";
  char *val = nullptr;
  if (mpv_get_property(m_mpv, path.c_str(), MPV_FORMAT_STRING, &val) < 0)
    return false;
  out = val ? val : "";
  mpv_free(val);
  return true;
}

void MpvBackend::SetVideoZoom(double zoom) {
  if (!m_mpv)
    return;
  mpv_set_property_string(m_mpv, "video-zoom", std::to_string(zoom).c_str());
}

void MpvBackend::SetVideoAspect(const std::string &aspect) {
  if (!m_mpv)
    return;
  mpv_set_property_string(m_mpv, "video-aspect-override", aspect.c_str());
}

void MpvBackend::SetVideoRotate(int degrees) {
  if (!m_mpv)
    return;
  mpv_set_property_string(m_mpv, "video-rotate",
                          std::to_string(degrees).c_str());
}

void MpvBackend::SetAudioDelay(double delay) {
  if (!m_mpv)
    return;
  mpv_set_property_string(m_mpv, "audio-delay", std::to_string(delay).c_str());
}

void MpvBackend::AdjustAudioDelay(double delta) {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv,
                     ("add audio-delay " + std::to_string(delta)).c_str());
}

void MpvBackend::GetVideoZoom(double &zoom) const {
  zoom = 0.0;
  if (!m_mpv)
    return;
  mpv_get_property(m_mpv, "video-zoom", MPV_FORMAT_DOUBLE, &zoom);
}

void MpvBackend::GetVideoRotate(int &degrees) const {
  degrees = 0;
  if (!m_mpv)
    return;
  int64_t val = 0;
  if (mpv_get_property(m_mpv, "video-rotate", MPV_FORMAT_INT64, &val) >= 0)
    degrees = static_cast<int>(val);
}

void MpvBackend::ToggleVideoMirror() {
  if (!m_mpv)
    return;
  // @mirror — метка. При первом вызове добавит hflip, при повторном — удалит.
  mpv_command_string(m_mpv, "vf toggle @mirror:hflip");
}

void MpvBackend::ToggleVideoFlipVertical() {
  if (!m_mpv)
    return;
  // @vflip — метка. Первый вызов добавит vflip, повторный — удалит.
  mpv_command_string(m_mpv, "vf toggle @vflip:vflip");
}

void MpvBackend::ResetVideoFilters() {
  if (!m_mpv)
    return;
  // vf set "" перезаписывает цепочку целиком — удаляет и @mirror, и @vflip,
  // и @deint, и @sharp, и @crop. vf clr для этого не годится.
  mpv_command_string(m_mpv, "vf set \"\"");
}

void MpvBackend::SendCommand(const std::string &cmd) {
  if (!m_mpv)
    return;
  mpv_command_string(m_mpv, cmd.c_str());
}

void MpvBackend::ToggleVideoDeinterlace() {
  if (!m_mpv)
    return;
  // yadif — встроенный фильтр деинтерлейсинга.
  mpv_command_string(m_mpv, "vf toggle @deint:yadif");
}

void MpvBackend::ToggleVideoSharpen() {
  if (!m_mpv)
    return;
  // unsharp — встроенный фильтр повышения резкости.
  mpv_command_string(m_mpv, "vf toggle @sharp:unsharp");
}

std::vector<MpvBackend::AudioDevice> MpvBackend::GetAudioDevices() const {
  std::vector<AudioDevice> result;
  if (!m_mpv)
    return result;

  mpv_node node;
  if (mpv_get_property(m_mpv, "audio-device-list", MPV_FORMAT_NODE, &node) < 0)
    return result;
  if (node.format != MPV_FORMAT_NODE_ARRAY) {
    mpv_free_node_contents(&node);
    return result;
  }

  // Собираем сырой список (name, description) от mpv.
  struct RawDev {
    std::string name;
    std::string description;
  };
  std::vector<RawDev> raw;
  raw.reserve(node.u.list->num);

  mpv_node_list *list = node.u.list;
  for (int i = 0; i < list->num; ++i) {
    mpv_node *item = &list->values[i];
    if (item->format != MPV_FORMAT_NODE_MAP)
      continue;

    std::string name, description;
    mpv_node_list *il = item->u.list;
    for (int j = 0; j < il->num; ++j) {
      std::string key = il->keys[j] ? il->keys[j] : "";
      mpv_node *v = &il->values[j];
      if (key == "name" && v->format == MPV_FORMAT_STRING && v->u.string)
        name = v->u.string;
      else if (key == "description" && v->format == MPV_FORMAT_STRING &&
               v->u.string)
        description = v->u.string;
    }
    if (!name.empty())
      raw.push_back({std::move(name), std::move(description)});
  }
  mpv_free_node_contents(&node);

  // ---- Фильтр ----
  // Белый список: оставляем только реальные устройства и верхнеуровневый
  // "auto". Всё прочее (no, null, lavc/*, */auto, oss/*, sdl/*,
  // directsound/*, portaudio/*, PipeWire-эффекты и ALSA-плагины типа
  // plug/dmix/surround51/front/iec958/sysdefault/default) — отсеивается.
  //
  // На каждой платформе mpv вернёт только те бэкенды, что реально
  // доступны, поэтому лишних ветвей не будет.
  auto isTopAuto = [](const std::string &n) { return n == "auto"; };

  auto startsWith = [](const std::string &s, const char *prefix) {
    size_t len = std::strlen(prefix);
    return s.size() >= len && s.compare(0, len, prefix) == 0;
  };

  auto isWhitelisted = [&](const std::string &n) {
    if (n == "auto")
      return true;

    // Windows
    if (startsWith(n, "wasapi/"))
      return true;

    // macOS
    if (startsWith(n, "coreaudio/"))
      return true;

    // Linux — реальные бэкенды
    if (startsWith(n, "pipewire/"))
      return true;
    if (startsWith(n, "pulse/"))
      return true;
    if (startsWith(n, "jack/"))
      return true;

    // ALSA: только прямое железо (hw:X,Y) и его конвертирующая обёртка
    // (plughw:X,Y).
    if (startsWith(n, "alsa/hw:"))
      return true;
    if (startsWith(n, "alsa/plughw:"))
      return true;

    // ALSA: многоканальные аналоговые выходы (5.1 / 7.1 на три-четыре
    // мини-джека). Префиксный матч — имена могут иметь суффикс карты
    // (alsa/surround51:CARD=...,DEV=...).
    if (startsWith(n, "alsa/surround51"))
      return true;
    if (startsWith(n, "alsa/surround71"))
      return true;

    // ALSA: цифровой выход S/PDIF (он же IEC958) и HDMI. Могут иметь
    // суффикс карты. Passthrough (AC3/DTS) настраивается отдельно —
    // опцией --audio-spdif, а не выбором устройства.
    if (startsWith(n, "alsa/iec958"))
      return true;
    if (startsWith(n, "alsa/hdmi"))
      return true;

    return false;
  };

  auto backendPrefix = [](const std::string &n) -> std::string {
    auto slash = n.find('/');
    if (slash == std::string::npos)
      return "";
    return n.substr(0, slash);
  };

  // ---- Сборка результата: сначала auto, потом остальные в исходном
  //      порядке ----
  for (const auto &d : raw) {
    if (!isTopAuto(d.name))
      continue;
    result.emplace_back(d.name, d.description.empty() ? d.name : d.description);
  }

  for (const auto &d : raw) {
    if (isTopAuto(d.name) || !isWhitelisted(d.name))
      continue;

    if (startsWith(d.name, "alsa/plughw:")) {
      const std::string &desc = d.description;
      if (desc.find("HDMI") != std::string::npos ||
          desc.find("IEC958") != std::string::npos ||
          desc.find("S/PDIF") != std::string::npos ||
          desc.find("Surround") != std::string::npos) {
        continue;
      }
    }

    std::string backend = backendPrefix(d.name);
    wxString label =
        wxString::FromUTF8(d.description.empty() ? d.name : d.description);
    if (!backend.empty())
      label = "[" + wxString::FromUTF8(backend) + "] " + label;

    result.emplace_back(d.name, std::string(label.ToUTF8().data()));
  }

  return result;
}

double MpvBackend::GetAudioDelay() const {
  if (!m_mpv)
    return 0.0;
  double delay = 0.0;
  int ret = mpv_get_property(m_mpv, "audio-delay", MPV_FORMAT_DOUBLE, &delay);
  if (ret < 0)
    return 0.0;
  return delay;
}

double MpvBackend::GetSubtitleDelay() const {
  if (!m_mpv)
    return 0.0;
  double delay = 0.0;
  int ret = mpv_get_property(m_mpv, "sub-delay", MPV_FORMAT_DOUBLE, &delay);
  if (ret < 0)
    return 0.0;
  return delay;
}

double MpvBackend::GetSubtitleScale() const {
  if (!m_mpv)
    return 1.0;
  double scale = 1.0;
  int ret = mpv_get_property(m_mpv, "sub-scale", MPV_FORMAT_DOUBLE, &scale);
  if (ret < 0)
    return 1.0;
  return scale;
}

int MpvBackend::GetSubtitlePos() const {
  if (!m_mpv)
    return 100;
  int64_t pos = 100;
  int ret = mpv_get_property(m_mpv, "sub-pos", MPV_FORMAT_INT64, &pos);
  if (ret < 0)
    return 100;
  return static_cast<int>(pos);
}

static std::vector<std::pair<int, wxString>> GetTracksByType(mpv_handle *mpv,
                                                             const char *type) {
  std::vector<std::pair<int, wxString>> result;
  if (!mpv)
    return result;

  mpv_node node;
  if (mpv_get_property(mpv, "track-list", MPV_FORMAT_NODE, &node) < 0)
    return result;

  if (node.format != MPV_FORMAT_NODE_ARRAY)
    return result;

  mpv_node_list *list = node.u.list;
  for (int i = 0; i < list->num; ++i) {
    mpv_node *item = &list->values[i];
    if (item->format != MPV_FORMAT_NODE_MAP)
      continue;

    int id = -1;
    wxString label;
    bool isType = false;

    mpv_node_list *itemList = item->u.list;
    for (int j = 0; j < itemList->num; ++j) {
      char *key = itemList->keys[j]; // ключ – строка
      mpv_node *value = &itemList->values[j];

      if (!key)
        continue;
      std::string keyStr(key);

      if (keyStr == "id" && value->format == MPV_FORMAT_INT64) {
        id = (int)value->u.int64;
      } else if (keyStr == "type" && value->format == MPV_FORMAT_STRING) {
        if (value->u.string && strcmp(value->u.string, type) == 0)
          isType = true;
      } else if (keyStr == "lang" && value->format == MPV_FORMAT_STRING) {
        if (value->u.string)
          label = wxString::FromUTF8(value->u.string);
      } else if (keyStr == "title" && value->format == MPV_FORMAT_STRING) {
        if (value->u.string) {
          if (!label.empty())
            label += " - ";
          label += wxString::FromUTF8(value->u.string);
        }
      }
    }

    if (isType && id >= 0) {
      if (label.empty())
        label = wxString::Format("Track %d", id);
      result.push_back({id, label});
    }
  }

  mpv_free_node_contents(&node);
  return result;
}

std::vector<std::pair<int, wxString>> MpvBackend::GetAudioTracks() const {
  return GetTracksByType(m_mpv, "audio");
}

int MpvBackend::GetCurrentAudioTrack() const {
  if (!m_mpv)
    return -1;

  // Свойство audio-track возвращает -1/auto при автоматическом выборе.
  // Реальную текущую дорожку берём из track-list по флагу current.
  mpv_node node;
  if (mpv_get_property(m_mpv, "track-list", MPV_FORMAT_NODE, &node) < 0)
    return -1;
  if (node.format != MPV_FORMAT_NODE_ARRAY) {
    mpv_free_node_contents(&node);
    return -1;
  }

  int result = -1;
  mpv_node_list *list = node.u.list;
  for (int i = 0; i < list->num; ++i) {
    mpv_node *item = &list->values[i];
    if (item->format != MPV_FORMAT_NODE_MAP)
      continue;

    int id = -1;
    bool isAudio = false;
    bool isCurrent = false;

    mpv_node_list *il = item->u.list;
    for (int j = 0; j < il->num; ++j) {
      std::string key = il->keys[j] ? il->keys[j] : "";
      mpv_node *v = &il->values[j];

      if (key == "id" && v->format == MPV_FORMAT_INT64)
        id = static_cast<int>(v->u.int64);
      else if (key == "type" && v->format == MPV_FORMAT_STRING && v->u.string &&
               strcmp(v->u.string, "audio") == 0)
        isAudio = true;
      else if (key == "current" && v->format == MPV_FORMAT_FLAG)
        isCurrent = (v->u.flag != 0);
    }

    if (isAudio && isCurrent && id >= 0) {
      result = id;
      break;
    }
  }

  mpv_free_node_contents(&node);
  return result;
}

void MpvBackend::SetAudioTrack(int trackId) {
  if (!m_mpv)
    return;
  mpv_set_property(m_mpv, "audio-track", MPV_FORMAT_INT64, &trackId);
}

std::vector<std::pair<int, wxString>> MpvBackend::GetSubtitleTracks() const {
  return GetTracksByType(m_mpv, "sub");
}

int MpvBackend::GetCurrentSubtitleTrack() const {
  if (!m_mpv)
    return -1;

  mpv_node node;
  if (mpv_get_property(m_mpv, "track-list", MPV_FORMAT_NODE, &node) < 0)
    return -1;
  if (node.format != MPV_FORMAT_NODE_ARRAY) {
    mpv_free_node_contents(&node);
    return -1;
  }

  int result = -1;
  mpv_node_list *list = node.u.list;
  for (int i = 0; i < list->num; ++i) {
    mpv_node *item = &list->values[i];
    if (item->format != MPV_FORMAT_NODE_MAP)
      continue;

    int id = -1;
    bool isSub = false;
    bool isCurrent = false;

    mpv_node_list *il = item->u.list;
    for (int j = 0; j < il->num; ++j) {
      std::string key = il->keys[j] ? il->keys[j] : "";
      mpv_node *v = &il->values[j];

      if (key == "id" && v->format == MPV_FORMAT_INT64)
        id = static_cast<int>(v->u.int64);
      else if (key == "type" && v->format == MPV_FORMAT_STRING && v->u.string &&
               strcmp(v->u.string, "sub") == 0)
        isSub = true;
      else if (key == "current" && v->format == MPV_FORMAT_FLAG)
        isCurrent = (v->u.flag != 0);
    }

    if (isSub && isCurrent && id >= 0) {
      result = id;
      break;
    }
  }

  mpv_free_node_contents(&node);
  return result;
}

void MpvBackend::SetSubtitleTrack(int trackId) {
  if (!m_mpv)
    return;
  mpv_set_property(m_mpv, "sub-track", MPV_FORMAT_INT64, &trackId);
}

// ============================================================================
// Recording (only stream-record)
// ============================================================================

void MpvBackend::StartRecording(const std::string &filename) {
  if (!m_mpv) {
    if (m_recordStateCb)
      m_recordStateCb(false, filename, "mpv handle is null");
    return;
  }

  if (m_isRecording) {
    if (m_recordStateCb)
      m_recordStateCb(false, filename, "already recording");
    return;
  }

  int64_t idle = 0;
  if (mpv_get_property(m_mpv, "idle", MPV_FORMAT_INT64, &idle) >= 0 && idle) {
    if (m_recordStateCb)
      m_recordStateCb(false, filename, "cannot record in idle state");
    return;
  }

  int ret = mpv_set_property_string(m_mpv, "stream-record", filename.c_str());
  if (ret >= 0) {
    m_isRecording = true;
    LOG_DEBUG("Recording started: %s", filename.c_str());
    if (m_recordStateCb)
      m_recordStateCb(true, filename, "");
  } else {
    LOG_ERROR("Failed to start recording: %s (ret=%d)", mpv_error_string(ret),
              ret);
    if (m_recordStateCb)
      m_recordStateCb(false, filename, mpv_error_string(ret));
  }
}

void MpvBackend::StopRecording() {
  if (!m_mpv || !m_isRecording)
    return;

  int ret = mpv_set_property_string(m_mpv, "stream-record", "");
  if (ret >= 0) {
    m_isRecording = false;
    LOG_DEBUG("Recording stopped");
    if (m_recordStateCb)
      m_recordStateCb(false, "", "");
  } else {
    LOG_ERROR("Failed to stop recording: %s (ret=%d)", mpv_error_string(ret),
              ret);
    if (m_recordStateCb)
      m_recordStateCb(true, "", mpv_error_string(ret));
  }
}

void MpvBackend::ShowOsdText(const std::string &text, int durationMs) {
  if (!m_mpv)
    return;

  std::string escaped;
  escaped.reserve(text.size());
  for (char c : text) {
    if (c == '"' || c == '\\')
      escaped += '\\';
    escaped += c;
  }

  std::string cmd;
  if (durationMs < 0) {
    // Persistent: пока не будет перезаписано другим show-text.
    cmd = "show-text \"" + escaped + "\" 144000";
  } else if (durationMs == 0) {
    // Дефолтная длительность mpv (osd-duration).
    cmd = "show-text \"" + escaped + "\"";
  } else {
    cmd = "show-text \"" + escaped + "\" " + std::to_string(durationMs);
  }

  mpv_command_string(m_mpv, cmd.c_str());
}

bool MpvBackend::Loadfile(const std::string &path, const std::string &opts) {
  ++m_playEpoch;
  m_loadConfirmed = false;
  m_logRing.clear();   // ring belongs only to current attempt
  if (m_mpv)
    mpv_set_property_string(m_mpv, "ytdl", m_ytdlEnabled ? "yes" : "no");
  int r = -1;
  if (opts.empty()) {
    const char *cmd[] = {"loadfile", path.c_str(), nullptr};
    r = mpv_command(m_mpv, cmd);
  } else if (m_loadfile5Args) {
    const char *cmd[] = {"loadfile", path.c_str(), "replace", "-1",
                         opts.c_str(), nullptr};
    r = mpv_command(m_mpv, cmd);
  } else {
    const char *cmd[] = {"loadfile", path.c_str(), "replace",
                         opts.c_str(), nullptr};
    r = mpv_command(m_mpv, cmd);
  }
  if (r < 0)
    LOG_ERROR("MpvBackend: loadfile failed: %s", mpv_error_string(r));
  if (r >= 0) {
    m_watchdogArmed = true;
    m_watchdogArmedAt = wxGetUTCTimeMillis().GetValue();
  }
  return r >= 0;
}

std::string MpvBackend::BuildLoadfileOpts(double startPos) const {
  std::string s;
  if (startPos > 0.0) {
    std::ostringstream os;
    os.imbue(std::locale::classic()); // "12.34", not "12,34" under LC_NUMERIC=ru_RU
    os << std::fixed << std::setprecision(2) << "start=" << startPos;
    s += os.str();
  }
  if (m_networkTimeoutSec > 0) {
    if (!s.empty()) s += ",";
    s += "network-timeout=";
    s += std::to_string(m_networkTimeoutSec);
  }
  return s;
}

void MpvBackend::MaybeResetRetryCount() {
  // Not in playback — reset not for us. Without guard, a session that
  // already played (m_lastPlayingSince > 0) after loadfile failure would
  // reset counter on every retry — infinite loop.
  if (!m_loadConfirmed)
    return;
  if (m_lastPlayingSince > 0.0) {
    const double nowSec = wxGetUTCTimeMillis().GetValue() / 1000.0;
    if (nowSec - m_lastPlayingSince > m_retryPolicy.stabilityResetSec &&
        m_lastPlayingSince > m_retryLoopStart)
      m_retryCount = 0;
  }
}

void MpvBackend::ScheduleRetry(int errorCode, const std::string &reasonText) {
  ++m_retryCount;
  if (m_retryCount == 1)
    m_retryLoopStart = wxGetUTCTimeMillis().GetValue() / 1000.0;
  const int shift = std::min<int>(m_retryCount - 1, 4);
  const int delay = std::min<int>(m_retryPolicy.baseDelayMs << shift,
                                  m_retryPolicy.maxDelayMs);
  m_retryTimer.Stop();
  m_retryEpoch = m_playEpoch;
  m_retryTimer.StartOnce(delay);
  if (m_errorCallback)
    m_errorCallback(errorCode, "reconnecting",
                    PlaybackErrorSeverity::Retryable,
                    m_retryCount, m_retryPolicy.maxRetries);
  LOG_INFO("MpvBackend: retry scheduled (%s): attempt %d/%d, delay %d ms",
           reasonText.c_str(), m_retryCount, m_retryPolicy.maxRetries, delay);
}

void MpvBackend::RetryOrFail(int errorCode, const std::string &reasonText,
                              const std::string &finalMessage) {
  // Server explicitly refused (HTTP 4xx, except 408/429): retry pointless —
  // report immediately without waiting for backoff.
  std::string netDetail;
  if (IsFatalNetworkError(netDetail)) {
    EmitFatal(errorCode, netDetail);
    return;
  }

  // Stability reset — BEFORE clearing m_loadConfirmed: MaybeResetRetryCount
  // checks m_loadConfirmed (guard against infinite retry on loadfile failure,
  // see MaybeResetRetryCount fix).
  MaybeResetRetryCount();

  m_loadConfirmed = false;

  if (m_retryCount < m_retryPolicy.maxRetries) {
    if (m_isRecording) {
      m_recordWasActive = true; // recording continues as segment on retry
      StopRecording();
    }
    m_retryStartPos = m_retryPolicy.restartOnEof ? 0.0 : m_lastKnownPos;
    ScheduleRetry(errorCode, reasonText);
    return;
  }

  EmitFatal(errorCode,
            finalMessage.empty() ? BuildErrorDescription(errorCode)
                                 : finalMessage);
}

bool MpvBackend::IsFatalNetworkError(std::string &detail) const {
  for (const std::string &line : m_logRing) {
    if (line.find("HTTP error 408") != std::string::npos ||
        line.find("HTTP error 429") != std::string::npos)
      continue; // client timeout and rate limit — transient
    if (line.find("HTTP error 4") != std::string::npos) {
      detail = line;
      return true;
    }
  }
  return false;
}

void MpvBackend::EmitFatal(int errorCode, const std::string &msg) {
  // Session ended. Clear m_loadConfirmed — otherwise stall-detector
  // escalates on idle player with flags from previous session. Bump epoch and
  // Stop() — otherwise a tick already queued in wxWidgets would silently
  // restart m_lastUrl behind the error status.
  m_loadConfirmed = false;
  ++m_playEpoch;
  m_retryTimer.Stop();
  if (m_isRecording) StopRecording();
  m_recordWasActive = false;
  if (m_errorCallback)
    m_errorCallback(errorCode, msg, PlaybackErrorSeverity::Fatal, -1, -1);
  if (m_stateCallback) m_stateCallback(4);
}

bool MpvBackend::ClassifyEndFileError(int code) const {
  switch (code) {
  case MPV_ERROR_NOTHING_TO_PLAY:
  case MPV_ERROR_UNKNOWN_FORMAT:
  case MPV_ERROR_UNSUPPORTED:
  case MPV_ERROR_AO_INIT_FAILED:
  case MPV_ERROR_VO_INIT_FAILED:
  case MPV_ERROR_INVALID_PARAMETER:
    return false;
  default:
    return true;
  }
}

std::string MpvBackend::BuildErrorDescription(int code) const {
  const char *s = mpv_error_string(code);
  if (s && *s)
    return std::string(s);
  return "mpv error " + std::to_string(code);
}

void MpvBackend::OnRetryTimer(wxTimerEvent &) {
  if (m_retryEpoch != m_playEpoch) return;
  if (m_lastUrl.empty()) return;
  const double startPos = m_retryStartPos;
  m_retryStartPos = 0.0;
  // Echo of AbortLoad either arrived or never will (load cancelled
  // without END_FILE). Without reset, next session lives with m_aborting=true:
  // no OSD, no escalation, and its error is swallowed as echo. Silent death.
  m_aborting = false;
  if (!Loadfile(m_lastUrl, BuildLoadfileOpts(startPos))) {
    // Command not sent — also an attempt outcome: otherwise infinite
    // "Reconnecting N/N" without retry, without fatal, without watchdog.
    RetryOrFail(0, "loadfile failed", "failed to start playback");
  }
}

void MpvBackend::OnHealthTimer(wxTimerEvent &) {
  const int64_t nowMs = wxGetUTCTimeMillis().GetValue();

  // 1) watchdog загрузки
  if (m_watchdogArmed && !m_loadConfirmed &&
      nowMs - m_watchdogArmedAt >= m_retryPolicy.watchdogMs) {
    m_watchdogArmed = false;
    RetryOrFail(0, "watchdog timeout", "no response from source");
    AbortLoad();
    return;
  }

  // 2) stalled: недолив кэша ИЛИ замерший playback-time
  bool paused = false;
  ReadPropAsBool(m_mpv, "pause", paused);
    // m_lastPlayingSince не требуем: после сбоя hook-этапа FILE_LOADED может
  // не прийти вовсе, а сессия будет «жива» (ffmpeg перецепляется) без
  // единого кадра. Достаточно loadConfirmed — замерший pos всё равно
  // накапливает застой через окно здоровья.
  const bool armed = m_loadConfirmed && !paused && !m_aborting;
  if (!armed) {
    m_stallProbePos = GetTimePos();
    m_stallProbeMs = nowMs;
    ClearStallOsd();
    return;
  }

  const double pos = GetTimePos();
  if (std::abs(pos - m_stallProbePos) > 0.05) {
    m_stallProbePos = pos;
    m_stallProbeMs = nowMs;
  }

  // Порог из политики сессии (network-timeout на локаль не действует).
  const int64_t timeoutMs =
      static_cast<int64_t>(m_retryPolicy.stallTimeoutSec) * 1000;
  const int64_t probeMs = timeoutMs > 0 ? timeoutMs : 30000;
  const bool cacheStarved = IsPausedForCache();
  const bool frozen = (nowMs - m_stallProbeMs) >= probeMs;
  if (!cacheStarved && !frozen) {
    ClearStallOsd();
    return;
  }

  if (m_stallSinceMs == 0) {
    m_stallSinceMs = cacheStarved ? nowMs : m_stallProbeMs;
    m_lastOsdUpdateMs = 0;
  }
  if (nowMs - m_lastOsdUpdateMs >= 1000) {
    m_lastOsdUpdateMs = nowMs;
    const wxString osd =
        cacheStarved
            ? wxString::Format(_U("Buffering %d%%"), GetCachePercent())
            : _U("Buffering...");
    ShowOsdText(std::string(osd.ToUTF8().data()), 1100);
    m_bufferingOsdShown = true;
  }

  if (timeoutMs > 0 && nowMs - m_stallSinceMs >= timeoutMs) {
    m_stallSinceMs = 0;
    m_lastOsdUpdateMs = 0;
    RetryOrFail(0, cacheStarved ? "stalled playback" : "playback frozen",
                "playback stalled");
    AbortLoad();
  }
}

// ============================================================================
// Stalled detection helpers (v3+)
// ============================================================================

bool MpvBackend::ReadPropAsBool(mpv_handle *mpv, const char *name, bool &out) {
  if (!mpv || !name)
    return false;
  int64_t val = 0;
  const int ret = mpv_get_property(mpv, name, MPV_FORMAT_INT64, &val);
  if (ret < 0)
    return false;
  out = (val != 0);
  return true;
}

void MpvBackend::AbortLoad() {
  m_aborting = true;
  m_loadConfirmed = false;
  // Real stop: interrupts hanging FFmpeg load via interrupt
  // callback. In retry window the command is not needed: next loadfile
  // replace unloads the file itself — this is a deliberate decision, not a bug.
  if (!m_retryTimer.IsRunning() && m_mpv) {
    m_echoPending = true;
    const char *cmd[] = {"stop", nullptr};
    mpv_command(m_mpv, cmd);
  }
}

void MpvBackend::ClearStallOsd() {
  if (m_bufferingOsdShown) {
    m_bufferingOsdShown = false;
    ShowOsdText("", 0);
  }
  m_stallSinceMs = 0;
  m_lastOsdUpdateMs = 0;
}
