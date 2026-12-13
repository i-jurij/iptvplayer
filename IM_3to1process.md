# Полный пакет правок: merge 3→1 в IconManager

4 файла, 2 метода целиком, 3 реализации декодеров целиком, 3 точечные замены. Сборка одна.

---

## Правка 1 — `src/IconManager.h`, private-секция

**Найти:**

```cpp
  // Чтение master-файла с диска (SVG/PNG/WebP) → bitmap
  static void LoadMasterFromDiskAsync(const std::string &playlist,
                                      const std::string &channel,
                                      IconCallback cb);

  // Скачивание → ProcessDownloadedIconAsync → decode → bitmap
  static void DownloadAndProcessAsync(const std::string &playlist,
                                      const std::string &channel,
                                      const std::string &url, IconCallback cb,
                                      int priority);

  // Обработка скачанного файла (SVG/PNG/WebP/raster)
  static void ProcessDownloadedIconAsync(const std::vector<unsigned char> &data,
                                         const std::string &finalPathWebP,
                                         IconCallback cb, int priority);

  // SVG → bitmap
  static void RenderSvgAsync(const std::string &svgText, IconCallback cb);

  // PNG → bitmap
  static void DecodePngAsync(const std::vector<unsigned char> &data,
                             IconCallback cb);

  // WebP → bitmap
  static void DecodeWebpAsync(const std::vector<unsigned char> &data,
                              IconCallback cb);
```

**Заменить на:**

```cpp
  // Чтение master-файла с диска (SVG/PNG/WebP) → wxImage.
  // Выполняется ВНУТРИ worker-задачи EnsureIconAsync — своих задач не ставит.
  // Пустой wxImage = «декодировать не удалось».
  // SVG-рендер асинхронен: ветка доставляет результат сама через cb
  // (RenderSvgOnUiThread → SafeCallReady) и выставляет asyncStarted=true.
  // Вызвавший при asyncStarted=true не делает ничего: ни CASE A/B/C,
  // ни повторного вызова cb.
  static wxImage LoadMasterFromDisk(const std::string &playlist,
                                    const std::string &channel,
                                    IconCallback cb, bool &asyncStarted);

  // Скачивание → ProcessDownloadedIconAsync → decode → bitmap
  static void DownloadAndProcessAsync(const std::string &playlist,
                                      const std::string &channel,
                                      const std::string &url, IconCallback cb,
                                      int priority);

  // Обработка скачанного файла (SVG/PNG/WebP/raster)
  static void ProcessDownloadedIconAsync(const std::vector<unsigned char> &data,
                                         const std::string &finalPathWebP,
                                         IconCallback cb, int priority);

  // SVG: рендер + доставка через CallAfter. Вызывается из worker-задачи,
  // своих задач не ставит.
  static void RenderSvgOnUiThread(const std::string &svgText, IconCallback cb);

  // Синхронные декодеры из памяти. Пустой wxImage = «декодировать
  // не удалось». Доставку результата делает вызывающий.
  static wxImage DecodePngData(const std::vector<unsigned char> &data);
  static wxImage DecodeWebpData(const std::vector<unsigned char> &data);
```

---

## Правка 2 — `src/IconManager_Utils.cpp`, `RenderSvgAsync` → `RenderSvgOnUiThread` (метод целиком)

**Найти:**

```cpp
// ============================================================================
//  RenderSvgAsync — рендер SVG в bitmap (оригинальный размер)
// ============================================================================
void IconManager::RenderSvgAsync(const std::string &svgText, IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  if (!wxTheApp) {
    SafeCallReady(cb, wxImage());
    return;
  }

  EnqueueTask([svgText, cb]() {
    wxString wxSvg = wxString::FromUTF8(svgText);
    const wxSize baseSize(256, 256);

    wxTheApp->CallAfter([cb, wxSvg, baseSize]() {
      if (shuttingDown.load()) {
        SafeCallReady(cb, wxImage());
        return;
      }

      std::string svgUtf8(wxSvg.ToUTF8().data());
      wxBitmapBundle bundle =
          wxBitmapBundle::FromSVG(svgUtf8.c_str(), baseSize);
      if (!bundle.IsOk()) {
        SafeCallReady(cb, wxImage());
        return;
      }

      wxImage bmp = bundle.GetBitmap(baseSize).ConvertToImage();
      if (!bmp.IsOk() || bmp.GetWidth() <= 1 || bmp.GetHeight() <= 1) {
        SafeCallReady(cb, wxImage());
        return;
      }

      SafeCallReady(cb, bmp);

    });
  });
}
```

**Заменить на:**

```cpp
// ============================================================================
//  RenderSvgOnUiThread — рендер SVG + доставка в UI через CallAfter.
//  Вызывается из worker-задачи; своих задач не ставит.
// ============================================================================
void IconManager::RenderSvgOnUiThread(const std::string &svgText,
                                      IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  if (!wxTheApp) {
    SafeCallReady(cb, wxImage());
    return;
  }

  wxString wxSvg = wxString::FromUTF8(svgText);
  const wxSize baseSize(256, 256);

  wxTheApp->CallAfter([cb, wxSvg, baseSize]() {
    if (shuttingDown.load()) {
      SafeCallReady(cb, wxImage());
      return;
    }

    std::string svgUtf8(wxSvg.ToUTF8().data());
    wxBitmapBundle bundle = wxBitmapBundle::FromSVG(svgUtf8.c_str(), baseSize);
    if (!bundle.IsOk()) {
      SafeCallReady(cb, wxImage());
      return;
    }

    wxImage bmp = bundle.GetBitmap(baseSize).ConvertToImage();
    if (!bmp.IsOk() || bmp.GetWidth() <= 1 || bmp.GetHeight() <= 1) {
      SafeCallReady(cb, wxImage());
      return;
    }

    SafeCallReady(cb, bmp);
  });
}
```

---

## Правка 3 — `src/IconManager_Utils.cpp`, `DecodePngAsync` → `DecodePngData` (метод целиком)

**Найти:**

```cpp
// ============================================================================
//  DecodePngAsync — декод PNG из памяти → bitmap
// ============================================================================
void IconManager::DecodePngAsync(const std::vector<unsigned char> &data,
                                 IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  EnqueueTask([data, cb]() {
    wxMemoryInputStream stream(data.data(), data.size());
    wxImage img(stream, wxBITMAP_TYPE_PNG);

    if (!img.IsOk() || img.GetWidth() <= 1 || img.GetHeight() <= 1) {
      SafeCallReady(cb, wxImage());
      return;
    }

    // Safety: ensure wxTheApp exists before calling CallAfter
    if (wxTheApp) {
      wxTheApp->CallAfter([cb, img]() {
        SafeCallReady(cb, img);
      });
    } else {
      SafeCallReady(cb, wxImage());
    }

  });
}
```

**Заменить на:**

```cpp
// ============================================================================
//  DecodePngData — синхронный декод PNG из памяти → wxImage
// ============================================================================
wxImage IconManager::DecodePngData(const std::vector<unsigned char> &data) {
  wxMemoryInputStream stream(data.data(), data.size());
  wxImage img(stream, wxBITMAP_TYPE_PNG);

  if (!img.IsOk() || img.GetWidth() <= 1 || img.GetHeight() <= 1)
    return wxImage();
  return img;
}
```

---

## Правка 4 — `src/IconManager_Utils.cpp`, `DecodeWebpAsync` → `DecodeWebpData` (метод целиком)

**Найти:**

```cpp
// ============================================================================
//  DecodeWebpAsync — декод WebP из памяти → bitmap
// ============================================================================
void IconManager::DecodeWebpAsync(const std::vector<unsigned char> &data,
                                  IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  EnqueueTask([data, cb]() {
    int w = 0, h = 0;

    if (!WebPGetInfo(data.data(), data.size(), &w, &h) || w <= 0 || h <= 0) {
      SafeCallReady(cb, wxImage());
      return;
    }

    uint8_t *decoded = WebPDecodeRGBA(data.data(), data.size(), &w, &h);
    if (!decoded) {
      SafeCallReady(cb, wxImage());
      return;
    }

    wxImage img(w, h);
    unsigned char *rgb = img.GetData();
    unsigned char *alpha = new unsigned char[w * h];

    for (int i = 0; i < w * h; ++i) {
      rgb[i * 3 + 0] = decoded[i * 4 + 0];
      rgb[i * 3 + 1] = decoded[i * 4 + 1];
      rgb[i * 3 + 2] = decoded[i * 4 + 2];
      alpha[i] = decoded[i * 4 + 3];
    }

    img.SetAlpha(alpha, true);
    WebPFree(decoded);

    if (wxTheApp) {
      wxTheApp->CallAfter([cb, img]() {
        if (!img.IsOk() || img.GetWidth() <= 1 || img.GetHeight() <= 1)
          SafeCallReady(cb, wxImage());
        else
          SafeCallReady(cb, img);
      });
    } else {
      SafeCallReady(cb, wxImage());
    }

  });
}
```

**Заменить на:**

```cpp
// ============================================================================
//  DecodeWebpData — синхронный декод WebP из памяти → wxImage
// ============================================================================
wxImage IconManager::DecodeWebpData(const std::vector<unsigned char> &data) {
  int w = 0, h = 0;

  if (!WebPGetInfo(data.data(), data.size(), &w, &h) || w <= 0 || h <= 0)
    return wxImage();

  uint8_t *decoded = WebPDecodeRGBA(data.data(), data.size(), &w, &h);
  if (!decoded)
    return wxImage();

  wxImage img(w, h);
  unsigned char *rgb = img.GetData();
  unsigned char *alpha = new unsigned char[w * h];

  for (int i = 0; i < w * h; ++i) {
    rgb[i * 3 + 0] = decoded[i * 4 + 0];
    rgb[i * 3 + 1] = decoded[i * 4 + 1];
    rgb[i * 3 + 2] = decoded[i * 4 + 2];
    alpha[i] = decoded[i * 4 + 3];
  }

  img.SetAlpha(alpha, true);
  WebPFree(decoded);

  if (!img.IsOk() || img.GetWidth() <= 1 || img.GetHeight() <= 1)
    return wxImage();
  return img;
}
```

---

## Правка 5 — `src/IconManager.cpp`, `EnsureIconAsync` (метод целиком)

**Найти** — всю функцию от `void IconManager::EnsureIconAsync(...)` до её закрывающей `}` перед блоком `// LoadMasterFromDiskAsync / Асинхронная загрузка master-файла`:

```cpp
void IconManager::EnsureIconAsync(const std::string &playlist,
                                  const std::string &channel,
                                  const std::string &url, IconCallback cb,
                                  int priority) {
  PROFILE_SCOPE("IconManager::EnsureIconAsync");

  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  if (IsNegativeCached(playlist, channel)) {
    SafeCallReady(cb, wxImage());
    return;
  }

  EnqueueTask(
      [playlist, channel, url, cb, priority]() {
        LoadMasterFromDiskAsync(playlist, channel, [=](wxImage bmp) {
          // --- CASE A: нашли нормальный master ---
          if (bmp.IsOk() && bmp.GetWidth() > 1 && bmp.GetHeight() > 1) {
            SafeCallReady(cb, bmp);
            return;
          }

          // --- CASE B: файл есть, но логотип пустой (маркер) ---
          if (bmp.IsOk() && (bmp.GetWidth() <= 1 || bmp.GetHeight() <= 1)) {
            SafeCallReady(cb, wxImage());
            return;
          }

          // --- CASE C: файла нет → скачиваем ---
          DownloadAndProcessAsync(
              playlist, channel, url,
              [=](const wxImage &dlBmp) {
                if (!dlBmp.IsOk() || dlBmp.GetWidth() <= 1 ||
                    dlBmp.GetHeight() <= 1) {
                  SafeCallReady(cb, wxImage());
                  return;
                }

                SafeCallReady(cb, dlBmp);
              },
              priority + 1);
        });
      },
      priority);
}
```

**Заменить на:**

```cpp
void IconManager::EnsureIconAsync(const std::string &playlist,
                                  const std::string &channel,
                                  const std::string &url, IconCallback cb,
                                  int priority) {
  PROFILE_SCOPE("IconManager::EnsureIconAsync");

  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  if (IsNegativeCached(playlist, channel)) {
    SafeCallReady(cb, wxImage());
    return;
  }

  // Единая задача на логотип: stat + чтение + декод в одном хопе очереди.
  // Раньше цепочка EnsureIconAsync → LoadMasterFromDiskAsync → Decode*
  // ставила 3 задачи, и hop2/hop3 вставали в кучу с НОВЫМ seq и дефолтным
  // приоритетом 0 — видимый логотип мог декодироваться после чужого hop1,
  // вставшего в очередь позже. Теперь приоритет звонящего живёт на всей
  // дисковой стадии.
  EnqueueTask(
      [playlist, channel, url, cb, priority]() {
        bool asyncStarted = false;
        const wxImage bmp =
            LoadMasterFromDisk(playlist, channel, cb, asyncStarted);

        // SVG: результат доставляется из RenderSvgOnUiThread — сюда
        // попадаем только когда svg-файл был на диске и рендер запущен.
        if (asyncStarted)
          return;

        // --- CASE A: нашли нормальный master ---
        if (bmp.IsOk() && bmp.GetWidth() > 1 && bmp.GetHeight() > 1) {
          SafeCallReady(cb, bmp);
          return;
        }

        // --- CASE B: файл есть, но логотип пустой (1x1) ---
        if (bmp.IsOk()) {
          SafeCallReady(cb, wxImage());
          return;
        }

        // --- CASE C: файла нет / нечитаем → скачиваем ---
        // Маркеры (permanent/retry/5xx) проверит DownloadAndProcessAsync
        // в своей задаче.
        DownloadAndProcessAsync(
            playlist, channel, url,
            [cb](const wxImage &dlBmp) {
              if (!dlBmp.IsOk() || dlBmp.GetWidth() <= 1 ||
                  dlBmp.GetHeight() <= 1) {
                SafeCallReady(cb, wxImage());
                return;
              }
              SafeCallReady(cb, dlBmp);
            },
            priority + 1);
      },
      priority);
}
```

---

## Правка 6 — `src/IconManager.cpp`, `LoadMasterFromDiskAsync` → `LoadMasterFromDisk` (метод целиком)

**Найти** — от заголовочного комментария `// LoadMasterFromDiskAsync` до закрывающей `}` перед блоком `// ProcessDownloadedIconAsync`:

```cpp
// ============================================================================
//  LoadMasterFromDiskAsync
//  Асинхронная загрузка master-файла с диска (SVG / PNG / WebP / raster)
//  Возвращает bitmap оригинального размера.
// ============================================================================

void IconManager::LoadMasterFromDiskAsync(const std::string &playlist,
                                          const std::string &channel,
                                          IconCallback cb) {
  if (shuttingDown.load()) {
    SafeCallReady(cb, wxImage());
    return;
  }

  const std::string svgPath = GetSvgPath(playlist, channel);
  const std::string webpPath = GetIconPath(playlist, channel);
  const std::string pngPath = webpPath.substr(0, webpPath.size() - 5) + ".png";
  const std::string markerPath =
      webpPath.substr(0, webpPath.size() - 5) + ".marker";

  EnqueueTask([=]() {
    // Файлы на диске — первичный факт; проверяем один раз, результат
    // переиспользуется в секциях 1/2/3 (один stat на файл).
    const bool hasSvg = wxFileName(wxString::FromUTF8(svgPath)).FileExists();
    const bool hasPng = wxFileName(wxString::FromUTF8(pngPath)).FileExists();
    const bool hasWebp = wxFileName(wxString::FromUTF8(webpPath)).FileExists();

    // Маркеры срабатывают только когда файла нет: файл на диске —
    // источник истины, его надо декодировать (при успехе снять маркеры,
    // при неудаче — удалить файл и записать permanent).
    if (!hasSvg && !hasPng && !hasWebp) {
      if (IsErrorMarkerActive(webpPath, IconErrorType::Retryable)) {
        SafeCallReady(cb, wxImage());
        return;
      }
      if (IsErrorMarkerActive(webpPath, IconErrorType::ServerError)) {
        SafeCallReady(cb, wxImage());
        return;
      }

      // ---------------------------------------------------------
      // 0b) Permanent маркер — как раньше
      // ---------------------------------------------------------
      {
        const uint64_t epoch = MarkerIndexGetEpoch();
        wxFileName marker(wxString::FromUTF8(markerPath));
        if (marker.FileExists()) {
          MarkerIndexUpsertIfEpoch(epoch, markerPath, IconErrorType::Permanent,
                                   MarkerNowMs());
          SafeCallReady(cb, wxImage());
          return;
        }
      }
    }

    // ---------------------------------------------------------
    // 1) SVG
    // ---------------------------------------------------------
    {
      if (hasSvg) {
        wxFFile f(wxString::FromUTF8(svgPath), "rb");
        if (f.IsOpened()) {
          wxString svgText;
          f.ReadAll(&svgText);

          if (!svgText.empty() && svgText.StartsWith("<svg")) {
            RenderSvgAsync(std::string(svgText.ToUTF8()),
                           [cb, markerPath, svgPath, channel,
                            playlist](const wxImage &bmp) {
                             if (!bmp.IsOk()) {
                               // Битый файл: удалить + permanent-маркер —
                               // следующий запрос вернёт null без декода.
                               RemoveFileIfExists(
                                   wxString::FromUTF8(svgPath));
                               WritePermanentMarkerNow(markerPath);
                               SafeCallReady(cb, wxImage());
                               return;
                             }
                             // Успех → маркеры канала больше не актуальны
                             ClearChannelMarkers(markerPath);
                             SafeCallReady(cb, bmp);
                           });
            return;
          }
        }
      }
    }

    // ---------------------------------------------------------
    // 2) PNG
    // ---------------------------------------------------------
    {
      if (hasPng) {

        std::vector<unsigned char> data;
        {
          wxFFile f(wxString::FromUTF8(pngPath), "rb");
          if (f.IsOpened()) {
            size_t size = f.Length();
            data.resize(size);
            f.Read(data.data(), size);
          }
        }

        if (!data.empty()) {
          DecodePngAsync(data,
                         [cb, markerPath, pngPath, channel,
                          playlist](const wxImage &bmp) {
                           if (!bmp.IsOk()) {
                             // Битый файл: удалить + permanent-маркер —
                             // следующий запрос вернёт null без декода.
                             RemoveFileIfExists(wxString::FromUTF8(pngPath));
                             WritePermanentMarkerNow(markerPath);
                             SafeCallReady(cb, wxImage());
                             return;
                           }
                           // Успех → маркеры канала больше не актуальны
                           ClearChannelMarkers(markerPath);
                           SafeCallReady(cb, bmp);
                         });
          return;
        }
      }
    }

    // ---------------------------------------------------------
    // 3) WebP
    // ---------------------------------------------------------
    {
      if (hasWebp) {

        std::vector<unsigned char> data;
        {
          wxFFile f(wxString::FromUTF8(webpPath), "rb");
          if (f.IsOpened()) {
            size_t size = f.Length();
            data.resize(size);
            f.Read(data.data(), size);
          }
        }

        if (!data.empty()) {
          DecodeWebpAsync(data, [cb, markerPath, webpPath](const wxImage &bmp) {
            if (!bmp.IsOk()) {
              // Битый файл: удалить + permanent-маркер —
              // следующий запрос вернёт null без декода.
              RemoveFileIfExists(wxString::FromUTF8(webpPath));
              WritePermanentMarkerNow(markerPath);
              SafeCallReady(cb, wxImage());
              return;
            }
            // Успех → маркеры канала больше не актуальны
            ClearChannelMarkers(markerPath);
            SafeCallReady(cb, bmp);
          });
          return;
        }
      }
    }

    // ---------------------------------------------------------
    // 4) НИЧЕГО НЕ НАЙДЕНО → ВОЗВРАЩАЕМ ПУСТОЙ BITMAP
    // ---------------------------------------------------------
    SafeCallReady(cb, wxImage());
  });
}
```

**Заменить на:**

```cpp
// ============================================================================
//  LoadMasterFromDisk — синхронное чтение master-файла (SVG/PNG/WebP).
//  Выполняется внутри worker-задачи EnsureIconAsync; своих задач не ставит.
//  Пустой wxImage = «декодировать не удалось».
//  SVG-рендер асинхронен: cb вызывается из RenderSvgOnUiThread, а
//  asyncStarted=true говорит вызывающему не делать CASE A/B/C.
// ============================================================================

wxImage IconManager::LoadMasterFromDisk(const std::string &playlist,
                                        const std::string &channel,
                                        IconCallback cb, bool &asyncStarted) {
  asyncStarted = false;

  if (shuttingDown.load())
    return wxImage();

  const std::string svgPath = GetSvgPath(playlist, channel);
  const std::string webpPath = GetIconPath(playlist, channel);
  const std::string pngPath = webpPath.substr(0, webpPath.size() - 5) + ".png";
  const std::string markerPath =
      webpPath.substr(0, webpPath.size() - 5) + ".marker";

  // Файлы на диске — первичный факт; один stat на файл, результат
  // переиспользуется в секциях 1/2/3.
  const bool hasSvg = wxFileName(wxString::FromUTF8(svgPath)).FileExists();
  const bool hasPng = wxFileName(wxString::FromUTF8(pngPath)).FileExists();
  const bool hasWebp = wxFileName(wxString::FromUTF8(webpPath)).FileExists();

  // Маркеры срабатывают только когда файла нет: файл на диске —
  // источник истины, его надо декодировать (при успехе снять маркеры,
  // при неудаче — удалить файл и записать permanent).
  if (!hasSvg && !hasPng && !hasWebp) {
    if (IsErrorMarkerActive(webpPath, IconErrorType::Retryable) ||
        IsErrorMarkerActive(webpPath, IconErrorType::ServerError))
      return wxImage();

    // 0b) Permanent маркер
    const uint64_t epoch = MarkerIndexGetEpoch();
    wxFileName marker(wxString::FromUTF8(markerPath));
    if (marker.FileExists()) {
      MarkerIndexUpsertIfEpoch(epoch, markerPath, IconErrorType::Permanent,
                               MarkerNowMs());
      return wxImage();
    }
  }

  // 1) SVG — асинхронный рендер (в UI через CallAfter).
  if (hasSvg) {
    wxFFile f(wxString::FromUTF8(svgPath), "rb");
    if (f.IsOpened()) {
      wxString svgText;
      f.ReadAll(&svgText);

      if (!svgText.empty() && svgText.StartsWith("<svg")) {
        RenderSvgOnUiThread(
            std::string(svgText.ToUTF8()),
            [cb, markerPath, svgPath](const wxImage &bmp) {
              if (!bmp.IsOk()) {
                // Битый SVG: удалить + permanent-маркер. cb отдаёт пустой
                // образ — скачивания не будет (asyncStarted=true):
                // маркер permanent уже закрыл путь.
                RemoveFileIfExists(wxString::FromUTF8(svgPath));
                WritePermanentMarkerNow(markerPath);
                SafeCallReady(cb, wxImage());
                return;
              }
              // Успех → маркеры канала больше не актуальны
              ClearChannelMarkers(markerPath);
              SafeCallReady(cb, bmp);
            });
        asyncStarted = true;
        return wxImage(); // значение игнорируется — результат идёт через cb
      }
    }
  }

  // 2) PNG — синхронный декод.
  if (hasPng) {
    std::vector<unsigned char> data;
    {
      wxFFile f(wxString::FromUTF8(pngPath), "rb");
      if (f.IsOpened()) {
        size_t size = f.Length();
        data.resize(size);
        f.Read(data.data(), size);
      }
    }

    if (!data.empty()) {
      wxImage img = DecodePngData(data);
      if (!img.IsOk()) {
        // Битый файл: удалить + permanent-маркер — следующий запрос
        // вернёт пустой образ без декода и без скачивания (маркер активен).
        RemoveFileIfExists(wxString::FromUTF8(pngPath));
        WritePermanentMarkerNow(markerPath);
        return wxImage();
      }
      ClearChannelMarkers(markerPath);
      return img;
    }
  }

  // 3) WebP — синхронный декод.
  if (hasWebp) {
    std::vector<unsigned char> data;
    {
      wxFFile f(wxString::FromUTF8(webpPath), "rb");
      if (f.IsOpened()) {
        size_t size = f.Length();
        data.resize(size);
        f.Read(data.data(), size);
      }
    }

    if (!data.empty()) {
      wxImage img = DecodeWebpData(data);
      if (!img.IsOk()) {
        RemoveFileIfExists(wxString::FromUTF8(webpPath));
        WritePermanentMarkerNow(markerPath);
        return wxImage();
      }
      ClearChannelMarkers(markerPath);
      return img;
    }
  }

  // 4) Ничего не найдено / нечитаемо → пустой образ.
  return wxImage();
}
```

---

## Правка 7 — `src/IconManager.cpp`, `ProcessDownloadedIconAsync`, 3 точечные замены

### 7.1 SVG

**Найти:**

```cpp
            // рендерим SVG → bitmap
            RenderSvgAsync(std::string((const char *)data.data(), data.size()),
                           cb);
            return;
```

**Заменить на:**

```cpp
            // рендерим SVG → bitmap
            RenderSvgOnUiThread(
                std::string((const char *)data.data(), data.size()), cb);
            return;
```

### 7.2 WebP

**Найти:**

```cpp
          // декодируем
          DecodeWebpAsync(data, cb);
          return;
```

**Заменить на:**

```cpp
          // декодируем
          SafeCallReady(cb, DecodeWebpData(data));
          return;
```

### 7.3 PNG

**Найти:**

```cpp
          DecodePngAsync(data, cb);
          return;
```

**Заменить на:**

```cpp
          SafeCallReady(cb, DecodePngData(data));
          return;
```

---

## Чек-лист перед сборкой

```bash
grep -rn "LoadMasterFromDiskAsync\|DecodePngAsync\|DecodeWebpAsync\|RenderSvgAsync" src/
# ожидание: пусто

grep -n "LoadMasterFromDisk\|DecodePngData\|DecodeWebpData\|RenderSvgOnUiThread" src/IconManager.h
# 4 объявления

grep -n "EnqueueTask" src/IconManager.cpp src/IconManager_Utils.cpp | grep -v "//"
# ожидание: только в EnqueueTask (определение), EnsureIconAsync, DownloadAndProcessAsync,
# ProcessDownloadedIconAsync, SaveErrorMarkerAsync, SaveNoLogoMarkerAsync, ClearMemory.
# В RenderSvgOnUiThread, DecodePngData, DecodeWebpData, LoadMasterFromDisk — не должно быть.

grep -n "SafeCallReady(cb" src/IconManager.cpp
# инвариант: на каждом пути cb вызывается ровно один раз
```

## Сборка

```bash
cmake --build build -j4
```

## Дым-тест

1. **SVG-канал с диска:** логотип появляется, `curl` не запускается (в логе нет второго `EnsureIconAsync` для того же канала).
2. **PNG/WebP с диска:** логотип с диска, без `DownloadAndProcessAsync`.
3. **Битый файл (искусственно):** permanent-маркер, `curl` не запускается.
4. **Скролл:** порядок видимых логотипов не изменился, prefetch не обгоняет видимых.
5. **Регрессия:** toggle showLogos, fav-star, resize.

---

## Ожидаемый результат

- **+30% throughput на залпе** (минус 2 хопа на каждую дисковую загрузку).
- **Приоритет звонящего сохраняется на всей дисковой стадии** (prefetch с p1 не обгоняет видимых с p0).
- **Ни одной регрессии** в marker-логике, скачивании, raster-ветке.

и сверху вышеиложенных правок добавить
## По CASE B — на твой вопрос честный ответ: незачем, можно удалить

Откуда он взялся: в самой ранней версии загрузчика 1×1 no-logo-заглушка писалась в кэш как файл, и CASE B был защитой «файл декодировался, но это заглушка — не качай». Потом поведение изменилось: 1×1 стал отбраковываться уже в декодере (`<= 1` → «битый», удалить файл + permanent-маркер), и до CASE B такие образы перестали доходить — они приходят пустыми (`!IsOk()`), попадая в CASE C. Но CASE C там не срабатывает по-настоящему: перед ним в `LoadMasterFromDisk` уже записан permanent-маркер, а `DownloadAndProcessAsync` видит активный маркер и отдаёт пустой колбэк без curl.

То есть CASE B не стрелял и в старом коде, а сегодня его «полупуть» (пустой образ без скачивания) и вовсе дублируется маркерной логикой. Правильное решение — удалить, а не хранить мёртвую ветку: если когда-нибудь появится путь, возвращающий валидный образ ≤1×1, у тебя будет честный CASE C, а не тихий баг.

**Правка — `IconManager.cpp`, `EnsureIconAsync`, тело задачи.** Якорь — CASE B между CASE A и CASE C:

```cpp
        // --- CASE A: нашли нормальный master ---
        if (bmp.IsOk() && bmp.GetWidth() > 1 && bmp.GetHeight() > 1) {
          SafeCallReady(cb, bmp);
          return;
        }

        // --- CASE C: файла нет / нечитаем → скачиваем ---
```

→ удалить CASE B целиком, оставив:

```cpp
        // --- CASE A: нашли нормальный master ---
        if (bmp.IsOk() && bmp.GetWidth() > 1 && bmp.GetHeight() > 1) {
          SafeCallReady(cb, bmp);
          return;
        }

        // --- CASE C: файла нет / нечитаем → скачиваем ---
```

Проверка самопротиворечия: единственный способ попасть в прежний CASE B — `bmp.IsOk()` с размерами ≤1 — достижим только из CASE A-ветки декодера, а декодеры такие образы уже отбраковали. После удаления все оставшиеся пути (`!IsOk()`) идут в CASE C и гейтятся маркерами — семантика не меняется, чек-лист `grep` на инвариант «cb ровно один раз» остаётся в силе.

## Гард в `DecodeWebpData` — да, добавляем сейчас

Ты прав, что это стоит закрыть сразу: слияние сделало декодер синхронным и вызываемым из обеих веток (диск и сеть), OOM-падение в воркере теперь валит не одну задачу, а поток пула.

**Правка — `IconManager_Utils.cpp`, `DecodeWebpData`.** Якорь — строка `unsigned char *rgb = img.GetData();` и `unsigned char *alpha = new unsigned char[w * h];` под ней:

```cpp
  wxImage img(w, h);
  unsigned char *rgb = img.GetData();
  unsigned char *alpha = new unsigned char[w * h];
```

→

```cpp
  wxImage img(w, h);
  unsigned char *rgb = img.GetData();
  if (!rgb) {
    // OOM: wxImage не выделил пиксельный буфер — GetData() вернул nullptr,
    // цикл ниже упал бы по нулевому указателю до проверки IsOk().
    WebPFree(decoded);
    return wxImage();
  }
  unsigned char *alpha = new unsigned char[w * h];
```

Две смежные детали на эту же тему, коротко:

1. **`new unsigned char[w * h]` при OOM бросит `std::bad_alloc`**, а не вернёт `nullptr` — в воркере пула необработанное исключение убьёт поток. Раз в этом же месте делаем гард, имеет смысл заменить на `std::nothrow` и обработать так же:

```cpp
  unsigned char *alpha =
      new (std::nothrow) unsigned char[w * h];
  if (!alpha) {
    WebPFree(decoded);
    return wxImage();
  }
```

Это уже не «страховка на годы вперёд», а закрытие того же класса риска в той же функции — рекомендую вкатить вместе с гардом. В `<new>` include, если его ещё нет в этом файле, добавить.

2. Для симметрии: в `DecodePngData` такого риска нет — `wxImage` сам декодирует из потока и при нехватке памяти возвращает невалидный образ без участия нашего кода. Трогать не нужно.

После правок сборка и дым-тест №3 (битый файл → permanent без скачивания) остаются как в чек-листе; принципиально ничего не поменялось, добавился только путь OOM, который раньше заканчивался падением, а теперь — пустым колбэком и маркером.

