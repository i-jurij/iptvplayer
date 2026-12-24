Все замечания принимаю — одно уточнение по пункту 3: факты из него я не выдумывал, они подтверждены вашим же грепом в этом диалоге (`m_xtreamClient` — `shared_ptr` в `PlaylistManager.h:298`, `make_shared` в `:88`, `= default` деструктора, обе строки потоков с захватом `client`). Но вы правы в главном: инструкция должна быть самодостаточной для исполнителя, которому эти грепы недоступны. Поэтому добавляю обязательный предполётный контроль.

Что изменено в этой версии: исправлена маска (сэмплирование по центрам пикселей), убрана фраза про `<memory>`, добавлен предполётный grep-блок как «Шаг 0», в чек-лист шага 3 добавлен `badgeBmp.HasAlpha()`, в шаг 2 добавлен явный регресс-тест на 100%, в код 3.3 добавлен комментарий про DIP-радиус, в шаг 1 добавлены примечание о возможном пересоздании клиента и проверка сигнатур вызовов.

---

# Инструкция для исполнителя: правки 1–4 (`06_xtream_fixes`) — финальная

## Задача

Внести четыре исправления: UAF с сырым `XtreamApiClient` в рабочих потоках, alpha-бейдж рейтинга, двойное масштабирование шрифтов/отступов на HiDPI, асимметрия `Pause`/`Resume` загрузки логотипов.

## Порядок внесения

| Шаг | Правка | Файлы | Проверка после шага |
|---|---|---|---|
| 0 | Предполётный контроль | — | Все грепы подтвердили ожидания |
| 1 | Правка 3 — `shared_ptr` клиента в потоках | `PlaylistManager.h`, `SeriesPanel.h/.cpp`, `MainFrame_XtreamUI.cpp`, `EPGManager.cpp` | Сборка + контрольный grep |
| 2 | Правка 1 — шрифты и отступы | `PosterCards.cpp` (строки 384, 429, 470, 474) | Сборка, рендер на 100% и HiDPI |
| 3 | Правка 2 — alpha-бейдж | `PosterCards.cpp` (шаги 3.1–3.3) | Сборка, визуальная проверка |
| 4 | Правка 4 — `ResumeLogoLoading` | `SeriesPanel.cpp` (строки 2198–2201) | Сборка, сценарий Pause/Resume |
| 5 | Финальный контроль | — | Полный регресс + обновление `06_xtream_fixes` |

Шаги 2 и 3 — один файл, одна пересборка: правку 1 вносить до правки 2 (физ. радиус скругления в шаге 3 считается через `cs`, что согласуется с правкой 1).

---

## Шаг 0 — Предполётный контроль (обязателен до старта)

Все пункты — «verify before apply». Если хоть один не подтвердился — остановиться и вернуть правку на доработку, не вносить её «как есть».

```bash
# 1. Тип поля клиента: ДОЛЖЕН быть std::shared_ptr.
#    Если unique_ptr — правка 3 требует смены ownership-модели,
#    вернуть на доработку.
grep -n "m_xtreamClient" src/PlaylistManager.h
# Ожидание: std::shared_ptr<xtream::XtreamApiClient> m_xtreamClient;

# 2. Клиент создаётся через make_shared и не пересоздаётся после этого
#    (перезапись поля допускается — shared_ptr-копии в потоках это
#    покрывают; важно отсутствие .release()/.get() с передачей владения).
grep -n "m_xtreamClient\s*=" src/PlaylistManager.cpp
grep -n "m_xtreamClient\.release\|m_xtreamClient\.get()" src/PlaylistManager.cpp

# 3. Четыре потока с захватом client (строки могут сместиться — искать по якорям):
grep -rn "std::thread(\[" src/ | grep -i "client"
# Ожидание: SeriesPanel.cpp (DrillIntoSeries, StartSeriesInfoFetch),
#           EPGManager.cpp (RequestProgramsForChannelAsync),
#           MainFrame_XtreamUI.cpp (StartVodInfoFetch).

# 4. Деструктор клиента не требует main-thread affinity:
grep -n "~XtreamApiClient" src/xtream/XtreamApiClient.h src/xtream/XtreamApiClient.cpp

# 5. Сигнатуры фетчей в потоках — клиент должен передаваться ПО УКАЗАТЕЛЮ:
grep -rn "FetchSeriesInfo\|GetShortEpg\|FetchVodInfo" src/xtream/XtreamApiClient.h
# Если какой-то метод принимает const XtreamApiClient& — заменить в правке
# `client->Method(...)` на `(*client).Method(...)`; суть правки не меняется.
```

Примечание о возможном пересоздании клиента: если при переподключении к плейлисту `m_xtreamClient` переприсваивается, `shared_ptr`-копия в потоке — ровно тот механизм, который это покрывает (поток живёт на старом клиенте до завершения, результат отбрасывается guard-проверками `plUuid`). Если клиент не пересоздаётся — правка всё равно корректна, просто закрывает только сценарий закрытия приложения.

---

## Шаг 1 — Правка 3: `shared_ptr` для `XtreamApiClient` в рабочих потоках

### Анализ

- Клиент уже `std::shared_ptr` (подтверждено шагом 0.1) — пункт исходного документа «сменить владение» отменён, добавляется только геттер.
- Деструктор тривиальный (подтверждено шагом 0.4) — риск деструкции с UI-тягой в рабочем потоке снят.
- Сырой `XtreamApiClient*` захватывается в `std::thread(...).detach()` в четырёх местах (подтверждено шагом 0.3):

| Файл : строка | Функция | Вызов |
|---|---|---|
| `SeriesPanel.cpp` ~1165 | `DrillIntoSeries` | `FetchSeriesInfo` |
| `SeriesPanel.cpp` ~2308 | `StartSeriesInfoFetch` | `FetchSeriesInfo` |
| `EPGManager.cpp` ~1457 | `RequestProgramsForChannelAsync` | `GetShortEpg` |
| `MainFrame_XtreamUI.cpp` ~541 | `StartVodInfoFetch` | `FetchVodInfo` |

- Реальные сценарии UAF: закрытие приложения при активном фетче (`PlaylistManager` разрушается — сырой указатель повисает в detached-потоке) и пересоздание клиента при переподключении. Guard-проверка «живости» указателя невозможна (UB), локальный `std::atomic<bool> cancel{false}` снаружи не взводится. Паттерн уже отработан в тех же лямбдах: `GetDbShared()`.
- `PlayEpisode`, `BuildSeriesEpisodeUrl` и прочие использования — UI-поток, не меняем. Job-структуры уже держат `shared_ptr` (`PlaylistManager.cpp:942`) — не трогаем. `enable_shared_from_this` в проекте нет — альтернатива неактуальна.

### Код

**1.1 — `PlaylistManager.h`, рядом со строкой 165** (после `GetXtreamClient()`):

```cpp
std::shared_ptr<xtream::XtreamApiClient> GetXtreamClientShared() const {
  return m_xtreamClient;
}
```

**1.2 — `SeriesPanel.h`, рядом с `GetClient()`:**

```cpp
std::shared_ptr<xtream::XtreamApiClient> GetClientShared() const;  // для рабочих потоков
```

**1.3 — `SeriesPanel.cpp`, рядом с реализацией `GetClient()`:**

```cpp
std::shared_ptr<xtream::XtreamApiClient>
SeriesPanel::GetClientShared() const {
  if (!m_mainFrame)
    return nullptr;
  auto *mgr = m_mainFrame->getPlaylistManager();
  return mgr ? mgr->GetXtreamClientShared() : nullptr;
}
```

**1.4 — `SeriesPanel.cpp`, `DrillIntoSeries` (~1160):** якорь `auto *client = GetClient();` перед `m_pendingSeriesId = seriesId;`

```cpp
// Было: auto *client = GetClient();
auto client = GetClientShared();
```

Лямбда `[weakThis, db, client, plCopy, seriesId]` не меняется: `client` — теперь копия `shared_ptr`, живёт до конца потока.

**1.5 — `SeriesPanel.cpp`, `StartSeriesInfoFetch` (~2300):** якорь `auto *client = GetClient();` после `auto dbShared = GetDbShared();`

```cpp
// Было: auto *client = GetClient();
auto client = GetClientShared();
```

Лямбда `[weakThis, dbShared, client, plCopy, seriesId, plUuid]` не меняется.

**1.6 — `MainFrame_XtreamUI.cpp`, `StartVodInfoFetch` (~533):**

```cpp
// Было:
//   auto db = mgr->GetXtreamDbShared(*pl);
//   auto *client = mgr->GetXtreamClient();
auto db = mgr->GetXtreamDbShared(*pl);
auto client = mgr->GetXtreamClientShared();
if (!db || !client)
  return;
```

Лямбда `[weakThis, db, client, plCopy, streamId, plUuid]` не меняется.

**1.7 — `EPGManager.cpp`, `RequestProgramsForChannelAsync` (~1416):**

```cpp
// Было:
//   auto *client = m_playlistManager->GetXtreamClient();
auto client = m_playlistManager->GetXtreamClientShared();
if (!client) {
  cb({});
  return;
}
```

Лямбда не меняется. В `EPGManager.h` ничего не добавляется.

### Проверка после шага 1

```bash
grep -rn "std::thread(\[" src/ | grep -v "clientShared"
```

В лямбда-захватах не должно остаться сырого `XtreamApiClient*`. Сборка — без ошибок типов (поле не менялось). Сценарий «закрытие приложения во время любого из четырёх фетчей»: клиент живёт до завершения потока, UI-часть гасится гварами `weakThis.get() && !IsBeingDeleted()`. Сценарий «смена плейлиста»: существующие guard-проверки (`plUuid`, `m_pendingSeriesId`, `m_activeVodFetchId`, `m_activeInfoFetchId`) отбрасывают устаревший результат — не меняются.

---

## Шаг 2 — Правка 1: двойное масштабирование на HiDPI (`PosterCards.cpp`)

### Анализ

- Якоря подтверждены: строка 384 (`wxFontInfo(dip(64)).Bold()` — плейсхолдер) и 429 (`wxFontInfo(dip(m_layout.titleFontPt))` — заголовок).
- `RenderTile` рисует в **логических координатах scaled DC** (битмапу задан `SetScaleFactor(cs)`): логическая единица DC — один DIP. А `dip()` возвращает физические пиксели (`v·cs`) → внутри DC wx умножает ещё раз на `cs`, итог `v·cs²` физических. На 100% невидимо, на HiDPI шрифт удваивается.
- Альтернатива `PixelSize(dip(...))` из документа не годится — удвоит так же и меняет вид при 100%. Правильный фикс — убрать `dip()` из point size: при 100% рендер идентичен, на HiDPI исчезает удвоение. Косвенное подтверждение: «пустая сетка» (строки 599–601) задаёт point size без `dip()` — работает верно.
- **Дополнительная находка (в документ не входила, та же причина):** строки 470 и 474 — `pad = dip(6)` и `badgeY = posterH - badgeH - dip(4)` — отступы бейджа тоже удваиваются на HiDPI.

### Код

**2.1 — строка 384 (плейсхолдер):**

```cpp
// Было: wxFont f = wxFontInfo(dip(64)).Bold();
wxFont f = wxFontInfo(64).Bold();
```

**2.2 — строка 429 (заголовок):**

```cpp
// Было: mdc.SetFont(wxFontInfo(dip(m_layout.titleFontPt)));
mdc.SetFont(wxFontInfo(m_layout.titleFontPt));
```

**2.3 — строки 470 и 474 (отступы бейджа):**

```cpp
// Было:
//   const int pad = dip(6);
//   const int badgeY = posterH - badgeH - dip(4);
// Стало (внутри scaled DC координаты уже в DIP; dip() удваивает):
const int pad = 6;
// ...
const int badgeY = posterH - badgeH - 4;
```

### Проверка после шага 2

- **100% — регресс-тест на скриншотах до/после:** шрифты, позиции и отступы бейджа **идентичны до правки и после** (6 DIP = 6 DIP, 64 pt = 64 pt). Изменение на 100% — признак ошибки, его быть не должно.
- HiDPI (150–200%): заголовок и плейсхолдер занимают ту же долю карточки, что при 100%; отступы бейджа пропорциональны. Гейт для 2.3: убедиться, что на >100% карточка рендерится корректно целиком (постер заполняет плашку, бар заголовка внизу) — это подтверждает рассуждение про scaled DC.

---

## Шаг 3 — Правка 2: alpha-бейдж рейтинга (`PosterCards.cpp`)

### Анализ

- Битмап тайла создаётся с дефолтной глубиной, alpha-канал не инициализирован (строки 322–324); блок бейджа 476–483 совпадает с документом дословно.
- GDI-кисть альфу игнорирует: сейчас бейдж рисуется **полностью непрозрачным** — фикс регресса не создаст. При переходе к альфа-композитингу без инициализации альфы бейдж дал бы `A_out = 0.5` — просвечивание на фон окна.
- Инициализация альфы защищает и постер: он рисуется через `mdc.DrawBitmap(*cached, dx, dy, true)` (AlphaBlend SourceOver) — при альфе приёмника 255 выходная альфа всегда 255, «дыр» не будет даже на PNG с прозрачностью.
- **Вариант через `wxGraphicsContext` из документа отклонён:** GC от `wxMemoryDC` работает через HDC напрямую и не гарантированно подхватывает `SetScaleFactor(cs)` — на DPI > 100% бейдж (GC) и текст (GDI) разъедутся. Взамен — тот же путь AlphaBlend, что и у постера: бейдж собирается в маленький 32bpp-битмап с альфа-маской и рисуется через `DrawBitmap(..., true)`. Работает на любой сборке wx, fallback не нужен, `wx/graphics.h` не требуется.

### Код

**3.1 — хелпер в анонимный namespace** (якорь: после `ComputePosterLayout`, перед `ConvertToChannel`). Сэмплирование по центрам пикселей — все четыре угла симметричны, без off-by-1:

```cpp
// Rounded-rect alpha mask for the rating badge: alphaVal inside, 0 outside.
// GDI brushes ignore colour alpha, so the badge is pre-blended into a small
// 32bpp bitmap and drawn via DrawBitmap (AlphaBlend SourceOver) onto the
// tile DIB. Corner radius is tiny (4 DIP), a binary mask is sufficient.
// Pixels are sampled at their centers (x+0.5, y+0.5) so all four corners
// share the same geometry.
void BuildRoundedAlphaMask(wxImage &img, int r, unsigned char alphaVal) {
  const int w = img.GetWidth();
  const int h = img.GetHeight();
  r = std::max(0, std::min(r, std::min(w, h) / 2));
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      const double cx = x + 0.5;
      const double cy = y + 0.5;
      double dx = 0.0;
      double dy = 0.0;
      if (cx < r)
        dx = r - cx;
      else if (cx > w - r)
        dx = cx - (w - r);
      if (cy < r)
        dy = r - cy;
      else if (cy > h - r)
        dy = cy - (h - r);
      img.SetAlpha(x, y,
                   (dx * dx + dy * dy <= double(r) * r) ? alphaVal : 0);
    }
  }
}
```

**3.2 — создание tile-битмапа** (якорь: строки 322–324):

```cpp
// Tile bitmap: 32bpp with the alpha channel initialized opaque (InitAlpha
// fills 255). GDI fills and text write only RGB and leave the alpha byte
// as is; without initialization it stays 0, and AlphaBlend (poster above,
// badge below) would blend against a transparent background instead of
// the poster. With alpha = 255, SourceOver keeps alpha = 255 everywhere.
wxBitmap bmp;
{
  wxImage init(physCardW, physCardH);
  init.InitAlpha();
  bmp = wxBitmap(init);
}
bmp.SetScaleFactor(cs);
wxMemoryDC mdc(bmp);
```

RGB остаётся нулевым: вся карта закрашивается ниже (плашка постера `0..posterH` + бар заголовка).

**3.3 — отрисовка бейджа** (якорь: строки 476–483). Примечание: `4.0` в `physR` — это **DIP-радиус** бейджа (совпадает с радиусом в исходном `DrawRoundedRectangle(..., 4)`), а не магическое число; перевод в физические пиксели делается умножением на `cs`. Не «исправлять» на `dip(4)` — внутри scaled DC это удвоило бы радиус:

```cpp
    // Was: GDI brush with semi-transparent colour — alpha is ignored,
    // the badge renders fully opaque. Now: pre-blend the badge into a
    // small 32bpp bitmap with an alpha mask and draw it via DrawBitmap
    // (AlphaBlend SourceOver) — blends against the poster underneath.
    // Note: 4.0 below is the badge corner radius in DIP units (matches the
    // original DrawRoundedRectangle radius); multiplied by cs to get
    // physical pixels. Do NOT replace with dip(4) inside this scaled DC.
    const unsigned char badgeA = static_cast<unsigned char>(dark ? 128 : 140);
    const int physBadgeW =
        std::max(1, static_cast<int>(std::lround(badgeW * cs)));
    const int physBadgeH =
        std::max(1, static_cast<int>(std::lround(badgeH * cs)));
    const int physR = std::max(1, static_cast<int>(std::lround(4.0 * cs)));

    wxImage badgeImg(physBadgeW, physBadgeH);
    badgeImg.SetRGB(wxRect(0, 0, physBadgeW, physBadgeH),
                    dark ? 0 : 255, dark ? 0 : 255, dark ? 0 : 255);
    badgeImg.InitAlpha();
    BuildRoundedAlphaMask(badgeImg, physR, badgeA);

    wxBitmap badgeBmp(badgeImg);
    badgeBmp.SetScaleFactor(cs);
    mdc.DrawBitmap(badgeBmp, badgeX, badgeY, true);

    mdc.SetTextForeground(dark ? *wxWHITE : wxColour(0, 0, 0));
    mdc.DrawText(ratingText, badgeX + pad, badgeY + (badgeH - rh) / 2);
```

Новых include не требуется (`<cmath>` и `<algorithm>` уже есть).

### Проверка после шага 3

- `bmp.HasAlpha()` после 3.2 — `true`; у готового тайла альфа = 255 везде.
- **`badgeBmp.HasAlpha()` после 3.3 — `true`.** Если `false` (нестандартная сборка wx вернула 24bpp из `wxImage` с альфой), `DrawBitmap(..., true)` не задействует AlphaBlend и бейдж отрисуется непрозрачным — это не регресс, но фикс «пропал молча». Проверка отличает «правка не сработала» от «правка не применилась».
- Визуально на 100% и >100%: бейдж полупрозрачный на обеих темах, смешан с постером и letterbox-плашкой, углы скруглены симметрично, нет «протёков» на фон окна.
- Регресс-тест: постер с PNG-прозрачностью + бейдж — без «дыр».
- Замер `RenderTile` (`wxGetUTCTimeMillis()` до/после) — маска считается за микросекунды, тайлы кэшируются.

---

## Шаг 4 — Правка 4: асимметрия `Pause`/`Resume` (`SeriesPanel.cpp`)

### Анализ

- Якоря подтверждены дословно (строки 2185–2201): после `Pause` обе сетки перерисовываются в плейсхолдеры (`InvalidateAll` + `RefreshCards`), после `Resume` — нет.
- `PauseLogoLoading`/`ResumeLogoLoading`/`InvalidateAll`/`RefreshCards` определены в базовом `CardsBase` (файлы базы не приложены), но добавление `InvalidateAll()` + `RefreshCards()` в `Resume` безопасно при любой реализации: дублирование идемпотентно, дефект чинится. Постеры из RAM-кэша — перерисовка мгновенная.
- Контроль по базе до внесения (см. шаг 0 или отдельно):

```bash
grep -rln "class CardsBase" src/
# затем по найденным файлам:
grep -n "ResumeLogoLoading\|InvalidateAll\|RefreshCards" <найденные файлы>
```

### Код (строки 2198–2201)

```cpp
// Было:
//   void SeriesPanel::ResumeLogoLoading() {
//     if (m_cards) m_cards->ResumeLogoLoading();
//     if (m_seasonsCards) m_seasonsCards->ResumeLogoLoading();
//   }
void SeriesPanel::ResumeLogoLoading() {
  if (m_cards) {
    m_cards->ResumeLogoLoading();
    m_cards->InvalidateAll();
    m_cards->RefreshCards();
  }
  if (m_seasonsCards) {
    m_seasonsCards->ResumeLogoLoading();
    m_seasonsCards->InvalidateAll();
    m_seasonsCards->RefreshCards();
  }
}
```

### Проверка после шага 4

- Сценарий: логотипы включить → выкл (`Pause`) → включить (`Resume`) — плитки возвращаются к постерам сразу, без скролла и повторного входа в панель.
- Поведение `Pause` не изменилось.

---

## Шаг 5 — Финальный контроль и обновление документации

1. Полная сборка проекта, запуск на 100% и 150–200% масштабе Windows: карточки Xtream-панели (постер + бар заголовка + бейдж) без артефактов; на 100% рендер совпадает с до-правочным (шаги 2.3 и 3).
2. Сценарии многопоточности: drill-in по сериалу, info-фетч VOD, короткий EPG — при смене плейлиста и закрытии приложения в процессе фетча — без крашей.
3. Сценарий Pause/Resume логотипов (шаг 4).
4. Обновить `06_xtream_fixes`:
   - правка 2: «alpha реализована через pre-blended DrawBitmap, без wxGraphicsContext (GC-вариант отклонён: неопределённый scale-factor на wxMSW)»;
   - правка 1: «фикс расширен на отступы бейджа (pad, badgeY) — та же причина: dip() внутри scaled DC»;
   - правка 3: «владение уже shared_ptr, добавлен только GetXtreamClientShared; охват расширен до четырёх потоков (SeriesPanel ×2, MainFrame_XtreamUI, EPGManager)»;
   - примечание вне скоупа: лямбда в `RequestProgramsForChannelAsync` захватывает `cb` (std::function по значению) — если колбэк держит сырой `this` панели, гварды `weakThis` его не защищают;
   - примечание вне скоупа: `cancel` в потоках остаётся локальным и никогда не взводится снаружи — кандидат на общий `std::shared_ptr<std::atomic<bool>>` при следующем проходе.

Если на шаге 5 что-то поведёт себя не так — присылайте скриншот и, для потоков, вывод контрольного grep из шага 1; разберу точечно.
