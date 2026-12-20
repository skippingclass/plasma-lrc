# Changelog

## 1.12.0 — 2026-12-20

- Add **Smooth karaoke fill** (`wordStyle = 5`) in Appearance settings with VSync-synchronized left-to-right syllable sweep, continuous multi-syllable group progress, and aligned backing vocals, plus an animated live karaoke preview in the Appearance page.
- Add **Panel font** and **Font scale** (80%–160%) customization in Appearance settings, and configurable **Mouse wheel** actions on the panel in Lyrics settings (player volume via MPRIS2, previous/next track, or ±50 ms per-song offset adjustment with HUD feedback).
- Add **unsynced (plain/static) lyrics** fallback across providers (LRCLIB `plainLyrics`, local `.lrc`/`.txt`, NetEase, KuGou, QQ Music, lrc.red, AMLL, and `None`-synced matches in *Choose another match…*): static lyrics never preempt synchronized sources, keep the panel clean, and can be opened and read in *Open song lyrics…*.
- Add **Export .lrc… / Export .txt…** in *Song lyrics* (applying the current song offset for timed exports; disabled for Spicy Lyrics per ToS).
- Upgrade the panel popup with a clickable **MPRIS player switcher** menu on the player pill, a quick **Choose another match…** button, and uniform footer icon sizing.
- Fix KuGou KRC / TTML backing vocal parsing and projection: preserve explicit zero-duration tokens (`(`, `)`, `,`) instead of stretching them to `line.endMs`, prevent `groupStart..groupEnd` from merging across `isBackground` / `backgroundGroup` boundaries (eliminating stray `),` artifacts), strip leading spaces before punctuation after removed inline backing vocals, and compute backing phrase bounds using min/max word timestamps.
- Fix lines with backing vocals appearing after an intro or instrumental break rendering only backing vocals when fade transitions are enabled by emitting text/backing updates before `activeChanged`/`lineIndexChanged` and synchronizing `main.qml` directly from `Plasmoid` state.

## 1.11.2 — 2026-12-15

- Eliminate initial lyric flicker by holding back provisional line-synced results for up to 350 ms when higher-priority or word-synced providers are still in flight (`LyricsPipelineManager::hasPotentialUpgrade`), smoothing initial appearance from empty in `main.qml` with a 75 ms fade-in, preserving `prevTrackLastPositionMs` across `nextTrack()`/`previousTrack()` with extended stale-position retries, and deferring pause-hidden reveal until fresh position arrives on resume.
- Keep focus on the currently watched paused player instead of jumping to another paused player with a higher score, and pin the player explicitly paused through the widget UI (`togglePlayPause()`) so already-playing background media does not steal focus until a newly started player takes over or the pinned player resumes/stops.
- Add a bounded in-memory session lyrics cache in `LrcApplet` (keyed by track identity and active provider configuration, respecting Spicy Lyrics expiry and invalidated on retry/clear/settings changes) so pausing/unpausing or switching between two players restores already-fetched lyrics immediately without re-running network searches.

## 1.11.1 — 2026-12-06

- Snap playback position immediately when lyrics load after track start or upgrade from line-synced to word-synced, eliminating multi-second phase-lock lag from initial stream buffering.
- Resynchronize displayed panel text and word highlight offsets on `lyricsChanged` even when an upgraded provider resolves on the same `lineIndex`, and clear stale lines immediately when a new revision lands in an intro or inter-line gap.
- Compute acoustic remaining time (`currentPos - gaplessLeadMs`) on track transitions so drained streams never receive a false 1000 ms gapless delay while consecutive pre-buffered Spotify transitions keep exact compensation.
- Verify `Seeked(0)` on track start and detect stationary/buffering playheads across all MPRIS players (both at `0 ms` and early-track frame stalls) so the interpolation clock never races ahead of silent buffering.
- Restart in-flight or mismatched lookups when `mpris:length` arrives after initial track metadata, avoid `800 ms` stale-position retry freezes when attaching mid-track, and prevent proxy ping-pong (`playerctld` / underlying player) on identical tracks.

## 1.11.0 — 2026-11-22

- Redesign the panel popup into a full MPRIS media controller with large album art, soft ambient cover-color glow, click-to-raise player support, separated track title/artist/album typography, and a live playback status badge.
- Add interactive playback transport controls (play/pause, previous/next track, shuffle, and repeat/loop cycling) plus a seekable progress slider with live elapsed and total duration timestamps.
- Add Appearance settings to toggle the popup's blurred album-art background glow and rounded album cover corners (both enabled by default).
- Keep the current word-synced lyric line, status/placeholder feedback, provider attribution links, and quick lyric actions (open full song lyrics, retry search, discard/restore, and blacklist) integrated in the popup.

## 1.10.1 — 2026-11-20

- Open the full lyrics from the beginning and remove the window's live karaoke mode, playback checkbox, and auto-scroll.
- Keep the song offset available while the displayed track is current.
- Keep lyrics synchronized through player switches, pause settings changes, expired results, and failed refreshes.
- Preserve timing and spacing in TTML and reject out-of-range timestamps in synchronized formats.
- Keep cancelled search replies out of the candidate cache and preserve the configured limit on simultaneous requests.
- Report provider errors accurately, avoid caching transient failures, and keep authenticated redirects on the original origin.
- Preserve unrelated Plasma settings during uninstall and reject duplicate release tags before modifying the checkout.
- Add regression tests for manual search, provider replies, playback transitions, and installation rollback.

## 1.10.0 — 2026-11-18

- Remember a selected lyrics match and timing offset for each song across playback sessions.
- Follow the song in a live karaoke window with word highlighting, auto-scroll, and seeking on supported players. The full text view is available from the same window.
- Import a local LRC with a timed preview and a per-song offset. Imported files take precedence in automatic lookup when Local Files is enabled.
- Continue local search past unreadable or unsynchronized files and show the correct attribution for local and custom sources.
- Apply the LRC line limit to expanded timestamps and process adjacent equal timestamps in one pass.
- Show a retry countdown when all candidate sources are rate limited.
- Stage source and release installations and restore the previous package if replacement fails. Run CTest for pull requests and pushes to `main`.

## 1.9.3 — 2026-11-11

- Fix provider lifecycle: pipeline cancellation and lookup requests no longer abort in-flight manual candidate searches and candidate fetches across all providers (LRCLIB, lrc.red, AMLL, NetEase, KuGou, QQ Music, Unison).
- Candidate Search Controller:
  - Fresh negative cache hits correctly mark positive response status (`nomatches` instead of false `no_response`).
  - Explicit refresh ("Search again") preserves previously loaded candidates on rate-limit cooldown (HTTP 429) and displays a non-blocking warning message.
- Provider enhancements:
  - QQ Music: implement two-step candidate lyrics fetch, trying word-synced QRC first (`PlayLyricInfo`) before falling back to line-synced LRC (`fcg_query_lyric_new.fcg`).
  - Unison: fix candidate search query parameter (`q`), candidate JSON parsing, duration milliseconds conversion, and dynamic `apiBase` support.
  - lrc.red: assign candidate `syncType` (Word for TTML, Line for LRC) and support fallback from `.ttml` to `.lrc` for ISRC candidates.
  - NetEase & KuGou: enforce configured `apiBase` throughout all lookup and download steps.
- Security & Limit boundaries:
  - Strictly propagate `outLimitExceeded` flag across all parsers (LrcParser, KrcParser, YrcParser, QrcDecoder, SpicyLyrics, LrclibClient, ZlibCodec) on line count (> 10 000), line length (> 16 384 chars), and decompression bomb (> 16 MiB) violations.
  - Return `MissingReason::SizeLimitExceeded` to prevent cache pollution and ensure transparent diagnostic reporting.
- Applet & Synchronization:
  - Suppress `isIntro` and `isBreak` while playback is paused (`pauseHidden`) or lyrics are discarded.
  - Candidate selection cancels in-flight pipeline lookups, arms expiry generation for Spicy, and clears line projection caches.
  - Fix negative user lyric offset formatting in Diagnostics report (no double minus).
  - Synchronize provider default ordering and Spicy API key toggle reactivity in QML settings.
- Documentation: update English and Russian README with 10-provider architecture, provider matrix, and clean technical formatting.

## 1.9.2 — 2026-11-02

- Faster automatic and manual search: each source gets a four-second total attempt budget, freeing one of the two lookup slots for the next source instead of waiting for multiple network timeouts. The overall search deadline remains 20 seconds.
- New default network order: lrc.red → LRCLIB → NetEase → KuGou → Unison → Spicy Lyrics → AMLL → QQ Music → Custom URL. Local files stay first; existing custom orders are preserved.
- Choose another match: available candidates can be selected while other sources are still searching. Early selection cancels background requests without discarding completed search caches.
- Show cached candidates immediately during refresh and retain successful source results when another source fails. Empty search results expire after one minute.
- Propagate candidate HTTP errors and malformed JSON as failures rather than caching them as successful empty searches. Respect HTTP 429 Retry-After without treating ordinary network errors as rate limits.
- Correct candidate cache byte accounting and cover timeout, late callback, partial refresh and real HTTP failure paths with regression tests.

## 1.9.1 — 2026-11-02

- Кэширование ручного поиска совпадений («Choose another match…»):
  - Полноценный кэш кандидатов в оперативной памяти с изоляцией по трекам: 5 минут для свежих результатов, 30 минут с пометкой `(Cached)` для устаревших, 60 секунд отрицательного кэша для пустых ответов и 60 секунд глобального кулдауна при HTTP 429.
  - Ограничение по объёму и вытеснение по LRU: до 20 контекстов треков и не более 16 МиБ суммарного объёма.
  - Мгновенное инкрементальное сохранение результатов по каждому провайдеру по мере поступления ответов.
  - Повторное открытие окна использует свежие результаты без дополнительных сетевых запросов.
  - Повторный запуск при уже активном поиске фокусирует окно без сброса и перезапуска очереди.
  - Динамическая пересортировка и фильтрация при изменении настроек провайдеров без повторных сетевых вызовов с сохранением выбранного элемента по паре `(providerId, candidateId)`.
  - «Search again» выполняет явное обновление с сохранением отображаемого списка кандидатов и отображением неблокирующего предупреждения в случае сбоя.
  - Интеграция с кнопкой очистки кэша в настройках (`Clear cache`).
- Валидация идентичности ожидаемого артиста в дисковом и оперативном кэше:
  - Включение `expectedTitle` и `expectedArtist` в ключи кэша LRCLIB, lrc.red и AMLL TTML DB для предотвращения коллизий при поиске без указания исполнителя (вариант 3 для веб-плееров).
  - Верификация идентичности кандидата (`TrackMatch::matchCandidate`) при чтении из памяти и диска (sidecar-файлы `.meta` для lrc.red и AMLL): отказ от кэшированного текста чужого исполнителя с очисткой некорректной записи.
  - Полная инвалидация на Retry: `invalidateCache` удаляет кэш всех поисковых вариантов (`generateSearchVariants(meta)`), гарантируя, что устаревший текст не покажется повторно.
- Улучшения пайплайна и интерфейса:
  - Разрешён переход к следующим поисковым вариантам при наличии построчного текста, если доступны провайдеры с пословной синхронизацией.
  - Регистрация возможностей AMLL: объявление `Capability::LineSync | Capability::SearchByTitleArtist`.
  - Сброс ручного выбора при отключении активного провайдера в настройках плазмоида.
  - Поддержка вариантов названий YouTube в контроллере кандидатов (`prepareCandidateSearchMetadata`).
  - Разблокировка кнопки «Use selected» при статусе `error` для повторной попытки или переключения на другого кандидата.
  - Добавлен список опробованных вариантов (`attemptedVariantsFormatted`) в окно и отчёт диагностики.
  - Разделение статусов `nomatches`, `no_response` и `all_disabled` в интерфейсе с локализованными сообщениями.
  - Всплывающие подсказки (ToolTip) с полными названиями трека и исполнителя в строках кандидатов.
  - Выделен общий заголовочный хелпер пунктуации и пробелов `TokenPunctuationHelper` для QRC, KRC и YRC.

## 1.9.0 — 2026-11-01

- Ограничения входных данных и защита от атак декомпрессии (Input Boundaries & Limits):
  - Централизованный контроль лимитов входящих данных (`LyricsLimits`): максимум 8 МиБ на сетевой ответ/файл, 16 МиБ на декодированный/распакованный текст, 10 000 строк, 100 000 слов/слогов, 16 384 символов UTF-16 в одной строке.
  - Потоковый сторож сетевых ответов (`attachSizeLimitGuard`) для мгновенного прерывания передачи при превышении лимита 8 МиБ без ожидания полной загрузки.
  - Потоковое ограничение распаковки zlib/gzip (`ZlibCodec::decompressWithWindowBits`) с остановкой до превышения порога 16 МиБ (защита от «decompression bomb»).
  - Строгий отказ от частичных или превышающих лимиты результатов без записи в положительный или отрицательный дисковый кэш.
  - Причины отказа `SizeLimitExceeded` прозрачно отображаются в статусах провайдеров окна диагностики.
- Фильтрация служебных строк и улучшение поисковых запросов:
  - Расширенная консервативная фильтрация служебных меток и авторов (`LyricFilter::isCreditOrNotice`): секционные маркеры (`[Intro]`, `[Verse]`, `[Chorus]`, `[Куплет]`, `[Припев]`), строки указания авторов/продюсеров с двоеточием и без (`Written by:`, `作词：`, `Producer:`, `Composer:`, `Written by Name`, `作词 某某`).
  - Сохранение временных границ в LRC: удаляемые служебные строки не растягивают время звучания предшествующей спетой строки, сохраняя невидимый разделитель `{timeMs, QString()}`.
  - Многовариантный поиск для сессий браузера (YouTube и веб-плееры): последовательная проверка исходных очищенных названий, разделения `Artist — Title` и поиска без артиста с лимитом параллельности и общим дедлайном 20 секунд.
  - Разделение параметров запроса и ожидаемой идентичности: поисковые варианты без артиста не очищают `expectedArtist`, исключая принятие лирики другого исполнителя с одинаковым названием песни.
- Ручной выбор другого совпадения («Choose another match…»):
  - Новое окно ручного выбора совпадений для поиска и переключения текстов среди 7 провайдеров (LRCLIB, lrc.red, AMLL TTML DB, NetEase Cloud Music, KuGou, QQ Music, Unison).
  - Отображение источника, названия, артиста, длительности и типа синхронизации.
  - Сортировка по пользовательскому приоритету источников с ранжированием релевантности внутри каждого.
  - Действия: «Search again», «Use selected», «Close» с состояниями поиска, загрузки, отсутствия совпадений и ошибок.
  - Защита ручного выбора: блокирует автоматическое замещение текста для текущего воспроизведения.
  - Действие контекстного меню «Use automatic selection» для быстрого возврата к стандартному автоматическому поиску.
  - Полный жизненный цикл контроллера: уникальные fetch ID, отмена предыдущих запросов и загрузок при закрытии окна или быстром переключении A -> B, 15-секундный таймаут загрузки.
  - Корректный сброс при смене трека/плеера с сохранением при режиме Repeat-One.
  - Независимость кэша: ручной выбор не перезаписывает автоматический кэш наилучшего совпадения.

## 1.8.6 — 2026-11-01

- Парсинг пунктуации и форматирование токенов (QRC/KRC/YRC):
  - Корректная расстановка пробелов после запятых, двоеточий, точек с запятой и знаков препинания.
  - Исправлена склейка и контекстный разрыв отдельно стоящих апострофов:
    - Завершающие апострофы (`fuckin' God`, `girls' night`) прикрепляются к предшествующему слову с пробелом перед следующим.
    - Сленговые начальные апострофы (`Fuck 'em`, `'cause`, `'bout`, `'til`) прикрепляются к последующему слову с пробелом перед апострофом.
    - Стяжения (`can't`, `it's`) соединяются без пробелов.
  - Контекстная обработка прямых кавычек `"`: исключены ложные пробелы после открывающих кавычек (`"Hello`) и перед закрывающими (`Hello"`), с пробелом перед следующим словом (`"Hello" world`).
- Провайдер lrc.red:
  - Исправлено ложное выставление 24-часового отрицательного кэша при обрезании очереди кандидатов (truncate > 3) при неудаче первых трёх.
  - При несинхронизированном/статическом TTML кандидата реализован fallback на LRC этого же кандидата и продолжение проверки оставшихся кандидатов в очереди.
- Провайдер AMLL:
  - Повреждённый или невалидный JSON (временный сбой сервера) больше не кэшируется как отрицательный результат на сутки.
- Пайплайн и управление чёрным списком (Blacklist):
  - Добавление трека в чёрный список немедленно отменяет текущие поисковые запросы и сбрасывает поколение, предотвращая запоздалое отображение текста.
  - Снятие трека из чёрного списка через окно настроек сразу возобновляет поиск текстов.
- Бэк-вокал и отображение:
  - Инвалидация кэша проекции бэк-вокала при смене ревизии текстов предотвращает ошибочное наложение разметки от предыдущего источника.
- Окно диагностики:
  - Точное вычисление нормализованных метаданных поиска, отображение истинного возраста замера позиции по монотонным часам и фильтрованной позиции.

## 1.8.1 — 2026-10-26

- Диагностика поиска и синхронизации (Search & Synchronization Diagnostics):
  - Новое окно диагностики, доступное через контекстное меню («Diagnostics…»).
  - Вкладка **Search**: исходные и нормализованные метаданные (название, артист, длительность), текущий провайдер, качество синхронизации, таблица статусов всех провайдеров конвейера (`disabled`, `skipped`, `pending`, `searching`, `provisional`, `selected`, `failed`), подтверждённые причины отказа (несовпадение длительности/артиста, 404, rate limit) и статус кэша (`Hit (disk)`, `Hit (memory)`, `Miss`).
  - Вкладка **Synchronization**: плеер, состояние воспроизведения, разложенная математическая формула расчёта позиции (`Base MPRIS + elapsed - gaplessLead - 90ms audioLead - userOffset = Final`), курсоры основного и бэк-вокала, флаги состояния (`paused`, `hidden`, `discarded`, `blacklisted`, `intro`, `break`).
  - Экспорт и безопасность: кнопка «Copy diagnostic report» для безопасного копирования отчёта в буфер обмена без приватных токенов, ключей и текстов песен с визуальным подтверждением («Copied!»).
  - Кнопка «Refresh» для мгновенного снимка памяти без лишних сетевых запросов.
- Временный сброс текстов (Discard / Restore lyrics):
  - Пункт контекстного меню «Discard lyrics for this track» («Restore lyrics for this track») для временного скрытия текста текущего трека без добавления в постоянный блэклист.
  - Сохранение оригинала для мгновенного восстановления без повторных сетевых запросов с проверкой актуальности блэклиста и активности источника.
- Настройка и переключение ноты на интро и паузах:
  - Опция «Show note symbol during intros and pauses» для гибкого переключения символа ноты во время пауз и инструментальных партий.
- Исправления отображения и переходов:
  - Устранено мерцание и сброс белой подсветки в серый цвет на уходящей строке во время анимации затухания перехода (`fadeTransition`) в режиме «Sung words become white».
  - Независимое обновление бэк-вокала при смене фраз внутри одной строки: бэк-вокал больше не застывает со старыми координатами при неизменном `lineIndex`.
  - Корректный пересчёт спетой части белым при перемотке назад внутри текущей строки.
  - Корректная обработка времени истечения срока кэша (`expiryGeneration`) после цепочки действий Discard → Restore.

## 1.8.0 — 2026-10-24

- Режим пословного отображения «Sung words become white»:
  - Добавлен стиль отображения (индекс 4), в котором ещё не спетые слова отображаются серым цветом, а уже спетые — белым.
  - Послоговые слова строго группируются в единые слова: при начале первого слога всё слово целиком загорается белым.
  - Устранено мерцание текста во время пения: прогресс спетых слов сделан строго монотонным в пределах строки.
- Устранение мигания текста при смене строк:
  - Отображаемый текст обновляется исключительно в фазе полной прозрачности анимации затухания (0.0 opacity).
  - Устранены скачки и резкое мерцание строк между старым и новым текстом.
- Корректная обработка интро и инструментальных проигрышей:
  - Добавлены свойства `hasLyrics`, `isIntro` и `isBreak`.
  - При длинном вступлении (интро) виджет больше не пишет ложное сообщение об отсутствии текстов: тултип сразу сообщает источник текстов (`via Spicy Lyrics` / `via LRCLIB`).
  - Иконка ноты остаётся активной на панели во время интро и пауз.
  - В окне попапа во время вступления выводится `♪ Intro ♪` с сохранением атрибуции, а во время инструментальных пауз между строками — `♪ Instrumental ♪`.
- Поддержка и раздельное отображение бэк-вокала:
  - Добавлена опция «Experimental backing vocals» для отображения бэк-вокала отдельным потоком при наличии вокальных тегов.
  - Раздельная независимая пословная синхронизация для основного вокала и бэк-вокала.
  - В `SpicyLyrics` добавлен разбор массива `Background` вокала и его интеграция в общий поток строк.
  - Бэки изначально отображаются ещё более приглушённым серым цветом, плавно переходя в белый по мере пения.
- Улучшения пайплайна и сопоставления:
  - Консервативное сопоставление по названию, исполнителю и длительности с сохранением различий между версиями треков.
  - До двух одновременных запросов текстов с общим дедлайном 20 секунд, мгновенным показом предварительных построчных таймингов и последующим переходом на пословные.
  - Принудительное обновление сбрасывает кэш текущего трека для всех провайдеров.
  - Расширенное покрытие оффлайн-тестами интеграции пайплайна, кэша, сопоставления и апплета (10 тестовых наборов в CTest).

## 1.7.2 — 2026-10-24

- Исправление перехода между строками текста:
  - Устранено растягивание ширины и эффект «печатания на ходу» при переходе на более длинную строку.
  - Реализован быстрый двухфазный фейд (60 мс затухание старой строки -> мгновенная подгонка ширины при прозрачности 0 -> 80 мс плавное появление новой строки).
- Настройка пословного выделения:
  - Добавлен пункт **«None»** (`wordStyle = 3`) в меню «Sung word:» для отключения пословного синка и затемнения при желании читать текст чисто построчно.
- Исправление минимальной базы 200px:
  - Исправлено сжатие виджета в 2-пиксельную полоску при отсутствии текста или в паузе (`pauseHidden`).
  - Минимальная ширина на горизонтальной панели теперь гарантированно составляет не менее 200px (`floorWidth` и `Layout.minimumWidth`), благодаря чему виджет всегда легко прокликать.

## 1.7.1 — 2026-10-24

- Новые провайдеры текстов и кодеки из `spicylyrics/mobile`:
  - **KuGou (酷狗音乐)**: дешифрование KRC (Base64 + XOR + zlib inflate) с поддержкой пословных/слоговых таймингов и автоматическим fallback на LRC.
  - **NetEase (网易云音乐)**: облачный поиск и пословная синхронизация YRC с фильтрацией лицензионных/служебных строк и fallback на построчный LRC.
  - **Unison (boidu.dev)**: прямой и поисковый поиск с разбором TTML и LRC и атрибуцией автора синхронизации.
  - **QQ Music (QQ音乐)**: 3DES-ECB расшифровка пословных текстов QRC и fallback на LRC.
  - **Локальные файлы (Local Files)**: автоматический поиск `.lrc` и `.ttml` рядом с воспроизводимым треком (`xesam:url`), а также в `~/.lyrics/`, `~/Music/lyrics/` и настраиваемой пользователем папке.
  - **Пользовательский URL (Custom URL Provider)**: настраиваемый HTTP эндпоинт с макросами `{title}`, `{artist}`, `{album}`, `{duration}`, `{durationMs}`, `{spotifyId}` и кастомными заголовками.
- Минимальная ширина виджета на панели:
  - Базовая ширина виджета на горизонтальной панели увеличена до 200px (`Layout.minimumWidth` и `floorWidth` >= 200px).
  - Виджет больше не сжимается до размера одного символа при отсутствии текста или в режиме ожидания, благодаря чему по нему всегда легко кликать мышью.
- Интеграция в окно настроек:
  - Все 10 провайдеров доступны для изменения порядка и включения/выключения в `configSource.qml`.
  - Добавлены поля настройки локальной папки и параметров пользовательского HTTP-источника.

## 1.7.0 — 2026-10-24

- Модульный пайплайн провайдеров текстов (Multi-Source Lyrics Pipeline):
  - Новая архитектура источников с настраиваемым приоритетом опроса и индивидуальным отключением во вкладке «Sources» окна настроек (`configSource.qml`).
  - Поддержка провайдера `lrc.red`: пословные TTML/LRC тексты Apple Music по ISRC или поиску с автоматическим fallback на `.lrc`.
  - Поддержка провайдера `amll-ttml-db`: синхронизированные TTML тексты из открытой базы AMLL по Spotify Track ID.
  - Сохранение и бесшовный фоллбек на Spicy Lyrics и нативный LRCLIB.
- Исправление TTML парсера:
  - Корректная обработка пробелов между XML-тегами `<span>` и внутристрочных пробелов в Apple Music TTML (устранено склеивание слов вроде `Willnotletyougo`).
  - Поддержка вложенных контейнеров бэк-вокала (`ttm:role="x-bg"`) с игнорированием дублирующих переводов и романизаций.
- Устранение рассинхрона при переходе треков и рестарте plasmashell:
  - Динамический расчёт компенсации предбуферизации (`m_gaplessLeadMs`): компенсация применяется строго при положительном остатке звучания старого трека (`remainingMs > 0 && remainingMs <= 2500`) и равна фактическому остатку, исключая навязывание секундной задержки уже завершившимся трекам.
  - Исправлен `restoreSyncState`: устранено ошибочное добавление 1000 мс задержки при рестарте плазмашелла, если трек завершился до или во время перезапуска.
  - Сохранение флага `m_trackJustChanged` во время буферизации на позиции 0 для надёжного отсечения устаревшего playhead предыдущего трека.
  - Ограничение RTT компенсации D-Bus до 50 мс и снижение порога `kPositionSnapToleranceMs` до 500 мс.
  - В `lrc.red` добавлена строгая проверка совместимости длительности трека при поиске, предотвращающая загрузку текстов от несовпадающих версий/ремиксов.
- Обновление настроек по умолчанию:
  - Иконка ноты рядом с текстом отключена по умолчанию (`showIcon = false`).
  - Максимальная длина строки увеличена до 100 символов (`maxCharacters = 100`).
  - Задержка скрытия на паузе уменьшена до 3 секунд (`pauseHideDelay = 3`).
  - Стиль активного пословного слова изменён на жирный (`wordStyle = Bold`).

## 1.6.0 — 2026-10-24

- Обязательная атрибуция API: имя провайдера отображается на панели, во всплывающем окне и в окне полного текста; для `source=spicy_lyrics` отдельно указаны и связаны ссылками maker и uploader при наличии данных, для Spotify и Apple Music указан только провайдер. Атрибуцию API больше нельзя скрыть; устаревший режим компактной панели (`compactPanel`) удалён.
- Компоновка панели и скрытие атрибуции LRCLIB: добавлена настройка расположения атрибуции (`attributionLayout`) с выбором «Справа от текста» (`Right of lyrics`, по умолчанию) или «Под текстом» (`Below lyrics` для стандартных панелей от 30px); для нативного источника LRCLIB атрибуция на панели скрыта и отображается только в попапе и окне песни, сохраняя стандартную однострочную высоту панели.
- Исправление геометрии и подсказок панели: длинный текст переведён на `Text.StyledText` с лимитом в одну строку, отсечением (`clip`) и фиксированной базовой шириной без наложения на блок авторства; всплывающая подсказка виджета больше не повторяет строку текста (исключая неатрибутированные строки) и выводит имя активного провайдера.
- Окно полного текста песни (ридер) и разделение копирования: окно полного текста («Open song lyrics…») поддерживает все источники без караоке-разметки; для данных API доступно только стандартное экранное выделение и ручное копирование (Ctrl+C), а кнопки «Copy all lyrics», «Copy selection» и пункт контекстного меню «Copy current lyric line» зарезервированы исключительно для нативного LRCLIB (эндпоинты выгрузки или скачивания отсутствуют).
- Строгий срок хранения и очистка кэша: все ответы API хранятся на диске не более 30 дней (построчный синк — 2 дня, негативный кэш — 1 день), а ответы с неизвестным или неположительным сроком действия отклоняются; кэш принудительно очищается на диске, в оперативной памяти и в открытом окне ридера при запуске, доступе и по таймеру обслуживания во время работы виджета (фоновая очистка при остановленном приложении/ПК не выполняется).
- Блокировка кэша при приостановке приложения: получение ответа `application_suspended` блокирует выдачу кэшированных текстов API до получения свежего авторизованного ответа HTTP 200; обычные сбои сети и HTTP 429 по-прежнему позволяют использовать действующий локальный кэш; нативный источник LRCLIB продолжает работать независимо.
- Онбординг на базе клиентских ключей: виджет подготовлен для работы с индивидуальными клиентскими ключами (`sl_pk_...`) через шаблон приложения в каталоге без использования общих встроенных ключей; переменная окружения `SPICY_LYRICS_SECRET_KEY` сохранена для совместимости и принимает клиентские ключи.

## 1.5.2 — 2026-10-21

- Исправлена ложная секундная задержка при перемотке к началу трека:
  компенсация повтора теперь учитывает LoopStatus и реальную границу конца песни.
- Исправлено направление тега offset в LRC и скрытие атрибуции вместе с лирикой на паузе.
- LRCLIB ищет треки без исполнителя, отбрасывает явно несовместимые длительности
  и защищён от устаревших ответов при быстром переключении A → B → A.
- Spicy Lyrics различает приостановку приложения, отклонение ключа, лимит запросов
  и повреждённый ответ. Ошибки сервера не кэшируются как отсутствие синхронизации;
  после HTTP 403/429 запросы приостанавливаются, ручное обновление позволяет повторить попытку.
- Срок жизни кэша в памяти ограничен; ручное обновление сбрасывает кэш текущего трека Spicy.
- Виджет переименован в Plasma LRC, инструкции переведены на клиентские ключи через шаблон приложения.
- Обновлены английская и русская демо-GIF с видимой атрибуцией и скрипт обрезки записей.
- Добавлены тесты синхронизации и обоих HTTP-клиентов на локальном сервере;
  все четыре набора запускаются при выпуске и сборке пакета.
- Бинарный архив получил установщик готовых файлов без повторной компиляции.

## 1.4.0 — 2026-10-08

- Полноценная вкладка «Blacklist» в окне настроек виджета:
  - Ручное добавление любого трека или шаблона названия.
  - Кнопка быстрого добавления текущего играющего трека в один клик.
  - Список заблокированных треков в виде карточек с индивидуальной кнопкой удаления.
  - Кнопка «Clear All» для быстрой очистки всего списка.
  - Мгновенная синхронизация с контекстным меню виджета и всплывающим окном в реальном времени.
- Исправлено скрытие текста на паузе («Hide on pause»):
  - Таймер синхронизации слов больше не восстанавливает скрытый текст во время паузы.
  - Текст остаётся скрытым до возобновления трека, смены песни или перемотки.
- Метаданные автора обновлены на `skippingclass`.

## 1.3.1 — 2026-10-08

- Идеальная синхронизация при переключении треков (Flawless Sync):
  - Устранена рассинхронизация при воспроизведении подряд треков из разных источников (Spicy Lyrics word2word и lrclib line-sync).
  - Компенсация аппаратного опережения декодера Spotify при gapless-переходах (`kSpotifyGaplessLeadMs`).
  - Устранено заикание звука и «пролаги» из-за D-Bus шторма при частых переключениях.
  - Отсечение устаревших позиций D-Bus (`stale playhead`) от предыдущих треков.
  - Исправлены пресеты цветов во вкладке оформления.

## 1.3.0 — 2026-10-07

- Расширенная кастомизация оформления:
  - Выбор стиля отображения текущего слова (подчёркивание, жирный, цветной акцент).
  - Кастомный цвет подсветки слова и быстрые пресеты популярных цветов (Spotify Green, Cyan, Purple, Yellow, Coral, White).
  - Настройка выравнивания текста на панели (по центру или по левому краю).
  - Плавная анимация затухания между строками текста (`fadeTransition`).
- Управление поведением:
  - Настройка задержки скрытия текста при паузе (`pauseHideDelay`).
  - Настраиваемые действия для левого и среднего клика мыши по панели (открытие окна, пауза, следующий трек).
  - Корректная обработка пауз между куплетами без зависания подсветки слов.

## 1.2.1 — 2026-10-06

- Разовая загрузка полного LRC (`lrc_tty --dump`) один раз на трек с локальным отсчётом
  времени по монотонным часам: отказ от опроса процессов каждые 200 мс. Процессор не
  нагружается (0% CPU), ~900 fork/exec на песню устранены.
- Устранён бесконечный цикл вызовов `lrc_tty --dump` при отсутствии слов у трека в базе:
  состояние поиска кэшируется на время звучания трека (`m_lyricsLookupDone`).
- Реализована работа настройки «Timestamps» (`showTimestamp`): теперь строки корректно
  префиксуются метками `[mm:ss]` с точным сохранением подсветки слов.
- Исправлено зависание подсветки слова во время инструментальных пауз между куплетами.
- Устранена потеря смены треков для плееров без Spotify ID (Elisa, Strawberry, MPV, VLC):
  отслеживание переведено на универсальный путь `mpris:trackid`.
- Улучшена очистка клиповых названий от висячих Unicode-тире (`–`, `—`) и добавлено
  двустороннее распознавание артиста и веб-сессий для YouTube в Firefox.
- Отображение атрибуции и ссылки на `lrclib.net` для стандартных текстов.
- Настройки «Favourite player» (берётся, пока играет) и «Lock to player» (следить только
  за ним).

## 1.2.0 — 2026-10-05

- Последнее слово строки подсвечивается (корректный разбор завершающих слов).
- Перемотка больше не ломает панель: двоичный поиск строки и отслеживание перемотки назад.
- Перемотка замечается за 400 мс вместо двух секунд.
- Очистка названий из браузера и YouTube перед поиском в lrclib (`(Official Video)`,
  `[4K]`, `| Lyrics video`, `- Topic`, `VEVO`, `(feat. …)`).
- Настройка сдвига лирики (−2000…+2000 мс) для синков, которые спешат или опаздывают.
- Кэш ответов API чистится, а оценки ушедших с шины плееров больше не копятся.
- Версия согласована между `metadata.json`, `CMakeLists.txt` и `PKGBUILD`.

## 1.1.0 — 2026-10-04

- Пословные тайминги от Spicy Lyrics API: одно обращение на трек, кэш на диске,
  разбор обоих форматов ответа (community и Apple Music).
- Атрибуция: короткий суффикс в панели и полная ссылка в окне.
- Автоопределение MPRIS-плеера по метаданным, а не по имени.
- Ширина панели не проваливается, всплывающее окно обжимается по содержимому.
- Тесты парсера в репозитории.

## 1.0.0 — 2026-10-03

- Первая версия: строка текущей строки песни через `lrc_tty`, опрос раз в 200 мс.
- Установочные скрипты для Plasma 6.
