# Этап 1 — конкретные правки по файлам (v7, раунд Q внесён)

Патч-лист этапа 1: где менять, что, на что. Построен на присланном патче (v5) после проверки;
уточнения рецензента внесены прямо в текст (помечены **У1**–**У5**), расхождений по сути нет.

---

## Уточнения рецензента (внесены в патч)

### У1 — критично: таймерам нужны разные id
`wxTimer::SetOwner(this)` с дефолтным id даёт обоим таймерам `wxID_ANY`. `Bind(wxEVT_TIMER, handler, this, wxID_ANY)`
матчит события **любого** таймера этого владельца: каждый тик health-таймера вызывал бы и `OnRetryTimer`,
и наоборот. Для retry это фатально — как только retry запланирован (эпохи совпали), первый же тик
health-таймера (500 мс) дернул бы `Loadfile` вместо запланированной задержки 0.5–8 с. Исправление
интегрировано в правку 3.1 (явные id `wxID_HIGHEST + 1001/1002`; перед стартом сверить, что эти id
не заняты в приложении — альтернатива: проверять `evt.GetId()` внутри обработчиков).

### У2 — includes
`IPlayerBackend.h`: нужны `#include <functional>` (std::function) и `#include <string>` — добавить, если их нет.
`MpvBackend.cpp`: `MPV_MAKE_VERSION` приходит из client.h (уже включён); `wxGetUTCTimeMillis()` — из wx/time.h,
обычно доступно через уже включённые wx-заголовки, при сборке проверить.

### У3 — сверить фактические имена перед компиляцией
Патч использует `GetTimePos()` / `GetDuration()` (3.8) и `GetConfig()` (9.1–9.2) по нотации док 12.
Перед внесением сверить с реальными именами в `MpvBackend` / `VideoPanel` (могут быть `GetPosition`,
геттер конфига через `wxGetApp().GetConfig()` или синглтон). Правки сниппетов тривиальны, но компиляцию ломают.

### У4 — defensive-guard в END_FILE
Существующий код проверяет `end` на nullptr перед использованием (`if (end && ...)`) — в сниппете 3.8
проверка потеряна. Восстановлена (см. правку 3.8).

### У5 — доступ к ключу канала
9.1 читает `m_currentMediaKey` напрямую. `SetCurrentMediaKey(...)` существует; убедиться, что поле
именно так называется и доступно из `VP_actions.cpp` (тот же класс) — иначе использовать существующий геттер.

---

## Раунд Q — вердикты (v7)

| Пункт | Вердикт | Комментарий |
|---|---|---|
| Q1 (m_errorMessage не читается в Error-ветке) | **Принят целиком** | Настоящий пробел: 8.1 писал `m_errorMessage`, но никто не читал — цель этапа «диагностика реальной причины» не достигалась. Новая секция 8.7 (замена errMsg по doc 12, 7.4) + `m_errorMessage.clear()` в 9.1/9.2/9.3 |
| Q2 (m_loadAttempts: асимметрия) | **Принят, вариант ревьюера** | `m_loadAttempts = 0;` остаётся в `Stop` (9.3); полное удаление во всех трёх местах — отдельным пунктом этапа 5. Полу-рефакторинг в этапе 1 не создаём |
| Q3 (LOG_WARN в OnPlaybackError) | **Принят** | Параметры `code`/`severity` более не заглушены; лог полезен для тестов 1–5 |
| Q4 (хрупкость isLive) | **Принят как документирование** | Комментарий в 9.1 фиксирует зависимость от порядка SetCurrentMediaKey; вынесение в явный признак канала — кандидат в этап 5 |

Все четыре приняты; блокирующих находок в раунде нет — Q1 закрывал функциональный пробел, но не регресс.

---

## Пробел, который надо закрыть (без него тесты 1–5 не пройдут)

**VP_actions не устанавливает политику.** В сниппетах 7.1–7.12 нет ни одного места, где вызывается
`SetRetryPolicy`. `RetryPolicy` по умолчанию — `maxRetries = 0` → retry **выключен**. Тест 1 («мёртвый
URL live: 4 попытки») требует, чтобы политика была выставлена. В доке 12, 7.6 это есть, в шаге 1 — потеряно.

Правки 9.1–9.2 ниже закрывают пробел. Их надо отразить в документе этапа 1: раздел 5 (Файлы,
строка VP_actions) и раздел 6 (шаг 12).

---

# Конкретные правки

## 1. `IPlayerBackend.h`

**1.1** После `struct ProgressInfo { ... };` добавить (**У2**: вместе с `<functional>` / `<string>` при необходимости):

```cpp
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
};
```

**1.2** В `class IPlayerBackend`, рядом с `SetRecordStateCallback` / `StartRecording` (в конец public-секции)
добавить три no-op виртуальных метода:

```cpp
virtual void SetErrorCallback(ErrorCallback cb) {}
virtual void SetRetryPolicy(const RetryPolicy &policy) {}
virtual void SetNetworkTimeout(int seconds) {}
```

---

## 2. `MpvBackend.h`

**2.1** В `private:` секцию (рядом с `m_isRecording` / `m_recordStateCb`) добавить поля:

```cpp
// --- retry engine (stage 1) ---
RetryPolicy m_retryPolicy;
int m_retryCount = 0;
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
wxTimer m_retryTimer;
wxTimer m_healthTimer;
ErrorCallback m_errorCallback;
```

**2.2** В `private:` (рядом с `HandleEvent`) добавить прототипы:

```cpp
bool Loadfile(const std::string &path, const std::string &opts);
std::string BuildLoadfileOpts(double startPos) const;
void ScheduleRetry(int errorCode, const std::string &reasonText);
void MaybeResetRetryCount();
void RetryOrFail(int errorCode, const std::string &reasonText,
                 const std::string &finalMessage);
bool ClassifyEndFileError(int code) const;
std::string BuildErrorDescription(int code) const;
void OnRetryTimer(wxTimerEvent &);
void OnHealthTimer(wxTimerEvent &);
```

**2.3** В `public:` секцию (рядом с `SetRecordStateCallback`) добавить overrides:

```cpp
void SetErrorCallback(ErrorCallback cb) override {
  m_errorCallback = std::move(cb);
}
void SetRetryPolicy(const RetryPolicy &policy) override {
  m_retryPolicy = policy;
}
void SetNetworkTimeout(int seconds) override {
  m_networkTimeoutSec = seconds;
}
```

---

## 3. `MpvBackend.cpp`

### 3.1 Конструктор — в конец тела, после `mpv_set_wakeup_callback(...)`

**БЫЛО** (конец конструктора):
```cpp
mpv_set_wakeup_callback(m_mpv, &MpvBackend::WakeupCallback, this);
}
```

**СТАЛО** (**У1**: явные id таймеров):
```cpp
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
```

### 3.2 `Shutdown()` — в начало тела, после `if (!m_mpv) return;`

**БЫЛО**:
```cpp
void MpvBackend::Shutdown() {
  if (!m_mpv)
    return;

  if (m_isRecording) {
    StopRecording();
  }
  ...
```

**СТАЛО**:
```cpp
void MpvBackend::Shutdown() {
  if (!m_mpv)
    return;

  m_retryTimer.Stop();
  m_healthTimer.Stop();

  if (m_isRecording) {
    StopRecording();
  }
  ...
```

### 3.3 `PlayFile` — полная замена тела

**БЫЛО** (целиком):
```cpp
bool MpvBackend::PlayFile(const std::string &path, double startPosition) {
  if (!m_mpv)
    return false;

  if (startPosition > 0.0) {
    const std::string startStr = std::to_string(startPosition);
    mpv_set_option_string(m_mpv, "start", startStr.c_str());
  } else {
    mpv_set_option_string(m_mpv, "start", "none");
  }

  const char *cmd[] = {"loadfile", path.c_str(), nullptr};
  int r = mpv_command(m_mpv, cmd);
  return r >= 0;
}
```

**СТАЛО**:
```cpp
bool MpvBackend::PlayFile(const std::string &path, double startPosition) {
  if (!m_mpv)
    return false;
  m_retryCount = 0;
  m_retryStartPos = 0.0;
  m_lastPlayingSince = 0.0;
  m_recordWasActive = false;
  m_lastUrl.clear();
  return Loadfile(path, BuildLoadfileOpts(startPosition));
}
```

### 3.4 `PlayUrl` — полная замена тела

**БЫЛО** (целиком):
```cpp
bool MpvBackend::PlayUrl(const std::string &url, double startPosition) {
  if (!m_mpv)
    return false;

  if (startPosition > 0.0) {
    const std::string startStr = std::to_string(startPosition);
    mpv_set_option_string(m_mpv, "start", startStr.c_str());
  } else {
    mpv_set_option_string(m_mpv, "start", "none");
  }

  m_lastUrl = url;
  const char *cmd[] = {"loadfile", m_lastUrl.c_str(), nullptr};
  int r = mpv_command(m_mpv, cmd);
  return r >= 0;
}
```

**СТАЛО**:
```cpp
bool MpvBackend::PlayUrl(const std::string &url, double startPosition) {
  if (!m_mpv)
    return false;
  m_retryCount = 0;
  m_retryStartPos = 0.0;
  m_lastPlayingSince = 0.0;
  m_recordWasActive = false;
  m_lastUrl = url;
  return Loadfile(url, BuildLoadfileOpts(startPosition));
}
```

### 3.5 `Stop` — полная замена тела

**БЫЛО**:
```cpp
void MpvBackend::Stop() {
  if (!m_mpv)
    return;
  ShowOsdText("", 0);
  const char *cmd[] = {"stop", nullptr};
  mpv_command(m_mpv, cmd);
}
```

**СТАЛО**:
```cpp
void MpvBackend::Stop() {
  if (!m_mpv)
    return;
  m_retryTimer.Stop();
  m_watchdogArmed = false;
  ++m_playEpoch;
  m_retryCount = 0;
  m_lastPlayingSince = 0.0;
  m_loadConfirmed = false;
  ShowOsdText("", 0);
  const char *cmd[] = {"stop", nullptr};
  mpv_command(m_mpv, cmd);
}
```

### 3.6 `HandleEvent` — добавить case `MPV_EVENT_START_FILE`

**БЫЛО**: кейса нет вообще.

**СТАЛО** — вставить в `switch (ev->event_id)` перед `case MPV_EVENT_FILE_LOADED:`:

```cpp
case MPV_EVENT_START_FILE:
  m_loadConfirmed = true;
  m_watchdogArmed = false;
  break;
```

### 3.7 `HandleEvent` — в `case MPV_EVENT_FILE_LOADED:` добавить в конец (перед `break;`)

**БЫЛО** (конец кейса):
```cpp
  if (m_stateCallback) {
    m_stateCallback(2); // 2 = FILE_LOADED
  }
  break;
}
```

**СТАЛО**:
```cpp
  if (m_stateCallback) {
    m_stateCallback(2); // 2 = FILE_LOADED
  }
  m_loadConfirmed = true;
  m_watchdogArmed = false;
  m_lastPlayingSince = wxGetUTCTimeMillis().GetValue() / 1000.0;
  break;
}
```

### 3.8 `HandleEvent` — `case MPV_EVENT_END_FILE:` полная замена

**БЫЛО** (целиком):
```cpp
case MPV_EVENT_END_FILE: {
  auto *end = static_cast<mpv_event_end_file *>(ev->data);
  if (end && end->reason == MPV_END_FILE_REASON_ERROR) {
    LOG_ERROR("MpvBackend: END_FILE with error code: %d", end->error);
    if (m_stateCallback) {
      m_stateCallback(4); // 4 = Error
    }
  } else {
    // Нормальное завершение (включая остановку пользователем)
    if (m_stateCallback) {
      m_stateCallback(0); // 0 = Stopped
    }
  }
  EmitProgress();

  if (m_isRecording) {
    StopRecording();
  }

  break;
}
```

**СТАЛО** — сниппет 7.6 документа целиком, плюс `EmitProgress()` перед хвостом `StopRecording` (Z1)
и defensive-guard на `end` (**У4**):

```cpp
case MPV_EVENT_END_FILE: {
  mpv_event_end_file *end = (mpv_event_end_file *)ev->data;
  if (!end)
    break; // У4: defensive — данные END_FILE всегда приходят, но подстрахуемся как в старом коде

  m_watchdogArmed = false;
  bool handledEarly = false;

  if (end->reason == MPV_END_FILE_REASON_REDIRECT) {
    handledEarly = true;
  } else if (end->reason == MPV_END_FILE_REASON_STOP ||
             end->reason == MPV_END_FILE_REASON_QUIT) {
    if (end->reason == MPV_END_FILE_REASON_STOP && m_stateCallback)
      m_stateCallback(0);
    handledEarly = true;
  } else if (end->reason == MPV_END_FILE_REASON_RESTART) {
    if (m_isRecording) StopRecording();
    m_recordWasActive = false;
    handledEarly = true;
  }

  if (!handledEarly) {
    const int code = end->error;
    if (code == MPV_ERROR_SUCCESS) {
      if (m_retryPolicy.restartOnEof) {
        RetryOrFail(0, "live stream ended", "stream ended after retries");
      } else {
        const double pos = GetTimePos();   // У3: сверить имя метода
        const double dur = GetDuration();  // У3: сверить имя метода
        if (dur > 0.0 && pos > 0.5 &&
            (dur - pos) > static_cast<double>(m_retryPolicy.eofSlackSec))
          RetryOrFail(0, "truncated stream", "truncated stream");
        else if (m_stateCallback)
          m_stateCallback(0);
      }
    } else if (!ClassifyEndFileError(code)) {
      if (m_isRecording) StopRecording();
      m_recordWasActive = false;
      if (m_errorCallback)
        m_errorCallback(code, BuildErrorDescription(code),
                        PlaybackErrorSeverity::Fatal, -1, -1);
      if (m_stateCallback) m_stateCallback(4);
    } else {
      RetryOrFail(code, "load error", std::string());
    }
  }

  EmitProgress();
  if (m_isRecording) StopRecording();
  break;
}
```

### 3.9 Новые методы — добавить в конец `MpvBackend.cpp`

Вставить целиком (по сниппетам 7.3, 7.7, 7.8, 7.9 документа, с Z2):

```cpp
bool MpvBackend::Loadfile(const std::string &path, const std::string &opts) {
  ++m_playEpoch;
  m_loadConfirmed = false;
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
    char buf[64];
    snprintf(buf, sizeof(buf), "start=%.2f", startPos);
    s += buf;
  }
  if (m_networkTimeoutSec > 0) {
    if (!s.empty()) s += ",";
    s += "network-timeout=";
    s += std::to_string(m_networkTimeoutSec);
  }
  return s;
}

void MpvBackend::MaybeResetRetryCount() {
  if (m_lastPlayingSince > 0.0) {
    const double nowSec = wxGetUTCTimeMillis().GetValue() / 1000.0;
    if (nowSec - m_lastPlayingSince > m_retryPolicy.stabilityResetSec)
      m_retryCount = 0;
  }
}

void MpvBackend::ScheduleRetry(int errorCode, const std::string &reasonText) {
  ++m_retryCount;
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
  if (m_isRecording) {
    m_recordWasActive = true;
    StopRecording();
  }
  MaybeResetRetryCount();
  if (m_retryCount < m_retryPolicy.maxRetries) {
    m_retryStartPos = m_retryPolicy.restartOnEof ? 0.0 : GetTimePos(); // У3: сверить имя
    ScheduleRetry(errorCode, reasonText);
    return;
  }
  m_recordWasActive = false;
  if (m_errorCallback) {
    const std::string msg = finalMessage.empty()
        ? BuildErrorDescription(errorCode) : finalMessage;
    m_errorCallback(errorCode, msg, PlaybackErrorSeverity::Fatal, -1, -1);
  }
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
  Loadfile(m_lastUrl, BuildLoadfileOpts(startPos));
}

void MpvBackend::OnHealthTimer(wxTimerEvent &) {
  if (m_watchdogArmed && !m_loadConfirmed) {
    const int64_t now = wxGetUTCTimeMillis().GetValue();
    if (now - m_watchdogArmedAt >= m_retryPolicy.watchdogMs) {
      m_watchdogArmed = false;
      RetryOrFail(0, "watchdog timeout", "no response from source");
      return;
    }
  }
}
```

---

## 4. `PlayerController.h`

**4.1** В `private:` (рядом с `m_recordStateCallback`):

```cpp
RetryPolicy m_retryPolicy;
int m_networkTimeout = 0;
ErrorCallback m_errorCallback;
```

**4.2** В `public:` (рядом с `SetRecordStateCallback`):

```cpp
void SetRetryPolicy(const RetryPolicy &policy);
void SetNetworkTimeout(int sec);
void SetErrorCallback(ErrorCallback cb);
```

---

## 5. `PlayerController.cpp`

**5.1** Добавить новые методы (в конец файла, рядом с `SetRecordStateCallback`):

```cpp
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
```

**5.2** В `SetBackend` — в конец, после существующих реаплаев:

**БЫЛО** (конец `SetBackend`):
```cpp
  if (m_recordStateCallback)
    m_backend->SetRecordStateCallback(m_recordStateCallback);
}
```

**СТАЛО**:
```cpp
  if (m_recordStateCallback)
    m_backend->SetRecordStateCallback(m_recordStateCallback);

  if (m_backend) {
    m_backend->SetRetryPolicy(m_retryPolicy);
    m_backend->SetNetworkTimeout(m_networkTimeout);
    if (m_errorCallback)
      m_backend->SetErrorCallback(m_errorCallback);
  }
}
```

---

## 6. `VideoPanel.h`

**6.1** В `private:` рядом с `m_errorMessage`:

```cpp
int m_retryAttempt = 0;
int m_retryMax = 0;
```

**6.2** В `private:` рядом с `void OnPlayerState(wxCommandEvent &evt);` (VP_events секция):

```cpp
void OnPlaybackError(int code, const std::string &message,
                     PlaybackErrorSeverity severity,
                     int attempt, int maxAttempts);
```

---

## 7. `VideoPanel.cpp` (конструктор)

**7.1** Рядом с существующей подпиской на `SetRecordStateCallback`:

**БЫЛО** (в конце блока подписок):
```cpp
    m_playerController->SetRecordStateCallback(
        [this](bool isRecording, const std::string &filename,
               const std::string &error) {
          wxTheApp->CallAfter([this, isRecording, filename, error]() {
            OnRecordStateChanged(isRecording, filename, error);
          });
        });
  }
```

**СТАЛО** — добавить после `SetRecordStateCallback`:

```cpp
    m_playerController->SetRecordStateCallback(
        [this](bool isRecording, const std::string &filename,
               const std::string &error) {
          wxTheApp->CallAfter([this, isRecording, filename, error]() {
            OnRecordStateChanged(isRecording, filename, error);
          });
        });

    m_playerController->SetErrorCallback(
        [this](int code, const std::string &msg,
               PlaybackErrorSeverity sev, int attempt, int maxAttempts) {
          wxTheApp->CallAfter([this, code, msg, sev, attempt, maxAttempts]() {
            OnPlaybackError(code, msg, sev, attempt, maxAttempts);
          });
        });
  }
```

---

## 8. `VP_events.cpp`

### 8.1 Новый метод `OnPlaybackError` — добавить в конец файла

```cpp
void VideoPanel::OnPlaybackError(int code, const std::string &message,
                                 PlaybackErrorSeverity severity,
                                 int attempt, int maxAttempts) {
  // Q3: лог потока колбэков — видно в логах тестов 1–5
  LOG_WARN("OnPlaybackError: code=%d sev=%d attempt=%d/%d msg=%s",
           code, (int)severity, attempt, maxAttempts, message.c_str());
  if (attempt > 0) {
    m_isLoading = true;
    m_tempState = TempPlayState::Loading;
    m_retryAttempt = attempt;
    m_retryMax = maxAttempts;
    m_eofFreezeCount = 0;
    m_eofLastPos = -1.0;
    UpdateUiButtons();
  } else if (attempt < 0) {
    m_errorMessage = wxString::FromUTF8(message.c_str());
  }
}
```

*(Q3: `severity` в этапе 1 игнорируется по действию, но логируется — различие
Retryable/Fatal станет действующим в этапах 3–4; `m_errorMessage` читает ветка
Error в 8.7 и чистится в стартах сессий — 9.1/9.2/9.3.)*

### 8.2 `OnPlayerState` — `case PlayerState::FileLoaded:` добавить первую строку

**БЫЛО**:
```cpp
case PlayerState::FileLoaded: {
  m_lastFileLoadedTime = std::chrono::steady_clock::now();
  m_fileLoadedThisPlay = true;
  ...
```

**СТАЛО**:
```cpp
case PlayerState::FileLoaded: {
  m_isLoading = false;
  m_lastFileLoadedTime = std::chrono::steady_clock::now();
  m_fileLoadedThisPlay = true;
  ...
```

### 8.3 `OnPlayerState` — `case PlayerState::Playing:` добавить две строки

**БЫЛО** (после `m_tempState = TempPlayState::Playing;`):
```cpp
m_tempState = TempPlayState::Playing;
if (m_autoPausedByTabSwitch)
```

**СТАЛО**:
```cpp
m_tempState = TempPlayState::Playing;
m_isLoading = false;
m_retryAttempt = 0;
if (m_autoPausedByTabSwitch)
```

### 8.4 `OnPlayerState` — `case PlayerState::Error:` добавить сброс eofFreeze

**БЫЛО** (начало кейса):
```cpp
case PlayerState::Error: {
  m_isLoading = false;
  m_tempState = TempPlayState::Error;
```

**СТАЛО**:
```cpp
case PlayerState::Error: {
  m_isLoading = false;
  m_tempState = TempPlayState::Error;
  m_eofFreezeCount = 0;
  m_eofLastPos = -1.0;
```

### 8.5 `UpdateUiButtons` — изменить ветку `if (m_isLoading)`

**БЫЛО**:
```cpp
  if (m_isLoading) {
    statusText = _U("Loading...");
  } else {
    switch (effectiveState) { ... }
  }
```

**СТАЛО**:
```cpp
  if (m_isLoading) {
    if (m_retryAttempt > 0 && m_retryMax > 0)
      statusText = wxString::Format(_U("Reconnecting %d/%d..."),
                                    m_retryAttempt, m_retryMax);
    else
      statusText = _U("Loading...");
  } else {
    switch (effectiveState) { ... }
  }
```

*(Проверка в ветке `if (m_isLoading)`, не в `switch` — иначе `FileLoaded` с устаревшим
`m_retryAttempt` покажет «Reconnecting» на уже загруженном файле; это снимает P7 структурно.)*

### 8.6 `OnEofTimer` — гвард только у fallback-EOF

**БЫЛО**:
```cpp
  // === Temporary playlist fallback ===
  if (!m_isTempPlaylistPlaying)
    return;
  if (m_tempPlaylist.size() < 2)
    return;
  if (m_playerController->GetState() != PlayerState::Playing) {
    m_eofFreezeCount = 0;
    m_eofLastPos = -1.0;
    return;
  }
```

**СТАЛО** — вставить гвард после существующего `if (!m_isTempPlaylistPlaying)`:
```cpp
  // === Temporary playlist fallback ===
  if (!m_isTempPlaylistPlaying)
    return;
  if (m_isLoading || m_tempState != TempPlayState::Playing) {
    m_eofFreezeCount = 0;
    m_eofLastPos = -1.0;
    return;
  }
  if (m_tempPlaylist.size() < 2)
    return;
  if (m_playerController->GetState() != PlayerState::Playing) {
    m_eofFreezeCount = 0;
    m_eofLastPos = -1.0;
    return;
  }
```

### 8.7 `OnPlayerState` — `case PlayerState::Error:` показать причину (Q1)

**Пробел раунда Q:** `OnPlaybackError` (8.1) пишет `m_errorMessage` при финальном колбэке
(`attempt < 0`), но существующая Error-ветка `OnPlayerState` не читает его — пользователь
видит «Failed to load «name»» без причины. Без этой правки заявленная цель этапа
(«диагностика реальной причины») не достигается: Fatal-колбэк с «unknown format» или
«stream ended after retries» доходит только до лога. Doc 12, 7.4 — это требовало явно.

**БЫЛО** (существующий код, сразу после правки 8.4):
```cpp
case PlayerState::Error: {
  m_isLoading = false;
  m_tempState = TempPlayState::Error;
  m_eofFreezeCount = 0;
  m_eofLastPos = -1.0;
  wxString errMsg = m_currentName.empty()
                        ? wxString(_U("Failed to load stream"))
                        : wxString::Format(_U("Failed to load «%s»"),
                                           wxString::FromUTF8(m_currentName));
```

**СТАЛО**:
```cpp
case PlayerState::Error: {
  m_isLoading = false;
  m_tempState = TempPlayState::Error;
  m_eofFreezeCount = 0;
  m_eofLastPos = -1.0;
  wxString errMsg = m_errorMessage.empty()
      ? (m_currentName.empty()
             ? wxString(_U("Failed to load stream"))
             : wxString::Format(_U("Failed to load «%s»"),
                                wxString::FromUTF8(m_currentName)))
      : wxString::Format(_U("Failed to load «%s»: %s"),
                         wxString::FromUTF8(m_currentName), m_errorMessage);
  m_errorMessage.clear();
```

И **три строки** `m_errorMessage.clear();` рядом с другими сбросами — в `PlayChannel`
(9.1), `StartTempPlayAsync` (9.2), `Stop` (9.3) — см. обновлённые сниппеты ниже.

---

## 9. `VP_actions.cpp` (закрывает пробел)

### 9.1 `PlayChannel` — сброс retryAttempt (P4) и установка политики

**БЫЛО** (конец SetCurrentMediaKey-блока в `PlayChannel`):
```cpp
  } else {
    SetCurrentMediaKey("");
  }
  std::string url = ch.getUrl();
```

**СТАЛО** (**У5**: сверить имя `m_currentMediaKey`; **У3**: сверить геттер конфига):
```cpp
  } else {
    SetCurrentMediaKey("");
  }

  // P4: сброс retry-статуса новой сессии (Q1: и старой причины ошибки)
  m_retryAttempt = 0;
  m_retryMax = 0;
  m_errorMessage.clear();

  // Q4: isLive вычисляется ПОСЛЕ SetCurrentMediaKey-блока — не менять
  // порядок. Хрупкость осознана; этап 5 может заменить на явный признак
  // (например, mediaType канала), не полагаясь на m_currentMediaKey.
  // GAP-fix: политика retry для live/VOD (дефолты через getInt; ключи
  // допишет этап 2, до тех пор getInt возвращает default)
  {
    const bool isLive = m_currentMediaKey.empty();
    ConfigManager *cfg = GetConfig();
    const int liveTo  = cfg ? cfg->getInt("net_timeout_live_sec", 8)  : 8;
    const int vodTo   = cfg ? cfg->getInt("net_timeout_vod_sec", 15) : 15;
    const int liveRet = cfg ? cfg->getInt("retry_max_live", 4) : 4;
    const int vodRet  = cfg ? cfg->getInt("retry_max_vod", 2) : 2;
    const int eofSlack = cfg ? cfg->getInt("playback_eof_slack_sec", 5) : 5;
    m_playerController->SetNetworkTimeout(isLive ? liveTo : vodTo);
    m_playerController->SetRetryPolicy(
        isLive ? RetryPolicy{liveRet, true, 500, 8000, 10,
                             liveTo * 1000 + 2000, eofSlack}
               : RetryPolicy{vodRet, false, 500, 8000, 10,
                             vodTo * 1000 + 5000, eofSlack});
  }

  std::string url = ch.getUrl();
```

### 9.2 `StartTempPlayAsync` — сброс retryAttempt + политика (VOD для remote, off для локальных)

**БЫЛО** (внутри `StartTempPlayAsync`):
```cpp
    const bool remote = isUrl || IsRemotePath(path);
    if (remote)
      m_currentPlaybackPath.clear();
    else
      m_currentPlaybackPath = ResumeKey(path);
```

**СТАЛО** — добавить после этого блока (**У3**: сверить геттер конфига):
```cpp
    const bool remote = isUrl || IsRemotePath(path);
    if (remote)
      m_currentPlaybackPath.clear();
    else
      m_currentPlaybackPath = ResumeKey(path);

    // P4 + GAP-fix + Q1: сброс retry-статуса и причины, политика
    // (VOD для remote, off для локальных)
    m_retryAttempt = 0;
    m_retryMax = 0;
    m_errorMessage.clear();
    {
      ConfigManager *cfg = GetConfig();
      const int vodTo = cfg ? cfg->getInt("net_timeout_vod_sec", 15) : 15;
      const int eofSlack = cfg ? cfg->getInt("playback_eof_slack_sec", 5) : 5;
      // SetNetworkTimeout(0) для локальных: BuildLoadfileOpts пропускает
      // network-timeout при <= 0. RetryPolicy{} для локальных: maxRetries=0
      // (retry off), watchdogMs=20000/eofSlackSec=5 — безвредно, явные значения
      // политика получает в этапе 2.
      m_playerController->SetNetworkTimeout(remote ? vodTo : 0);
      m_playerController->SetRetryPolicy(
          remote ? RetryPolicy{2, false, 500, 8000, 10,
                               vodTo * 1000 + 5000, eofSlack}
                 : RetryPolicy{});
    }
```

*(Прокси `PlayerController` копит значения и реаплаит в `SetBackend` — вызов безопасен и до
ленивого создания backend, EnsurePlayerBackend можно не трогать.)*

### 9.3 `Stop` — сброс retryAttempt

**БЫЛО** (в `VideoPanel::Stop`):
```cpp
  m_isLoading = false;
  m_loadAttempts = 0;

  m_pendingTempPlay = false;
```

**СТАЛО** (Q2: `m_loadAttempts = 0;` ОСТАВЛЕН — удаление во всех трёх местах,
как требует doc 12, 7.4, отдельный пункт этапа 5; в этапе 1 не создаём
полу-рефакторинг «в 2 из 3 мест»):
```cpp
  m_isLoading = false;
  m_loadAttempts = 0;   // Q2: не трогаем в этапе 1 (см. примечание)
  m_retryAttempt = 0;
  m_retryMax = 0;
  m_errorMessage.clear();  // Q1

  m_pendingTempPlay = false;
```

---

## Порядок применения

1. `IPlayerBackend.h` → компилируется (структуры/enum добавлены, no-op методы).
2. `MpvBackend.h` + `MpvBackend.cpp` (шаги 3.1–3.9) → компилируется. Тесты ещё не проходят (нет политики).
3. `PlayerController.h/.cpp` (4–5) → компилируется.
4. `VideoPanel.h/.cpp` (6–7) → компилируется.
5. `VP_events.cpp` (8) → компилируется.
6. `VP_actions.cpp` (9) → **после этого тесты 1–20 проходят**.

---

## Синхронизация документа этапа 1

Патч-лист выше — самодостаточный источник для кода. Дополнительно в документ этапа 1
(`12_step1_retry_core.md`) внести:

- раздел 5 (Файлы): строка `VP_actions.cpp` — «PlayChannel/StartTempPlayAsync/Stop: P4-сбросы +
  установка RetryPolicy и network-timeout (GAP-fix)»;
- раздел 6 (шаг 12): пункт «в `VP_actions.cpp` установить политику и таймаут через прокси
  `PlayerController` (9.1–9.2)»;
- раздел 2 (вердикты): строка про **У1** — таймерам даны явные id (wxID_ANY у обоих таймеров
  сводил бы оба Bind к одному матчу, retry стрелял бы по тику health-таймера);
- раздел 2 (вердикты): примечание **У3** — сверить имена `GetTimePos`/`GetDuration`/`GetConfig`
  по фактическому коду перед компиляцией;
- раздел 7 (сниппеты): добавить ссылку «полная правка OnPlayerState::Error — в патч-листе,
  секция 8.7 (Q1)»: errMsg c `m_errorMessage` + `m_errorMessage.clear()`;
- раздел 6 (шаг 12): пункт «сброс `m_errorMessage` в PlayChannel/StartTempPlayAsync/Stop (Q1)»;
- раздел 2 (вердикты): строка про раунд Q — Q1–Q4 приняты, `m_loadAttempts` не трогается
  до этапа 5 (Q2).

---

## Резюме пробела

Этап 1 в документе **не упоминает** установку политики в `VP_actions` — только сброс `m_retryAttempt`
(P4). Но тесты 1–5 требуют, чтобы `RetryPolicy` был выставлен live=4/VOD=2. Правки 9.1–9.2 закрывают
пробел; они отражены в разделе 5 (Файлы, строка VP_actions) и разделе 6 (шаг 12) документа этапа 1.

---

## Контроль применения

Подстроки, которые должны найтись после внесения всех правок:

- `wxID_HIGHEST + 1001` (У1, конструктор MpvBackend);
- `if (!end)` внутри `case MPV_EVENT_END_FILE` (У4);
- `GAP-fix: политика retry для live/VOD` (9.1);
- `m_retryAttempt = 0;` — минимум в трёх местах (`PlayChannel`, `StartTempPlayAsync`, `Stop`);
- `EmitProgress();` перед хвостом `if (m_isRecording) StopRecording();` (Z1);
- `if (r >= 0) {` вокруг армы watchdog в `Loadfile` (Z2);
- `### 8.7` и `m_errorMessage.clear()` — минимум в четырёх местах
  (8.7, 9.1, 9.2, 9.3) (Q1);
- `m_loadAttempts = 0;` в сниппете 9.3 (Q2, оставлен);
- `LOG_WARN("OnPlaybackError:` в 8.1 (Q3);
- `Q4: isLive вычисляется ПОСЛЕ` в 9.1 (Q4).
