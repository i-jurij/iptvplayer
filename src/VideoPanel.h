#pragma once

#include "Application.h"
#include "Channel.h"
#include "MpvBackend.h"
#include "MpvGLCanvas.h"
#include "PlayerController.h"
#include "VP_progressSlider.h"

#include <wx/event.h>
#include <wx/listctrl.h>
#include <wx/splitter.h>
#include <wx/statline.h>
#include <wx/tglbtn.h>
#include <wx/timer.h>
#include <wx/wx.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

struct ProgressInfo;

class FocusManager {
public:
  FocusManager(wxWindow *videoArea, wxWindow *ownerPanel)
      : m_videoArea(videoArea), m_ownerPanel(ownerPanel) {}

  void EnsureFocus() {
    if (!m_videoArea || !m_ownerPanel)
      return;

    // Панель должна быть видима
    if (!m_ownerPanel->IsShownOnScreen())
      return;

    // Окно должно быть активным (только wxTopLevelWindow имеет IsActive)
    wxWindow *tlw = wxGetTopLevelParent(m_ownerPanel);
    wxTopLevelWindow *top = wxDynamicCast(tlw, wxTopLevelWindow);
    if (top && !top->IsActive())
      return;

    // Если фокус уже на видео — ничего не делаем
    if (m_videoArea->HasFocus())
      return;

    // Вернуть фокус
    m_videoArea->SetFocus();
  }

private:
  wxWindow *m_videoArea = nullptr;
  wxWindow *m_ownerPanel = nullptr;
};

class ConfigManager;

wxDECLARE_EVENT(wxEVT_PLAYER_STATE, wxCommandEvent);
wxDECLARE_EVENT(wxEVT_PLAYER_INFO, wxCommandEvent);

class VideoPanel : public wxPanel {
public:
  VideoPanel(wxWindow *parent);
  ~VideoPanel();

  wxWindow *GetVideoArea() const { return m_videoArea; }

  std::unique_ptr<PlayerController> m_playerController;

  int GetLastVolume() const { return m_lastVolume; };

  void PlayChannel(const Channel &ch, const std::string &userAgent = "",
                   double startPosition = 0.0,
                   const std::string &mediaKey = "");

  // mediaKey = "vod:<id>" / "episode:<id>". Пусто — не шлём
  // callback (Live, файлы, temp playlist).
  void SetCurrentMediaKey(const std::string &key);

  // flush = true при pause/stop/error/eof; false при обычном progress
  // (≈ каждые 100 мс). MainFrame throttle'ит запись в БД.
  using MediaPosCallback = std::function<void(
      const std::string &mediaKey, double pos, double dur, bool flush)>;
  void SetMediaPosCallback(MediaPosCallback cb) {
    m_mediaPosCallback = std::move(cb);
  }

  // Drag & drop
  bool AcceptsFocus() const override { return true; }

  void HandleDroppedFiles(const wxArrayString &files, int recursionDepth = 0);

  std::function<void(const wxString &)> m_onPlayerState;
  std::function<void(const wxString &)> m_onStreamInfo;
  std::function<void(const ProgressInfo &)> m_onProgress;

  void SetRecentFiles(const std::vector<wxString> &files);
  std::vector<wxString> GetRecentFiles() const;
  void AddToRecent(const wxString &path);
  std::vector<wxString> m_recentFiles;

  void SetUIElementsToHide(wxPanel *headerPanel, wxGauge *gaugeTop);

  std::function<void(int)> m_onRequestTabSwitch;

  void SetStreamInfoCallback(std::function<void(const wxString &)> cb) {
    m_onStreamInfo = std::move(cb);
  }

  void SetProgressCallback(std::function<void(const ProgressInfo &)> cb) {
    m_onProgress = std::move(cb);
  }

  // Обработчик прогресса из PlayerController
  void OnProgressInfo(const ProgressInfo &info);

  // API для уведомления о видимости вкладки
  void SetTabActive(bool active);

  // Сохранить позицию текущего локального файла и очистить маркер.
  // clearIfNearEnd: у конца файла запись удаляется, а не сохраняется.
  // Вызывается из Stop/переключения/EOF/деструктора и MainFrame::OnCloseWindow.
  void FlushResumePosition(bool clearIfNearEnd = true);

  void StartTempPlayAsync(const wxString &path, int sel = -1,
                          bool isUrl = false, const char *source = "manual",
                          bool clearPlayNextInProgressOnFinish = false);

  bool IsFullscreen() const { return m_isFullscreen; }
  void SetControlsVisible(bool show, bool startTimer = true);
  bool IsControlsVisible() const { return m_controlsVisible; }

  void ToggleFullscreen();

  wxButton *GetRecordButton() const { return m_btnRecord; }
  wxString GetRecordDirectory() const { return m_recordDirectory; }
  void SetRecordDirectory(const wxString &dir) { m_recordDirectory = dir; }
  bool IsRecording() const { return m_isRecording; }

  // --- Restore last playback ---
  // IsIdle(): «за сессию ещё не было ни одного запуска» (restore-at-startup).
  // НЕ использовать как «сейчас не играет».
  bool IsIdle() const { return m_tempState == TempPlayState::Idle; }
  // Активный playback: загрузка/старт/воспроизведение/пауза. Guard для
  // UI-синхронизации во время просмотра. Stop/Error навсегда оставляют
  // Stopped/Error — возврата в Idle нет, поэтому IsIdle() после первого
  // просмотра всегда false.
  bool IsPlaybackActive() const {
    switch (m_tempState) {
    case TempPlayState::Requesting:
    case TempPlayState::Loading:
    case TempPlayState::FileLoaded:
    case TempPlayState::Starting:
    case TempPlayState::Playing:
    case TempPlayState::Paused:
      return true;
    case TempPlayState::Idle:
    case TempPlayState::Stopped:
    case TempPlayState::Error:
      return false;
    }
    return false;
  }
  bool IsBackendReady() const {
    return m_playerController && m_playerController->GetBackend() != nullptr;
  }
  // Пауза на первом FileLoaded (режим auto_pause). Pause() здесь не годится:
  // PlayerController::Pause() имеет debounce 200 мс, а PlayChannel только что
  // вызвал Play() — пауза была бы отброшена.
  void RequestPauseOnStart() { m_pauseOnNextPlaying = true; }
  // Играть сохранённый локальный путь. Если он есть в temp-плейлисте —
  // запускаем с его индексом, иначе автопереход пойдёт с начала списка.
  void RestoreLocalFile(const wxString &path);

  // --- Рантайм-настройки mpv (для меню) ---
  void SetMpvPropertyAndPersist(const char *name, const std::string &value);
  void ResetMpvPropertyToDefault(const char *name);
   void SetNetworkCacheMB(int mb);
   void ResetNetworkCacheToDefault();

private:
  StreamInfo m_lastStreamInfoData;
  wxString DetermineRecordExtension(const StreamInfo &info) const;
  wxString m_lastStreamInfo;

  // --- Запись ---
  wxButton *m_btnRecord = nullptr;
  bool m_isRecording = false;
  wxString m_recordDirectory;
  wxString m_recordMethod = "stream-record";
  wxTimer m_recordStatusTimer;
  wxLongLong m_recordStartTime;

  void OnRecord(wxCommandEvent &evt);
  void UpdateRecordButtonState();
  wxString GenerateRecordFilename() const;
  void OnRecordStateChanged(bool isRecording, const std::string &filename,
                            const std::string &error);
  void OnRecordStatusTimer(wxTimerEvent &evt);
  bool InitializeRecordDirectory();

  // Читает mpv - *ключи из ConfigManager в MpvInitOptions.
   MpvInitOptions LoadMpvOptionsFromConfig() const;
   RetryPolicy BuildLocalRetryPolicy() const;

  // Возвращает ConfigManager через Application (или nullptr).
  ConfigManager *GetConfig() const;
  
  void EnsurePlayerBackend();

  int m_autoHideDelayMs = 3000;
  
  int m_eofFreezeCount = 0;
  double m_eofLastPos = -1.0;

  bool m_isLoading = false;
  bool m_bufferingStatusShown = false;
  int m_loadAttempts = 0;
  wxString m_errorMessage;
  int m_retryAttempt = 0;
  int m_retryMax = 0;
  void SetErrorStatus(const wxString &errorMsg);

  wxTimer m_forceBlackTimer;
  bool m_forceBlackActive = false;
  void OnForceBlackTimer(wxTimerEvent &);

  struct TempPlayRequest {
    uint64_t id;
    int index;
    wxString path;
    bool isUrl;
  };

  enum class TempPlayState {
    Idle,
    Requesting,
    Loading,
    FileLoaded,
    Starting,
    Playing,
    Paused,
    Stopped,
    Error
  };

  enum class UiState { Idle, Loading, Playing, Paused };

  TempPlayState m_tempState = TempPlayState::Idle;
  bool IsUiLoading() const;
  bool IsUiPlaying() const;

  TempPlayRequest m_currentTempRequest;
  uint64_t m_currentRequestId = 0;

  bool m_wasPlayingBeforeStop = false;
  // Был ли file-loaded для текущего запуска. Защищает от преждевременного
  // Playing (pause=false до загрузки файла), который иначе помечает
  // воспроизведение как состоявшееся и блокирует возврат при ошибке старта.
  bool m_fileLoadedThisPlay = false;
  std::chrono::steady_clock::time_point m_lastFileLoadedTime =
      std::chrono::steady_clock::time_point::min();
  const int kStoppedDebounceMs = 500;

  // ---- Resume position (только локальные файлы) ----
  static constexpr double kResumeMinPosSec = 5.0;    // короче — не сохраняем
  static constexpr double kResumeEndMarginSec = 5.0; // у конца — очищаем
  static constexpr long kResumeSaveIntervalMs = 15000;

  // Нормализованный путь текущего локального воспроизведения. Для URL и
  // IPTV-каналов пуст — их позиции не сохраняются и не восстанавливаются.
  wxString m_currentPlaybackPath;
  // Восстановленная позиция текущего запуска: одноразовая сверка с реальной
  // длительностью (файл мог быть укорочен или заменён).
  double m_resumeAppliedPos = 0.0;
  // Троттлинг периодического сохранения (UTC мс).
  wxLongLong m_lastResumeSaveMs = 0;

  void SaveResumePosition(const wxString &path, double pos);
  double GetResumePosition(const wxString &path);
  void ClearResumePosition(const wxString &path);

  bool m_statusLockedUntilPlaying = false;

  wxPanel *m_loadingOverlay = nullptr;
  wxStaticText *m_loadingLabel = nullptr;

  bool m_autoPausedByTabSwitch = false;
  bool m_wasPlayingBeforeTabSwitch = false;
  bool m_tabIsActive = true;

  // Метод для централизованного обновления кнопок
  void UpdateUiButtons();

  wxSplitterWindow *m_splitter = nullptr;
  wxPanel *m_videoPanel = nullptr;

  wxStaticText *m_timeCurrentLabel = nullptr;   // "1:23:45"
  wxStaticText *m_timeDurationLabel = nullptr;  // "/ 2:30:00"
  wxStaticText *m_timeRemainingLabel = nullptr; // "-1:06:15"
  wxStaticText *m_statusLabel = nullptr;        // "Buffering...", etc.
  bool m_isDraggingProgress = false;

  static wxString FormatTime(double seconds);
  void UpdateProgressDisplay(const ProgressInfo &info);

  std::string m_currentName;
  std::string m_currentMediaKey;
  MediaPosCallback m_mediaPosCallback;

public:
  // вызывается при PlayerState::Stopped, если не ручной Stop()
  // и не temp playlist. Используется для авто-перехода к следующему эпизоду.
  std::function<void()> m_onPlaybackEnded;

  // wxWindow* на панель-источник (m_channelsPage / m_favoritesPanel / nullptr)
  wxWindow *m_playbackSource = nullptr;

private:
  bool m_stoppedByUser = false;
  bool m_pauseOnNextPlaying = false;

  FocusManager *m_focusManager = nullptr;

  void OnFrameKey(wxKeyEvent &evt);

  bool m_isAttached = false;

  void OnWindowCreated(wxShowEvent &event);
  // Типы
  bool IsVideoFile(const wxString &path);
  bool IsPlaylist(const wxString &path);
  bool IsDvdFolder(const wxString &path);

  // Временный плейлист
  struct TempEntry { wxString path; wxString name; };
  std::vector<TempEntry> m_tempPlaylist;
  void AddToTempPlaylist(const wxArrayString &files,
                         const wxArrayString &names = {});
  void RefreshTempPlaylistWithoutSorting();
  void ShowTempPlaylist();

  // UI
  wxPanel *m_headerPanel = nullptr;
  wxGauge *m_gaugeTop = nullptr;
  wxWindow *m_videoArea;
  wxPanel *m_controlsPanel = nullptr;
  wxTimer m_eofTimer;
  ProgressInfo m_lastProgress;
  wxPanel *m_progressPanel = nullptr;

  wxTimer m_hideCursorTimer;
  bool m_cursorVisible = true;

  wxButton *m_btnOpen = nullptr;
  wxButton *m_btnPlay = nullptr;
  wxButton *m_btnPause = nullptr;
  wxButton *m_btnStop = nullptr;
  wxToggleButton *m_btnMute = nullptr;
  wxSlider *m_volumeSlider = nullptr;
  wxButton *m_btnFullscreen = nullptr;

  // Боковая панель временного плейлиста
  wxPanel *m_tempPlaylistPanel = nullptr;
  wxListCtrl *m_tempPlaylistList = nullptr;

  // Меню для кнопки Open
  wxMenu *m_openMenu = nullptr;

  bool m_isFullscreen = false;
  int m_lastVolume = 100;
  bool m_controlsVisible = true;
  bool m_isTempPlaylistPlaying = false;
  int m_tempCurrentIndex = -1;
  wxString m_lastPlayedFile;

  wxTimer m_clickTimer;
  bool m_waitingSingleClick = false;
  void OnClickTimer(wxTimerEvent &);

  // -------------------------
  // Events (VP_events.cpp)
  // -------------------------
  void OnOpen(wxCommandEvent &);
  void OnPlay(wxCommandEvent &);
  void OnPause(wxCommandEvent &);
  void OnStop(wxCommandEvent &);
  void OnMute(wxCommandEvent &);
  void OnVolume(wxCommandEvent &);
  void OnFullscreen(wxCommandEvent &);
  void OnKey(wxKeyEvent &);
  void OnHideTimer(wxTimerEvent &);
  void OnTempPlaylistContextMenu(wxContextMenuEvent &evt);
  void OnTempPlaylistKeyDown(wxKeyEvent &evt);
  void OnTempPlaylistRemove();
  void OnTempPlaylistOpenFolder(wxCommandEvent &evt);
  void OnVideoAreaResize(wxSizeEvent &event);
  void OnPlayerState(wxCommandEvent &evt);
  void OnPlaybackError(int code, const std::string &message,
                       PlaybackErrorSeverity severity,
                       int attempt, int maxAttempts);
  void OnEofTimer(wxTimerEvent &evt);
  void OnHideCursorTimer(wxTimerEvent &);

  // -------------------------
  // Actions (VP_actions.cpp)
  // -------------------------
  void OpenFile();
  void OpenCatalog();
  void OpenUrl();
  void LoadAndPlayPlaylist(const wxString &path);
  // Одиночное открытие = temp-плейлист из одного элемента (как в mpv:
  // внеочередного воспроизведения нет). Панель при size == 1 не показывается.
  void PlaySingleAsTempList(const wxString &path, bool isUrl,
                            const char *source);
  // Ядро: запускает уже распарсенный плейлист. Общий путь для
  // LoadAndPlayPlaylist и OpenFile — без двойного парсинга.
  void PlayLoadedPlaylist(const wxArrayString &list,
                          const wxArrayString &names);

  void Play();
  void Pause();
  void Stop();
  void ToggleMute();
  void SetVolume(int vol);
  void ClearTempPlaylist();
  void OpenRecent(size_t index);

  void LoadTempPlaylistFromConfig();
  void SaveTempPlaylistToConfig();
  bool LoadPlaylistFile(const wxString &path, wxArrayString &out,
                        wxArrayString *outNames = nullptr,
                        bool *outEmpty = nullptr);

  void PlayNextTempItem();
  void OnTempPlaylistListActivate(wxListEvent &evt);
  void TempPlaylistPlay();
  void TempPlaylistMoveUp();
  void TempPlaylistMoveDown();
  void TempPlaylistRename();
  // Собирает видеофайлы из путей, группируя по каталогам и сортируя внутри
  void CollectVideoFiles(const wxArrayString &paths, wxArrayString &outFiles,
                         int depth);
  // функция для сравнения имён с учётом числовых суффиксов
  static bool CompareNamesWithNumbers(const wxString &a, const wxString &b);
  // функция для извлечения номера из имени (используется в сравнении)
  static bool ExtractNumberFromName(const wxString &name, int &outNumber);

  wxPanel *m_tempPlaylistButtonsPanel = nullptr;

  wxBitmapButton *m_btnPrev = nullptr;
  wxBitmapButton *m_btnNext = nullptr;
  wxBitmapButton *m_btnShuffle = nullptr;
  wxBitmapButton *m_btnRemove = nullptr;
  wxBitmapButton *m_btnClear = nullptr;

  bool m_shuffleActive = false;
  std::vector<TempEntry> m_tempPlaylistOriginalOrder;
  void ToggleShuffleTempPlaylist(bool enable);
  void PlayPrevTempItem();

  // pending play (если запускаем из temp playlist — помечаем, ждём Playing)
  bool m_pendingTempPlay = false;
  int m_pendingTempIndex = -1;

  wxLongLong m_lastSeekTime = 0;
  // константа: как долго блокируем таймер после seek (мс)
  static constexpr long kSeekBlockMs = 400;
  int m_lastSeekSliderValue = 0; // позиция слайдера при последнем seek

  ProgressSlider *m_progress = nullptr;
  int m_pendingSeekPercent = -1;
  wxLongLong m_seekRequestTime = 0;
  static constexpr long kSeekConfirmTimeoutMs = 1200;
  bool m_isLiveStream = false;
};
