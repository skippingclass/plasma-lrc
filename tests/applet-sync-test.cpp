// SPDX-License-Identifier: MIT
#include "lrcapplet.h"
#include "lyricspipelinemanager.h"
#include "trackname.h"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <KConfigGroup>
#include <QGuiApplication>
#include <KPluginMetaData>
#include <KLocalizedContext>
#include <QTemporaryDir>
#include <QQmlEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QThread>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <cstdio>
#include <utility>
#include "http-test-server.h"
#include "candidatesearchcontroller.h"
#include "lrclibprovider.h"
#include "lrcredprovider.h"
#include "amllprovider.h"
#include "neteaseprovider.h"
#include "kugouprovider.h"
#include "qqmusicprovider.h"
#include "unisonprovider.h"
#include "krcparser.h"
#include "ttmlparser.h"
#include "lyricselection.h"

class FakeSettingsProvider : public LyricsProvider
{
public:
    explicit FakeSettingsProvider(QString id = QStringLiteral("settings-test"),
                                  Capabilities caps = Capability::LineSync)
        : m_id(std::move(id))
        , m_caps(caps)
    {
    }
    ~FakeSettingsProvider() override = default;

    QString id() const override { return m_id; }
    QString displayName() const override { return QStringLiteral("Settings Test Provider"); }
    Capabilities capabilities() const override { return m_caps; }

    void emitLoaded(quint64 generation, const Lyrics &lyrics)
    {
        Q_EMIT lyricsLoaded(generation, lyrics, m_id);
    }

    void emitFailed(quint64 generation, MissingReason reason)
    {
        Q_EMIT lyricsFailed(generation, reason, m_id);
    }

    bool isEnabled() const override { return m_enabled; }

    bool canHandle(const TrackMetadata &meta) const override
    {
        Q_UNUSED(meta);
        return true;
    }

    void requestLyrics(const TrackMetadata &meta, quint64 generation) override
    {
        requestCalls++;
        lastGeneration = generation;
        lastMeta = meta;
    }

    void cancel() override
    {
        cancelCalls++;
    }

    int requestCalls = 0;
    int cancelCalls = 0;
    quint64 lastGeneration = 0;
    TrackMetadata lastMeta;

private:
    QString m_id;
    Capabilities m_caps = Capability::LineSync;
};

class LrcAppletSyncTest
{
public:
    static int run()
    {
        int failures = 0;
        auto check = [&](const char *name, bool ok, const QString &detail = QString()) {
            if (!ok && !detail.isEmpty()) {
                std::printf("%s: FAIL (%s)\n", name, detail.toUtf8().constData());
            } else {
                std::printf("%s: %s\n", name, ok ? "ok" : "FAIL");
            }
            failures += !ok;
        };
        LrcApplet widget(nullptr, KPluginMetaData(), {});
        widget.m_watchedService = "org.mpris.MediaPlayer2.audit";
        widget.m_player = "spotify";
        widget.m_playing = true;
        widget.m_playingKnown = true;
        widget.m_trackLengthUs = 200000000;
        auto position = [&](qint64 ms) {
            widget.m_positionValid = true;
            widget.m_positionBaseMs = ms;
            widget.m_positionClock.invalidate();
            widget.m_trackJustChanged = false;
            widget.m_gaplessLeadMs = 0;
            widget.m_recentSeekTimer.invalidate();
        };
        position(198000);
        widget.onPlayerSeeked(500000);
        check("manual seek near end does not add one second", widget.m_gaplessLeadMs == 0);
        check("manual seek is recorded", widget.m_recentSeekTimer.isValid());
        widget.applyPlayerProperties({{"LoopStatus", "Track"}}, {});
        position(198000);
        widget.onPlayerSeeked(500000);
        check("repeat enabled does not turn early manual seek into wrap", widget.m_gaplessLeadMs == 0);
        position(200000);
        widget.onPlayerSeeked(500000);
        check("actual repeat boundary retains compensation", widget.m_gaplessLeadMs == 1000);
        widget.applyPlayerProperties({{"PlaybackStatus", "Paused"}}, {});
        check("pause resets gapless lead", widget.m_gaplessLeadMs == 0);
        widget.applyPlayerProperties({}, {"LoopStatus"});
        check("invalidated loop mode cannot imply repeat", !widget.m_repeatTrack);

        {
            const QString player = QStringLiteral("auditplayer");
            const QString service = QStringLiteral("org.mpris.MediaPlayer2.") + player;
            const QString track = QStringLiteral("Previous player's track");
            LrcApplet playerWidget(nullptr, KPluginMetaData(), {});
            playerWidget.m_player = player;
            playerWidget.m_watchedService = service;
            playerWidget.m_playing = true;
            playerWidget.m_playingKnown = true;
            playerWidget.m_trackTitle = track;
            playerWidget.setTrackInfo(track);
            playerWidget.onServiceOwnerChanged(service, QStringLiteral(":1.10"), QStringLiteral(":1.11"));
            const QVariantMap sync = playerWidget.diagnosticData().value(QStringLiteral("sync")).toMap();
            check("player replacement clears the previous owner's track and requests fresh state",
                  playerWidget.trackInfo().isEmpty() && sync.value(QStringLiteral("playbackStatus")).toString() == QStringLiteral("Unknown")
                      && playerWidget.m_watchedService == service && playerWidget.m_propertyWatcher);

            playerWidget.onServiceOwnerChanged(service, QStringLiteral(":1.11"), {});
            playerWidget.m_candidates = {player};
            playerWidget.m_busPlayers = {player};
            playerWidget.sortCandidatesByScore();
            check("player can attach again after disappearing and returning under the same name",
                  playerWidget.m_watchedService == service && playerWidget.m_propertyWatcher);

            playerWidget.m_watchedService = service;
            playerWidget.m_configuredPlayer = QStringLiteral("offlineplayer");
            playerWidget.m_candidates = {playerWidget.m_configuredPlayer};
            playerWidget.m_trackTitle = track;
            playerWidget.setTrackInfo(track);
            playerWidget.probeCandidates();
            check("lock to an unavailable player clears the formerly selected player's state",
                  playerWidget.m_watchedService.isEmpty() && playerWidget.trackInfo().isEmpty());
        }

        {
            LrcApplet pauseWidget(nullptr, KPluginMetaData(), {});
            pauseWidget.setPlaying(true, true);
            pauseWidget.setPlaying(false, true);
            check("pause starts the hide grace period", pauseWidget.m_pauseTimer.isActive());
            auto settings = pauseWidget.config().group(QStringLiteral("General"));
            settings.writeEntry("pauseHideDelay", 0);
            pauseWidget.readSettings();
            check("never hide cancels a pending pause hide", !pauseWidget.m_pauseTimer.isActive());
            settings.deleteEntry("pauseHideDelay");
        }

        {
            LrcApplet settingsWidget(nullptr, KPluginMetaData(), {});
            settingsWidget.m_player = QStringLiteral("previousplayer");
            settingsWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.previousplayer");
            settingsWidget.m_playingKnown = true;
            settingsWidget.m_trackTitle = QStringLiteral("Paused track");
            settingsWidget.setTrackInfo(settingsWidget.m_trackTitle);
            auto settings = settingsWidget.config().group(QStringLiteral("General"));
            settings.writeEntry("pauseWhenIdle", true);
            settings.writeEntry("player", QStringLiteral("offlineplayer"));
            settingsWidget.readSettings();
            check("player lock stops following a paused player even when idle polling is disabled",
                  settingsWidget.m_watchedService.isEmpty() && settingsWidget.trackInfo().isEmpty());
            settings.deleteEntry("pauseWhenIdle");
            settings.deleteEntry("player");
        }

        {
            LrcApplet stateWidget(nullptr, KPluginMetaData(), {});
            stateWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.statewidget");
            for (auto *source : stateWidget.m_pipeline->allProviders()) {
                source->setEnabled(false);
            }
            const QString playerInterface = QStringLiteral("org.mpris.MediaPlayer2.Player");
            const QVariantMap metadata{{QStringLiteral("xesam:title"), QStringLiteral("New track")}};
            stateWidget.onPlayerPropertiesChanged(playerInterface, {{QStringLiteral("Metadata"), metadata}},
                                                  {QStringLiteral("PlaybackStatus")});
            check("invalidated status preserves Metadata in the same signal and requests fresh status",
                  stateWidget.trackInfo() == QStringLiteral("New track") && stateWidget.m_propertyWatcher);
            stateWidget.onPlayerPropertiesChanged(playerInterface, {}, {QStringLiteral("Metadata")});
            check("invalidated Metadata retires the previous track until fresh state arrives",
                  stateWidget.trackInfo().isEmpty() && stateWidget.songKey().isEmpty() && stateWidget.m_propertyWatcher);
        }

        {
            int expiryNotifications = 0;
            LrcApplet expiryWidget(nullptr, KPluginMetaData(), {});
            for (auto *source : expiryWidget.m_pipeline->allProviders()) {
                source->setEnabled(false);
            }
            auto *pending = new FakeSettingsProvider;
            pending->setParent(expiryWidget.m_pipeline);
            expiryWidget.m_pipeline->registerProvider(pending);
            expiryWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.expirytest");
            expiryWidget.m_trackTitle = QStringLiteral("Expiring provisional lyrics");
            expiryWidget.m_playingKnown = true;
            expiryWidget.m_pauseHidden = true;
            Lyrics lyrics;
            lyrics.type = LyricsType::Line;
            LyricLine line;
            line.startMs = 0;
            line.endMs = 5000;
            line.text = QStringLiteral("Expiring line");
            lyrics.lines = {line};
            lyrics.validUntilMs = QDateTime::currentMSecsSinceEpoch() + 200;
            expiryWidget.onPipelineResolved(expiryWidget.m_lookupGeneration, lyrics, QStringLiteral("spicy"));
            expiryWidget.requestLyrics();
            check("pending lookup keeps the displayed paused lyrics until their deadline",
                  expiryWidget.fullLyrics() == line.text && pending->requestCalls == 1);
            QObject::connect(&expiryWidget, &LrcApplet::lyricsChanged, [&] { ++expiryNotifications; });
            check("pending lookup retains an expiry event for paused lyrics", waitFor([&] { return expiryNotifications > 0; }, 800)
                      && expiryWidget.fullLyrics().isEmpty() && pending->requestCalls == 1);
        }

        {
            int clearedBacking = 0;
            int clearedLine = 0;
            bool reportedFailure = false;
            LrcApplet failureWidget(nullptr, KPluginMetaData(), {});
            failureWidget.m_showBackingVocals = true;
            failureWidget.m_positionValid = true;
            failureWidget.m_positionBaseMs = 2000;

            Lyrics previous;
            previous.type = LyricsType::Line;
            LyricLine mainLine;
            mainLine.text = QStringLiteral("Lead vocals");
            mainLine.startMs = 1000;
            mainLine.endMs = 5000;
            auto backingLine = mainLine;
            backingLine.text = QStringLiteral("Backing vocals");
            backingLine.isBackground = true;
            previous.lines = {mainLine, backingLine};
            const quint64 generation = failureWidget.m_lookupGeneration;
            QObject::connect(&failureWidget, &LrcApplet::backingChanged, [&] {
                if (failureWidget.backingText().isEmpty()) {
                    ++clearedBacking;
                }
            });
            QObject::connect(&failureWidget, &LrcApplet::lineIndexChanged, [&] {
                if (failureWidget.lineIndex() == -1) {
                    ++clearedLine;
                }
            });
            QObject::connect(&failureWidget, &LrcApplet::lyricsChanged, [&] {
                reportedFailure = failureWidget.apiUnreachable();
            });

            failureWidget.onPipelineResolved(generation, previous, QStringLiteral("local"));
            check("refresh: previous lyrics are rendered with a selected row and backing vocals",
                  failureWidget.lineIndex() == 0 && failureWidget.backingText() == backingLine.text);
            failureWidget.onPipelineAllFailed(generation, MissingReason::Unreachable);
            check("refresh: all providers failing clears and notifies both row and backing vocals",
                  failureWidget.lineIndex() == -1 && failureWidget.backingText().isEmpty()
                      && clearedLine == 1 && clearedBacking == 1 && reportedFailure);

            failureWidget.onPipelineResolved(generation, previous, QStringLiteral("local"));
            Lyrics expired = previous;
            expired.validUntilMs = QDateTime::currentMSecsSinceEpoch() - 1;
            failureWidget.onPipelineResolved(generation, expired, QStringLiteral("spicy"));
            check("refresh: an expired API result clears and notifies both row and backing vocals",
                  failureWidget.lineIndex() == -1 && failureWidget.backingText().isEmpty()
                      && clearedLine == 2 && clearedBacking == 2 && failureWidget.activeProviderId().isEmpty());

            failureWidget.onPipelineResolved(generation, previous, QStringLiteral("local"));
            failureWidget.m_fetchingFromSpicy = true;
            failureWidget.onSpicyLoaded(failureWidget.m_spotifyTrackId, expired);
            check("refresh: an expired legacy API result clears and notifies both row and backing vocals",
                  failureWidget.lineIndex() == -1 && failureWidget.backingText().isEmpty()
                      && clearedLine == 3 && clearedBacking == 3 && failureWidget.activeProviderId().isEmpty());

            failureWidget.m_positionBaseMs = 0;
            previous.validUntilMs = QDateTime::currentMSecsSinceEpoch() + 60000;
            failureWidget.onPipelineResolved(generation, previous, QStringLiteral("spicy"));
            check("expiry: initial intro is observable before the first line", failureWidget.isIntro() && failureWidget.lineIndex() == -1);
            const int signalsBeforeExpiry = clearedLine;
            failureWidget.m_lyrics.validUntilMs = expired.validUntilMs;
            failureWidget.onLyricsExpired();
            check("expiry: a displayed intro notifies the UI when its lyrics expire",
                  !failureWidget.isIntro() && clearedLine == signalsBeforeExpiry + 1);
        }

        {
            QStringList themeWarnings;
            QQmlEngine engine;
            KLocalizedContext localization(&engine);
            engine.rootContext()->setContextObject(&localization);
            const QString literalTitle = QStringLiteral("<b>Live take</b>");
            QQmlComponent popup(&engine, QUrl::fromLocalFile(QStringLiteral(SOURCE_DIR "/contents/ui/LyricPopup.qml")));
            QScopedPointer<QObject> popupObject(popup.createWithInitialProperties({{QStringLiteral("trackInfo"), literalTitle}}));
            check("popup: loads the track header", !popupObject.isNull(), popup.errorString());
            if (popupObject) {
                const auto labels = popupObject->findChildren<QObject *>();
                const auto header = std::find_if(labels.begin(), labels.end(), [&](const QObject *label) {
                    return label->property("text").toString() == literalTitle;
                });
                check("popup: track metadata displays literal angle brackets", header != labels.end()
                      && (*header)->property("textFormat").toInt() == Qt::PlainText);
            }

            QObject::connect(&engine, &QQmlEngine::warnings, [&](const QList<QQmlError> &warnings) {
                for (const auto &warning : warnings) {
                    if (warning.description().contains(QStringLiteral("Unable to assign [undefined] to QColor"))) {
                        themeWarnings.append(warning.toString());
                    }
                }
            });
            QQmlComponent appearance(&engine, QUrl::fromLocalFile(QStringLiteral(SOURCE_DIR "/contents/ui/configAppearance.qml")));
            QScopedPointer<QObject> appearanceObject(appearance.createWithInitialProperties({{QStringLiteral("cfg_wordStyle"), 2}}));
            check("appearance: loads the highlight color controls", !appearanceObject.isNull(), appearance.errorString());
            check("appearance: highlight swatches use defined theme colors", themeWarnings.isEmpty(), themeWarnings.join(QStringLiteral("\n")));
        }

        // Expiry & Clipboard tests
        {
            widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.audit");
            widget.m_player = QStringLiteral("spotify");
            widget.m_playing = true;
            widget.m_playingKnown = true;
            widget.m_trackTitle = QStringLiteral("Spicy Track");
            widget.m_trackArtist = QStringLiteral("Spicy Artist");
            widget.m_spotifyTrackId = QStringLiteral("4cOdK2wGLETKBW3PvgPWqT");

            // Seed active Spicy lyrics with future expiry
            Lyrics spicyLyrics;
            spicyLyrics.type = LyricsType::Line;
            LyricLine line1;
            line1.text = QStringLiteral("Spicy Lyric Line 1");
            line1.startMs = 0;
            line1.endMs = 5000;
            spicyLyrics.lines.append(line1);
            spicyLyrics.attribution = QStringLiteral("Spicy Attribution");
            spicyLyrics.attributionData.provider = QStringLiteral("Spicy Lyrics");
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            spicyLyrics.validUntilMs = now + 60000; // 60s in future

            widget.m_fetchingFromSpicy = true;
            widget.onSpicyLoaded(widget.m_spotifyTrackId, spicyLyrics);

            check("spicy lyrics loaded and fromSpicyLyrics is true", widget.fromSpicyLyrics());
            check("lyricsValidUntilMs returns expiry timestamp", widget.lyricsValidUntilMs() == spicyLyrics.validUntilMs);
            check("m_expiryTimer is active for positive expiry", widget.m_expiryTimer.isActive());
            check("fullLyrics returns active lyrics", widget.fullLyrics() == QStringLiteral("Spicy Lyric Line 1"));

            // 1. Spicy copy action doesn't alter clipboard
            QClipboard *clipboard = QGuiApplication::clipboard();
            clipboard->setText(QStringLiteral("sentinel-clipboard-value"));
            widget.m_lineIndex = 0;
            widget.m_text = QStringLiteral("Spicy Lyric Line 1");
            widget.copyCurrentLine();
            check("copyCurrentLine does nothing for spicy lyrics and does not alter clipboard", clipboard->text() == QStringLiteral("sentinel-clipboard-value"));

            // 2. Expired active API clearing / read guard
            // Seed expired validity timestamp while keeping m_lyrics active in memory
            widget.m_lyrics.validUntilMs = now - 5000;
            check("read guard: isSpicyExpired() is true", widget.isSpicyExpired());
            check("read guard: text() returns empty string", widget.text().isEmpty());
            check("read guard: fullLyrics() returns empty string", widget.fullLyrics().isEmpty());
            check("read guard: attribution() returns empty string", widget.attribution().isEmpty());
            check("read guard: provider() returns empty string", widget.provider().isEmpty());
            check("read guard: fromSpicyLyrics() returns false", !widget.fromSpicyLyrics());
            check("read guard: lyricsValidUntilMs() returns 0", widget.lyricsValidUntilMs() == 0);
            check("read guard: isActive() returns false", !widget.isActive());

            // Check read guard for API deadline 0
            widget.m_lyrics.validUntilMs = 0;
            check("read guard: isSpicyExpired() is true for API deadline 0", widget.isSpicyExpired());
            check("read guard: text() returns empty string for API deadline 0", widget.text().isEmpty());
            check("read guard: fromSpicyLyrics() returns false for API deadline 0", !widget.fromSpicyLyrics());
            check("read guard: lyricsValidUntilMs() returns 0 for API deadline 0", widget.lyricsValidUntilMs() == 0);

            // Normal entrypoint / cleanup event discards m_lyrics and resets state (offline isolation)
            widget.m_watchedService.clear();
            widget.onLyricsExpired();
            check("cleanup event discards m_lyrics", widget.m_lyrics.lines.isEmpty());
            check("cleanup event resets m_fromSpicy", !widget.m_fromSpicy);
            check("cleanup event stops m_expiryTimer", !widget.m_expiryTimer.isActive());

            // 3. Pause case: active lyrics discarded on expiry even when playback is paused
            spicyLyrics.validUntilMs = now + 10000;
            widget.m_fetchingFromSpicy = true;
            widget.onSpicyLoaded(widget.m_spotifyTrackId, spicyLyrics);
            check("reloaded spicy lyrics before pause test", widget.fromSpicyLyrics());

            widget.applyPlayerProperties({{QStringLiteral("PlaybackStatus"), QStringLiteral("Paused")}}, {});
            check("playback is paused", !widget.isPlaying());

            // Expire deadline while paused (offline isolation)
            widget.m_lyrics.validUntilMs = now - 1000;
            widget.m_watchedService.clear();
            widget.onLyricsExpired();
            check("pause case: active m_lyrics discarded on expiry", widget.m_lyrics.lines.isEmpty());
            check("pause case: fullLyrics is empty", widget.fullLyrics().isEmpty());
            check("pause case: fromSpicyLyrics is false", !widget.fromSpicyLyrics());

            // 4. New track timer can't clear new data
            // Load track 1 with expiry timer armed
            widget.applyPlayerProperties({{QStringLiteral("PlaybackStatus"), QStringLiteral("Playing")}}, {});
            spicyLyrics.validUntilMs = now + 10000;
            widget.m_fetchingFromSpicy = true;
            widget.onSpicyLoaded(widget.m_spotifyTrackId, spicyLyrics);
            const quint64 track1ExpiryGeneration = widget.m_expiryGeneration;

            // Transition to new track
            widget.m_trackTitle = QStringLiteral("New Track Title");
            widget.m_spotifyTrackId = QStringLiteral("5cOdK2wGLETKBW3PvgPWqT");
            widget.resetTrackPosition(true); // increments m_lookupGeneration

            Lyrics track2Lyrics;
            track2Lyrics.type = LyricsType::Line;
            LyricLine line2;
            line2.text = QStringLiteral("New Track Lyric Line");
            line2.startMs = 0;
            line2.endMs = 4000;
            track2Lyrics.lines.append(line2);
            track2Lyrics.validUntilMs = now + 60000;

            widget.m_fetchingFromSpicy = true;
            widget.onSpicyLoaded(widget.m_spotifyTrackId, track2Lyrics);
            check("track 2 lyrics loaded", widget.fullLyrics() == QStringLiteral("New Track Lyric Line"));

            // Simulate stale track 1 timer firing with old generation (offline isolation)
            widget.m_expiryGeneration = track1ExpiryGeneration;
            widget.m_watchedService.clear();
            widget.onLyricsExpired();
            check("old timer cannot clear new track lyrics", widget.fullLyrics() == QStringLiteral("New Track Lyric Line"));
            check("track 2 lyrics remain fromSpicy", widget.fromSpicyLyrics());
            // Restore proper generation
            widget.m_expiryGeneration = widget.m_lookupGeneration;

            // 5. Reject API deadline 0 and past deadline in onSpicyLoaded with prior text, no stale visible getters
            widget.m_watchedService.clear(); // Ensure isolated/offline
            widget.m_text = QStringLiteral("Stale API Text 0");
            widget.m_word = QStringLiteral("StaleWord0");
            widget.m_wordStart = 4;
            widget.m_wordEnd = 12;
            widget.m_wordProgress = 0.6;
            widget.m_wordSynced = true;
            widget.m_fromSpicy = true;
            widget.m_expiryRetryCount = 1;

            Lyrics zeroDeadlineLyrics;
            zeroDeadlineLyrics.type = LyricsType::Line;
            LyricLine zLine;
            zLine.text = QStringLiteral("API Deadline Zero Line");
            zeroDeadlineLyrics.lines.append(zLine);
            zeroDeadlineLyrics.attribution = QStringLiteral("Zero Attribution");
            zeroDeadlineLyrics.attributionData.provider = QStringLiteral("Zero Provider");
            zeroDeadlineLyrics.validUntilMs = 0;

            widget.m_fetchingFromSpicy = true;
            widget.onSpicyLoaded(widget.m_spotifyTrackId, zeroDeadlineLyrics);

            check("reject API deadline 0: fromSpicyLyrics is false", !widget.fromSpicyLyrics());
            check("reject API deadline 0: m_fromSpicy is false", !widget.m_fromSpicy);
            check("reject API deadline 0: text() is empty", widget.text().isEmpty());
            check("reject API deadline 0: m_text is cleared", widget.m_text.isEmpty());
            check("reject API deadline 0: word() is empty", widget.word().isEmpty());
            check("reject API deadline 0: m_word is cleared", widget.m_word.isEmpty());
            check("reject API deadline 0: wordStart is 0", widget.wordStart() == 0);
            check("reject API deadline 0: wordEnd is 0", widget.wordEnd() == 0);
            check("reject API deadline 0: wordProgress is 0.0", widget.wordProgress() == 0.0);
            check("reject API deadline 0: isWordSynced is false", !widget.isWordSynced());
            check("reject API deadline 0: fullLyrics() is empty", widget.fullLyrics().isEmpty());
            check("reject API deadline 0: attribution() is empty", widget.attribution().isEmpty());
            check("reject API deadline 0: provider() is empty", widget.provider().isEmpty());
            check("reject API deadline 0: lyricsValidUntilMs is 0", widget.lyricsValidUntilMs() == 0);
            check("reject API deadline 0: m_expiryTimer is inactive", !widget.m_expiryTimer.isActive());
            check("reject API deadline 0: m_expiryRetryCount is not reset", widget.m_expiryRetryCount == 1);

            // Rejection of past deadline with prior API text in m_text
            widget.m_text = QStringLiteral("Stale API Text Past");
            widget.m_word = QStringLiteral("StaleWordPast");
            widget.m_wordStart = 5;
            widget.m_wordEnd = 14;
            widget.m_wordProgress = 0.4;
            widget.m_wordSynced = true;
            widget.m_fromSpicy = true;
            widget.m_expiryRetryCount = 1;

            Lyrics pastDeadlineLyrics;
            pastDeadlineLyrics.type = LyricsType::Line;
            LyricLine pLine;
            pLine.text = QStringLiteral("API Past Deadline Line");
            pastDeadlineLyrics.lines.append(pLine);
            pastDeadlineLyrics.attribution = QStringLiteral("Past Attribution");
            pastDeadlineLyrics.attributionData.provider = QStringLiteral("Past Provider");
            pastDeadlineLyrics.validUntilMs = now - 10000;

            widget.m_fetchingFromSpicy = true;
            widget.onSpicyLoaded(widget.m_spotifyTrackId, pastDeadlineLyrics);

            check("reject past deadline: fromSpicyLyrics is false", !widget.fromSpicyLyrics());
            check("reject past deadline: m_fromSpicy is false", !widget.m_fromSpicy);
            check("reject past deadline: text() is empty", widget.text().isEmpty());
            check("reject past deadline: m_text is cleared", widget.m_text.isEmpty());
            check("reject past deadline: word() is empty", widget.word().isEmpty());
            check("reject past deadline: m_word is cleared", widget.m_word.isEmpty());
            check("reject past deadline: wordStart is 0", widget.wordStart() == 0);
            check("reject past deadline: wordEnd is 0", widget.wordEnd() == 0);
            check("reject past deadline: wordProgress is 0.0", widget.wordProgress() == 0.0);
            check("reject past deadline: isWordSynced is false", !widget.isWordSynced());
            check("reject past deadline: fullLyrics() is empty", widget.fullLyrics().isEmpty());
            check("reject past deadline: attribution() is empty", widget.attribution().isEmpty());
            check("reject past deadline: provider() is empty", widget.provider().isEmpty());
            check("reject past deadline: lyricsValidUntilMs is 0", widget.lyricsValidUntilMs() == 0);
            check("reject past deadline: m_expiryTimer is inactive", !widget.m_expiryTimer.isActive());
            check("reject past deadline: m_expiryRetryCount is not reset", widget.m_expiryRetryCount == 1);

            // Valid payload accepts and resets retry count
            Lyrics validFutureLyrics;
            validFutureLyrics.type = LyricsType::Line;
            LyricLine vfLine;
            vfLine.text = QStringLiteral("Valid Future Line");
            validFutureLyrics.lines.append(vfLine);
            validFutureLyrics.validUntilMs = now + 60000;

            widget.m_fetchingFromSpicy = true;
            widget.onSpicyLoaded(widget.m_spotifyTrackId, validFutureLyrics);
            check("valid payload accepted: fromSpicyLyrics is true", widget.fromSpicyLyrics());
            check("valid payload accepted: m_expiryRetryCount is reset to 0", widget.m_expiryRetryCount == 0);
            check("valid payload accepted: fullLyrics returns text", widget.fullLyrics() == QStringLiteral("Valid Future Line"));
            check("valid payload accepted: m_expiryTimer is active", widget.m_expiryTimer.isActive());

            // 6. Native LRCLIB unaffected and native zero deadline still valid
            widget.clearLyrics();
            Lyrics lrclibLyrics;
            lrclibLyrics.type = LyricsType::Line;
            LyricLine lrcLine;
            lrcLine.text = QStringLiteral("LRCLIB Lyric Line");
            lrcLine.startMs = 0;
            lrcLine.endMs = 3000;
            lrclibLyrics.lines.append(lrcLine);
            lrclibLyrics.attribution = QStringLiteral("LRCLIB Attribution");
            lrclibLyrics.attributionData.provider = QStringLiteral("lrclib");
            lrclibLyrics.validUntilMs = 0; // Native LRCLIB expiry is 0

            widget.m_fetchingLrc = true;
            widget.m_lrclibKey = QStringLiteral("lrclib-test-key");
            widget.onLrclibLoaded(widget.m_lrclibKey, lrclibLyrics);

            check("native LRCLIB loaded successfully", !widget.fromSpicyLyrics());
            check("native LRCLIB lyricsValidUntilMs is 0", widget.lyricsValidUntilMs() == 0);
            check("native LRCLIB m_expiryTimer is inactive", !widget.m_expiryTimer.isActive());
            check("native LRCLIB fullLyrics returns text", widget.fullLyrics() == QStringLiteral("LRCLIB Lyric Line"));
            check("native LRCLIB isSpicyExpired is false", !widget.isSpicyExpired());

            // Native LRCLIB copyCurrentLine works and preserves copying without timestamps
            widget.m_lineIndex = 0;
            widget.m_text = QStringLiteral("[00:01] LRCLIB Lyric Line");
            check("native LRCLIB text() returns text with zero deadline", widget.text() == QStringLiteral("[00:01] LRCLIB Lyric Line"));
            widget.copyCurrentLine();
            check("native LRCLIB copyCurrentLine copies without timestamps", clipboard->text() == QStringLiteral("LRCLIB Lyric Line"));
        }

        // 7. Pipeline resolution, provisional -> upgrade progress, stale line resurrection, and allFailed
        {
            widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.audit");
            widget.m_player = QStringLiteral("spotify");
            widget.m_playing = true;
            widget.m_playingKnown = true;
            widget.m_trackTitle = QStringLiteral("Pipeline Test Track");
            widget.m_trackArtist = QStringLiteral("Pipeline Test Artist");
            widget.m_spotifyTrackId = QStringLiteral("spotify-test-id-123");
            widget.m_lookupGeneration = 10;
            widget.m_fetchingLrc = true;
            widget.m_lyricsLookupDone = false;

            const qint64 now = QDateTime::currentMSecsSinceEpoch();

            // A. Provisional Line lyrics from provider "lrclib"
            Lyrics provLyrics;
            provLyrics.type = LyricsType::Line;
            LyricLine pLine;
            pLine.text = QStringLiteral("Provisional Line Lyrics");
            pLine.startMs = 0;
            pLine.endMs = 5000;
            provLyrics.lines.append(pLine);
            provLyrics.attribution = QStringLiteral("LRCLIB attribution");
            provLyrics.attributionData.provider = QStringLiteral("lrclib");
            provLyrics.validUntilMs = 0;

            widget.onPipelineResolved(10, provLyrics, QStringLiteral("lrclib"));

            check("pipeline provisional: text is set", widget.fullLyrics() == QStringLiteral("Provisional Line Lyrics"));
            check("pipeline provisional: provider is lrclib", widget.activeProviderId() == QStringLiteral("lrclib"));
            check("pipeline provisional: fromSpicy is false", !widget.fromSpicyLyrics());
            check("pipeline provisional: isWordSynced is false", !widget.isWordSynced());
            check("pipeline provisional: fetching remains in flight", widget.m_fetchingLrc);
            check("pipeline provisional: lookupDone is false so continuing pipeline not blocked", !widget.m_lyricsLookupDone);
            check("pipeline provisional: expiry timer not active", !widget.m_expiryTimer.isActive());

            // B. Obsolete generation callback during provisional does not overwrite
            Lyrics staleGenLyrics;
            staleGenLyrics.type = LyricsType::Syllable;
            LyricLine sgLine;
            sgLine.text = QStringLiteral("Stale Generation Lyrics");
            staleGenLyrics.lines.append(sgLine);
            widget.onPipelineResolved(9, staleGenLyrics, QStringLiteral("spicy"));
            check("generation guard: stale generation rejected", widget.fullLyrics() == QStringLiteral("Provisional Line Lyrics"));
            check("generation guard: provider remains lrclib", widget.activeProviderId() == QStringLiteral("lrclib"));

            // C. Upgrade to Syllable lyrics from "spicy" with valid future deadline
            Lyrics upgradeLyrics;
            upgradeLyrics.type = LyricsType::Syllable;
            LyricLine uLine;
            uLine.text = QStringLiteral("Upgraded Syllable Lyrics");
            uLine.startMs = 0;
            uLine.endMs = 5000;
            upgradeLyrics.lines.append(uLine);
            upgradeLyrics.attribution = QStringLiteral("Spicy Community");
            upgradeLyrics.attributionData.provider = QStringLiteral("Spicy Lyrics");
            upgradeLyrics.validUntilMs = now + 60000;

            widget.onPipelineResolved(10, upgradeLyrics, QStringLiteral("spicy"));

            check("pipeline upgrade: text updated to syllable", widget.fullLyrics() == QStringLiteral("Upgraded Syllable Lyrics"));
            check("pipeline upgrade: provider upgraded to spicy", widget.activeProviderId() == QStringLiteral("spicy"));
            check("pipeline upgrade: fromSpicy is true", widget.fromSpicyLyrics());
            check("pipeline upgrade: isWordSynced is true", widget.isWordSynced());
            check("pipeline upgrade: lookupDone is true on syllable", widget.m_lyricsLookupDone);
            check("pipeline upgrade: fetching is finished", !widget.m_fetchingLrc);
            check("pipeline upgrade: expiry timer armed", widget.m_expiryTimer.isActive());
            check("pipeline upgrade: expiry timestamp valid", widget.lyricsValidUntilMs() == upgradeLyrics.validUntilMs);
            check("pipeline upgrade: expiry generation matches", widget.m_expiryGeneration == 10);

            // D. Upgrade from Spicy to a non-Spicy provider stops expiry timer and resets fromSpicy
            Lyrics amllUpgradeLyrics;
            amllUpgradeLyrics.type = LyricsType::Syllable;
            LyricLine aLine;
            aLine.text = QStringLiteral("AMLL Upgraded Lyrics");
            aLine.startMs = 0;
            aLine.endMs = 5000;
            amllUpgradeLyrics.lines.append(aLine);
            amllUpgradeLyrics.attribution = QStringLiteral("AMLL Provider");
            amllUpgradeLyrics.attributionData.provider = QStringLiteral("amll");
            amllUpgradeLyrics.validUntilMs = 0;

            widget.onPipelineResolved(10, amllUpgradeLyrics, QStringLiteral("amll"));

            check("spicy upgrade to non-spicy: provider is amll", widget.activeProviderId() == QStringLiteral("amll"));
            check("spicy upgrade to non-spicy: fromSpicy is false", !widget.fromSpicyLyrics());
            check("spicy upgrade to non-spicy: expiry timer stopped", !widget.m_expiryTimer.isActive());
            check("spicy upgrade to non-spicy: lyricsValidUntilMs is 0", widget.lyricsValidUntilMs() == 0);
            check("spicy upgrade to non-spicy: text updated", widget.fullLyrics() == QStringLiteral("AMLL Upgraded Lyrics"));

            // E. Stale line resurrection prevention on onPipelineAllFailed
            widget.m_lookupGeneration = 11;
            widget.m_fetchingLrc = true;
            widget.m_lyricsLookupDone = false;

            // Pipeline fails for all providers on generation 11
            widget.onPipelineAllFailed(11, MissingReason::NotFound);

            check("allFailed: fetching cleared", !widget.m_fetchingLrc);
            check("allFailed: activeProvider cleared", widget.activeProviderId().isEmpty());
            check("allFailed: m_lyrics cleared", widget.m_lyrics.lines.isEmpty());
            check("allFailed: fullLyrics is empty", widget.fullLyrics().isEmpty());
            check("allFailed: text() is empty", widget.text().isEmpty());
            check("allFailed: attribution is empty", widget.attribution().isEmpty());
            check("allFailed: provider is empty", widget.provider().isEmpty());
            check("allFailed: fromSpicyLyrics is false", !widget.fromSpicyLyrics());
            check("allFailed: expiry timer inactive", !widget.m_expiryTimer.isActive());

            // Simulate wordTimer ticking by calling updateWord() - must NOT resurrect old lyrics!
            widget.m_positionValid = true;
            widget.m_positionMs = 1000;
            widget.updateWord();
            check("stale line resurrection prevented: text() remains empty after updateWord", widget.text().isEmpty());
            check("stale line resurrection prevented: word() remains empty after updateWord", widget.word().isEmpty());

            // F. onPipelineLookupFinished completion handling
            widget.m_lookupGeneration = 12;
            widget.m_fetchingLrc = true;
            widget.m_lyricsLookupDone = false;
            widget.onPipelineLookupFinished(12);
            check("lookupFinished: fetching marked finished", !widget.m_fetchingLrc);
            check("lookupFinished: lookupDone marked true", widget.m_lyricsLookupDone);
        }

        // 8. Settings change entrypoint tests: provider settings vs appearance settings
        {
            // Disable all production providers persistently using config General disabledProviders
            QStringList prodDisabled;
            for (LyricsProvider *p : widget.m_pipeline->allProviders()) {
                if (p) {
                    prodDisabled.append(p->id());
                }
            }
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("disabledProviders"), prodDisabled.join(QLatin1Char(',')));

            FakeSettingsProvider &fakeProvider = *new FakeSettingsProvider;
            fakeProvider.setParent(widget.m_pipeline);
            widget.m_pipeline->registerProvider(&fakeProvider);
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("providerOrder"), QStringLiteral("settings-test"));

            widget.m_watchedService.clear();
            widget.readSettings();

            widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.audit");
            widget.m_trackTitle = QStringLiteral("Settings Test Track");
            widget.m_trackArtist = QStringLiteral("Settings Test Artist");
            widget.m_lyricsLookupDone = true;
            widget.m_lookupGeneration = 20;

            // Custom URL change re-requests
            const int callsBeforeCustom = fakeProvider.requestCalls;
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("customLyricsUrl"), QStringLiteral("https://custom.test/{title}"));
            widget.readSettings();
            check("settings: customLyricsUrl re-requests with invalidated lookupDone", !widget.m_lyricsLookupDone);
            check("settings: customLyricsUrl bumps generation", widget.m_lookupGeneration > 20);
            check("settings: customUrlConfig updated", widget.m_customUrlConfig == QStringLiteral("https://custom.test/{title}"));
            check("settings: customLyricsUrl calls fake provider", fakeProvider.requestCalls == callsBeforeCustom + 1);
            check("settings: customLyricsUrl fake provider generation matches", fakeProvider.lastGeneration == widget.m_lookupGeneration);

            // Local folder change re-requests
            widget.m_lyricsLookupDone = true;
            const quint64 genAfterCustom = widget.m_lookupGeneration;
            const int callsBeforeLocal = fakeProvider.requestCalls;
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("localLyricsFolder"), QStringLiteral("/tmp/local_lyrics_test"));
            widget.readSettings();
            check("settings: localLyricsFolder re-requests with invalidated lookupDone", !widget.m_lyricsLookupDone);
            check("settings: localLyricsFolder bumps generation", widget.m_lookupGeneration > genAfterCustom);
            check("settings: localFolderConfig updated", widget.m_localFolderConfig == QStringLiteral("/tmp/local_lyrics_test"));
            check("settings: localLyricsFolder calls fake provider", fakeProvider.requestCalls == callsBeforeLocal + 1);
            check("settings: localLyricsFolder fake provider generation matches", fakeProvider.lastGeneration == widget.m_lookupGeneration);

            // Spicy key change re-requests even when currently active
            widget.m_lyricsLookupDone = true;
            const quint64 genBeforeKey = widget.m_lookupGeneration;
            const int callsBeforeKey = fakeProvider.requestCalls;
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("spicyKey"), QStringLiteral("test-spicy-key-456"));
            widget.readSettings();
            check("settings: spicy key change re-requests with invalidated lookupDone", !widget.m_lyricsLookupDone);
            check("settings: spicy key change bumps generation", widget.m_lookupGeneration > genBeforeKey);
            check("settings: spicyKey updated", widget.m_spicyKey == QStringLiteral("test-spicy-key-456"));
            check("settings: actual key applied to m_spicy", widget.m_spicy->key() == QStringLiteral("test-spicy-key-456"));
            check("settings: spicy key change calls fake provider", fakeProvider.requestCalls == callsBeforeKey + 1);
            check("settings: spicy key change fake provider generation matches", fakeProvider.lastGeneration == widget.m_lookupGeneration);

            // Provider enable change (useSpicy false) re-requests
            widget.m_lyricsLookupDone = true;
            const quint64 genBeforeEnable = widget.m_lookupGeneration;
            const int callsBeforeEnable = fakeProvider.requestCalls;
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("useSpicyLyrics"), false);
            widget.readSettings();
            check("settings: useSpicyLyrics change re-requests with invalidated lookupDone", !widget.m_lyricsLookupDone);
            check("settings: useSpicyLyrics change bumps generation", widget.m_lookupGeneration > genBeforeEnable);
            check("settings: useSpicy is false", !widget.m_useSpicy);
            check("settings: actual enable applied to m_spicy (disabled)", !widget.m_spicy->isEnabled());
            check("settings: production spicy stays disabled via disabledProviders", !widget.m_pipeline->provider(QStringLiteral("spicy"))->isEnabled());
            check("settings: useSpicyLyrics change calls fake provider", fakeProvider.requestCalls == callsBeforeEnable + 1);
            check("settings: useSpicyLyrics change fake provider generation matches", fakeProvider.lastGeneration == widget.m_lookupGeneration);

            // Provider enable change (useSpicy true) re-requests
            widget.m_lyricsLookupDone = true;
            const quint64 genBeforeEnableTrue = widget.m_lookupGeneration;
            const int callsBeforeEnableTrue = fakeProvider.requestCalls;
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("useSpicyLyrics"), true);
            widget.readSettings();
            check("settings: useSpicyLyrics true re-requests with invalidated lookupDone", !widget.m_lyricsLookupDone);
            check("settings: useSpicyLyrics true bumps generation", widget.m_lookupGeneration > genBeforeEnableTrue);
            check("settings: useSpicy is true", widget.m_useSpicy);
            check("settings: actual enable applied to m_spicy (enabled)", widget.m_spicy->isEnabled());
            check("settings: production spicy stays disabled when useSpicy true", !widget.m_pipeline->provider(QStringLiteral("spicy"))->isEnabled());
            check("settings: useSpicyLyrics true calls fake provider", fakeProvider.requestCalls == callsBeforeEnableTrue + 1);
            check("settings: useSpicyLyrics true fake provider generation matches", fakeProvider.lastGeneration == widget.m_lookupGeneration);

            // Appearance settings changes (wordStyle, maxCharacters) must NOT re-request
            widget.m_lyricsLookupDone = true;
            const quint64 genBeforeAppearance = widget.m_lookupGeneration;
            const int callsBeforeAppearance = fakeProvider.requestCalls;
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("wordStyle"), 2);
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("maxCharacters"), 120);
            widget.readSettings();
            check("settings: appearance change does not re-request (lookupDone remains true)", widget.m_lyricsLookupDone);
            check("settings: appearance change does not bump generation", widget.m_lookupGeneration == genBeforeAppearance);
            check("settings: appearance change does not call fake provider", fakeProvider.requestCalls == callsBeforeAppearance);
        }

        // -------------------------------------------------------------
        // Backing vocals, Simultaneous highlights, Primary priority, Reset & Search metadata tests
        // -------------------------------------------------------------
        {
            // 1. Entrypoints & Default settings
            check("backing: showBackingVocals defaults to false", !widget.showBackingVocals());
            check("backing: backingText defaults to empty", widget.backingText().isEmpty());
            check("backing: backingWordStart defaults to 0", widget.backingWordStart() == 0);
            check("backing: backingWordEnd defaults to 0", widget.backingWordEnd() == 0);

            // Toggle showBackingVocals via settings without refetching providers
            widget.m_lyricsLookupDone = true;
            const quint64 genBeforeToggle = widget.m_lookupGeneration;
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), true);
            widget.readSettings();
            check("backing: showBackingVocals updated to true", widget.showBackingVocals());
            check("backing: toggle does not invalidate lookupDone", widget.m_lyricsLookupDone);
            check("backing: toggle does not bump generation", widget.m_lookupGeneration == genBeforeToggle);

            // 2. Prepare syllable test lyrics with overlapping main and backing words
            // Line: "bands (Blegh, blegh)"
            // Word 0 (main): "bands" [1000..2000ms, groupStart=0, groupEnd=5, isBackground=false]
            // Word 1 (back): "(Blegh," [1000..1500ms, groupStart=6, groupEnd=13, isBackground=true, backgroundGroup=0]
            // Word 2 (back): "blegh)" [1500..2000ms, groupStart=14, groupEnd=20, isBackground=true, backgroundGroup=0]
            LyricLine testLine;
            testLine.text = QStringLiteral("bands (Blegh, blegh)");
            testLine.startMs = 1000;
            testLine.endMs = 2500;
            testLine.isBackground = false;

            LyricWord w0;
            w0.text = QStringLiteral("bands");
            w0.startMs = 1000;
            w0.endMs = 2000;
            w0.groupStart = 0;
            w0.groupEnd = 5;
            w0.isBackground = false;
            w0.backgroundGroup = -1;

            LyricWord w1;
            w1.text = QStringLiteral("(Blegh,");
            w1.startMs = 1000;
            w1.endMs = 1500;
            w1.groupStart = 6;
            w1.groupEnd = 13;
            w1.isBackground = true;
            w1.backgroundGroup = 0;

            LyricWord w2;
            w2.text = QStringLiteral("blegh)");
            w2.startMs = 1500;
            w2.endMs = 2000;
            w2.groupStart = 14;
            w2.groupEnd = 20;
            w2.isBackground = true;
            w2.backgroundGroup = 0;

            testLine.words = {w0, w1, w2};

            Lyrics testLyrics;
            testLyrics.type = LyricsType::Syllable;
            testLyrics.lines = {testLine};

            widget.m_lyrics = testLyrics;
            widget.m_wordSynced = true;
            widget.m_positionValid = true;
            widget.m_playing = true;
            widget.m_playingKnown = true;
            widget.m_pauseHidden = false;
            widget.m_positionClock.invalidate();
            widget.m_gaplessLeadMs = 0;
            widget.m_lyricOffset = 0;

            // 3. Test primary priority in legacy mode (showBackingVocals = false)
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), false);
            widget.readSettings();
            widget.m_positionBaseMs = 1200; // at 1200ms, both w0 (main) and w1 (back) are active
            widget.updateWord();

            check("legacy: full line text displayed", widget.text() == QStringLiteral("bands (Blegh, blegh)"));
            check("legacy: primary priority selects main word", widget.word() == QStringLiteral("bands"));
            check("legacy: main word start is 0", widget.wordStart() == 0);
            check("legacy: main word end is 5", widget.wordEnd() == 5);
            check("legacy: backingText is empty", widget.backingText().isEmpty());
            check("legacy: backingWordStart is 0", widget.backingWordStart() == 0);
            check("legacy: backingWordEnd is 0", widget.backingWordEnd() == 0);

            // 4. Test SIMULTANEOUS & independent highlights (showBackingVocals = true)
            widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), true);
            widget.readSettings();

            // At 1200ms: Word 0 ("bands") and Word 1 ("(Blegh,") are both singing
            widget.m_positionBaseMs = 1200;
            widget.updateWord();

            check("separate: main text excludes bg range", widget.text() == QStringLiteral("bands"));
            check("separate: main word is bands", widget.word() == QStringLiteral("bands"));
            check("separate: main wordStart is 0", widget.wordStart() == 0);
            check("separate: main wordEnd is 5", widget.wordEnd() == 5);
            check("separate: backingText is (Blegh, blegh)", widget.backingText() == QStringLiteral("(Blegh, blegh)"));
            check("separate: backingWordStart is 0", widget.backingWordStart() == 0);
            check("separate: backingWordEnd is 7 for (Blegh,", widget.backingWordEnd() == 7);

            // At 1700ms: Word 0 ("bands") is still singing, and Word 2 ("blegh)") is singing
            widget.m_positionBaseMs = 1700;
            widget.updateWord();

            check("simultaneous: main word remains bands", widget.word() == QStringLiteral("bands"));
            check("simultaneous: backingWordStart advances to 8", widget.backingWordStart() == 8);
            check("simultaneous: backingWordEnd advances to 14 for blegh)", widget.backingWordEnd() == 14);

            // 5. Test Bg-only line sets active true
            LyricLine bgOnlyLine;
            bgOnlyLine.text = QStringLiteral("(Backing Only)");
            bgOnlyLine.startMs = 3000;
            bgOnlyLine.endMs = 4000;
            bgOnlyLine.isBackground = true;
            LyricWord bgW;
            bgW.text = QStringLiteral("(Backing Only)");
            bgW.startMs = 3000;
            bgW.endMs = 4000;
            bgW.groupStart = 0;
            bgW.groupEnd = 14;
            bgW.isBackground = true;
            bgOnlyLine.words = {bgW};

            testLyrics.lines.append(bgOnlyLine);
            widget.m_lyrics = testLyrics;
            widget.m_positionBaseMs = 3500;
            widget.updateWord();

            check("bg-only: main text is empty", widget.text().isEmpty());
            check("bg-only: backingText has content", widget.backingText() == QStringLiteral("(Backing Only)"));
            check("bg-only: active is true when bg-only and experimental nonempty", widget.isActive());

            // 6. Test pause reset, track change, outro, expiry clears backing
            widget.m_playing = false;
            widget.m_playingKnown = true;
            widget.onPauseTimeout();
            check("pause reset: backingText cleared", widget.backingText().isEmpty());
            check("pause reset: backingWordStart is 0", widget.backingWordStart() == 0);
            check("pause reset: backingWordEnd is 0", widget.backingWordEnd() == 0);

            // Restore position and playing state explicitly before later cases
            widget.m_playing = true;
            widget.m_playingKnown = true;
            widget.m_pauseHidden = false;
            widget.m_positionClock.invalidate();
            widget.m_gaplessLeadMs = 0;
            widget.m_lyricOffset = 0;
            widget.m_positionBaseMs = 1200;
            widget.updateWord();
            check("restore: backingText restored", !widget.backingText().isEmpty());

            widget.clearDisplay();
            check("clearDisplay: backingText cleared", widget.backingText().isEmpty());

            // 7. Test search metadata normalization in requestLyrics and refresh
            {
                TrackMetadata rawMeta;
                rawMeta.title = QStringLiteral("Song Title (Official Video) [4K]");
                rawMeta.artist = QStringLiteral("Artist Name - Topic");
                rawMeta.url = QStringLiteral("file:///home/user/Music/song.mp3");

                TrackMetadata normMeta = rawMeta;
                normalizeTrackMetadata(&normMeta);

                check("normalization: title cleaned", normMeta.title == QStringLiteral("Song Title"), normMeta.title);
                check("normalization: artist cleaned", normMeta.artist == QStringLiteral("Artist Name"), normMeta.artist);
                check("normalization: url preserved for local file match", normMeta.url == rawMeta.url);

                widget.m_trackTitle = rawMeta.title;
                widget.m_trackArtist = rawMeta.artist;
                widget.m_trackUrl = rawMeta.url;

                // Test that requestLyrics does not mutate displayed raw title/artist
                widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.mock");
                widget.m_lyricsLookupDone = false;
                widget.requestLyrics();

                check("requestLyrics: displayed title unmutated", widget.m_trackTitle == rawMeta.title);
                check("requestLyrics: displayed artist unmutated", widget.m_trackArtist == rawMeta.artist);
            }

            // 8. Regression (1): BG paragraph starts later than primary main line (main 0..5000, bg 1000..3000 at 1500 => BOTH active)
            {
                LyricLine mainLine0;
                mainLine0.text = QStringLiteral("Primary Main Line");
                mainLine0.startMs = 0;
                mainLine0.endMs = 5000;
                mainLine0.isBackground = false;

                LyricWord mw0;
                mw0.text = QStringLiteral("Primary");
                mw0.startMs = 0;
                mw0.endMs = 2500;
                mw0.groupStart = 0;
                mw0.groupEnd = 7;
                mw0.isBackground = false;
                mainLine0.words = {mw0};

                LyricLine bgLine1;
                bgLine1.text = QStringLiteral("(Backing Later Paragraph)");
                bgLine1.startMs = 1000;
                bgLine1.endMs = 3000;
                bgLine1.isBackground = true;

                LyricWord bw1;
                bw1.text = QStringLiteral("(Backing Later Paragraph)");
                bw1.startMs = 1000;
                bw1.endMs = 3000;
                bw1.groupStart = 0;
                bw1.groupEnd = 25;
                bw1.isBackground = true;
                bgLine1.words = {bw1};

                Lyrics overlapLyrics;
                overlapLyrics.type = LyricsType::Syllable;
                overlapLyrics.lines = {mainLine0, bgLine1};

                widget.m_lyrics = overlapLyrics;
                widget.m_wordSynced = true;
                widget.m_positionValid = true;
                widget.m_playing = true;
                widget.m_playingKnown = true;
                widget.m_pauseHidden = false;
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), true);
                widget.readSettings();

                widget.m_positionBaseMs = 1500;
                widget.updateWord();

                check("regression 1: main line active at 1500ms", widget.text() == QStringLiteral("Primary Main Line"));
                check("regression 1: bg line active at 1500ms", widget.backingText() == QStringLiteral("(Backing Later Paragraph)"));
                check("regression 1: both active", widget.isActive());
            }

            // 9. Regression (2): Legacy mode single wordAt (main ends 1000, bg 900..1500, at 1050 picks bg)
            {
                LyricLine legLine;
                legLine.text = QStringLiteral("main (back)");
                legLine.startMs = 800;
                legLine.endMs = 2000;
                legLine.isBackground = false;

                LyricWord mw;
                mw.text = QStringLiteral("main");
                mw.startMs = 800;
                mw.endMs = 1000;
                mw.groupStart = 0;
                mw.groupEnd = 4;
                mw.isBackground = false;

                LyricWord bw;
                bw.text = QStringLiteral("(back)");
                bw.startMs = 900;
                bw.endMs = 1500;
                bw.groupStart = 5;
                bw.groupEnd = 11;
                bw.isBackground = true;

                legLine.words = {mw, bw};

                Lyrics legLyrics;
                legLyrics.type = LyricsType::Syllable;
                legLyrics.lines = {legLine};

                widget.m_lyrics = legLyrics;
                widget.m_wordSynced = true;
                widget.m_playing = true;
                widget.m_playingKnown = true;
                widget.m_pauseHidden = false;
                widget.m_gaplessLeadMs = 0;
                widget.m_lyricOffset = 0;
                widget.m_positionClock.invalidate();
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), false);
                widget.readSettings();

                // updateWord subtracts 90ms audio lead compensation, so setting base 1140 yields effective 1050ms
                widget.m_positionBaseMs = 1140;
                widget.updateWord();

                check("regression 2: effective position is 1050ms", widget.m_positionMs == 1050, QString::number(widget.m_positionMs));
                check("regression 2: legacy picks active bg at 1050ms", widget.word() == QStringLiteral("(back)"));
                check("regression 2: legacy wordStart is 5", widget.wordStart() == 5);
                check("regression 2: legacy wordEnd is 11", widget.wordEnd() == 11);
            }

            // 10. Regression (3): Multiple simultaneous nested BG groups in same line
            {
                LyricLine multiLine;
                multiLine.text = QStringLiteral("main (first) (second)");
                multiLine.startMs = 1000;
                multiLine.endMs = 3000;
                multiLine.isBackground = false;

                LyricWord mw;
                mw.text = QStringLiteral("main");
                mw.startMs = 1000;
                mw.endMs = 3000;
                mw.groupStart = 0;
                mw.groupEnd = 4;
                mw.isBackground = false;

                LyricWord bg1;
                bg1.text = QStringLiteral("(first)");
                bg1.startMs = 1000;
                bg1.endMs = 1500;
                bg1.groupStart = 5;
                bg1.groupEnd = 12;
                bg1.isBackground = true;
                bg1.backgroundGroup = 0;

                LyricWord bg2;
                bg2.text = QStringLiteral("(second)");
                bg2.startMs = 1500;
                bg2.endMs = 2000;
                bg2.groupStart = 13;
                bg2.groupEnd = 21;
                bg2.isBackground = true;
                bg2.backgroundGroup = 1;

                multiLine.words = {mw, bg1, bg2};

                Lyrics multiLyrics;
                multiLyrics.type = LyricsType::Syllable;
                multiLyrics.lines = {multiLine};

                widget.m_lyrics = multiLyrics;
                widget.m_wordSynced = true;
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), true);
                widget.readSettings();

                // At 1200ms: phrase 0 (first) is active
                widget.m_positionBaseMs = 1200;
                widget.updateWord();
                check("regression 3: phrase 0 text is (first)", widget.backingText() == QStringLiteral("(first)"));
                check("regression 3: phrase 0 wordStart is 0", widget.backingWordStart() == 0);
                check("regression 3: phrase 0 wordEnd is 7", widget.backingWordEnd() == 7);

                // At 1700ms: phrase 1 (second) is active
                widget.m_positionBaseMs = 1700;
                widget.updateWord();
                check("regression 3: phrase 1 text is (second)", widget.backingText() == QStringLiteral("(second)"));
                check("regression 3: phrase 1 wordStart is 0", widget.backingWordStart() == 0);
                check("regression 3: phrase 1 wordEnd is 8", widget.backingWordEnd() == 8);
            }

            // 11. Regression (4): Bg-only line end clears active
            {
                LyricLine bgOnly;
                bgOnly.text = QStringLiteral("(Outro Backing)");
                bgOnly.startMs = 1000;
                bgOnly.endMs = 2000;
                bgOnly.isBackground = true;

                LyricWord bw;
                bw.text = QStringLiteral("(Outro Backing)");
                bw.startMs = 1000;
                bw.endMs = 2000;
                bw.groupStart = 0;
                bw.groupEnd = 15;
                bw.isBackground = true;
                bgOnly.words = {bw};

                Lyrics bgOnlyLyrics;
                bgOnlyLyrics.type = LyricsType::Syllable;
                bgOnlyLyrics.lines = {bgOnly};

                widget.m_lyrics = bgOnlyLyrics;
                widget.m_wordSynced = true;
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), true);
                widget.readSettings();

                widget.m_positionBaseMs = 1500;
                widget.updateWord();
                check("regression 4: bg active at 1500", widget.isActive());
                check("regression 4: backingText at 1500", widget.backingText() == QStringLiteral("(Outro Backing)"));

                // Seek/advance past bg line end
                widget.m_positionBaseMs = 2500;
                widget.updateWord();
                check("regression 4: backingText cleared after bg only line ends", widget.backingText().isEmpty());
                check("regression 4: active false after bg only line ends", !widget.isActive());
            }

            {
                // Regression 5: Repeated lines with identical main and backing lyrics (Playboi Carti - Stop Breathing)
                LyricWord w1_1;
                w1_1.text = QStringLiteral("I take");
                w1_1.startMs = 1000;
                w1_1.endMs = 2000;
                w1_1.groupStart = 0;
                w1_1.groupEnd = 6;
                w1_1.isBackground = false;

                LyricWord w1_bg;
                w1_bg.text = QStringLiteral("(Yeah)");
                w1_bg.startMs = 2200;
                w1_bg.endMs = 2800;
                w1_bg.groupStart = 7;
                w1_bg.groupEnd = 13;
                w1_bg.isBackground = true;
                w1_bg.backgroundGroup = 0;

                LyricLine line1;
                line1.text = QStringLiteral("I take (Yeah)");
                line1.startMs = 1000;
                line1.endMs = 3000;
                line1.isBackground = false;
                line1.words = {w1_1, w1_bg};

                LyricWord w2_1;
                w2_1.text = QStringLiteral("I take");
                w2_1.startMs = 3000;
                w2_1.endMs = 4000;
                w2_1.groupStart = 0;
                w2_1.groupEnd = 6;
                w2_1.isBackground = false;

                LyricWord w2_bg;
                w2_bg.text = QStringLiteral("(Yeah)");
                w2_bg.startMs = 4200;
                w2_bg.endMs = 4800;
                w2_bg.groupStart = 7;
                w2_bg.groupEnd = 13;
                w2_bg.isBackground = true;
                w2_bg.backgroundGroup = 0;

                LyricLine line2;
                line2.text = QStringLiteral("I take (Yeah)");
                line2.startMs = 3000;
                line2.endMs = 5000;
                line2.isBackground = false;
                line2.words = {w2_1, w2_bg};

                Lyrics cartiLyrics;
                cartiLyrics.type = LyricsType::Syllable;
                cartiLyrics.lines = {line1, line2};

                widget.m_lyrics = cartiLyrics;
                widget.m_wordSynced = true;
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("showBackingVocals"), true);
                widget.readSettings();

                // Position in line 1 during backing vocal (Yeah)
                widget.m_positionBaseMs = 2500;
                widget.updateWord();
                check("regression 5: line 1 index is 0", widget.lineIndex() == 0);
                check("regression 5: line 1 text matches", widget.text() == QStringLiteral("I take"));
                check("regression 5: line 1 backingText matches", widget.backingText() == QStringLiteral("(Yeah)"));
                check("regression 5: line 1 backingWordEnd is positive (sung)", widget.backingWordEnd() > 0);

                // Position advances to line 2 during first main word "I", before backing vocal
                widget.m_positionBaseMs = 3200;
                widget.updateWord();
                check("regression 5: line 2 index is 1", widget.lineIndex() == 1);
                check("regression 5: line 2 text matches", widget.text() == QStringLiteral("I take"));
                check("regression 5: line 2 backingText matches", widget.backingText() == QStringLiteral("(Yeah)"));
                check("regression 5: line 2 backingWordEnd reset to 0 before backing sung", widget.backingWordEnd() == 0);
            }

            // Regression 6: hasLyrics, isIntro, isBreak logic
            {
                LyricLine lineA;
                lineA.text = QStringLiteral("Intro track line 1");
                lineA.startMs = 15000;
                lineA.endMs = 20000;

                LyricLine lineB;
                lineB.text = QStringLiteral("Track line 2 after break");
                lineB.startMs = 30000;
                lineB.endMs = 35000;

                Lyrics trackLyrics;
                trackLyrics.type = LyricsType::Line;
                trackLyrics.lines = {lineA, lineB};

                widget.m_lyrics = trackLyrics;

                // Before line 1 (intro at 5000ms)
                widget.m_positionBaseMs = 5000;
                widget.updateWord();
                check("regression 6: intro hasLyrics is true", widget.hasLyrics());
                check("regression 6: isIntro is true at 5s", widget.isIntro());
                check("regression 6: isBreak is false at 5s", !widget.isBreak());
                check("regression 6: text is empty during intro", widget.text().isEmpty());

                // Line 1 actively playing at 16000ms
                widget.m_positionBaseMs = 16000;
                widget.updateWord();
                check("regression 6: isIntro is false during line 1", !widget.isIntro());
                check("regression 6: isBreak is false during line 1", !widget.isBreak());
                check("regression 6: lineIndex is 0", widget.lineIndex() == 0);

                // Instrumental break at 25000ms (between line 1 and line 2, gap is 10s >= 2.5s, > 1.2s grace)
                widget.m_positionBaseMs = 25000;
                widget.updateWord();
                check("regression 6: isIntro is false during break", !widget.isIntro());
                check("regression 6: isBreak is true during break", widget.isBreak());
                check("regression 6: lineIndex is -1 during break", widget.lineIndex() == -1);

                // Line 2 actively playing at 31000ms
                widget.m_positionBaseMs = 31000;
                widget.updateWord();
                check("regression 6: isIntro is false during line 2", !widget.isIntro());
                check("regression 6: isBreak is false during line 2", !widget.isBreak());
                check("regression 6: lineIndex is 1", widget.lineIndex() == 1);
            }

            // Regression 7: discard lyrics this time, restore lyrics, and reset on track change
            {
                LyricLine lineA;
                lineA.text = QStringLiteral("Test line for discard");
                lineA.startMs = 5000;
                lineA.endMs = 15000;

                Lyrics trackLyrics;
                trackLyrics.type = LyricsType::Line;
                trackLyrics.lines = {lineA};

                widget.m_trackTitle = QStringLiteral("Discard Song");
                widget.m_lyrics = trackLyrics;
                widget.m_positionBaseMs = 6000;
                widget.updateWord();

                check("regression 7: initial hasLyrics is true", widget.hasLyrics());
                check("regression 7: initial isLyricsDiscarded is false", !widget.isLyricsDiscarded());
                check("regression 7: text is active", !widget.text().isEmpty());

                // Discard lyrics for current track
                widget.discardCurrentLyrics();
                check("regression 7: isLyricsDiscarded is true", widget.isLyricsDiscarded());
                check("regression 7: hasLyrics is false after discard", !widget.hasLyrics());
                check("regression 7: text is empty after discard", widget.text().isEmpty());

                // Restore lyrics
                widget.restoreCurrentLyrics();
                check("regression 7: isLyricsDiscarded is false after restore", !widget.isLyricsDiscarded());
                check("regression 7: hasLyrics is true after restore", widget.hasLyrics());
                check("regression 7: text is restored", !widget.text().isEmpty());

                // Toggle discard
                widget.toggleDiscardCurrentLyrics();
                check("regression 7: toggleDiscardCurrentLyrics sets discarded", widget.isLyricsDiscarded());
                check("regression 7: hasLyrics is false after toggle", !widget.hasLyrics());

                // Track change resets discarded state
                QVariantMap nextMeta;
                nextMeta.insert(QStringLiteral("xesam:title"), QStringLiteral("Next Song"));
                nextMeta.insert(QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Artist")});
                widget.applyMetadata(nextMeta);
                check("regression 7: track change resets isLyricsDiscarded", !widget.isLyricsDiscarded());

                // showNoteDuringPauses check
                check("regression 7: showNoteDuringPauses default is false", !widget.showNoteDuringPauses());
            }

            // Regression 8: Spicy expiry after Discard -> Restore & saved copy expiration
            {
                widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.audit");
                widget.m_player = QStringLiteral("spotify");
                widget.m_playing = true;
                widget.m_playingKnown = true;
                widget.m_trackTitle = QStringLiteral("Expiry Track");
                widget.m_trackArtist = QStringLiteral("Expiry Artist");
                widget.m_spotifyTrackId = QStringLiteral("track_expiry_1");

                Lyrics spicy;
                spicy.type = LyricsType::Line;
                LyricLine l1;
                l1.text = QStringLiteral("Expiring line");
                l1.startMs = 0;
                l1.endMs = 10000;
                spicy.lines.append(l1);
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                spicy.validUntilMs = now + 50000;

                widget.m_fetchingFromSpicy = true;
                widget.onSpicyLoaded(widget.m_spotifyTrackId, spicy);
                check("regression 8: spicy loaded initially", widget.fromSpicyLyrics());
                check("regression 8: expiry timer active", widget.m_expiryTimer.isActive());

                // Discard
                widget.discardCurrentLyrics();
                check("regression 8: lyrics discarded", widget.isLyricsDiscarded());
                check("regression 8: m_lyrics empty after discard", !widget.hasLyrics());

                // Restore
                widget.restoreCurrentLyrics();
                check("regression 8: lyrics restored", !widget.isLyricsDiscarded());
                check("regression 8: hasLyrics true after restore", widget.hasLyrics());
                check("regression 8: m_expiryGeneration synced to m_lookupGeneration", widget.m_expiryGeneration == widget.m_lookupGeneration);
                check("regression 8: expiry timer active after restore", widget.m_expiryTimer.isActive());

                // Simulate expiry trigger (reach deadline)
                widget.m_lyrics.validUntilMs = now - 1000;
                widget.m_watchedService.clear(); // offline isolation
                widget.onLyricsExpired();
                check("regression 8: onLyricsExpired drops lyrics after discard->restore", !widget.hasLyrics());
                check("regression 8: fromSpicyLyrics is false after expiry", !widget.fromSpicyLyrics());

                // Saved copy expiration before restore
                widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.audit");
                spicy.validUntilMs = now + 50000;
                widget.m_fetchingFromSpicy = true;
                widget.onSpicyLoaded(widget.m_spotifyTrackId, spicy);
                check("regression 8: spicy reloaded", widget.hasLyrics());

                widget.discardCurrentLyrics();
                check("regression 8: discarded again", widget.isLyricsDiscarded());

                // Expire the saved discarded copy while discarded
                widget.m_discardedLyrics.validUntilMs = now - 5000;
                check("regression 8: isDiscardedSpicyExpired is true", widget.isDiscardedSpicyExpired());

                // Restoring expired copy must not restore it, and must clear it
                widget.restoreCurrentLyrics();
                check("regression 8: expired saved copy not restored", !widget.hasLyrics());
                check("regression 8: discarded copy cleared after restore attempt", !widget.m_discardedLyrics.isUsable());
                check("regression 8: lookup requested afresh", !widget.m_lyricsLookupDone);

                // Expiry cleanup clears discarded copy if expiry happens
                widget.m_discardedFromSpicy = true;
                widget.m_discardedLyrics = spicy;
                widget.m_lyrics = spicy;
                widget.m_fromSpicy = true;
                widget.m_expiryGeneration = widget.m_lookupGeneration;
                widget.handleLyricsExpired();
                check("regression 8: handleLyricsExpired clears discarded copy", !widget.m_discardedLyrics.isUsable());
                check("regression 8: handleLyricsExpired clears m_discardedFromSpicy", !widget.m_discardedFromSpicy);
            }

            // Regression 9: Blacklist & disabled provider bypass via Discard -> Blacklist / Disable -> Restore
            {
                widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.audit");
                widget.m_player = QStringLiteral("spotify");
                widget.m_trackTitle = QStringLiteral("Blacklist Bypass Song");
                widget.m_trackArtist = QStringLiteral("Blacklist Artist");

                LyricLine blLine;
                blLine.text = QStringLiteral("Sensitive Lyrics");
                blLine.startMs = 0;
                blLine.endMs = 10000;
                Lyrics normalLyrics;
                normalLyrics.type = LyricsType::Line;
                normalLyrics.lines.append(blLine);

                widget.m_lyrics = normalLyrics;
                widget.m_lyricsLookupDone = true;
                widget.m_text = blLine.text;
                check("regression 9: lyrics loaded initially", widget.hasLyrics());

                // Discard
                widget.discardCurrentLyrics();
                check("regression 9: discarded", widget.isLyricsDiscarded());

                // Blacklist current track while discarded
                widget.addBlacklistTrack(QStringLiteral("Blacklist Artist - Blacklist Bypass Song"));
                check("regression 9: track is now blacklisted", widget.isCurrentTrackBlacklisted());
                check("regression 9: discarded copy purged on blacklist", !widget.m_discardedLyrics.isUsable());

                // Attempt to restore
                widget.restoreCurrentLyrics();
                check("regression 9: restore does not return blacklisted lyrics", !widget.hasLyrics());
                check("regression 9: discarded lyrics remain cleared", !widget.m_discardedLyrics.isUsable());
                check("regression 9: isLyricsDiscarded reset to false", !widget.isLyricsDiscarded());

                // Clean blacklist for provider test
                widget.clearBlacklist();
                check("regression 9: blacklist cleared", !widget.isCurrentTrackBlacklisted());

                // Test disabled provider: discarded copy from provider that gets disabled
                widget.m_lyrics = normalLyrics;
                widget.m_activeProviderId = QStringLiteral("custom");
                widget.discardCurrentLyrics();
                check("regression 9: custom provider lyrics discarded", widget.isLyricsDiscarded());

                // Disable provider
                if (widget.m_pipeline) {
                    LyricsProvider *p = widget.m_pipeline->provider(QStringLiteral("custom"));
                    if (p) {
                        p->setEnabled(false);
                    }
                }
                // Restore
                widget.restoreCurrentLyrics();
                check("regression 9: disabled provider copy not restored", !widget.hasLyrics());
                check("regression 9: discarded copy cleared", !widget.m_discardedLyrics.isUsable());
                check("regression 9: fresh request triggered", !widget.m_lyricsLookupDone);

                // Re-enable provider
                if (widget.m_pipeline) {
                    LyricsProvider *p = widget.m_pipeline->provider(QStringLiteral("custom"));
                    if (p) {
                        p->setEnabled(true);
                    }
                }
            }

            // Regression 10: Frozen backing vocals with fadeTransition & Rewind within line (QML & signals)
            {
                QQmlEngine engine;
                engine.rootContext()->setContextProperty(QStringLiteral("Plasmoid"), &widget);

                QQmlComponent component(&engine);
                component.setData(QByteArrayLiteral(R"qml(
                    import QtQuick
                    Item {
                        id: root
                        property string lyricText: Plasmoid.text
                        property string backingText: Plasmoid.backingText
                        property bool hasLyrics: Plasmoid.hasLyrics
                        property string displayedLyric: lyricText
                        property string displayedBacking: backingText
                        property int sungEnd: (Plasmoid.sungEnd !== undefined ? Plasmoid.sungEnd : 0)
                        property int backingSungEnd: (Plasmoid.backingSungEnd !== undefined ? root.stripOuterBrackets(root.backingText, 0, Plasmoid.backingSungEnd).end : 0)

                        function stripOuterBrackets(str, bStart, bEnd) {
                            if (!str || str.length === 0) return { text: "", start: 0, end: 0 };
                            var s = 0;
                            while (s < str.length && str.charAt(s) === ' ') s++;
                            if (s < str.length && (str.charAt(s) === '(' || str.charAt(s) === '[')) {
                                s++;
                                while (s < str.length && str.charAt(s) === ' ') s++;
                            }
                            var trailing = str.length;
                            while (trailing > s && str.charAt(trailing - 1) === ' ') trailing--;
                            if (trailing > s && (str.charAt(trailing - 1) === ')' || str.charAt(trailing - 1) === ']')) {
                                trailing--;
                                while (trailing > s && str.charAt(trailing - 1) === ' ') trailing--;
                            }
                            var text = str.substring(s, trailing);
                            var adjStart = Math.max(0, Math.min((bStart !== undefined ? bStart : 0) - s, text.length));
                            var adjEnd = Math.max(adjStart, Math.min((bEnd !== undefined ? bEnd : 0) - s, text.length));
                            return { text: text, start: adjStart, end: adjEnd };
                        }

                        function formatCompactLine(lineText) {
                            var text = lineText !== undefined ? lineText : lyricText;
                            if (Plasmoid.wordStyle === 4) {
                                if (!Plasmoid.wordSynced) return "<white>" + text + "</white>";
                                var sungBoundary = Math.max(0, Math.min(root.sungEnd, text.length));
                                if (sungBoundary <= 0) return "<gray>" + text + "</gray>";
                                if (sungBoundary >= text.length) return "<white>" + text + "</white>";
                                return "<white>" + text.substring(0, sungBoundary) + "</white><gray>" + text.substring(sungBoundary) + "</gray>";
                            }
                            return text;
                        }

                        function formatBackingLine(text) {
                            var str = text !== undefined ? text : root.displayedBacking;
                            if (!str || str.length === 0) return "";
                            var stripped = stripOuterBrackets(str, 0, root.backingSungEnd);
                            var visibleText = stripped.text;
                            if (Plasmoid.wordStyle === 4) {
                                var bgSungBoundary = Math.max(0, Math.min(root.backingSungEnd, visibleText.length));
                                if (bgSungBoundary <= 0) return "<faint>" + visibleText + "</faint>";
                                if (bgSungBoundary >= visibleText.length) return "<white>" + visibleText + "</white>";
                                return "<white>" + visibleText.substring(0, bgSungBoundary) + "</white><faint>" + visibleText.substring(bgSungBoundary) + "</faint>";
                            }
                            return visibleText;
                        }

                        Connections {
                            target: Plasmoid
                            function onWordChanged() {
                                if (Plasmoid.sungEnd !== undefined) {
                                    root.sungEnd = Plasmoid.sungEnd;
                                } else {
                                    root.sungEnd = (Plasmoid.wordEnd !== undefined ? Plasmoid.wordEnd : 0);
                                }
                            }
                            function onBackingChanged() {
                                if (Plasmoid.backingSungEnd !== undefined) {
                                    var stripped = root.stripOuterBrackets(root.displayedBacking, 0, Plasmoid.backingSungEnd);
                                    root.backingSungEnd = stripped.end;
                                } else {
                                    var be = Plasmoid.backingWordEnd !== undefined ? Plasmoid.backingWordEnd : 0;
                                    var stripped = root.stripOuterBrackets(root.displayedBacking, 0, be);
                                    root.backingSungEnd = stripped.end;
                                }
                            }
                        }

                        Connections {
                            target: root
                            function onBackingTextChanged() {
                                root.displayedBacking = root.backingText;
                                if (Plasmoid.backingSungEnd !== undefined) {
                                    var stripped = root.stripOuterBrackets(root.backingText, 0, Plasmoid.backingSungEnd);
                                    root.backingSungEnd = stripped.end;
                                }
                            }
                            function onLyricTextChanged() {
                                root.displayedLyric = root.lyricText;
                            }
                        }
                    }
                )qml"), QUrl());

                QScopedPointer<QObject> qmlRoot(component.create());
                check("regression 10: QML component created", !qmlRoot.isNull());

                if (qmlRoot) {
                    widget.m_showBackingVocals = true;
                    widget.m_fadeTransition = true;
                    widget.m_active = true;

                    // A: Backing phrase changes within same main line while fadeTransition is true
                    LyricLine lineWithPhrases;
                    lineWithPhrases.text = QStringLiteral("Main vocal line (first backing) (second backing)");
                    lineWithPhrases.startMs = 1000;
                    lineWithPhrases.endMs = 20000;
                    lineWithPhrases.isBackground = false;

                    LyricWord mw1; mw1.text = QStringLiteral("Main"); mw1.startMs = 1000; mw1.endMs = 3000; mw1.textStart = 0; mw1.textEnd = 4;
                    LyricWord mw2; mw2.text = QStringLiteral("vocal"); mw2.startMs = 3000; mw2.endMs = 5000; mw2.textStart = 5; mw2.textEnd = 10;
                    LyricWord mw3; mw3.text = QStringLiteral("line"); mw3.startMs = 5000; mw3.endMs = 7000; mw3.textStart = 11; mw3.textEnd = 15;

                    LyricWord bw1; bw1.text = QStringLiteral("(first"); bw1.startMs = 8000; bw1.endMs = 10000; bw1.textStart = 16; bw1.textEnd = 22; bw1.isBackground = true;
                    LyricWord bw2; bw2.text = QStringLiteral("backing)"); bw2.startMs = 10000; bw2.endMs = 12000; bw2.textStart = 23; bw2.textEnd = 31; bw2.isBackground = true;

                    LyricWord bw3; bw3.text = QStringLiteral("(second"); bw3.startMs = 14000; bw3.endMs = 16000; bw3.textStart = 32; bw3.textEnd = 39; bw3.isBackground = true;
                    LyricWord bw4; bw4.text = QStringLiteral("backing)"); bw4.startMs = 16000; bw4.endMs = 18000; bw4.textStart = 40; bw4.textEnd = 48; bw4.isBackground = true;

                    lineWithPhrases.words = {mw1, mw2, mw3, bw1, bw2, bw3, bw4};

                    Lyrics phraseLyrics;
                    phraseLyrics.type = LyricsType::Syllable;
                    phraseLyrics.lines = {lineWithPhrases};

                    widget.m_lyrics = phraseLyrics;
                    widget.m_wordSynced = true;
                    widget.m_positionBaseMs = 8500; // inside first backing phrase
                    widget.m_positionValid = true;
                    widget.m_positionClock.invalidate();

                    int backingChangedSignalCount = 0;
                    QObject::connect(&widget, &LrcApplet::backingChanged, qmlRoot.data(), [&]() {
                        backingChangedSignalCount++;
                    });

                    widget.updateWord();

                    check("regression 10: first backing text active in C++", widget.backingText().contains(QStringLiteral("first backing")));
                    check("regression 10: displayedBacking in QML matches first backing", qmlRoot->property("displayedBacking").toString().contains(QStringLiteral("first backing")));
                    check("regression 10: lineIndex is 0", widget.lineIndex() == 0);

                    // Advance to second backing phrase inside the SAME main line (lineIndex remains 0)
                    widget.m_positionBaseMs = 15000;
                    backingChangedSignalCount = 0;
                    widget.updateWord();

                    check("regression 10: lineIndex still 0", widget.lineIndex() == 0);
                    check("regression 10: backingChanged signal fired on phrase switch", backingChangedSignalCount > 0);
                    check("regression 10: second backing text active in C++", widget.backingText().contains(QStringLiteral("second backing")));
                    check("regression 10: displayedBacking in QML updated to second backing (NOT frozen)", qmlRoot->property("displayedBacking").toString().contains(QStringLiteral("second backing")));

                    // B: Rewind within line in wordStyle 4 ("Sung words become white")
                    widget.m_wordStyle = 4;
                    widget.m_showBackingVocals = false;

                    LyricLine rLine;
                    rLine.text = QStringLiteral("One Two Three Four");
                    rLine.startMs = 1000;
                    rLine.endMs = 10000;

                    LyricWord rw1; rw1.text = QStringLiteral("One"); rw1.startMs = 1200; rw1.endMs = 2500; rw1.textStart = 0; rw1.textEnd = 3;
                    LyricWord rw2; rw2.text = QStringLiteral("Two"); rw2.startMs = 3000; rw2.endMs = 4500; rw2.textStart = 4; rw2.textEnd = 7;
                    LyricWord rw3; rw3.text = QStringLiteral("Three"); rw3.startMs = 5000; rw3.endMs = 6500; rw3.textStart = 8; rw3.textEnd = 13;
                    LyricWord rw4; rw4.text = QStringLiteral("Four"); rw4.startMs = 7000; rw4.endMs = 8500; rw4.textStart = 14; rw4.textEnd = 18;
                    rLine.words = {rw1, rw2, rw3, rw4};

                    Lyrics rLyrics;
                    rLyrics.type = LyricsType::Syllable;
                    rLyrics.lines = {rLine};

                    widget.m_lyrics = rLyrics;
                    widget.m_wordSynced = true;

                    int wordChangedSignalCount = 0;
                    QObject::connect(&widget, &LrcApplet::wordChanged, qmlRoot.data(), [&]() {
                        wordChangedSignalCount++;
                    });

                    // 1. Play forward to word 3 (Three, 5500ms)
                    widget.m_positionBaseMs = 5500;
                    widget.updateWord();

                    check("regression 10: sungEnd reaches word 3 (13 chars)", widget.sungEnd() == 13);
                    check("regression 10: QML sungEnd matches C++ sungEnd (13)", qmlRoot->property("sungEnd").toInt() == 13);
                    QVariant fmt1;
                    QMetaObject::invokeMethod(qmlRoot.data(), "formatCompactLine", Qt::DirectConnection, Q_RETURN_ARG(QVariant, fmt1), Q_ARG(QVariant, QVariant(widget.text())));
                    check("regression 10: QML formatCompactLine has 13 chars white", fmt1.toString() == QStringLiteral("<white>One Two Three</white><gray> Four</gray>"));

                    // 2. REWIND within line to word 1 (One, 1500ms)
                    wordChangedSignalCount = 0;
                    widget.m_positionBaseMs = 1500;
                    widget.updateWord();

                    check("regression 10: wordChanged signal fired on rewind", wordChangedSignalCount > 0);
                    check("regression 10: sungEnd decreased on rewind to 3", widget.sungEnd() == 3);
                    check("regression 10: QML sungEnd decreased on rewind to 3 (NOT latched at 13)", qmlRoot->property("sungEnd").toInt() == 3);
                    QVariant fmt2;
                    QMetaObject::invokeMethod(qmlRoot.data(), "formatCompactLine", Qt::DirectConnection, Q_RETURN_ARG(QVariant, fmt2), Q_ARG(QVariant, QVariant(widget.text())));
                    check("regression 10: QML formatCompactLine white text recalculated backwards", fmt2.toString() == QStringLiteral("<white>One</white><gray> Two Three Four</gray>"));

                    // 3. REWIND to before any word (1100ms)
                    widget.m_positionBaseMs = 1100;
                    widget.updateWord();
                    check("regression 10: sungEnd rewinds to 0 before first word", widget.sungEnd() == 0);
                    check("regression 10: QML sungEnd rewinds to 0", qmlRoot->property("sungEnd").toInt() == 0);
                    QVariant fmt3;
                    QMetaObject::invokeMethod(qmlRoot.data(), "formatCompactLine", Qt::DirectConnection, Q_RETURN_ARG(QVariant, fmt3), Q_ARG(QVariant, QVariant(widget.text())));
                    check("regression 10: entire line gray before first word", fmt3.toString() == QStringLiteral("<gray>One Two Three Four</gray>"));

                    // 4. Backing rewind test
                    widget.m_showBackingVocals = true;
                    LyricLine bgLine;
                    bgLine.text = QStringLiteral("(Yeah Alright)");
                    bgLine.startMs = 1000;
                    bgLine.endMs = 5000;
                    bgLine.isBackground = true;
                    LyricWord bgw1; bgw1.text = QStringLiteral("(Yeah"); bgw1.startMs = 1000; bgw1.endMs = 2500; bgw1.textStart = 0; bgw1.textEnd = 6;
                    LyricWord bgw2; bgw2.text = QStringLiteral("Alright)"); bgw2.startMs = 3000; bgw2.endMs = 4500; bgw2.textStart = 7; bgw2.textEnd = 15;
                    bgLine.words = {bgw1, bgw2};

                    Lyrics bgLyrics;
                    bgLyrics.type = LyricsType::Syllable;
                    bgLyrics.lines = {bgLine};
                    widget.m_lyrics = bgLyrics;

                    // Play to second word (Alright)
                    widget.m_positionBaseMs = 3500;
                    widget.updateWord();
                    check("regression 10: backingSungEnd at word 2", widget.backingSungEnd() > 0);
                    const int secondBackingSungEnd = widget.backingSungEnd();

                    // Rewind backing to word 1
                    widget.m_positionBaseMs = 1500;
                    widget.updateWord();
                    check("regression 10: backingSungEnd decreased on rewind", widget.backingSungEnd() < secondBackingSungEnd);
                    check("regression 10: QML backingSungEnd decreased on rewind", qmlRoot->property("backingSungEnd").toInt() < secondBackingSungEnd);
                }
            }

            // Regression 11: Line switch white retention in "Sung words become white" mode
            // Verifies that outgoing line does not flash gray during fadeTransition,
            // and updates immediately when fadeTransition is disabled.
            {
                Lyrics testLyrics;
                testLyrics.type = LyricsType::Syllable;
                LyricLine line0;
                line0.text = QStringLiteral("First Line Of Track");
                line0.startMs = 0;
                line0.endMs = 5000;
                LyricLine line1;
                line1.text = QStringLiteral("Second Line Arrives");
                line1.startMs = 5000;
                line1.endMs = 10000;
                LyricLine line2;
                line2.text = QStringLiteral("Third Line Instant");
                line2.startMs = 10000;
                line2.endMs = 15000;
                testLyrics.lines = {line0, line1, line2};

                widget.m_lyrics = testLyrics;
                widget.m_lyricsLookupDone = true;
                widget.m_lyricsDiscarded = false;
                widget.m_wordStyle = 4; // "Sung words become white"
                widget.m_fadeTransition = true;
                widget.m_active = true;
                widget.m_wordSynced = true;
                widget.m_lineIndex = 0;
                widget.setText(QStringLiteral("First Line Of Track"));
                widget.m_sungEnd = 19;

                QQmlEngine engine;
                engine.rootContext()->setContextProperty(QStringLiteral("Plasmoid"), &widget);

                QQmlComponent component(&engine);
                component.setData(QByteArrayLiteral(R"qml(
                    import QtQuick
                    Item {
                        id: root
                        property string lyricText: Plasmoid.text
                        property string backingText: Plasmoid.backingText
                        property bool hasLyrics: Plasmoid.hasLyrics
                        property string displayedLyric: ""
                        property string displayedBacking: ""
                        property int displayedLineIndex: -1
                        property int sungEnd: 0

                        Component.onCompleted: {
                            root.displayedLyric = root.lyricText;
                            root.displayedBacking = root.backingText;
                            root.displayedLineIndex = Plasmoid.lineIndex;
                            root.sungEnd = (Plasmoid.sungEnd !== undefined ? Plasmoid.sungEnd : (Plasmoid.wordEnd !== undefined ? Plasmoid.wordEnd : 0));
                        }

                        function formatCompactLine(lineText) {
                            var text = lineText !== undefined ? lineText : displayedLyric;
                            if (Plasmoid.wordStyle === 4) {
                                if (!Plasmoid.wordSynced) return "<white>" + text + "</white>";
                                var sungBoundary = Math.max(0, Math.min(root.sungEnd, text.length));
                                if (sungBoundary <= 0) return "<gray>" + text + "</gray>";
                                if (sungBoundary >= text.length) return "<white>" + text + "</white>";
                                return "<white>" + text.substring(0, sungBoundary) + "</white><gray>" + text.substring(sungBoundary) + "</gray>";
                            }
                            return text;
                        }

                        // Simulates lineFadeAnim ScriptAction / immediate swap
                        function swapLine() {
                            root.displayedLyric = root.lyricText;
                            root.displayedBacking = root.backingText;
                            root.displayedLineIndex = Plasmoid.lineIndex;
                            root.sungEnd = (Plasmoid.sungEnd !== undefined ? Plasmoid.sungEnd : (Plasmoid.wordEnd !== undefined ? Plasmoid.wordEnd : 0));
                        }

                        Connections {
                            target: Plasmoid
                            function onLineIndexChanged() {
                                if (!Plasmoid.fadeTransition || !root.hasLyrics || root.displayedLyric.length === 0 || root.lyricText.length === 0) {
                                    root.swapLine();
                                }
                            }

                            function onWordChanged() {
                                if (root.displayedLineIndex >= 0 && Plasmoid.lineIndex !== root.displayedLineIndex) {
                                    return;
                                }
                                if (Plasmoid.sungEnd !== undefined) {
                                    root.sungEnd = Plasmoid.sungEnd;
                                } else {
                                    root.sungEnd = (Plasmoid.wordEnd !== undefined ? Plasmoid.wordEnd : 0);
                                }
                            }
                        }
                    }
                )qml"), QUrl());

                QScopedPointer<QObject> qmlRoot(component.create());
                check("regression 11: QML component created", !qmlRoot.isNull());

                if (qmlRoot) {
                    QVariant fmt0;
                    QMetaObject::invokeMethod(qmlRoot.data(), "formatCompactLine", Qt::DirectConnection,
                                              Q_RETURN_ARG(QVariant, fmt0),
                                              Q_ARG(QVariant, qmlRoot->property("displayedLyric")));
                    check("regression 11: line 0 initially 100% white", fmt0.toString() == QStringLiteral("<white>First Line Of Track</white>"));

                    // Switch to Line 1 in C++ with fadeTransition = true
                    widget.m_lineIndex = 1;
                    widget.setText(QStringLiteral("Second Line Arrives"));
                    widget.m_sungEnd = 0; // C++ resets sungEnd for new line
                    Q_EMIT widget.lineIndexChanged();
                    Q_EMIT widget.wordChanged();

                    // Check before swap: outgoing line must retain its white highlight
                    check("regression 11: fadeTransition displayedLineIndex remains 0 before swap", qmlRoot->property("displayedLineIndex").toInt() == 0);
                    check("regression 11: fadeTransition displayedLyric remains line 0", qmlRoot->property("displayedLyric").toString() == QStringLiteral("First Line Of Track"));
                    check("regression 11: fadeTransition sungEnd retained on outgoing line (19, not 0)", qmlRoot->property("sungEnd").toInt() == 19);

                    QVariant fmtFade;
                    QMetaObject::invokeMethod(qmlRoot.data(), "formatCompactLine", Qt::DirectConnection,
                                              Q_RETURN_ARG(QVariant, fmtFade),
                                              Q_ARG(QVariant, qmlRoot->property("displayedLyric")));
                    check("regression 11: outgoing line stays white during fade-out (does NOT flash gray)", fmtFade.toString() == QStringLiteral("<white>First Line Of Track</white>"));

                    // Execute swapLine (simulating lineFadeAnim ScriptAction firing after 60ms)
                    QMetaObject::invokeMethod(qmlRoot.data(), "swapLine");
                    check("regression 11: displayedLineIndex updated to 1 after swap", qmlRoot->property("displayedLineIndex").toInt() == 1);
                    check("regression 11: displayedLyric updated to line 1 after swap", qmlRoot->property("displayedLyric").toString() == QStringLiteral("Second Line Arrives"));
                    check("regression 11: sungEnd updated to 0 for line 1 after swap", qmlRoot->property("sungEnd").toInt() == 0);

                    QVariant fmtSwapped;
                    QMetaObject::invokeMethod(qmlRoot.data(), "formatCompactLine", Qt::DirectConnection,
                                              Q_RETURN_ARG(QVariant, fmtSwapped),
                                              Q_ARG(QVariant, qmlRoot->property("displayedLyric")));
                    check("regression 11: line 1 formatted gray initially", fmtSwapped.toString() == QStringLiteral("<gray>Second Line Arrives</gray>"));

                    // Now test with fadeTransition = false
                    widget.m_fadeTransition = false;
                    widget.m_sungEnd = 19; // Sing line 1 completely
                    Q_EMIT widget.wordChanged();
                    check("regression 11: line 1 sungEnd reached 19", qmlRoot->property("sungEnd").toInt() == 19);

                    // Switch to Line 2 immediately
                    widget.m_lineIndex = 2;
                    widget.setText(QStringLiteral("Third Line Instant"));
                    widget.m_sungEnd = 0;
                    Q_EMIT widget.lineIndexChanged();
                    Q_EMIT widget.wordChanged();

                    // Must update immediately without waiting for any swap
                    check("regression 11: fadeTransition false immediately updates displayedLineIndex to 2", qmlRoot->property("displayedLineIndex").toInt() == 2);
                    check("regression 11: fadeTransition false immediately updates displayedLyric", qmlRoot->property("displayedLyric").toString() == QStringLiteral("Third Line Instant"));
                    check("regression 11: fadeTransition false immediately resets sungEnd to 0", qmlRoot->property("sungEnd").toInt() == 0);

                    QVariant fmtInstant;
                    QMetaObject::invokeMethod(qmlRoot.data(), "formatCompactLine", Qt::DirectConnection,
                                              Q_RETURN_ARG(QVariant, fmtInstant),
                                              Q_ARG(QVariant, qmlRoot->property("displayedLyric")));
                    check("regression 11: fadeTransition false formatted correctly", fmtInstant.toString() == QStringLiteral("<gray>Third Line Instant</gray>"));
                }
            }

            // Regression 12: Search Diagnostics
            // Verifies raw and normalized metadata, current source & sync quality,
            // provider pipeline entries with statuses/reasons/cache, and generation binding.
            {
                widget.m_trackTitle = QStringLiteral("Supermarket (feat. Guest) [Music Video]");
                widget.m_trackArtist = QStringLiteral("madk1d - Topic");
                widget.m_trackAlbum = QStringLiteral("Single Album [Explicit]");
                widget.m_trackLengthUs = 180000000; // 3 minutes = 180000 ms

                Lyrics testLyrics;
                testLyrics.type = LyricsType::Syllable;
                LyricLine l1; l1.text = QStringLiteral("Supermarket text"); l1.startMs = 0; l1.endMs = 3000;
                testLyrics.lines = {l1};
                testLyrics.attribution = QStringLiteral("Test Attribution");
                testLyrics.attributionData.provider = QStringLiteral("lrc.red");
                widget.m_lyrics = testLyrics;
                widget.m_activeProviderId = QStringLiteral("lrcred");
                widget.m_wordSynced = true;

                const QVariantMap diag = widget.diagnosticData();
                check("regression 12: diagnosticData contains search section", diag.contains(QStringLiteral("search")));
                check("regression 12: diagnosticData contains sync section", diag.contains(QStringLiteral("sync")));

                const QVariantMap search = diag.value(QStringLiteral("search")).toMap();
                check("regression 12: rawTitle matches", search.value(QStringLiteral("rawTitle")).toString() == QStringLiteral("Supermarket (feat. Guest) [Music Video]"));
                check("regression 12: normalizedTitle stripped of noise", search.value(QStringLiteral("normalizedTitle")).toString() == QStringLiteral("Supermarket"));
                check("regression 12: rawArtist matches", search.value(QStringLiteral("rawArtist")).toString() == QStringLiteral("madk1d - Topic"));
                check("regression 12: normalizedArtist stripped of - Topic", search.value(QStringLiteral("normalizedArtist")).toString() == QStringLiteral("madk1d"));
                check("regression 12: rawDurationMs is 180000", search.value(QStringLiteral("rawDurationMs")).toLongLong() == 180000);
                check("regression 12: rawDurationFormatted is 3:00", search.value(QStringLiteral("rawDurationFormatted")).toString() == QStringLiteral("3:00 (180000 ms)"));
                check("regression 12: currentProviderId is lrcred", search.value(QStringLiteral("currentProviderId")).toString() == QStringLiteral("lrcred"));
                check("regression 12: syncQuality is Syllable-synced", search.value(QStringLiteral("syncQuality")).toString().contains(QStringLiteral("Syllable-synced")));
                check("regression 12: searchGeneration matches lookupGeneration", search.value(QStringLiteral("searchGeneration")).toULongLong() == widget.m_lookupGeneration);

                const QVariantList providers = search.value(QStringLiteral("providers")).toList();
                check("regression 12: providers list populated", !providers.isEmpty());

                bool foundLrcred = false;
                for (const auto &pVal : providers) {
                    const QVariantMap p = pVal.toMap();
                    check("regression 12: provider entry has id", !p.value(QStringLiteral("id")).toString().isEmpty());
                    check("regression 12: provider entry has name", !p.value(QStringLiteral("name")).toString().isEmpty());
                    check("regression 12: provider entry has status", !p.value(QStringLiteral("status")).toString().isEmpty());
                    check("regression 12: provider entry has cache field", p.contains(QStringLiteral("cache")));
                    check("regression 12: provider entry has reason field", p.contains(QStringLiteral("reason")));
                    if (p.value(QStringLiteral("id")).toString() == QStringLiteral("lrcred")) {
                        foundLrcred = true;
                    }
                }
                check("regression 12: lrcred provider in diagnostic list", foundLrcred);

                // Generation binding: new track lookup generation does not inherit old track results
                const quint64 gen1 = widget.m_lookupGeneration;
                widget.resetTrackPosition(true); // increments m_lookupGeneration
                const quint64 gen2 = widget.m_lookupGeneration;
                check("regression 12: resetTrackPosition increments lookup generation", gen2 > gen1);

                const QVariantMap search2 = widget.diagnosticData().value(QStringLiteral("search")).toMap();
                check("regression 12: diagnosticData strictly reports current generation", search2.value(QStringLiteral("searchGeneration")).toULongLong() == gen2);
            }

            // Regression 13: Synchronization Diagnostics
            // Verifies measurement age, gapless lead, audio lead compensation, user offset,
            // arithmetic formula correctness, vocal cursors, and state flags.
            {
                widget.m_trackTitle = QStringLiteral("Supermarket");
                widget.m_trackArtist = QStringLiteral("madk1d");
                widget.m_player = QStringLiteral("spotify");
                widget.m_playing = true;
                widget.m_playingKnown = true;
                widget.m_positionValid = true;
                widget.m_positionBaseMs = 70000;
                widget.m_positionClock.start();
                widget.m_gaplessLeadMs = 1000;
                widget.m_lyricOffset = 250;
                widget.m_lineIndex = 2;
                widget.m_word = QStringLiteral("testWord");
                widget.m_wordStart = 5;
                widget.m_wordEnd = 13;
                widget.m_sungEnd = 13;
                widget.m_backingText = QStringLiteral("(backing phrase)");
                widget.m_backingWordStart = 1;
                widget.m_backingWordEnd = 15;
                widget.m_backingSungEnd = 15;
                widget.m_pauseHidden = false;
                widget.m_lyricsDiscarded = false;
                widget.m_positionMs = widget.m_positionBaseMs + (widget.m_playing && widget.m_positionClock.isValid() ? widget.m_positionClock.elapsed() : 0) - widget.m_gaplessLeadMs - 90 - widget.m_lyricOffset;

                const QVariantMap sync = widget.diagnosticData().value(QStringLiteral("sync")).toMap();
                check("regression 13: player is spotify", sync.value(QStringLiteral("player")).toString() == QStringLiteral("spotify"));
                check("regression 13: playbackStatus is Playing", sync.value(QStringLiteral("playbackStatus")).toString() == QStringLiteral("Playing"));
                check("regression 13: positionValid is true", sync.value(QStringLiteral("positionValid")).toBool());
                check("regression 13: baseMprisPositionMs is 70000", sync.value(QStringLiteral("baseMprisPositionMs")).toLongLong() == 70000);
                check("regression 13: gaplessLeadMs is 1000", sync.value(QStringLiteral("gaplessLeadMs")).toLongLong() == 1000);
                check("regression 13: audioLeadCompensationMs is 90", sync.value(QStringLiteral("audioLeadCompensationMs")).toLongLong() == 90);
                check("regression 13: userOffsetMs is 250", sync.value(QStringLiteral("userOffsetMs")).toLongLong() == 250);

                // Check exact arithmetic formula:
                // positionMs = baseMs + elapsed - gaplessLead - audioLead - userOffset
                const qint64 baseMs = sync.value(QStringLiteral("baseMprisPositionMs")).toLongLong();
                const qint64 elapsedMs = sync.value(QStringLiteral("measurementAgeMs")).toLongLong();
                const qint64 finalMs = sync.value(QStringLiteral("finalPositionMs")).toLongLong();
                const qint64 expectedMs = std::max<qint64>(0, baseMs + elapsedMs - 1000 - 90 - 250);
                check("regression 13: finalPositionMs conforms to calculation formula", std::abs(finalMs - expectedMs) <= 3);

                const QString formulaStr = sync.value(QStringLiteral("calculationFormula")).toString();
                check("regression 13: calculationFormula text contains formula elements with units", formulaStr.contains(QStringLiteral("positionMs = baseMs")) && formulaStr.contains(QStringLiteral("ms")));

                // Cursors
                check("regression 13: lineIndex is 2", sync.value(QStringLiteral("lineIndex")).toInt() == 2);
                check("regression 13: primaryWord is testWord", sync.value(QStringLiteral("primaryWord")).toString() == QStringLiteral("testWord"));
                check("regression 13: primarySungEnd is 13", sync.value(QStringLiteral("primarySungEnd")).toInt() == 13);
                check("regression 13: backingText matches", sync.value(QStringLiteral("backingText")).toString() == QStringLiteral("(backing phrase)"));
                check("regression 13: backingSungEnd is 15", sync.value(QStringLiteral("backingSungEnd")).toInt() == 15);

                // State flags
                check("regression 13: isPaused false when playing", !sync.value(QStringLiteral("isPaused")).toBool());
                widget.applyPlayerProperties({{QStringLiteral("PlaybackStatus"), QStringLiteral("Paused")}}, {});
                const QVariantMap syncPaused = widget.diagnosticData().value(QStringLiteral("sync")).toMap();
                check("regression 13: isPaused true when paused", syncPaused.value(QStringLiteral("isPaused")).toBool());

                widget.discardCurrentLyrics();
                const QVariantMap syncDiscarded = widget.diagnosticData().value(QStringLiteral("sync")).toMap();
                check("regression 13: isDiscarded true when discarded", syncDiscarded.value(QStringLiteral("isDiscarded")).toBool());
                widget.restoreCurrentLyrics();

                widget.addBlacklistTrack(QStringLiteral("madk1d - Supermarket"));
                const QVariantMap syncBl = widget.diagnosticData().value(QStringLiteral("sync")).toMap();
                check("regression 13: isBlacklisted true when track on blacklist", syncBl.value(QStringLiteral("isBlacklisted")).toBool());
                widget.clearBlacklist();
            }

            // Regression 14: Diagnostic Report Plain Text & Security / Clipboard
            // Verifies report formatting, absence of secrets/tokens/lyrics lines, and clipboard copy.
            {
                const QString report = widget.diagnosticReport();
                check("regression 14: report header present", report.contains(QStringLiteral("=== PLASMA LRC DIAGNOSTIC REPORT ===")));
                check("regression 14: report search section present", report.contains(QStringLiteral("--- 1. TRACK & SEARCH DIAGNOSTICS ---")));
                check("regression 14: report sync section present", report.contains(QStringLiteral("--- 2. SYNCHRONIZATION DIAGNOSTICS ---")));
                check("regression 14: report calculation formula breakdown present", report.contains(QStringLiteral("Position Calculation (milliseconds):")));
                check("regression 14: report signs are explicit (+elapsed, -gaplessLead, -audioLeadComp, -userOffset)",
                      report.contains(QStringLiteral("Measurement Age (elapsed):          +")) &&
                      report.contains(QStringLiteral("Gapless Lead Buffer (gaplessLead):  -")) &&
                      report.contains(QStringLiteral("Audio Lead Latency (audioLeadComp): -")) &&
                      report.contains(QStringLiteral("User Lyric Offset (userOffset):     -")));
                check("regression 14: report state flags present", report.contains(QStringLiteral("State Flags:")));

                // Security / Privacy: Secret keys must NEVER be printed
                qputenv("SPICY_LYRICS_SECRET_KEY", "sensitive-secret-token-abcdef");
                const QString safeReport = widget.diagnosticReport();
                check("regression 14: NO secret key leaked in report", !safeReport.contains(QStringLiteral("sensitive-secret-token-abcdef")));
                check("regression 14: NO authorization header in report", !safeReport.contains(QStringLiteral("Bearer ")) && !safeReport.contains(QStringLiteral("Authorization")));
                qunsetenv("SPICY_LYRICS_SECRET_KEY");

                // Privacy: Full song lyric lines must NOT be dumped in report
                check("regression 14: full lyrics body not dumped in report", !safeReport.contains(QStringLiteral("Supermarket text")));

                // Clipboard copy integration
                widget.m_positionClock.invalidate();
                const QString finalReport = widget.diagnosticReport();
                QClipboard *clip = QGuiApplication::clipboard();
                clip->setText(QStringLiteral("sentinel-before-diagnostic-copy"));
                widget.copyDiagnosticReport();
                check("regression 14: copyDiagnosticReport writes plain text report to clipboard", clip->text() == finalReport);
            }

            // Regression 15: DiagnosticsWindow QML instantiation and data loading via plasmoidApplet
            {
                QQmlEngine diagEngine;
                QQmlEngine::setObjectOwnership(&widget, QQmlEngine::CppOwnership);
                diagEngine.rootContext()->setContextProperty(QStringLiteral("Plasmoid"), &widget);

                QString diagQmlPath;
#ifdef SOURCE_DIR
                diagQmlPath = QStringLiteral(SOURCE_DIR "/contents/ui/DiagnosticsWindow.qml");
#endif
                if (diagQmlPath.isEmpty() || !QFile::exists(diagQmlPath)) {
                    const QStringList candidates = {
                        QDir::currentPath() + QStringLiteral("/contents/ui/DiagnosticsWindow.qml"),
                        QCoreApplication::applicationDirPath() + QStringLiteral("/../contents/ui/DiagnosticsWindow.qml"),
                        QCoreApplication::applicationDirPath() + QStringLiteral("/contents/ui/DiagnosticsWindow.qml")
                    };
                    for (const auto &c : candidates) {
                        if (QFile::exists(c)) {
                            diagQmlPath = c;
                            break;
                        }
                    }
                }

                QQmlComponent diagComp(&diagEngine, QUrl::fromLocalFile(diagQmlPath));
                check("regression 15: DiagnosticsWindow.qml component loads", !diagComp.isError(), diagComp.errorString());
                QObject *diagObj = diagComp.create();
                check("regression 15: DiagnosticsWindow object created", diagObj != nullptr);

                if (diagObj) {
                    QQmlEngine::setObjectOwnership(diagObj, QQmlEngine::CppOwnership);
                    // Call openDiagnostics with &widget passed as plasmoidApplet
                    QMetaObject::invokeMethod(diagObj, "openDiagnostics", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(&widget))));

                    const QVariantMap searchMap = diagObj->property("searchData").toMap();
                    check("regression 15: searchData is not empty after openDiagnostics", !searchMap.isEmpty());
                    check("regression 15: rawTitle populated in DiagnosticsWindow", searchMap.value(QStringLiteral("rawTitle")).toString() == QStringLiteral("Supermarket"));

                    const QVariantMap syncMap = diagObj->property("syncData").toMap();
                    check("regression 15: syncData is not empty after openDiagnostics", !syncMap.isEmpty());
                    check("regression 15: player populated in DiagnosticsWindow", syncMap.value(QStringLiteral("player")).toString() == QStringLiteral("spotify"));

                    const QVariantList pList = diagObj->property("providerList").toList();
                    check("regression 15: providerList is populated in DiagnosticsWindow", !pList.isEmpty());

                    delete diagObj;
                }
            }

            // Regression 16: Audit fixes (SYNC-01 Rate, SYNC-05 Overlapping x-bg break, SYNC-06 Intro->Break signal)
            {
                widget.m_fromSpicy = false;
                widget.m_lyricsDiscarded = false;
                widget.m_pauseHidden = false;
                widget.m_positionValid = true;
                widget.m_gaplessLeadMs = 0;
                widget.m_lyricOffset = 0;
                widget.m_positionClock.invalidate();

                // SYNC-01: MPRIS Rate property tracking
                widget.applyPlayerProperties({{QStringLiteral("Rate"), 1.5}}, {});
                check("regression 16 (SYNC-01): Rate 1.5 applied to m_playbackRate",
                      qFuzzyCompare(widget.m_playbackRate, 1.5), QString::number(widget.m_playbackRate));
                widget.applyPlayerProperties({{QStringLiteral("Rate"), 1.0}}, {});
                check("regression 16 (SYNC-01): Rate 1.0 restored",
                      qFuzzyCompare(widget.m_playbackRate, 1.0), QString::number(widget.m_playbackRate));

                // SYNC-05: Overlapping short x-bg line inside long main line must not trigger false instrumental break
                LyricLine mainLong;
                mainLong.text = QStringLiteral("Long main vocal");
                mainLong.startMs = 1000;
                mainLong.endMs = 8000;
                mainLong.isBackground = false;

                LyricLine bgShort;
                bgShort.text = QStringLiteral("(Short bg)");
                bgShort.startMs = 1500;
                bgShort.endMs = 2000;
                bgShort.isBackground = true;

                LyricLine nextMain;
                nextMain.text = QStringLiteral("Next main vocal");
                nextMain.startMs = 10000;
                nextMain.endMs = 12000;
                nextMain.isBackground = false;

                Lyrics overlapLyrics;
                overlapLyrics.type = LyricsType::Line;
                overlapLyrics.lines = {mainLong, bgShort, nextMain};

                widget.m_lyrics = overlapLyrics;
                widget.m_wordSynced = false;
                widget.m_showNoteDuringPauses = true;
                widget.m_positionBaseMs = 5000; // First activate mainLong so m_text is populated
                widget.updateWord();
                check("regression 16 (SYNC-05): mainLong active at 5000ms", widget.m_lineIndex == 0);

                widget.m_positionBaseMs = 8500; // In the 2s gap (8000..10000) after mainLong ends; true gap is 2000ms < 5000ms
                widget.updateWord();
                check("regression 16 (SYNC-05): short overlapping bg does not cause false isBreak", !widget.isBreak());
                check("regression 16 (SYNC-05): mainLong held across 2s gap", widget.m_lineIndex == 0, QString::number(widget.m_lineIndex));

                // SYNC-06: Transition from non-intro to isIntro while m_lineIndex remains -1 emits lineIndexChanged
                LyricLine introFirst;
                introFirst.text = QStringLiteral("After long intro");
                introFirst.startMs = 10000;
                introFirst.endMs = 12000;

                Lyrics shortIntroLyrics;
                shortIntroLyrics.type = LyricsType::Line;
                LyricLine earlyFirst = introFirst;
                earlyFirst.startMs = 2000;
                shortIntroLyrics.lines = {earlyFirst};

                widget.m_lyrics = shortIntroLyrics;
                widget.m_positionBaseMs = 3000; // Active line at 3000ms -> isIntro() is false
                widget.updateWord();
                widget.m_lineIndex = -1; // Force lineIndex to -1 while m_positionMs is still ~2910 >= 2000 (not intro!)
                check("regression 16 (SYNC-06): initial isIntro is false when m_positionMs >= startMs", !widget.isIntro() && widget.m_lineIndex == -1);

                Lyrics introLyrics;
                introLyrics.type = LyricsType::Line;
                introLyrics.lines = {introFirst};
                widget.m_lyrics = introLyrics;
                widget.m_positionMs = 15000; // Ensure wasIntro is false and wasBreak is false (> last.endMs 12000) before updateWord()

                int lineIndexSignals = 0;
                QMetaObject::Connection conn = QObject::connect(&widget, &LrcApplet::lineIndexChanged, [&]() {
                    ++lineIndexSignals;
                });

                widget.m_positionBaseMs = 2000; // isIntro becomes true (m_positionMs ~1910 < 10000) while m_lineIndex stays -1
                widget.updateWord();
                check("regression 16 (SYNC-06): isIntro true at 2000ms", widget.isIntro());
                check("regression 16 (SYNC-06): lineIndexChanged emitted when isIntro changes with lineIndex -1",
                      lineIndexSignals == 1, QString::number(lineIndexSignals));
                QObject::disconnect(conn);
            }

            // Regression 17: Inter-line gap hold and updateWord() atomic signal ordering in wordStyle 4 ("Sung words become white")
            // Verifies that:
            // 1) During the gap between line 0 (endMs=3000) and line 1 (startMs=3800), updateWord() keeps sungEnd == line0.length() (NOT 0!)
            // 2) When line 1 starts at 3800ms with showBackingVocals=true, updateWord() updates lineIndex BEFORE emitting wordChanged(),
            //    so QML's outgoing line 0 remains 100% white during fadeTransition instead of flashing gray.
            // 3) When an overlapping background line trails past mainLine.endMs during a short inter-line gap, main text and sungEnd remain held.
            {
                LyricLine l0;
                l0.text = QStringLiteral("First Line Of Track");
                l0.startMs = 1000;
                l0.endMs = 3000;
                LyricWord l0w;
                l0w.text = l0.text;
                l0w.startMs = 1000;
                l0w.endMs = 2900;
                l0w.textStart = 0;
                l0w.textEnd = 19;
                l0w.groupStart = 0;
                l0w.groupEnd = 19;
                l0.words = {l0w};

                LyricLine l1;
                l1.text = QStringLiteral("Second Line Arrives");
                l1.startMs = 3800;
                l1.endMs = 6000;
                LyricWord l1w;
                l1w.text = l1.text;
                l1w.startMs = 4200; // First word starts 400ms after line start
                l1w.endMs = 5800;
                l1w.textStart = 0;
                l1w.textEnd = 19;
                l1w.groupStart = 0;
                l1w.groupEnd = 19;
                l1.words = {l1w};

                Lyrics gapLyrics;
                gapLyrics.type = LyricsType::Syllable;
                gapLyrics.lines = {l0, l1};

                widget.m_lyrics = gapLyrics;
                widget.m_wordSynced = true;
                widget.m_wordStyle = 4;
                widget.m_fadeTransition = true;
                widget.m_showBackingVocals = true;
                widget.m_positionValid = true;
                widget.m_pauseHidden = false;
                widget.m_fromSpicy = false;
                widget.m_positionClock.invalidate();
                widget.m_gaplessLeadMs = 0;
                widget.m_lyricOffset = 0;

                QQmlEngine engine;
                engine.rootContext()->setContextProperty(QStringLiteral("Plasmoid"), &widget);
                QQmlComponent component(&engine);
                component.setData(QByteArrayLiteral(R"qml(
                    import QtQuick
                    Item {
                        id: root
                        property string lyricText: Plasmoid.text
                        property string displayedLyric: ""
                        property int displayedLineIndex: -1
                        property int sungEnd: 0

                        function syncDisplayedState() {
                            root.displayedLyric = root.lyricText;
                            root.displayedLineIndex = Plasmoid.lineIndex;
                            root.sungEnd = Plasmoid.sungEnd;
                        }

                        Component.onCompleted: root.syncDisplayedState()

                        Connections {
                            target: Plasmoid
                            function onWordChanged() {
                                if (root.displayedLineIndex >= 0 && Plasmoid.lineIndex !== root.displayedLineIndex) {
                                    return;
                                }
                                root.sungEnd = Plasmoid.sungEnd;
                            }
                            function onLineIndexChanged() {
                                if (!Plasmoid.fadeTransition || root.displayedLyric.length === 0) {
                                    root.syncDisplayedState();
                                }
                            }
                        }
                    }
                )qml"), QUrl());
                QScopedPointer<QObject> qmlRoot(component.create());
                check("regression 17: QML component created", !qmlRoot.isNull());

                if (qmlRoot) {
                    // 1) Play during line 0 (effective 2500ms -> base 2590ms)
                    widget.m_positionBaseMs = 2590;
                    widget.updateWord();
                    QMetaObject::invokeMethod(qmlRoot.data(), "syncDisplayedState");
                    check("regression 17: line 0 sungEnd is 19 while active", widget.sungEnd() == 19, QString::number(widget.sungEnd()));
                    check("regression 17: QML sungEnd is 19 while active", qmlRoot->property("sungEnd").toInt() == 19);

                    // 2) Advance into inter-line gap (effective 3400ms -> base 3490ms, between 3000ms and 3800ms)
                    widget.m_positionBaseMs = 3490;
                    widget.updateWord();
                    check("regression 17: line 0 text held during 800ms inter-line gap", widget.text() == QStringLiteral("First Line Of Track"));
                    check("regression 17: C++ sungEnd remains 19 (NOT reset to 0) during inter-line gap",
                          widget.sungEnd() == 19, QString::number(widget.sungEnd()));
                    check("regression 17: QML sungEnd remains 19 (does NOT turn gray) during inter-line gap",
                          qmlRoot->property("sungEnd").toInt() == 19, QString::number(qmlRoot->property("sungEnd").toInt()));

                    // 3) Advance to start of line 1 before first word (effective 3900ms -> base 3990ms)
                    widget.m_positionBaseMs = 3990;
                    widget.updateWord();
                    check("regression 17: C++ advanced to line 1", widget.lineIndex() == 1);
                    check("regression 17: C++ sungEnd is 0 for new line 1 before its first word", widget.sungEnd() == 0);
                    check("regression 17: QML outgoing line 0 keeps sungEnd=19 during fadeTransition (atomic signal order)",
                          qmlRoot->property("sungEnd").toInt() == 19, QString::number(qmlRoot->property("sungEnd").toInt()));

                    // Complete fade swap
                    QMetaObject::invokeMethod(qmlRoot.data(), "syncDisplayedState");
                    check("regression 17: QML swapped to line 1 with sungEnd=0",
                          qmlRoot->property("displayedLineIndex").toInt() == 1 && qmlRoot->property("sungEnd").toInt() == 0);
                }
            }

            // Regression 18: Blacklist late response and fallback rejection
            {
                widget.m_trackTitle = QStringLiteral("Never Gonna Give You Up");
                widget.m_trackArtist = QStringLiteral("Rick Astley");
                widget.m_trackAlbum = QStringLiteral("Whenever You Need Somebody");
                widget.m_trackLengthUs = 213000000;
                widget.m_lookupGeneration = 100;

                widget.toggleBlacklistCurrentTrack();
                check("regression 18: track is blacklisted", widget.isCurrentTrackBlacklisted());
                check("regression 18: text is empty after blacklist", widget.text().isEmpty());
                check("regression 18: hasLyrics is false after blacklist", !widget.hasLyrics());

                Lyrics lateLyrics;
                lateLyrics.type = LyricsType::Line;
                LyricLine ll; ll.text = QStringLiteral("Never gonna give you up"); ll.startMs = 0; ll.endMs = 5000;
                lateLyrics.lines = {ll};

                // Simulate late response from a provider
                widget.onPipelineResolved(100, lateLyrics, QStringLiteral("lrcred"));
                check("regression 18: late onPipelineResolved ignored for blacklisted track", !widget.hasLyrics());
                check("regression 18: text remains empty after late resolved", widget.text().isEmpty());

                // Simulate late all-failed
                widget.onPipelineAllFailed(100, MissingReason::NotFound);
                check("regression 18: late onPipelineAllFailed does not launch fallback", !widget.m_fetchingLrc);

                // Verify unblacklisting via readSettings() resumes search
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("blacklistedTracks"), QStringLiteral("Rick Astley - Never Gonna Give You Up"));
                widget.readSettings();
                check("regression 18: track is blacklisted via settings", widget.isCurrentTrackBlacklisted());
                check("regression 18: m_lyricsLookupDone is true while blacklisted", widget.m_lyricsLookupDone);

                // Unblacklist by updating settings
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("blacklistedTracks"), QString());
                widget.readSettings();
                check("regression 18: track is no longer blacklisted after settings update", !widget.isCurrentTrackBlacklisted());
                check("regression 18: m_lyricsLookupDone reset to false on unblacklist via settings", !widget.m_lyricsLookupDone);
                check("regression 18: requestLyrics triggered (fetchingLrc is true)", widget.m_fetchingLrc);

                widget.clearBlacklist();
            }

            // Regression 19: Backing vocal projection invalidation across providers with identical text
            {
                widget.clearLyrics();
                widget.m_showBackingVocals = true;
                widget.m_wordSynced = true;
                widget.m_positionValid = true;
                widget.m_pauseHidden = false;
                widget.m_positionClock.invalidate();
                widget.m_positionBaseMs = 1590; // effective 1500ms

                // Provider A lyrics: 1 line, 3 words, all Voice::Main
                Lyrics lyricsA;
                lyricsA.type = LyricsType::Syllable;
                LyricLine lineA;
                lineA.text = QStringLiteral("Take on me");
                lineA.startMs = 1000;
                lineA.endMs = 3000;
                LyricWord w1; w1.text = QStringLiteral("Take "); w1.startMs = 1000; w1.endMs = 1400; w1.textStart = 0; w1.textEnd = 5; w1.isBackground = false;
                LyricWord w2; w2.text = QStringLiteral("on "); w2.startMs = 1400; w2.endMs = 1800; w2.textStart = 5; w2.textEnd = 8; w2.isBackground = false;
                LyricWord w3; w3.text = QStringLiteral("me"); w3.startMs = 1800; w3.endMs = 2500; w3.textStart = 8; w3.textEnd = 10; w3.isBackground = false;
                lineA.words = {w1, w2, w3};
                lyricsA.lines = {lineA};

                widget.onPipelineResolved(++widget.m_lookupGeneration, lyricsA, QStringLiteral("providerA"));
                widget.updateWord();
                check("regression 19: provider A projected revision matches lyrics revision", widget.m_cachedProjectedRevision == widget.m_lyricsRevision);
                check("regression 19: provider A backing text is empty", widget.m_backingText.isEmpty());

                // Provider B lyrics: SAME line text and word count, but "on" & "me" are Voice::Background
                Lyrics lyricsB;
                lyricsB.type = LyricsType::Syllable;
                LyricLine lineB;
                lineB.text = QStringLiteral("Take on me");
                lineB.startMs = 1000;
                lineB.endMs = 3000;
                LyricWord wb1 = w1; wb1.isBackground = false;
                LyricWord wb2 = w2; wb2.isBackground = true;
                LyricWord wb3 = w3; wb3.isBackground = true;
                lineB.words = {wb1, wb2, wb3};
                lyricsB.lines = {lineB};

                widget.onPipelineResolved(++widget.m_lookupGeneration, lyricsB, QStringLiteral("providerB"));
                widget.updateWord();
                check("regression 19: provider B reprojected despite identical line text", widget.m_cachedProjectedRevision == widget.m_lyricsRevision);
                check("regression 19: provider B backing text is populated", !widget.m_backingText.isEmpty());
            }

            // Regression 20: Diagnostics metadata accuracy, wall-clock measurement age on pause and 1.5x rate
            {
                widget.clearLyrics();
                widget.m_trackTitle = QStringLiteral("Shape of You (Official Music Video)");
                widget.m_trackArtist = QStringLiteral("Ed Sheeran - Topic");
                widget.m_trackAlbum = QStringLiteral("Divide [Deluxe]");
                widget.m_trackLengthUs = 233000000; // 233s
                widget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.spotify");

                widget.requestLyrics();
                const QVariantMap diag = widget.diagnosticData();
                const QVariantMap search = diag.value(QStringLiteral("search")).toMap();
                check("regression 20: raw title matches search query", search.value(QStringLiteral("rawTitle")).toString() == QStringLiteral("Shape of You (Official Music Video)"));
                check("regression 20: normalized title is cleaned in diagnostics", search.value(QStringLiteral("normalizedTitle")).toString() == QStringLiteral("Shape of You"));
                check("regression 20: normalized artist is cleaned in diagnostics", search.value(QStringLiteral("normalizedArtist")).toString() == QStringLiteral("Ed Sheeran"));

                // Accepted MPRIS measurement
                widget.setPlaying(true, true);
                widget.onPlayerSeeked(75000000); // 75000ms
                const QVariantMap sync1 = widget.diagnosticData().value(QStringLiteral("sync")).toMap();
                check("regression 20: lastMprisPositionMs recorded accurately", sync1.value(QStringLiteral("lastMprisPositionMs")).toLongLong() == 75000);
                check("regression 20: measurementAgeMs starts non-negative", sync1.value(QStringLiteral("measurementAgeMs")).toLongLong() >= 0);

                // Pause playback: extrapolation clock stops (currentClockElapsedMs == 0), but wall-clock age advances
                widget.setPlaying(false, true);
                QThread::msleep(25);
                const QVariantMap syncPaused = widget.diagnosticData().value(QStringLiteral("sync")).toMap();
                check("regression 20: currentClockElapsedMs is 0 when paused", widget.currentClockElapsedMs() == 0);
                check("regression 20: measurementAgeMs advances while paused", syncPaused.value(QStringLiteral("measurementAgeMs")).toLongLong() >= 20);

                // Play at 1.5x rate
                widget.m_playbackRate = 1.5;
                widget.setPlaying(true, true);
                widget.onPlayerSeeked(80000000);
                QThread::msleep(20);
                const QVariantMap syncRate = widget.diagnosticData().value(QStringLiteral("sync")).toMap();
                const qint64 age = syncRate.value(QStringLiteral("measurementAgeMs")).toLongLong();
                const qint64 scaledClock = syncRate.value(QStringLiteral("clockElapsedMs")).toLongLong();
                check("regression 20: clockElapsedMs scales with 1.5x rate", scaledClock >= age);

                widget.m_playbackRate = 1.0;
            }

            // Regression 21: Stage 3 candidate search across all 7 adapters, integration, and ChooseMatchWindow.qml
            {
                // Test the real adapters on loopback below. Widget calls to automatic
                // selection use fakes with the same IDs so settings never open a live request.
                widget.m_pipeline->cancel();
                auto *testPipeline = new LyricsPipelineManager(&widget);
                for (const auto *source : widget.m_pipeline->allProviders()) {
                    auto *fakeSource = new FakeSettingsProvider(source->id());
                    fakeSource->setParent(testPipeline);
                    testPipeline->registerProvider(fakeSource);
                }
                widget.m_pipeline = testPipeline;

                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("disabledProviders"), QString());
                widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("providerOrder"), QStringLiteral("lrcred,amll,spicy,lrclib,netease,kugou,qqmusic,unison"));
                widget.m_lyricsDiscarded = false;
                widget.readSettings();

                HttpTestServer server;
                TrackMetadata meta;
                meta.title = QStringLiteral("Hello");
                meta.artist = QStringLiteral("Adele");
                meta.durationMs = 200000;

                const QByteArray validTtml = R"(<?xml version="1.0" encoding="utf-8"?>
<tt xmlns="http://www.w3.org/ns/ttml">
  <body>
    <div>
      <p begin="00:01.000" end="00:03.000"><span>Hello</span></p>
    </div>
  </body>
</tt>)";

                // 1. LRCLIB candidate search & fetch
                {
                    server.responses.append({200, R"([{"id":101,"trackName":"Hello","artistName":"Adele","duration":200,"syncedLyrics":"[00:01.00]Hello world\n"}])", 0, {}});
                    server.responses.append({200, R"({"id":101,"trackName":"Hello","artistName":"Adele","duration":200,"syncedLyrics":"[00:01.00]Hello world\n"})", 0, {}});

                    LrclibProvider lrclib(nullptr, server.apiBase());
                    QList<LyricCandidate> found;
                    Lyrics loaded;
                    QObject::connect(&lrclib, &LyricsProvider::candidatesFound, [&](quint64, const QList<LyricCandidate> &c) {
                        found = c;
                    });
                    QObject::connect(&lrclib, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });

                    lrclib.searchCandidates(meta, 1);
                    check("regression 21: lrclib candidate search responds", waitFor([&] { return !found.isEmpty(); }));
                    check("regression 21: lrclib candidate id matches", !found.isEmpty() && found.first().id == QStringLiteral("101"));
                    check("regression 21: lrclib candidate syncType is Line", !found.isEmpty() && found.first().syncType == CandidateSyncType::Line);

                    lrclib.fetchCandidateLyrics(QStringLiteral("101"), 1);
                    check("regression 21: lrclib fetch candidate loads lyrics", waitFor([&] { return loaded.isUsable(); }));
                    check("regression 21: lrclib candidate attribution is LRCLIB", loaded.attributionData.provider.compare(QStringLiteral("lrclib"), Qt::CaseInsensitive) == 0);
                }

                // 2. lrc.red candidate search & fetch
                {
                    const QString fileUrl = QStringLiteral("http://127.0.0.1:%1/101.ttml").arg(server.serverPort());
                    server.responses.append({200, QStringLiteral(R"([{"title":"Hello","artist":"Adele","duration":200.0,"files":{"ttml":"%1"}}])").arg(fileUrl).toUtf8(), 0, {}});
                    server.responses.append({200, validTtml, 0, {}});

                    LrcRedProvider lrcred(nullptr, QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort()));
                    QList<LyricCandidate> found;
                    Lyrics loaded;
                    QObject::connect(&lrcred, &LyricsProvider::candidatesFound, [&](quint64, const QList<LyricCandidate> &c) {
                        found = c;
                    });
                    QObject::connect(&lrcred, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });

                    lrcred.searchCandidates(meta, 2);
                    check("regression 21: lrcred candidate search responds", waitFor([&] { return !found.isEmpty(); }));
                    check("regression 21: lrcred candidate syncType is Word", !found.isEmpty() && found.first().syncType == CandidateSyncType::Word);

                    if (!found.isEmpty()) {
                        lrcred.fetchCandidateLyrics(found.first().id, 2);
                        check("regression 21: lrcred fetch candidate loads lyrics", waitFor([&] { return loaded.isUsable(); }));
                        check("regression 21: lrcred candidate attribution", loaded.attributionData.provider == QStringLiteral("lrc.red"));
                    }
                }

                // 3. AMLL candidate search & fetch
                {
                    server.responses.append({200, R"([{"id":202,"name":"Hello","artist":"Adele","duration":200000}])", 0, {}});
                    server.responses.append({200, validTtml, 0, {}});

                    AmllProvider amll(nullptr, QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
                    QList<LyricCandidate> found;
                    Lyrics loaded;
                    QObject::connect(&amll, &LyricsProvider::candidatesFound, [&](quint64, const QList<LyricCandidate> &c) {
                        found = c;
                    });
                    QObject::connect(&amll, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });

                    amll.searchCandidates(meta, 3);
                    check("regression 21: amll candidate search responds", waitFor([&] { return !found.isEmpty(); }));
                    check("regression 21: amll candidate id is 202", !found.isEmpty() && found.first().id == QStringLiteral("202"));

                    amll.fetchCandidateLyrics(QStringLiteral("202"), 3);
                    check("regression 21: amll fetch candidate loads lyrics", waitFor([&] { return loaded.isUsable(); }));
                    check("regression 21: amll candidate attribution is AMLL", loaded.attributionData.provider == QStringLiteral("AMLL"));
                }

                // 4. NetEase candidate search & fetch
                {
                    server.responses.append({200, R"({"result":{"songs":[{"id":303,"name":"Hello","ar":[{"name":"Adele"}],"dt":200000}]}})", 0, {}});
                    server.responses.append({200, R"({"lrc":{"lyric":"[00:01.00]netease lyrics\n"}})", 0, {}});

                    NeteaseProvider netease(nullptr, QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
                    QList<LyricCandidate> found;
                    Lyrics loaded;
                    QObject::connect(&netease, &LyricsProvider::candidatesFound, [&](quint64, const QList<LyricCandidate> &c) {
                        found = c;
                    });
                    QObject::connect(&netease, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });

                    netease.searchCandidates(meta, 4);
                    check("regression 21: netease candidate search responds", waitFor([&] { return !found.isEmpty(); }));
                    check("regression 21: netease candidate id is 303", !found.isEmpty() && found.first().id == QStringLiteral("303"));

                    netease.fetchCandidateLyrics(QStringLiteral("303"), 4);
                    check("regression 21: netease fetch candidate loads lyrics", waitFor([&] { return loaded.isUsable(); }));
                    check("regression 21: netease candidate attribution is NetEase", loaded.attributionData.provider == QStringLiteral("NetEase"));
                }

                // 5. KuGou candidate search & fetch
                {
                    server.responses.append({200, R"({"data":{"info":[{"songname":"Hello","singername":"Adele","duration":200,"hash":"kghash123"}]}})", 0, {}});
                    server.responses.append({200, R"({"candidates":[{"id":"cand99","accesskey":"ackey99"}]})", 0, {}});
                    server.responses.append({200, R"({"data":{"content":"WzAwOjAxLjAwXWt1Z291IGx5cmljcw=="}})", 0, {}});

                    KugouProvider kugou(nullptr, QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
                    QList<LyricCandidate> found;
                    Lyrics loaded;
                    QObject::connect(&kugou, &LyricsProvider::candidatesFound, [&](quint64, const QList<LyricCandidate> &c) {
                        found = c;
                    });
                    QObject::connect(&kugou, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });

                    kugou.searchCandidates(meta, 5);
                    check("regression 21: kugou candidate search responds", waitFor([&] { return !found.isEmpty(); }));
                    check("regression 21: kugou candidate id contains hash", !found.isEmpty() && found.first().id.startsWith(QStringLiteral("kghash123")));

                    if (!found.isEmpty()) {
                        kugou.fetchCandidateLyrics(found.first().id, 5);
                        check("regression 21: kugou fetch candidate loads lyrics", waitFor([&] { return loaded.isUsable(); }));
                        check("regression 21: kugou candidate attribution is KuGou", loaded.attributionData.provider == QStringLiteral("KuGou"));
                    }
                }

                // 6. QQ Music candidate search & fetch
                {
                    server.responses.append({200, R"({"req_1":{"data":{"body":{"song":{"list":[{"mid":"mid007","name":"Hello","singer":[{"name":"Adele"}],"interval":200}]}}}}})", 0, {}});
                    server.responses.append({200, R"({"req":{"data":{"lyric":""}}})", 0, {}});
                    server.responses.append({200, R"({"lyric":"WzAwOjAxLjAwXXFxIGx5cmljcw=="})", 0, {}});

                    QqMusicProvider qqmusic(nullptr, QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
                    QList<LyricCandidate> found;
                    Lyrics loaded;
                    QObject::connect(&qqmusic, &LyricsProvider::candidatesFound, [&](quint64, const QList<LyricCandidate> &c) {
                        found = c;
                    });
                    QObject::connect(&qqmusic, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });

                    qqmusic.searchCandidates(meta, 6);
                    check("regression 21: qqmusic candidate search responds", waitFor([&] { return !found.isEmpty(); }));
                    check("regression 21: qqmusic candidate id is mid007", !found.isEmpty() && found.first().id == QStringLiteral("mid007"));

                    qqmusic.fetchCandidateLyrics(QStringLiteral("mid007"), 6);
                    check("regression 21: qqmusic fetch candidate loads lyrics", waitFor([&] { return loaded.isUsable(); }));
                    check("regression 21: qqmusic candidate attribution is QQ Music", loaded.attributionData.provider == QStringLiteral("QQ Music"));
                }

                // 7. Unison candidate search & fetch
                {
                    server.responses.append({200, R"({"data":[{"id":"uni88","song":"Hello","artist":"Adele","duration":200}]})", 0, {}});
                    server.responses.append({200, R"({"data":{"lyrics":"[00:01.00]unison lyrics\n","format":"lrc"}})", 0, {}});

                    UnisonProvider unison(nullptr, QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort()));
                    QList<LyricCandidate> found;
                    Lyrics loaded;
                    QObject::connect(&unison, &LyricsProvider::candidatesFound, [&](quint64, const QList<LyricCandidate> &c) {
                        found = c;
                    });
                    QObject::connect(&unison, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });

                    unison.searchCandidates(meta, 7);
                    check("regression 21: unison candidate search responds", waitFor([&] { return !found.isEmpty(); }));
                    check("regression 21: unison candidate id is uni88", !found.isEmpty() && found.first().id == QStringLiteral("uni88"));
                    check("regression 21: unison candidate duration converted from seconds to ms", !found.isEmpty() && found.first().durationMs == 200000);

                    unison.fetchCandidateLyrics(QStringLiteral("uni88"), 7);
                    check("regression 21: unison fetch candidate loads lyrics", waitFor([&] { return loaded.isUsable(); }));
                    check("regression 21: unison candidate attribution is Unison", loaded.attributionData.provider == QStringLiteral("Unison"));
                }

                // 7b. lrc.red ISRC candidate fallback from .ttml to .lrc
                {
                    server.responses.append({404, "not found", 0, {}});
                    server.responses.append({200, "[00:01.00]isrc fallback lrc\n", 0, {}});

                    LrcRedProvider lrcred(nullptr, QStringLiteral("http://127.0.0.1:%1/").arg(server.serverPort()));
                    Lyrics loaded;
                    QObject::connect(&lrcred, &LyricsProvider::candidateLyricsLoaded, [&](quint64, const Lyrics &l) {
                        loaded = l;
                    });
                    lrcred.fetchCandidateLyrics(QStringLiteral("isrc:USRC17607839"), 71);
                    check("regression 21: lrcred isrc candidate falls back from .ttml to .lrc", waitFor([&] { return loaded.isUsable(); }));
                }

                // Real HTTP failures must not masquerade as valid empty results in any adapter.
                {
                    const QString base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
                    QList<LyricsProvider *> adapters{
                        new LrclibProvider(nullptr, server.apiBase()), new LrcRedProvider(nullptr, base + '/'),
                        new AmllProvider(nullptr, base), new NeteaseProvider(nullptr, base),
                        new KugouProvider(nullptr, base), new QqMusicProvider(nullptr, base), new UnisonProvider(nullptr, base)};
                    for (auto *adapter : adapters) {
                        int successes = 0, errors = 0, retryAfter = 0;
                        QObject::connect(adapter, &LyricsProvider::candidatesFound, adapter,
                                         [&](quint64, const QList<LyricCandidate> &, const QString &) { ++successes; });
                        QObject::connect(adapter, &LyricsProvider::candidateSearchFailed, adapter,
                                         [&](quint64, MissingReason, const QString &, int retry) { ++errors; retryAfter = retry; });
                        server.responses.append({429, "{}", 0, "Retry-After: 42\r\n"});
                        adapter->searchCandidates(meta, 80);
                        check(qPrintable(adapter->id() + ": HTTP 429 reaches failure signal with retry-after"),
                              waitFor([&] { return errors == 1; }) && successes == 0 && retryAfter == 42);
                        server.responses.append({503, "{}", 0, {}});
                        adapter->searchCandidates(meta, 81);
                        check(qPrintable(adapter->id() + ": HTTP 503 does not become negative cache or rate-limit"),
                              waitFor([&] { return errors == 2; }) && successes == 0 && retryAfter == 0);
                        server.responses.append({200, "not JSON", 0, {}});
                        adapter->searchCandidates(meta, 82);
                        check(qPrintable(adapter->id() + ": malformed JSON is a failure"),
                              waitFor([&] { return errors == 3; }) && successes == 0);
                        delete adapter;
                    }
                }

                // Integration tests on widget with fully isolated mock candidate providers
                class MockCandProvider : public LyricsProvider {
                public:
                    MockCandProvider(const QString &id, const QString &name, QObject *parent = nullptr)
                        : LyricsProvider(parent), m_id(id), m_name(name) {}

                    QString id() const override { return m_id; }
                    QString displayName() const override { return m_name; }
                    Capabilities capabilities() const override { return Capability::LineSync; }
                    bool isConfigured() const override { return true; }
                    bool supportsCandidateSearch() const override { return true; }
                    bool canHandle(const TrackMetadata &) const override { return true; }
                    void requestLyrics(const TrackMetadata &, quint64) override {}
                    void cancel() override {}

                    void searchCandidates(const TrackMetadata &meta, quint64 searchId) override {
                        ++searchCalls;
                        m_activeSearchId = searchId;
                        if (autoRespondCandidates) {
                            LyricCandidate cand;
                            cand.id = m_id + QStringLiteral("_cand_1");
                            cand.title = meta.title;
                            cand.artist = meta.artist;
                            cand.providerId = m_id;
                            cand.syncType = CandidateSyncType::Line;
                            cand.durationMs = 180000;
                            QTimer::singleShot(0, this, [this, searchId, cand]() {
                                if (m_activeSearchId == searchId) {
                                    Q_EMIT candidatesFound(searchId, {cand}, m_id);
                                }
                            });
                        }
                    }

                    void cancelCandidateSearch(quint64 searchId) override {
                        if (searchId == 0 || searchId == m_activeSearchId) {
                            m_activeSearchId = 0;
                            ++cancelSearchCount;
                        }
                    }

                    void fetchCandidateLyrics(const QString &candidateId, quint64 fetchId) override {
                        Q_UNUSED(candidateId);
                        m_activeFetchId = fetchId;
                        if (autoRespondFetch) {
                            Lyrics l;
                            l.type = LyricsType::Line;
                            LyricLine line;
                            line.text = m_name + QStringLiteral(" Lyrics");
                            line.startMs = 0;
                            line.endMs = 5000;
                            l.lines.append(line);
                            l.attributionData.provider = m_name;
                            QTimer::singleShot(0, this, [this, fetchId, l]() {
                                if (m_activeFetchId == fetchId) {
                                    Q_EMIT candidateLyricsLoaded(fetchId, l, m_id);
                                }
                            });
                        }
                    }

                    void cancelCandidateFetch(quint64 fetchId) override {
                        if (fetchId == 0 || fetchId == m_activeFetchId) {
                            m_activeFetchId = 0;
                            ++cancelFetchCount;
                        }
                    }

                    bool autoRespondCandidates = false;
                    bool autoRespondFetch = false;
                    quint64 m_activeSearchId = 0;
                    quint64 m_activeFetchId = 0;
                    int searchCalls = 0;
                    int cancelSearchCount = 0;
                    int cancelFetchCount = 0;
                private:
                    QString m_id;
                    QString m_name;
                };

                auto *mockLrclib = new MockCandProvider(QStringLiteral("lrclib"), QStringLiteral("LRCLIB"), widget.m_candidateController);
                auto *mockLrcred = new MockCandProvider(QStringLiteral("lrcred"), QStringLiteral("lrc.red"), widget.m_candidateController);
                auto *mockAmll = new MockCandProvider(QStringLiteral("amll"), QStringLiteral("AMLL"), widget.m_candidateController);
                auto *mockNetease = new MockCandProvider(QStringLiteral("netease"), QStringLiteral("NetEase"), widget.m_candidateController);
                auto *mockKugou = new MockCandProvider(QStringLiteral("kugou"), QStringLiteral("KuGou"), widget.m_candidateController);
                auto *mockQqmusic = new MockCandProvider(QStringLiteral("qqmusic"), QStringLiteral("QQ Music"), widget.m_candidateController);
                auto *mockUnison = new MockCandProvider(QStringLiteral("unison"), QStringLiteral("Unison"), widget.m_candidateController);

                widget.m_candidateController->registerProvider(mockLrclib);
                widget.m_candidateController->registerProvider(mockLrcred);
                widget.m_candidateController->registerProvider(mockAmll);
                widget.m_candidateController->registerProvider(mockNetease);
                widget.m_candidateController->registerProvider(mockKugou);
                widget.m_candidateController->registerProvider(mockQqmusic);
                widget.m_candidateController->registerProvider(mockUnison);

                Lyrics candA;
                candA.type = LyricsType::Line;
                LyricLine lineA;
                lineA.text = QStringLiteral("Candidate A line");
                lineA.startMs = 1000;
                lineA.endMs = 3000;
                candA.lines.append(lineA);
                candA.attributionData.provider = QStringLiteral("LRCLIB");

                Lyrics candB;
                candB.type = LyricsType::Line;
                LyricLine lineB;
                lineB.text = QStringLiteral("Candidate B line");
                lineB.startMs = 1000;
                lineB.endMs = 3000;
                candB.lines.append(lineB);
                candB.attributionData.provider = QStringLiteral("AMLL");

                // Sequential selections
                widget.m_trackTitle = QStringLiteral("Hello");
                widget.m_trackArtist = QStringLiteral("Adele");
                widget.openChooseMatchWindow();

                widget.onCandidateLyricsLoaded(candA, QStringLiteral("lrclib"));
                check("regression 21: isManualCandidateSelected is true after candidate loaded", widget.isManualCandidateSelected());
                check("regression 21: active provider updated to lrclib", widget.provider() == QStringLiteral("LRCLIB"));

                widget.onCandidateLyricsLoaded(candB, QStringLiteral("amll"));
                check("regression 21: sequential selection updates provider to AMLL", widget.provider() == QStringLiteral("AMLL"));

                // Track change during candidate search/fetch resets and ignores late candidate
                widget.openChooseMatchWindow();
                const quint64 candGen = widget.m_candidateLookupGeneration;
                // Track change occurs
                widget.m_trackTitle = QStringLiteral("New Song");
                widget.m_trackArtist = QStringLiteral("New Artist");
                ++widget.m_lookupGeneration;
                check("regression 21: lookupGeneration advanced", widget.m_lookupGeneration != candGen);

                // Late candidate response arrives
                widget.onCandidateLyricsLoaded(candA, QStringLiteral("lrclib"));
                check("regression 21: late candidate from old track is rejected", widget.m_lyrics.lines.isEmpty() || widget.m_lyrics.lines.first().text != candA.lines.first().text);

                // Disabling provider in settings blocks acceptance
                widget.useAutomaticSelection();
                check("regression 21: manual selection reset", !widget.isManualCandidateSelected());
                widget.openChooseMatchWindow();
                widget.onCandidateLyricsLoaded(candA, QStringLiteral("non_existent_provider"));
                check("regression 21: disabled/unknown provider candidate rejected", !widget.isManualCandidateSelected());

                // Blacklist prevents candidate acceptance
                widget.m_trackTitle = QStringLiteral("Blacklisted Candidate Song");
                widget.m_trackArtist = QStringLiteral("Some Artist");
                widget.toggleBlacklistCurrentTrack();
                check("regression 21: track is blacklisted", widget.isCurrentTrackBlacklisted());
                widget.openChooseMatchWindow();
                widget.onCandidateLyricsLoaded(candA, QStringLiteral("lrclib"));
                check("regression 21: blacklisted track rejects candidate", !widget.isManualCandidateSelected());
                widget.toggleBlacklistCurrentTrack(); // unblacklist

                // Error preserves previously displayed lyrics
                widget.openChooseMatchWindow();
                widget.onCandidateLyricsLoaded(candA, QStringLiteral("lrclib"));
                check("regression 21: candA is active", widget.hasLyrics());
                widget.onCandidateLyricsFailed(QStringLiteral("404 Not Found"));
                check("regression 21: previous lyrics preserved on fetch failure", widget.hasLyrics());

                // Returning to automatic selection
                check("regression 21: isManualCandidateSelected is true before return", widget.isManualCandidateSelected());
                widget.useAutomaticSelection();
                check("regression 21: isManualCandidateSelected is false after useAutomaticSelection", !widget.isManualCandidateSelected());

                // --- Specific lifecycle edge cases ---
                // 1) Closing window during loading: status becomes idle, fetch cancelled, late reply ignored
                {
                    widget.m_candidateController->close();
                    widget.m_candidateController->clearCache();
                    widget.m_candidateController->startSearch(meta, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    LyricCandidate c1;
                    c1.id = QStringLiteral("c1");
                    c1.title = QStringLiteral("Hello");
                    c1.artist = QStringLiteral("Adele");
                    c1.providerId = QStringLiteral("lrclib");
                    c1.syncType = CandidateSyncType::Line;
                    c1.durationMs = 200000;
                    widget.m_candidateController->onCandidatesFound(widget.m_candidateController->m_searchId, {c1}, QStringLiteral("lrclib"));
                    widget.m_candidateController->setSelectedIndex(0);
                    widget.m_candidateController->useSelected();
                    check("regression 21 lifecycle: status loading after useSelected", widget.m_candidateController->status() == QStringLiteral("loading"));
                    const quint64 fetchId1 = widget.m_candidateController->m_fetchId;

                    widget.m_candidateController->close();
                    check("regression 21 lifecycle: close sets status to idle", widget.m_candidateController->status() == QStringLiteral("idle"));
                    check("regression 21 lifecycle: cancelCandidateFetch called", mockLrclib->cancelFetchCount > 0);

                    // Late candidate loaded for closed window
                    widget.m_candidateController->onCandidateLyricsLoaded(fetchId1, candA, QStringLiteral("lrclib"));
                    check("regression 21 lifecycle: late candidate after close ignored", !widget.isManualCandidateSelected());
                }

                // 2) Rapid selection A -> B: A cancelled, late reply for A dropped, B applied
                {
                    widget.m_candidateController->close();
                    widget.m_candidateController->clearCache();
                    widget.m_candidateController->startSearch(meta, {QStringLiteral("lrclib"), QStringLiteral("amll")}, {QStringLiteral("lrclib"), QStringLiteral("amll")});
                    LyricCandidate cA;
                    cA.id = QStringLiteral("cA");
                    cA.title = QStringLiteral("Hello");
                    cA.artist = QStringLiteral("Adele");
                    cA.providerId = QStringLiteral("lrclib");
                    cA.syncType = CandidateSyncType::Line;
                    cA.durationMs = 200000;

                    LyricCandidate cB;
                    cB.id = QStringLiteral("cB");
                    cB.title = QStringLiteral("Hello");
                    cB.artist = QStringLiteral("Adele");
                    cB.providerId = QStringLiteral("amll");
                    cB.syncType = CandidateSyncType::Line;
                    cB.durationMs = 200000;

                    widget.m_candidateController->onCandidatesFound(widget.m_candidateController->m_searchId, {cA, cB}, QStringLiteral("lrclib"));
                    widget.m_candidateController->setSelectedIndex(0);
                    widget.m_candidateController->useSelected();
                    const quint64 fetchIdA = widget.m_candidateController->m_fetchId;
                    const int cancelsBeforeB = mockLrclib->cancelFetchCount;

                    widget.m_candidateController->setSelectedIndex(1);
                    widget.m_candidateController->useSelected();
                    const quint64 fetchIdB = widget.m_candidateController->m_fetchId;
                    check("regression 21 lifecycle: A cancelled on selecting B", mockLrclib->cancelFetchCount > cancelsBeforeB);
                    check("regression 21 lifecycle: fetchId advanced for B", fetchIdB > fetchIdA);

                    // Late response for A arrives
                    widget.m_candidateController->onCandidateLyricsLoaded(fetchIdA, candA, QStringLiteral("lrclib"));
                    check("regression 21 lifecycle: late A reply rejected", widget.provider() != QStringLiteral("LRCLIB"));

                    // Response for B arrives
                    widget.m_candidateController->onCandidateLyricsLoaded(fetchIdB, candB, QStringLiteral("amll"));
                    check("regression 21 lifecycle: B applied", widget.isManualCandidateSelected() && widget.provider() == QStringLiteral("AMLL"));
                }

                // 3) Empty enabled list: status nomatches, 0 requests launched
                {
                    const quint64 sBefore = mockLrclib->m_activeSearchId;
                    widget.m_candidateController->startSearch(meta, {QStringLiteral("lrclib")}, {});
                    check("regression 21 lifecycle: empty enabled list sets all_disabled", widget.m_candidateController->status() == QStringLiteral("all_disabled"));
                    check("regression 21 lifecycle: 0 provider requests launched", mockLrclib->m_activeSearchId == sBefore);
                }

                // 4) Repeat-one track change vs repeat same track
                {
                    widget.openChooseMatchWindow();
                    widget.onCandidateLyricsLoaded(candA, QStringLiteral("lrclib"));
                    check("regression 21 lifecycle: manual candidate active before repeat test", widget.isManualCandidateSelected());

                    widget.m_repeatTrack = true;
                    // Same track repeated: trackChanged is false
                    QVariantMap sameMeta;
                    sameMeta.insert(QStringLiteral("xesam:title"), widget.m_trackTitle);
                    sameMeta.insert(QStringLiteral("xesam:artist"), QStringList{widget.m_trackArtist});
                    widget.applyMetadata(sameMeta);
                    check("regression 21 lifecycle: natural repeat of same track preserves manual candidate", widget.isManualCandidateSelected());

                    // Track changes to different song
                    QVariantMap otherMeta;
                    otherMeta.insert(QStringLiteral("xesam:title"), QStringLiteral("Other Title"));
                    otherMeta.insert(QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Other Artist")});
                    widget.applyMetadata(otherMeta);
                    check("regression 21 lifecycle: different song resets manual candidate", !widget.isManualCandidateSelected());
                    widget.m_repeatTrack = false;
                }

                // 5) Candidate cache: consecutive openings reuse fresh results with 0 network calls
                {
                    widget.m_candidateController->clearCache();
                    mockLrclib->autoRespondCandidates = true;
                    mockLrclib->searchCalls = 0;

                    TrackMetadata cacheMeta;
                    cacheMeta.title = QStringLiteral("Cache Title");
                    cacheMeta.artist = QStringLiteral("Cache Artist");
                    cacheMeta.durationMs = 180000;

                    widget.m_candidateController->startSearch(cacheMeta, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    check("regression 21 cache: first search finishes ready", waitFor([&] {
                        return widget.m_candidateController->status() == QStringLiteral("ready");
                    }));
                    check("regression 21 cache: candidate returned", widget.m_candidateController->rawCandidates().size() == 1);
                    check("regression 21 cache: first search called provider once", mockLrclib->searchCalls == 1);
                    check("regression 21 cache: isUsingCachedResults is false on first search", !widget.m_candidateController->isUsingCachedResults());

                    // Second search for the same track
                    widget.m_candidateController->startSearch(cacheMeta, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    check("regression 21 cache: second search immediately ready", widget.m_candidateController->status() == QStringLiteral("ready"));
                    check("regression 21 cache: 0 network calls on second search", mockLrclib->searchCalls == 1);
                    check("regression 21 cache: candidate preserved", widget.m_candidateController->rawCandidates().size() == 1);
                    check("regression 21 cache: isUsingCachedResults is true", widget.m_candidateController->isUsingCachedResults());
                }

                // 6) In-flight protection: reopening during search does not restart
                {
                    mockLrclib->autoRespondCandidates = false;
                    TrackMetadata inFlightMeta;
                    inFlightMeta.title = QStringLiteral("InFlight Title");
                    inFlightMeta.artist = QStringLiteral("InFlight Artist");

                    widget.m_candidateController->startSearch(inFlightMeta, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    check("regression 21 cache: status is searching", widget.m_candidateController->status() == QStringLiteral("searching"));
                    const quint64 sid1 = widget.m_candidateController->m_searchId;
                    const int callsBefore = mockLrclib->searchCalls;

                    // Reopen same track while searching
                    widget.m_candidateController->startSearch(inFlightMeta, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    check("regression 21 cache: searchId not changed on reopen", widget.m_candidateController->m_searchId == sid1);
                    check("regression 21 cache: no new provider call on reopen", mockLrclib->searchCalls == callsBefore);
                    widget.m_candidateController->close();
                }

                // 7) Partial cache: cached providers return immediately while uncached are queried
                {
                    widget.m_candidateController->clearCache();
                    mockLrclib->autoRespondCandidates = true;
                    mockAmll->autoRespondCandidates = true;
                    mockLrclib->searchCalls = 0;
                    mockAmll->searchCalls = 0;

                    TrackMetadata partMeta;
                    partMeta.title = QStringLiteral("Partial Title");
                    partMeta.artist = QStringLiteral("Partial Artist");

                    // Step 1: query lrclib only so it gets cached
                    widget.m_candidateController->startSearch(partMeta, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    check("regression 21 cache: lrclib search finishes", waitFor([&] {
                        return widget.m_candidateController->status() == QStringLiteral("ready");
                    }));
                    check("regression 21 cache: lrclib called once", mockLrclib->searchCalls == 1);

                    // Step 2: query both lrclib and amll
                    // lrclib should be reused from cache without call, amll should be called
                    widget.m_candidateController->startSearch(partMeta, {QStringLiteral("lrclib"), QStringLiteral("amll")}, {QStringLiteral("lrclib"), QStringLiteral("amll")});
                    check("regression 21 cache: combined search finishes", waitFor([&] {
                        return widget.m_candidateController->status() == QStringLiteral("ready");
                    }));
                    check("regression 21 cache: lrclib was not called again", mockLrclib->searchCalls == 1);
                    check("regression 21 cache: amll was called once", mockAmll->searchCalls == 1);
                    check("regression 21 cache: both candidates present", widget.m_candidateController->rawCandidates().size() == 2);
                }

                // 8) Search again failure preserves previous candidate list and sets warning
                {
                    check("regression 21 refresh: candidates present before refresh", widget.m_candidateController->rawCandidates().size() == 2);
                    mockLrclib->autoRespondCandidates = false;
                    mockAmll->autoRespondCandidates = false;

                    widget.m_candidateController->searchAgain();
                    check("regression 21 refresh: candidates preserved during searchAgain", widget.m_candidateController->rawCandidates().size() == 2);
                    check("regression 21 refresh: hasUsableResults is true", widget.m_candidateController->hasUsableResults());

                    const quint64 refSid = widget.m_candidateController->m_searchId;
                    widget.m_candidateController->onCandidateSearchFailed(refSid, MissingReason::Unreachable, QStringLiteral("lrclib"));
                    widget.m_candidateController->onCandidateSearchFailed(refSid, MissingReason::Unreachable, QStringLiteral("amll"));

                    check("regression 21 refresh: status returned to ready after refresh failure", widget.m_candidateController->status() == QStringLiteral("ready"));
                    check("regression 21 refresh: previous candidates still preserved", widget.m_candidateController->rawCandidates().size() == 2);
                    check("regression 21 refresh: refreshErrorMessage set", !widget.m_candidateController->refreshErrorMessage().isEmpty());
                }

                // 9) 429 cooldown: provider skipped during cooldown
                {
                    widget.m_candidateController->clearCache();
                    mockLrclib->autoRespondCandidates = false;
                    mockLrclib->searchCalls = 0;

                    TrackMetadata cdMeta1;
                    cdMeta1.title = QStringLiteral("429 Track 1");
                    cdMeta1.artist = QStringLiteral("Artist");

                    widget.m_candidateController->startSearch(cdMeta1, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    const quint64 sid429 = widget.m_candidateController->m_searchId;
                    widget.m_candidateController->onCandidateSearchFailed(sid429, MissingReason::Unreachable, QStringLiteral("lrclib"), 60);
                    check("regression 21 cooldown: lrclib called for track 1", mockLrclib->searchCalls == 1);

                    // Search different track during cooldown
                    TrackMetadata cdMeta2;
                    cdMeta2.title = QStringLiteral("429 Track 2");
                    cdMeta2.artist = QStringLiteral("Artist");

                    widget.m_candidateController->startSearch(cdMeta2, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    check("regression 21 cooldown: lrclib skipped during cooldown (searchCalls still 1)", mockLrclib->searchCalls == 1);
                    check("cooldown: empty search reports rate limit and retry time",
                          widget.m_candidateController->status() == QStringLiteral("rate_limited")
                          && widget.m_candidateController->retryAvailableAtMs() > QDateTime::currentMSecsSinceEpoch());
                }

                // 10) Candidate cache LRU eviction (max 20 contexts)
                {
                    widget.m_candidateController->clearCache();
                    mockLrclib->autoRespondCandidates = true;

                    for (int i = 0; i < 22; ++i) {
                        TrackMetadata lruMeta;
                        lruMeta.title = QStringLiteral("LRU Song %1").arg(i);
                        lruMeta.artist = QStringLiteral("Artist");
                        widget.m_candidateController->startSearch(lruMeta, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                        waitFor([&] { return widget.m_candidateController->status() == QStringLiteral("ready"); });
                    }

                    // Querying song 0 (which was evicted) should trigger a new search call
                    const int callsBefore0 = mockLrclib->searchCalls;
                    TrackMetadata song0;
                    song0.title = QStringLiteral("LRU Song 0");
                    song0.artist = QStringLiteral("Artist");
                    widget.m_candidateController->startSearch(song0, {QStringLiteral("lrclib")}, {QStringLiteral("lrclib")});
                    waitFor([&] { return widget.m_candidateController->status() == QStringLiteral("ready"); });
                    check("regression 21 LRU: song 0 was evicted and required network call", mockLrclib->searchCalls > callsBefore0);
                }

                // 11) Disabling active manual provider in settings resets manualCandidateSelected
                {
                    widget.m_activeProviderId = QStringLiteral("lrclib");
                    widget.m_manualCandidateSelected = true;
                    check("regression 21 settings: manual selection true before disabling", widget.isManualCandidateSelected());

                    bool signalEmitted = false;
                    const auto connection = QObject::connect(&widget, &LrcApplet::manualCandidateSelectedChanged, [&]() {
                        signalEmitted = true;
                    });

                    widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("disabledProviders"), QStringLiteral("lrclib,amll"));
                    widget.readSettings();
                    check("regression 21 settings: manual selection reset to false when provider disabled", !widget.isManualCandidateSelected());
                    check("regression 21 settings: manualCandidateSelectedChanged emitted", signalEmitted);
                    QObject::disconnect(connection);

                    // Restore configuration
                    widget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("disabledProviders"), QString());
                    widget.readSettings();
                }

                // ChooseMatchWindow.qml component verification
                QQmlEngine matchEngine;
                QQmlEngine::setObjectOwnership(&widget, QQmlEngine::CppOwnership);
                matchEngine.rootContext()->setContextObject(new KLocalizedContext(&matchEngine));
                matchEngine.rootContext()->setContextProperty(QStringLiteral("Plasmoid"), &widget);

                QString matchQmlPath;
#ifdef SOURCE_DIR
                matchQmlPath = QStringLiteral(SOURCE_DIR "/contents/ui/ChooseMatchWindow.qml");
#endif
                if (matchQmlPath.isEmpty() || !QFile::exists(matchQmlPath)) {
                    const QStringList cands = {
                        QDir::currentPath() + QStringLiteral("/contents/ui/ChooseMatchWindow.qml"),
                        QCoreApplication::applicationDirPath() + QStringLiteral("/../contents/ui/ChooseMatchWindow.qml"),
                        QCoreApplication::applicationDirPath() + QStringLiteral("/contents/ui/ChooseMatchWindow.qml")
                    };
                    for (const auto &c : cands) {
                        if (QFile::exists(c)) {
                            matchQmlPath = c;
                            break;
                        }
                    }
                }

                QQmlComponent matchComp(&matchEngine, QUrl::fromLocalFile(matchQmlPath));
                check("regression 21: ChooseMatchWindow.qml loads cleanly", !matchComp.isError(), matchComp.errorString());
                QObject *matchObj = matchComp.create();
                check("regression 21: ChooseMatchWindow object created", matchObj != nullptr);

                if (matchObj) {
                    QQmlEngine::setObjectOwnership(matchObj, QQmlEngine::CppOwnership);
                    QMetaObject::invokeMethod(matchObj, "openWindow", Q_ARG(QVariant, QVariant::fromValue(static_cast<QObject*>(&widget))));
                    check("regression 21: ChooseMatchWindow plasmoidApplet set", matchObj->property("plasmoidApplet").isValid());
                    check("regression 21: ChooseMatchWindow controller property valid", matchObj->property("controller").isValid());

                    // Exercise the real button while an uncached source is still pending.
                    auto *controller = widget.m_candidateController;
                    controller->close();
                    controller->clearCache();
                    controller->setProviderTimeoutMs(80);
                    mockLrclib->autoRespondCandidates = true;
                    mockLrclib->autoRespondFetch = false;
                    mockAmll->autoRespondCandidates = false;
                    TrackMetadata earlyMeta;
                    earlyMeta.title = QStringLiteral("Early selection");
                    earlyMeta.artist = QStringLiteral("Test Artist");
                    controller->startSearch(earlyMeta, {"lrclib", "amll"}, {"lrclib", "amll"});
                    check("early-choice: first candidate arrives before slow source finishes",
                          waitFor([&] { return controller->hasUsableResults(); }));
                    check("early-choice: background search is still active", controller->isSearching());
                    QObject *useButton = matchObj->findChild<QObject *>(QStringLiteral("useSelectedButton"));
                    check("early-choice: real QML button enabled during background search",
                          useButton && useButton->property("enabled").toBool());
                    const quint64 earlySearchId = controller->m_searchId;
                    const int previousCancels = mockAmll->cancelSearchCount;
                    if (useButton) QMetaObject::invokeMethod(useButton, "clicked");
                    check("early-choice: button starts download immediately", controller->isLoading());
                    check("early-choice: slow source cancelled", mockAmll->cancelSearchCount > previousCancels);
                    check("early-choice: late search callbacks invalidated", controller->m_searchId != earlySearchId);
                    mockAmll->candidatesFound(earlySearchId, {}, QStringLiteral("amll"));
                    check("early-choice: late callback cannot interrupt download", controller->isLoading());
                    controller->close();
                    const int callsBeforeCache = mockLrclib->searchCalls;
                    controller->startSearch(earlyMeta, {"lrclib", "amll"}, {"lrclib", "amll"});
                    check("early-choice: completed source cache survives early selection",
                          mockLrclib->searchCalls == callsBeforeCache && controller->hasUsableResults());
                    check("early-choice: cached result selectable while missing source refreshes",
                          useButton && useButton->property("enabled").toBool());
                    controller->close();

                    // Two stuck requests must release their slots for a fast reserve.
                    controller->clearCache();
                    mockNetease->autoRespondCandidates = false;
                    TrackMetadata timeoutMeta;
                    timeoutMeta.title = QStringLiteral("Provider budget fallback");
                    timeoutMeta.artist = QStringLiteral("Test Artist");
                    controller->startSearch(timeoutMeta, {"amll", "netease", "lrclib"}, {"amll", "netease", "lrclib"});
                    check("candidate-budget: fast reserve runs after slow sources expire",
                          waitFor([&] { return controller->status() == QStringLiteral("ready"); }, 800));
                    check("candidate-budget: reserve candidate available", controller->rawCandidates().size() == 1);
                    check("candidate-budget: scheduling timeout is not a rate limit",
                          !controller->m_providerRateLimitUntilMs.contains(QStringLiteral("amll"))
                          && !controller->m_providerRateLimitUntilMs.contains(QStringLiteral("netease")));

                    // A stale successful result remains usable while it is refreshed.
                    controller->close();
                    controller->m_trackCache[controller->m_currentContextKey].providerResults[QStringLiteral("lrclib")].timestampMs
                        -= CandidateSearchController::kFreshTtlMs + 1000;
                    mockLrclib->autoRespondCandidates = false;
                    controller->startSearch(timeoutMeta, {"lrclib"}, {"lrclib"});
                    check("stale-choice: cached candidates shown during refresh",
                          controller->isSearching() && controller->hasUsableResults());
                    check("stale-choice: cached result remains selectable",
                          useButton && useButton->property("enabled").toBool());
                    check("stale-choice: timeout preserves last successful candidates",
                          waitFor([&] { return controller->status() == QStringLiteral("ready"); }, 800)
                          && controller->rawCandidates().size() == 1);
                    controller->close();

                    // Empty results expire after one minute, not the five-minute positive TTL.
                    controller->clearCache();
                    controller->startSearch(earlyMeta, {"lrclib"}, {"lrclib"});
                    controller->onCandidatesFound(controller->m_searchId, {}, QStringLiteral("lrclib"));
                    controller->m_trackCache[controller->m_currentContextKey].providerResults[QStringLiteral("lrclib")].timestampMs
                        -= CandidateSearchController::kNegativeTtlMs + 1000;
                    const int callsBeforeNegativeExpiry = mockLrclib->searchCalls;
                    controller->startSearch(earlyMeta, {"lrclib"}, {"lrclib"});
                    check("negative-candidate-cache: one-minute expiry triggers new request",
                          mockLrclib->searchCalls == callsBeforeNegativeExpiry + 1);
                    controller->close();
                    controller->clearCache();
                    mockLrclib->autoRespondCandidates = true;
                    mockAmll->autoRespondCandidates = true;
                    controller->startSearch(earlyMeta, {"lrclib", "amll"}, {"lrclib", "amll"});
                    check("partial-refresh: initial sources succeed", waitFor([&] { return controller->status() == "ready"; }));
                    mockAmll->autoRespondCandidates = false;
                    controller->searchAgain();
                    Q_EMIT mockAmll->candidateSearchFailed(controller->m_searchId, MissingReason::Unreachable, "amll", 42);
                    check("partial-refresh: successful and failed source results retained",
                          waitFor([&] { return controller->status() == "ready"; }) && controller->rawCandidates().size() == 2);
                    check("partial-refresh: real rate-limit signal sets cooldown", controller->m_providerRateLimitUntilMs.contains("amll"));
                    check("candidate-cache: byte accounting stays bounded", controller->m_totalCacheSizeBytes > 0
                          && controller->m_totalCacheSizeBytes <= CandidateSearchController::kMaxCacheSizeBytes);

                    // Refresh when one provider is in 429 cooldown and the other fails must preserve previous candidates
                    mockLrclib->autoRespondCandidates = false;
                    controller->searchAgain();
                    Q_EMIT mockLrclib->candidateSearchFailed(controller->m_searchId, MissingReason::Unreachable, "lrclib", 0);
                    check("cooldown-refresh-failure: status stays ready and preserves previous candidates",
                          controller->status() == QStringLiteral("ready") && controller->rawCandidates().size() == 2);
                    check("cooldown-refresh-failure: refreshErrorMessage set when only rate-limited cached entry exists",
                          !controller->refreshErrorMessage().isEmpty());

                    // Fresh negative cache hit + failed network provider must report nomatches, not no_response
                    controller->close();
                    controller->clearCache();
                    mockLrclib->autoRespondCandidates = false;
                    mockAmll->autoRespondCandidates = false;
                    TrackMetadata negMeta;
                    negMeta.title = QStringLiteral("Negative Cache Song");
                    negMeta.artist = QStringLiteral("Artist");
                    controller->startSearch(negMeta, {"lrclib"}, {"lrclib"});
                    controller->onCandidatesFound(controller->m_searchId, {}, QStringLiteral("lrclib"));
                    check("negative-cache-hit: initial empty search sets nomatches", controller->status() == QStringLiteral("nomatches"));
                    controller->startSearch(negMeta, {"lrclib", "amll"}, {"lrclib", "amll"});
                    Q_EMIT mockAmll->candidateSearchFailed(controller->m_searchId, MissingReason::Unreachable, QStringLiteral("amll"), 0);
                    check("negative-cache-hit: cached empty response + network failure yields nomatches",
                          controller->status() == QStringLiteral("nomatches"));

                    // Pause hidden state must not report isIntro or isBreak
                    widget.m_pauseHidden = true;
                    check("pause-hidden: isIntro is false while pauseHidden", !widget.isIntro());
                    check("pause-hidden: isBreak is false while pauseHidden", !widget.isBreak());
                    widget.m_pauseHidden = false;

                    // Negative userOffsetMs in diagnosticReport must format with + instead of --
                    widget.m_lyricOffset = -200;
                    const QString negOffsetReport = widget.diagnosticReport();
                    check("diagnostic-report: negative userOffsetMs formatted as +200 ms without double minus",
                          negOffsetReport.contains(QStringLiteral("User Lyric Offset (userOffset):     +200 ms"))
                          && !negOffsetReport.contains(QStringLiteral("--200 ms")));
                    widget.m_lyricOffset = 0;

                    // Manual Spicy candidate without validUntilMs must be rejected, and valid one arms m_expiryGeneration
                    widget.openChooseMatchWindow();
                    Lyrics invalidSpicyCand;
                    invalidSpicyCand.type = LyricsType::Syllable;
                    LyricLine spicyLine;
                    spicyLine.startMs = 1000;
                    spicyLine.endMs = 2000;
                    spicyLine.text = QStringLiteral("line");
                    invalidSpicyCand.lines.append(spicyLine);
                    invalidSpicyCand.validUntilMs = 0;
                    widget.m_manualCandidateSelected = false;
                    widget.onCandidateLyricsLoaded(invalidSpicyCand, QStringLiteral("spicy"));
                    check("manual-spicy: candidate without validUntilMs rejected", !widget.isManualCandidateSelected());

                    Lyrics validSpicyCand = invalidSpicyCand;
                    validSpicyCand.validUntilMs = QDateTime::currentMSecsSinceEpoch() + 60000;
                    widget.onCandidateLyricsLoaded(validSpicyCand, QStringLiteral("spicy"));
                    check("manual-spicy: valid candidate accepted and arms expiryGeneration",
                          widget.isManualCandidateSelected() && widget.m_expiryGeneration == widget.m_lookupGeneration);

                    controller->close();
                    controller->setProviderTimeoutMs(4000);
                    delete matchObj;
                }

                // Exercise the public applet entry points with isolated providers and storage.
                LrcApplet songWidget(nullptr, KPluginMetaData(), {});
                for (auto *source : songWidget.m_pipeline->allProviders()) {
                    source->setEnabled(source->id() == QStringLiteral("local"));
                }
                auto *automatic = new FakeSettingsProvider;
                automatic->setParent(songWidget.m_pipeline);
                songWidget.m_pipeline->registerProvider(automatic);
                auto *remembered = new MockCandProvider(automatic->id(), QStringLiteral("Stored match"), songWidget.m_candidateController);
                remembered->autoRespondCandidates = true;
                remembered->autoRespondFetch = true;
                songWidget.m_candidateController->registerProvider(remembered);
                songWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.songtest");

                const QVariantMap firstSong{{QStringLiteral("xesam:title"), QStringLiteral("Stored song")},
                    {QStringLiteral("mpris:trackid"), QStringLiteral("/tracks/first")},
                    {QStringLiteral("mpris:length"), 180000000}};
                QVariantMap otherSong = firstSong;
                otherSong[QStringLiteral("xesam:album")] = QStringLiteral("Other release");
                otherSong[QStringLiteral("mpris:trackid")] = QStringLiteral("/tracks/other");
                songWidget.applyMetadata(firstSong);
                const QString firstKey = songWidget.songKey();
                songWidget.openChooseMatchWindow();
                check("remembered match: manual search completes", waitFor([&] { return songWidget.m_candidateController->hasUsableResults(); }));
                songWidget.m_candidateController->useSelected();
                check("remembered match: manual candidate selected", waitFor([&] { return songWidget.isManualCandidateSelected(); }));
                songWidget.rememberSongLyrics(firstKey, 350);
                check("remembered match: ID and song timing stored", songWidget.m_savedCandidateId == automatic->id() + QStringLiteral("_cand_1")
                      && songWidget.songLyricOffset() == 350);

                songWidget.applyMetadata(otherSong);
                check("remembered match: a different album has its own preferences", songWidget.songKey() != firstKey
                      && !songWidget.hasSongPreferences() && songWidget.songLyricOffset() == 0);
                const int autoCallsBeforeRestore = automatic->requestCalls;
                songWidget.applyMetadata(firstSong);
                check("remembered match: stored choice and offset restored", waitFor([&] { return songWidget.isManualCandidateSelected(); })
                      && songWidget.songLyricOffset() == 350 && automatic->requestCalls == autoCallsBeforeRestore);

                remembered->autoRespondFetch = false;
                songWidget.applyMetadata(otherSong);
                songWidget.applyMetadata(firstSong);
                check("remembered match: restoration starts for the saved song", songWidget.m_candidateController->isRestoringMatch());
                const int autoCallsBeforeFailure = automatic->requestCalls;
                Q_EMIT remembered->candidateLyricsFailed(remembered->m_activeFetchId, MissingReason::NotFound, automatic->id());
                check("remembered match: failed fetch falls back to automatic search", automatic->requestCalls == autoCallsBeforeFailure + 1
                      && !songWidget.isManualCandidateSelected() && songWidget.songLyricOffset() == 350);

                QTemporaryDir importFiles;
                const QByteArray sourceLrc = "[00:01.00]First <line>\n[00:03.00]Second line\n";
                const QString localLyrics = QStringLiteral("First <line>\nSecond line");
                QFile sourceFile(importFiles.filePath(QStringLiteral("song.lrc")));
                check("import: create a local LRC", sourceFile.open(QIODevice::WriteOnly));
                sourceFile.write(sourceLrc);
                sourceFile.close();
                const QUrl sourceUrl = QUrl::fromLocalFile(sourceFile.fileName());
                const auto preview = songWidget.previewLrcImport(sourceUrl, firstKey);
                check("import: valid LRC previews two timed lines", preview.value(QStringLiteral("lineCount")).toInt() == 2);
                songWidget.applyMetadata(otherSong);
                check("import: switching tracks invalidates the preview", !songWidget.saveLrcImport(firstKey, 200).isEmpty());
                songWidget.applyMetadata(firstSong);
                songWidget.previewLrcImport(sourceUrl, firstKey);
                check("import: saves a copy and shows it immediately", songWidget.saveLrcImport(firstKey, 200).isEmpty()
                      && songWidget.hasImportedLyrics() && songWidget.songLyricOffset() == 200
                      && songWidget.fullLyrics() == localLyrics);
                songWidget.applyMetadata(otherSong);
                songWidget.applyMetadata(firstSong);
                check("import: local copy and offset reload for the same track", songWidget.fullLyrics() == localLyrics
                      && songWidget.songLyricOffset() == 200 && songWidget.m_savedCandidateId.isEmpty());

                QQmlComponent readerComponent(&matchEngine, QUrl::fromLocalFile(QStringLiteral(SOURCE_DIR "/contents/ui/SongLyricsWindow.qml")));
                QScopedPointer<QObject> readerWindow(readerComponent.create());
                check("reader: lyrics window loads", !readerWindow.isNull(), readerComponent.errorString());
                if (readerWindow) {
                    QQmlEngine::setObjectOwnership(&songWidget, QQmlEngine::CppOwnership);
                    readerWindow->setProperty("plasmoidApplet", QVariant::fromValue(static_cast<QObject *>(&songWidget)));
                    songWidget.onPlayerSeeked(4000000);
                    check("reader fixture: playback is on the second line", songWidget.lineIndex() == 1);
                    const bool opened = QMetaObject::invokeMethod(readerWindow.data(), "openCurrentSnapshot");
                    QCoreApplication::processEvents();
                    auto *snapshotText = readerWindow->findChild<QObject *>(QStringLiteral("lyricsText"));
                    const auto *copyAll = readerWindow->findChild<QObject *>(QStringLiteral("copyAllButton"));
                    const auto *songOffset = readerWindow->findChild<QObject *>(QStringLiteral("songOffset"));
                    check("reader: opens at the beginning with the full text visible and no auto-selection",
                          opened && snapshotText && snapshotText->property("visible").toBool()
                              && snapshotText->property("text").toString() == localLyrics
                              && snapshotText->property("cursorPosition").toInt() == 0
                              && snapshotText->property("selectedText").toString().isEmpty());
                    check("reader: the displayed song's timing can be adjusted", songOffset && songOffset->property("visible").toBool()
                          && songOffset->property("value").toInt() == 200);
                    songWidget.applyMetadata(otherSong);
                    check("snapshot: track changes preserve local text and export", snapshotText && copyAll
                          && snapshotText->property("text").toString() == localLyrics
                          && copyAll->property("enabled").toBool());
                    check("reader: changing tracks hides the timing controls for the previous song",
                          songOffset && !songOffset->property("visible").toBool());
                    songWidget.applyMetadata(firstSong);

                    Lyrics apiSnapshot;
                    apiSnapshot.type = LyricsType::Line;
                    LyricLine apiLine;
                    apiLine.startMs = 1000;
                    apiLine.endMs = 8000;
                    apiLine.text = QStringLiteral("Temporary API lyric");
                    apiSnapshot.lines = {apiLine};
                    apiSnapshot.validUntilMs = QDateTime::currentMSecsSinceEpoch() + 250;
                    songWidget.onPipelineResolved(songWidget.m_lookupGeneration, apiSnapshot, QStringLiteral("spicy"));
                    QMetaObject::invokeMethod(readerWindow.data(), "openCurrentSnapshot");
                    songWidget.applyMetadata(otherSong);
                    check("snapshot: API text survives a track change with export disabled", snapshotText && copyAll
                          && snapshotText->property("text").toString() == apiLine.text && !copyAll->property("enabled").toBool());
                    check("snapshot: expired API content clears without replacing the current track",
                          waitFor([&] { return readerWindow->property("isExpired").toBool(); }, 1000)
                              && snapshotText && snapshotText->property("text").toString().isEmpty()
                              && songWidget.songKey() != firstKey);
                    songWidget.applyMetadata(firstSong);
                }

                QQmlComponent importComponent(&matchEngine, QUrl::fromLocalFile(QStringLiteral(SOURCE_DIR "/contents/ui/ImportLyricsWindow.qml")));
                QScopedPointer<QObject> importWindow(importComponent.create());
                check("import: file dialog and preview window load", !importWindow.isNull(), importComponent.errorString());
                if (importWindow) {
                    importWindow->setProperty("previewResult", preview);
                    const auto *previewText = importWindow->findChild<QObject *>(QStringLiteral("importPreviewText"));
                    check("import: preview displays local text with a timestamp", previewText
                          && previewText->property("text").toString().startsWith(QStringLiteral("0:01.000  First <line>")));
                }
                songWidget.removeImportedLyrics();
                check("import: removing the copy preserves the original", !songWidget.hasImportedLyrics() && sourceFile.exists());
            }
        }

        // Popup media controller & metadata tests
        {
            LrcApplet mediaWidget(nullptr, KPluginMetaData(), {});
            mediaWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.spotify");
            mediaWidget.m_player = QStringLiteral("spotify");
            mediaWidget.m_playing = true;
            mediaWidget.m_playingKnown = true;

            int trackNotifications = 0;
            QObject::connect(&mediaWidget, &LrcApplet::trackInfoChanged, [&] { ++trackNotifications; });

            const QVariantMap initialMeta = {
                {QStringLiteral("xesam:title"), QStringLiteral("breesh breesh")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Nettspend")}},
                {QStringLiteral("xesam:album"), QStringLiteral("HIM")},
                {QStringLiteral("mpris:length"), qint64(134000000)},
                {QStringLiteral("mpris:artUrl"), QStringLiteral("https://open.spotify.com/image/ab67616d0000b273deadbeef")},
                {QStringLiteral("mpris:trackid"), QStringLiteral("/com/spotify/track/3n3Ppam7vgaVa1iaRUc9Lp")}
            };
            mediaWidget.applyMetadata(initialMeta);
            check("media: extracts title, artist, album, duration, and rewrites legacy Spotify artUrl",
                  mediaWidget.trackTitle() == QStringLiteral("breesh breesh")
                      && mediaWidget.trackArtist() == QStringLiteral("Nettspend")
                      && mediaWidget.trackAlbum() == QStringLiteral("HIM")
                      && mediaWidget.trackDurationMs() == 134000
                      && mediaWidget.artUrl() == QStringLiteral("https://i.scdn.co/image/ab67616d0000b273deadbeef"));

            const int beforeUpdate = trackNotifications;
            QVariantMap delayedArtMeta = initialMeta;
            delayedArtMeta.insert(QStringLiteral("mpris:artUrl"), QStringLiteral("https://i.scdn.co/image/updatedcover"));
            mediaWidget.applyMetadata(delayedArtMeta);
            check("media: delayed artUrl update on same track notifies trackInfoChanged",
                  mediaWidget.artUrl() == QStringLiteral("https://i.scdn.co/image/updatedcover")
                      && trackNotifications > beforeUpdate);

            QVariantMap unsafeArtMeta = initialMeta;
            unsafeArtMeta.insert(QStringLiteral("mpris:artUrl"), QStringLiteral("javascript:alert(1)"));
            mediaWidget.applyMetadata(unsafeArtMeta);
            check("media: unsafe artUrl scheme is rejected", mediaWidget.artUrl().isEmpty());

            mediaWidget.applyPlayerProperties({
                {QStringLiteral("CanControl"), true},
                {QStringLiteral("CanPlay"), true},
                {QStringLiteral("CanPause"), true},
                {QStringLiteral("CanGoNext"), true},
                {QStringLiteral("CanGoPrevious"), false},
                {QStringLiteral("CanSeek"), true},
                {QStringLiteral("Shuffle"), true},
                {QStringLiteral("LoopStatus"), QStringLiteral("Playlist")}
            }, {});
            check("media: MPRIS player capabilities and modes are exposed",
                  mediaWidget.canPlayPause() && mediaWidget.canGoNext() && !mediaWidget.canGoPrevious()
                      && mediaWidget.canSeek() && mediaWidget.hasShuffle() && mediaWidget.shuffle()
                      && mediaWidget.hasLoopStatus() && mediaWidget.loopStatus() == QStringLiteral("Playlist"));

            mediaWidget.seekToPosition(45000);
            check("media: seekToPosition updates live playbackPositionMs immediately",
                  mediaWidget.playbackPositionMs() >= 45000 && mediaWidget.playbackPositionMs() <= 46000);

            mediaWidget.cycleLoopStatus();
            check("media: cycleLoopStatus transitions Playlist -> Track",
                  mediaWidget.loopStatus() == QStringLiteral("Track") && mediaWidget.m_repeatTrack);
            mediaWidget.toggleShuffle();
            check("media: toggleShuffle flips shuffle state", !mediaWidget.shuffle());

            mediaWidget.applyPlayerProperties({}, {QStringLiteral("Shuffle"), QStringLiteral("LoopStatus")});
            check("media: invalidating Shuffle and LoopStatus hides mode controls",
                  !mediaWidget.hasShuffle() && !mediaWidget.hasLoopStatus() && mediaWidget.loopStatus().isEmpty());

            mediaWidget.clearDisplay();
            check("media: clearDisplay clears separated metadata and artUrl",
                  mediaWidget.trackTitle().isEmpty() && mediaWidget.trackArtist().isEmpty()
                      && mediaWidget.trackAlbum().isEmpty() && mediaWidget.artUrl().isEmpty()
                      && mediaWidget.trackDurationMs() == 0);

            QStringList popupWarnings;
            QQmlEngine popupEngine;
            KLocalizedContext popupLocalization(&popupEngine);
            popupEngine.rootContext()->setContextObject(&popupLocalization);
            QObject::connect(&popupEngine, &QQmlEngine::warnings, [&](const QList<QQmlError> &warnings) {
                for (const auto &warning : warnings) {
                    popupWarnings.append(warning.toString());
                }
            });
            QQmlComponent fullPopup(&popupEngine, QUrl::fromLocalFile(QStringLiteral(SOURCE_DIR "/contents/ui/LyricPopup.qml")));
            QScopedPointer<QObject> fullPopupObj(fullPopup.createWithInitialProperties({
                {QStringLiteral("trackInfo"), QStringLiteral("Nettspend — breesh breesh")},
                {QStringLiteral("trackTitle"), QStringLiteral("breesh breesh")},
                {QStringLiteral("trackArtist"), QStringLiteral("Nettspend")},
                {QStringLiteral("trackAlbum"), QStringLiteral("HIM")},
                {QStringLiteral("playerName"), QStringLiteral("spotify")},
                {QStringLiteral("hasPlayer"), true},
                {QStringLiteral("playing"), true},
                {QStringLiteral("trackDurationMs"), 134000.0},
                {QStringLiteral("playbackPositionMs"), 42000.0},
                {QStringLiteral("canGoNext"), true},
                {QStringLiteral("canGoPrevious"), true},
                {QStringLiteral("canPlayPause"), true},
                {QStringLiteral("canSeek"), true},
                {QStringLiteral("hasShuffle"), true},
                {QStringLiteral("shuffle"), false},
                {QStringLiteral("hasLoopStatus"), true},
                {QStringLiteral("loopStatus"), QStringLiteral("Track")},
                {QStringLiteral("hasLyrics"), true},
                {QStringLiteral("line"), QStringLiteral("Current lyric line")},
                {QStringLiteral("attribution"), QStringLiteral("lrc.red")},
                {QStringLiteral("showAttribution"), true}
            }));
            check("media popup: loads full player controls without QML warnings",
                  !fullPopupObj.isNull() && popupWarnings.isEmpty(),
                  fullPopup.errorString() + popupWarnings.join(QStringLiteral("\n")));
            if (fullPopupObj) {
                const double w = fullPopupObj->property("implicitWidth").toDouble();
                const double h = fullPopupObj->property("implicitHeight").toDouble();
                check("media popup: reports full non-clipped implicit size for Plasma AppletPopup",
                      w >= 300.0 && h >= 200.0,
                      QStringLiteral("got %1x%2").arg(w).arg(h));
                fullPopupObj->setProperty("blurBackground", false);
                fullPopupObj->setProperty("roundedCorners", false);
                check("media popup: disables album cover rounding and background blur cleanly",
                      fullPopupObj->property("cardRadius").toInt() > 0
                          && fullPopupObj->property("coverRadius").toInt() == 0
                          && popupWarnings.isEmpty(),
                      popupWarnings.join(QStringLiteral("\n")));
            }
            check("media settings: popup blur and rounded corners default to enabled",
                  mediaWidget.popupBlurBackground() && mediaWidget.popupRoundedCorners());
            mediaWidget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("popupBlurBackground"), false);
            mediaWidget.config().group(QStringLiteral("General")).writeEntry(QStringLiteral("popupRoundedCorners"), false);
            mediaWidget.readSettings();
            check("media settings: popup blur and rounded corners follow configuration",
                  !mediaWidget.popupBlurBackground() && !mediaWidget.popupRoundedCorners());
        }

        // Late-loaded lyrics sync, acoustic gapless chain, delayed duration, and proxy anti-ping-pong tests
        {
            LrcApplet syncFixWidget(nullptr, KPluginMetaData(), {});
            auto *fakePipeProvider = new FakeSettingsProvider(QStringLiteral("fake-sync"));
            fakePipeProvider->setParent(syncFixWidget.m_pipeline);
            for (auto *source : syncFixWidget.m_pipeline->allProviders()) {
                source->setEnabled(false);
            }
            syncFixWidget.m_pipeline->registerProvider(fakePipeProvider);
            syncFixWidget.m_pipeline->setProviderOrder({fakePipeProvider->id()});

            syncFixWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.spotify");
            syncFixWidget.m_player = QStringLiteral("spotify");
            syncFixWidget.m_playing = true;
            syncFixWidget.m_playingKnown = true;

            // 1. Track 1 whose audio buffer already drained (currentPos > duration, remainingAtWrap == 0)
            // must NOT impose a false 1000ms gapless delay onto Track 2.
            const QVariantMap track1Meta = {
                {QStringLiteral("xesam:title"), QStringLiteral("First Song")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Artist A")}},
                {QStringLiteral("mpris:length"), qint64(180000000)},
                {QStringLiteral("mpris:trackid"), QStringLiteral("/com/spotify/track/1111111111111111111111")}
            };
            syncFixWidget.applyMetadata(track1Meta);
            syncFixWidget.m_positionValid = true;
            syncFixWidget.m_positionBaseMs = 180250;
            syncFixWidget.m_positionClock.invalidate();
            syncFixWidget.m_gaplessLeadMs = 0;
            syncFixWidget.m_prevTrackNaturalEndTimer.start();
            syncFixWidget.m_prevTrackRemainingAtWrapMs = 0;

            const QVariantMap track2Meta = {
                {QStringLiteral("xesam:title"), QStringLiteral("Second Song")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Artist A")}},
                {QStringLiteral("mpris:length"), qint64(200000000)},
                {QStringLiteral("mpris:trackid"), QStringLiteral("/com/spotify/track/2222222222222222222222")}
            };
            syncFixWidget.applyMetadata(track2Meta);
            check("sync-fix: drained previous track does not add false 1000ms gapless lead",
                  syncFixWidget.m_gaplessLeadMs == 0, QString::number(syncFixWidget.m_gaplessLeadMs));

            // 2. Consecutive gapless chain (Track 2 already had m_gaplessLeadMs = 1000ms; at raw 200000ms
            // its acoustic position is 199000ms, leaving 1000ms of acoustic audio in the sink buffer).
            syncFixWidget.m_positionValid = true;
            syncFixWidget.m_positionBaseMs = 200000;
            syncFixWidget.m_positionClock.invalidate();
            syncFixWidget.m_gaplessLeadMs = 1000;
            syncFixWidget.m_prevTrackNaturalEndTimer.invalidate();

            const QVariantMap track3Meta = {
                {QStringLiteral("xesam:title"), QStringLiteral("Third Song")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Artist A")}},
                {QStringLiteral("mpris:length"), qint64(190000000)},
                {QStringLiteral("mpris:trackid"), QStringLiteral("/com/spotify/track/3333333333333333333333")}
            };
            syncFixWidget.applyMetadata(track3Meta);
            check("sync-fix: consecutive gapless transition preserves acoustic 1000ms lead",
                  syncFixWidget.m_gaplessLeadMs == 1000, QString::number(syncFixWidget.m_gaplessLeadMs));
            check("sync-fix: prevTrackLastPositionMs recorded on track transition",
                  syncFixWidget.m_prevTrackLastPositionMs == 200000);

            // 3. Late-loaded lyrics & provisional Line -> Syllable upgrade on the same lineIndex (0),
            // plus clearing stale previous-provider text if upgraded lyrics are in a gap/intro.
            syncFixWidget.m_gaplessLeadMs = 0;
            syncFixWidget.m_lyricOffset = 0;
            syncFixWidget.m_positionValid = true;
            syncFixWidget.m_positionBaseMs = 2090; // effective m_positionMs = 2000ms
            syncFixWidget.m_positionClock.invalidate();

            Lyrics provisionalLine;
            provisionalLine.type = LyricsType::Line;
            LyricLine prov0;
            prov0.text = QStringLiteral("Yeah I know");
            prov0.startMs = 500;
            prov0.endMs = 4000;
            provisionalLine.lines = {prov0};

            const quint64 gen3 = syncFixWidget.m_lookupGeneration;
            syncFixWidget.onPipelineResolved(gen3, provisionalLine, QStringLiteral("lrclib"));
            check("sync-fix: provisional line active at index 0",
                  syncFixWidget.lineIndex() == 0 && syncFixWidget.text() == QStringLiteral("Yeah I know") && !syncFixWidget.isWordSynced());
            check("sync-fix: resolving lyrics arms snapNextPositionFetch",
                  syncFixWidget.m_snapNextPositionFetch);

            Lyrics upgradedSyllable;
            upgradedSyllable.type = LyricsType::Syllable;
            LyricLine syl0;
            syl0.text = QStringLiteral("Yeah, I know");
            syl0.startMs = 500;
            syl0.endMs = 4000;
            LyricWord sw0; sw0.text = QStringLiteral("Yeah,"); sw0.startMs = 500; sw0.endMs = 1200; sw0.textStart = 0; sw0.textEnd = 5; sw0.groupStart = 0; sw0.groupEnd = 5;
            LyricWord sw1; sw1.text = QStringLiteral("I"); sw1.startMs = 1500; sw1.endMs = 2500; sw1.textStart = 6; sw1.textEnd = 7; sw1.groupStart = 6; sw1.groupEnd = 7;
            LyricWord sw2; sw2.text = QStringLiteral("know"); sw2.startMs = 2600; sw2.endMs = 3800; sw2.textStart = 8; sw2.textEnd = 12; sw2.groupStart = 8; sw2.groupEnd = 12;
            syl0.words = {sw0, sw1, sw2};
            upgradedSyllable.lines = {syl0};

            int sameIndexLineSignals = 0;
            QMetaObject::Connection lineSigConn = QObject::connect(&syncFixWidget, &LrcApplet::lineIndexChanged, [&] {
                ++sameIndexLineSignals;
            });
            syncFixWidget.m_snapNextPositionFetch = false;
            syncFixWidget.onPipelineResolved(gen3, upgradedSyllable, QStringLiteral("lrcred"));
            QObject::disconnect(lineSigConn);

            check("sync-fix: syllable upgrade on same lineIndex emits lineIndexChanged and updates text/word",
                  sameIndexLineSignals == 1
                      && syncFixWidget.isWordSynced()
                      && syncFixWidget.text() == QStringLiteral("Yeah, I know")
                      && syncFixWidget.word() == QStringLiteral("I")
                      && syncFixWidget.m_snapNextPositionFetch);

            // Replace with lyrics where 2000ms falls inside an inter-line gap (0..1000ms, 3200..5000ms):
            // must NOT hold the previous provider's "Yeah, I know" text across the gap!
            Lyrics gapReplacement;
            gapReplacement.type = LyricsType::Syllable;
            LyricLine g0; g0.text = QStringLiteral("Early line"); g0.startMs = 0; g0.endMs = 1000;
            LyricLine g1; g1.text = QStringLiteral("Later line"); g1.startMs = 3200; g1.endMs = 5000;
            gapReplacement.lines = {g0, g1};
            syncFixWidget.m_lookupGeneration = ++syncFixWidget.m_candidateLookupGeneration;
            syncFixWidget.onCandidateLyricsLoaded(gapReplacement, fakePipeProvider->id(), QStringLiteral("cand-gap"));
            check("sync-fix: new lyrics revision in short gap clears previous provider text immediately",
                  syncFixWidget.text().isEmpty() && syncFixWidget.lineIndex() == -1 && !syncFixWidget.isActive());

            // 4. Delayed mpris:length update on the same track restarts in-flight lookup with real duration
            syncFixWidget.resetManualMatch();
            const QVariantMap zeroLenMeta = {
                {QStringLiteral("xesam:title"), QStringLiteral("Delayed Duration Song")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Browser Artist")}},
                {QStringLiteral("mpris:length"), qint64(0)},
                {QStringLiteral("mpris:trackid"), QStringLiteral("/org/chromium/MediaPlayer2/Track99")}
            };
            syncFixWidget.applyMetadata(zeroLenMeta);
            const int callsAtZeroDuration = fakePipeProvider->requestCalls;
            check("sync-fix: initial lookup recorded 0ms duration",
                  fakePipeProvider->lastMeta.durationMs == 0);

            QVariantMap realLenMeta = zeroLenMeta;
            realLenMeta.insert(QStringLiteral("mpris:length"), qint64(185000000));
            syncFixWidget.applyMetadata(realLenMeta);
            check("sync-fix: delayed mpris:length arrival re-requests lyrics with real duration",
                  fakePipeProvider->requestCalls == callsAtZeroDuration + 1
                      && fakePipeProvider->lastMeta.durationMs == 185000);

            // 5. Proxy anti-ping-pong: playerctld and spotify mirroring the exact same track
            syncFixWidget.m_player = QStringLiteral("playerctld");
            syncFixWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.playerctld");
            syncFixWidget.m_playing = true;
            syncFixWidget.m_playingKnown = true;
            syncFixWidget.m_trackTitle = QStringLiteral("breesh breesh");
            syncFixWidget.m_trackArtist = QStringLiteral("Nettspend");
            syncFixWidget.m_spotifyTrackId = QStringLiteral("3n3Ppam7vgaVa1iaRUc9Lp");
            syncFixWidget.m_candidates = {QStringLiteral("playerctld"), QStringLiteral("spotify")};
            syncFixWidget.m_busPlayers = syncFixWidget.m_candidates;
            syncFixWidget.m_playerPlaying = {{QStringLiteral("playerctld"), true}, {QStringLiteral("spotify"), true}};
            syncFixWidget.m_playerScores = {{QStringLiteral("playerctld"), 3}, {QStringLiteral("spotify"), 13}};
            syncFixWidget.m_playerTrackSignatures = {
                {QStringLiteral("playerctld"), QStringLiteral("sp:3n3Ppam7vgaVa1iaRUc9Lp")},
                {QStringLiteral("spotify"), QStringLiteral("sp:3n3Ppam7vgaVa1iaRUc9Lp")}
            };
            syncFixWidget.sortCandidatesByScore();
            check("sync-fix: proxy mirroring same track does not reset watched player mid-playback",
                  syncFixWidget.player() == QStringLiteral("playerctld")
                      && syncFixWidget.m_watchedService == QStringLiteral("org.mpris.MediaPlayer2.playerctld")
                      && syncFixWidget.trackTitle() == QStringLiteral("breesh breesh"));
        }

        // v1.11.2: Player selection stability on pause, widget-UI pause pin,
        // session lyrics cache across player switches, provisional holdback, and flicker guards.
        {
            // 1. Pausing with two idle/paused players stays on the current player instead of jumping to higher-scored paused player.
            LrcApplet playerSelWidget(nullptr, KPluginMetaData(), {});
            for (auto *source : playerSelWidget.m_pipeline->allProviders()) {
                source->setEnabled(false);
            }
            playerSelWidget.m_player = QStringLiteral("feishin");
            playerSelWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.feishin");
            playerSelWidget.m_playing = false;
            playerSelWidget.m_playingKnown = true;
            playerSelWidget.m_trackTitle = QStringLiteral("moral oral");
            playerSelWidget.m_trackArtist = QStringLiteral("bleood");
            playerSelWidget.m_candidates = {QStringLiteral("spotify"), QStringLiteral("feishin")};
            playerSelWidget.m_busPlayers = playerSelWidget.m_candidates;
            playerSelWidget.m_playerPlaying = {{QStringLiteral("spotify"), false}, {QStringLiteral("feishin"), false}};
            playerSelWidget.m_playerScores = {{QStringLiteral("spotify"), 8}, {QStringLiteral("feishin"), 5}};
            playerSelWidget.sortCandidatesByScore();
            check("v1.11.2: paused current player with track is not abandoned for another paused player",
                  playerSelWidget.player() == QStringLiteral("feishin")
                      && playerSelWidget.m_watchedService == QStringLiteral("org.mpris.MediaPlayer2.feishin")
                      && playerSelWidget.trackTitle() == QStringLiteral("moral oral"));

            // 2. Pausing via widget UI (togglePlayPause) pins the player even when a background player is already playing,
            //    and releases the pin when a *newly* playing player starts or when the pinned player resumes.
            playerSelWidget.m_playing = true;
            playerSelWidget.m_playingKnown = true;
            playerSelWidget.m_candidates = {QStringLiteral("chromium"), QStringLiteral("spotify"), QStringLiteral("feishin")};
            playerSelWidget.m_busPlayers = playerSelWidget.m_candidates;
            playerSelWidget.m_playerPlaying = {
                {QStringLiteral("chromium"), true},
                {QStringLiteral("spotify"), false},
                {QStringLiteral("feishin"), true}
            };
            playerSelWidget.m_playerScores = {
                {QStringLiteral("chromium"), 8},
                {QStringLiteral("spotify"), 7},
                {QStringLiteral("feishin"), 9}
            };
            playerSelWidget.togglePlayPause();
            playerSelWidget.applyPlayerProperties({{QStringLiteral("PlaybackStatus"), QStringLiteral("Paused")}}, {});
            check("v1.11.2: widget-UI pause pins current player and snapshots already-playing background players",
                  playerSelWidget.m_userPausedPlayer == QStringLiteral("feishin")
                      && playerSelWidget.m_playingAtUserPause.contains(QStringLiteral("chromium"))
                      && !playerSelWidget.m_playingAtUserPause.contains(QStringLiteral("spotify")));

            playerSelWidget.sortCandidatesByScore();
            check("v1.11.2: widget-UI pause does not jump to already-playing background player",
                  playerSelWidget.player() == QStringLiteral("feishin")
                      && playerSelWidget.m_watchedService == QStringLiteral("org.mpris.MediaPlayer2.feishin"));

            // Another player (spotify) newly starts playing -> releases pin and switches to spotify.
            playerSelWidget.m_playerPlaying[QStringLiteral("spotify")] = true;
            playerSelWidget.m_playerScores[QStringLiteral("spotify")] = 13;
            playerSelWidget.sortCandidatesByScore();
            check("v1.11.2: newly started player releases widget-UI pause pin and takes focus",
                  playerSelWidget.player() == QStringLiteral("spotify")
                      && playerSelWidget.m_userPausedPlayer.isEmpty());

            // 3. Session lyrics cache prevents re-searching across two-player switches, invalidates on retry/clearCache,
            //    and never reuses expired Spicy entries.
            LrcApplet cacheWidget(nullptr, KPluginMetaData(), {});
            for (auto *source : cacheWidget.m_pipeline->allProviders()) {
                source->setEnabled(false);
            }
            auto *cacheProv = new FakeSettingsProvider(QStringLiteral("cache-test"), LyricsProvider::Capability::LineSync);
            cacheProv->setParent(cacheWidget.m_pipeline);
            cacheWidget.m_pipeline->registerProvider(cacheProv);
            cacheWidget.m_pipeline->setProviderOrder({cacheProv->id()});
            cacheWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.feishin");
            cacheWidget.m_player = QStringLiteral("feishin");
            cacheWidget.m_playing = true;
            cacheWidget.m_playingKnown = true;

            const QVariantMap trackA = {
                {QStringLiteral("xesam:title"), QStringLiteral("moral oral")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("bleood")}},
                {QStringLiteral("mpris:length"), qint64(159000000)},
                {QStringLiteral("mpris:trackid"), QStringLiteral("/org/feishin/track/1")}
            };
            cacheWidget.applyMetadata(trackA);
            check("v1.11.2: initial track triggers 1 provider lookup", cacheProv->requestCalls == 1);

            Lyrics cachedLrc;
            cachedLrc.type = LyricsType::Line;
            LyricLine cl0;
            cl0.text = QStringLiteral("I don't even need no prop");
            cl0.startMs = 0;
            cl0.endMs = 10000;
            cachedLrc.lines = {cl0};
            cacheProv->emitLoaded(cacheProv->lastGeneration, cachedLrc);
            check("v1.11.2: initial lookup resolved and cached",
                  cacheWidget.hasLyrics() && cacheWidget.fullLyrics() == cl0.text);

            // Switch away to Player B (wipes m_lyrics via clearDisplay), then switch back to Player A with the same track.
            cacheWidget.clearDisplay();
            check("v1.11.2: clearDisplay clears active lyrics", !cacheWidget.hasLyrics());
            cacheWidget.applyMetadata(trackA);
            check("v1.11.2: returning to same track restores lyrics from session cache without re-searching",
                  cacheProv->requestCalls == 1
                      && cacheWidget.hasLyrics()
                      && cacheWidget.fullLyrics() == cl0.text
                      && !cacheWidget.isSearchingLyrics());

            // retryLyricsSearch invalidates session cache and re-queries.
            cacheWidget.retryLyricsSearch();
            check("v1.11.2: retryLyricsSearch invalidates session cache and triggers fresh lookup",
                  cacheProv->requestCalls == 2);

            // Re-populate and verify clearCache wipes session cache.
            cacheProv->emitLoaded(cacheProv->lastGeneration, cachedLrc);
            cacheWidget.clearCache();
            cacheWidget.clearDisplay();
            cacheWidget.applyMetadata(trackA);
            check("v1.11.2: clearCache wipes session lyrics cache", cacheProv->requestCalls == 3);

            // Expired Spicy lyrics in session cache are never reused.
            Lyrics expiredSpicy = cachedLrc;
            expiredSpicy.validUntilMs = QDateTime::currentMSecsSinceEpoch() + 5000;
            TrackMetadata spicyMeta = cacheWidget.currentTrackMetadata();
            cacheWidget.storeSessionLyrics(spicyMeta, expiredSpicy, QStringLiteral("spicy"), true);
            cacheWidget.m_sessionLyricsCache.last().lyrics.validUntilMs = QDateTime::currentMSecsSinceEpoch() - 1000;
            check("v1.11.2: expired Spicy session cache entry is rejected", !cacheWidget.restoreSessionLyrics(spicyMeta));

            // 4. Provisional holdback: fast Line held while WordSync provider is in flight -> Syllable arrives cleanly
            //    with a single lyricsChanged notification (no Line->Syllable flicker).
            LrcApplet holdWidget(nullptr, KPluginMetaData(), {});
            for (auto *source : holdWidget.m_pipeline->allProviders()) {
                source->setEnabled(false);
            }
            auto *fastLine = new FakeSettingsProvider(QStringLiteral("fast-line"), LyricsProvider::Capability::LineSync);
            auto *slowWord = new FakeSettingsProvider(QStringLiteral("slow-word"), LyricsProvider::Capability::WordSync);
            fastLine->setParent(holdWidget.m_pipeline);
            slowWord->setParent(holdWidget.m_pipeline);
            holdWidget.m_pipeline->registerProvider(fastLine);
            holdWidget.m_pipeline->registerProvider(slowWord);
            holdWidget.m_pipeline->setProviderOrder({fastLine->id(), slowWord->id()});
            holdWidget.m_watchedService = QStringLiteral("org.mpris.MediaPlayer2.holdtest");
            holdWidget.m_player = QStringLiteral("holdtest");
            holdWidget.m_playing = true;
            holdWidget.m_playingKnown = true;
            holdWidget.m_positionValid = true;
            holdWidget.m_positionBaseMs = 2000;

            int holdLyricsChangedCount = 0;
            QObject::connect(&holdWidget, &LrcApplet::lyricsChanged, [&] { ++holdLyricsChangedCount; });
            holdWidget.applyMetadata({
                {QStringLiteral("xesam:title"), QStringLiteral("Holdback Song")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Artist")}},
                {QStringLiteral("mpris:length"), qint64(180000000)}
            });
            holdLyricsChangedCount = 0; // ignore clearDisplay/clearLyrics signals during track transition

            Lyrics fastLineRes;
            fastLineRes.type = LyricsType::Line;
            LyricLine fl0; fl0.text = QStringLiteral("Provisional line"); fl0.startMs = 0; fl0.endMs = 10000;
            fastLineRes.lines = {fl0};
            fastLine->emitLoaded(fastLine->lastGeneration, fastLineRes);
            check("v1.11.2: provisional Line is held back while WordSync provider is still in flight",
                  holdWidget.m_pendingProvisional.active && holdWidget.m_provisionalTimer.isActive()
                      && !holdWidget.hasLyrics() && holdLyricsChangedCount == 0);

            Lyrics slowWordRes;
            slowWordRes.type = LyricsType::Syllable;
            LyricLine swl0; swl0.text = QStringLiteral("Upgraded syllable line"); swl0.startMs = 0; swl0.endMs = 10000;
            LyricWord lw0; lw0.text = QStringLiteral("Upgraded"); lw0.startMs = 0; lw0.endMs = 5000; lw0.textStart = 0; lw0.textEnd = 8; lw0.groupStart = 0; lw0.groupEnd = 8;
            swl0.words = {lw0};
            slowWordRes.lines = {swl0};
            slowWord->emitLoaded(slowWord->lastGeneration, slowWordRes);
            check("v1.11.2: Syllable arrival cancels holdback and renders once with no provisional flash",
                  !holdWidget.m_pendingProvisional.active && !holdWidget.m_provisionalTimer.isActive()
                      && holdWidget.isWordSynced() && holdWidget.fullLyrics() == swl0.text
                      && holdLyricsChangedCount == 1);

            // When WordSync fails before timer expires, held provisional Line commits immediately on lookupFinished.
            holdWidget.applyMetadata({
                {QStringLiteral("xesam:title"), QStringLiteral("Holdback Fallback Song")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Artist")}},
                {QStringLiteral("mpris:length"), qint64(180000000)}
            });
            holdLyricsChangedCount = 0;
            fastLine->emitLoaded(fastLine->lastGeneration, fastLineRes);
            check("v1.11.2: fallback test holds provisional Line before WordSync finishes",
                  holdWidget.m_pendingProvisional.active && !holdWidget.hasLyrics());
            slowWord->emitFailed(slowWord->lastGeneration, MissingReason::NotFound);
            check("v1.11.2: WordSync failure commits held provisional Line immediately on lookupFinished",
                  !holdWidget.m_pendingProvisional.active && !holdWidget.m_provisionalTimer.isActive()
                      && holdWidget.hasLyrics() && holdWidget.fullLyrics() == fl0.text
                      && holdLyricsChangedCount == 1);

            // 5. nextTrack() + applyMetadata() preserves m_prevTrackLastPositionMs and unpause guards prevent blanking.
            holdWidget.m_positionValid = true;
            holdWidget.m_positionBaseMs = 45000;
            holdWidget.m_positionClock.invalidate();
            holdWidget.nextTrack();
            holdWidget.applyMetadata({
                {QStringLiteral("xesam:title"), QStringLiteral("After Skip Song")},
                {QStringLiteral("xesam:artist"), QStringList{QStringLiteral("Artist")}},
                {QStringLiteral("mpris:length"), qint64(180000000)}
            });
            check("v1.11.2: nextTrack followed by Metadata preserves prevTrackLastPositionMs",
                  holdWidget.m_prevTrackLastPositionMs == 45000);

            // Same-track unpause while visible keeps m_positionValid and arms snapNextPositionFetch.
            holdWidget.m_playing = false;
            holdWidget.m_playingKnown = true;
            holdWidget.m_pauseHidden = false;
            holdWidget.m_positionValid = true;
            holdWidget.m_positionBaseMs = 12000;
            holdWidget.m_snapNextPositionFetch = false;
            holdWidget.applyPlayerProperties({{QStringLiteral("PlaybackStatus"), QStringLiteral("Playing")}}, {});
            check("v1.11.2: short-pause resume preserves m_positionValid and arms snapNextPositionFetch",
                  holdWidget.m_positionValid && holdWidget.m_snapNextPositionFetch && !holdWidget.m_pendingUnpauseReveal);

            // Same-track unpause while pauseHidden defers reveal until fresh D-Bus position reply.
            holdWidget.m_playing = false;
            holdWidget.m_playingKnown = true;
            holdWidget.m_pauseHidden = true;
            holdWidget.m_positionValid = true;
            holdWidget.applyPlayerProperties({{QStringLiteral("PlaybackStatus"), QStringLiteral("Playing")}}, {});
            check("v1.11.2: pause-hidden resume defers reveal until position arrives",
                  holdWidget.m_pendingUnpauseReveal && holdWidget.isPauseHidden());
        }

        // KuGou KRC inline backing vocals with zero-duration standalone brackets and trailing comma
        {
            const QString kugouKrc = QStringLiteral(
                "[29950,3580]<0,210,0>It's<210,0,0> <210,510,0>goin'<720,0,0> <720,270,0>up<990,0,0> "
                "<990,0,0>(<990,140,0>It's<1130,0,0> <1130,190,0>goin'<1320,0,0> <1320,40,0>up<1360,0,0>)"
                "<1360,0,0>,<1360,10,0> <1370,200,0>it's<1570,0,0> <1570,510,0>goin'<2080,0,0> <2080,210,0>up"
                "<2290,0,0>,<2290,0,0> <2290,150,0>it's<2440,10,0> <2450,440,0>goin'<2890,10,0> <2900,330,0>down<3230,0,0> "
                "<3230,0,0>(<3230,160,0>It's<3390,0,0> <3390,170,0>goin'<3560,0,0> <3560,20,0>up<3580,0,0>)\n");
            const QString ttml = KrcParser::toTtml(kugouKrc);
            Lyrics kugouLyrics;
            const bool parsed = TtmlParser::parseTtml(ttml, &kugouLyrics);
            check("kugou bg projection: parsed KRC->TTML", parsed && kugouLyrics.lines.size() == 1);
            if (parsed && kugouLyrics.lines.size() == 1) {
                const LyricLine &line = kugouLyrics.lines.first();
                const auto projected = LrcApplet::projectLineForSeparateRendering(line);
                check("kugou bg projection: mainText preserves comma without stray space",
                      projected.mainText == QStringLiteral("It's goin' up, it's goin' up, it's goin' down"));
                check("kugou bg projection: 2 distinct backing phrases", projected.bgPhrases.size() == 2);
                if (projected.bgPhrases.size() == 2) {
                    check("kugou bg projection: first phrase has clean text and endMs (not line end)",
                          projected.bgPhrases[0].text == QStringLiteral("(It's goin' up)")
                              && projected.bgPhrases[0].startMs == 30940
                              && projected.bgPhrases[0].endMs == 31310);
                    check("kugou bg projection: second phrase has clean text and bounds",
                          projected.bgPhrases[1].text == QStringLiteral("(It's goin' up)")
                              && projected.bgPhrases[1].startMs == 33180
                              && projected.bgPhrases[1].endMs == 33530);
                }
                // During main-only middle section (31700ms), first ')' must NOT stay active
                check("kugou bg projection: no phantom active bg word during main middle section",
                      LyricSelection::wordAt(line, 31700, LyricSelection::Voice::Background, 0) == -1);
                // During second bg phrase (33350ms), active bg word must belong to second phrase (backgroundGroup == 1)
                const int activeBg2 = LyricSelection::wordAt(line, 33350, LyricSelection::Voice::Background, 0);
                check("kugou bg projection: second phrase activates cleanly",
                      activeBg2 >= 0 && line.words.at(activeBg2).backgroundGroup == 1
                          && line.words.at(activeBg2).text == QStringLiteral("goin'"));
            }
        }

        // v1.12 features: static fallback readability, export .lrc/.txt + Spicy block, nudgeSongOffset, QML validation
        {
            LrcApplet featWidget(nullptr, KPluginMetaData(), {});
            featWidget.m_trackTitle = QStringLiteral("Demo Song");
            featWidget.m_trackArtist = QStringLiteral("Demo Artist");
            featWidget.m_trackLengthUs = 180000000;
            featWidget.updateSongContext();

            // 1. Static lyrics fallback keeps hasLyrics=false, hasReadableLyrics=true, survives onPipelineAllFailed
            Lyrics staticLyr;
            LrcParser::parsePlainText(QStringLiteral("Plain line A\nPlain line B"), &staticLyr);
            staticLyr.attribution = QStringLiteral("lrclib");
            const quint64 staticGen = ++featWidget.m_lookupGeneration;
            featWidget.onPipelineStaticResolved(staticGen, staticLyr, QStringLiteral("lrclib"));
            featWidget.onPipelineAllFailed(staticGen, MissingReason::Unsynced);
            check("v1.12 static: hasLyrics is false for static lyrics", !featWidget.hasLyrics());
            check("v1.12 static: isStaticLyrics and hasReadableLyrics are true",
                  featWidget.isStaticLyrics() && featWidget.hasReadableLyrics());
            check("v1.12 static: fullLyrics returns readable plain lines",
                  featWidget.fullLyrics() == QStringLiteral("Plain line A\nPlain line B"));

            // 2. Export static to .txt
            QTemporaryDir exportDir;
            const QUrl txtUrl = QUrl::fromLocalFile(exportDir.path() + QStringLiteral("/out.txt"));
            check("v1.12 export: static .txt export succeeds", featWidget.exportLyricsToFile(txtUrl, 0).isEmpty());
            QFile txtFile(txtUrl.toLocalFile());
            check("v1.12 export: static .txt content matches",
                  txtFile.open(QIODevice::ReadOnly) && QString::fromUtf8(txtFile.readAll()).trimmed() == QStringLiteral("Plain line A\nPlain line B"));

            // 3. Timed lyrics export .lrc + Spicy block + nudgeSongOffset
            Lyrics timedLyr;
            timedLyr.type = LyricsType::Line;
            LyricLine l0;
            l0.text = QStringLiteral("Hello world");
            l0.startMs = 2000;
            l0.endMs = 5000;
            timedLyr.lines = {l0};
            featWidget.m_lyrics = timedLyr;
            featWidget.m_fromSpicy = false;
            featWidget.m_lineIndex = 0;

            const QUrl lrcUrl = QUrl::fromLocalFile(exportDir.path() + QStringLiteral("/out.lrc"));
            check("v1.12 export: timed .lrc export with +500ms offset succeeds",
                  featWidget.exportLyricsToFile(lrcUrl, 500).isEmpty());
            QFile lrcFile(lrcUrl.toLocalFile());
            const QString lrcSaved = lrcFile.open(QIODevice::ReadOnly) ? QString::fromUtf8(lrcFile.readAll()) : QString();
            check("v1.12 export: .lrc contains shifted [00:02.50] timestamp",
                  lrcSaved.contains(QStringLiteral("[00:02.50]Hello world")));

            featWidget.m_fromSpicy = true;
            check("v1.12 export: Spicy Lyrics export is blocked per ToS",
                  !featWidget.exportLyricsToFile(lrcUrl, 0).isEmpty());
            featWidget.m_fromSpicy = false;

            const int nudged = featWidget.nudgeSongOffset(150);
            check("v1.12 offset: nudgeSongOffset updates songLyricOffset",
                  nudged == 150 && featWidget.songLyricOffset() == 150);

            // 4. QML compilation verification for updated UI files
            QQmlEngine qmlEngine;
            KLocalizedContext locCtx(&qmlEngine);
            qmlEngine.rootContext()->setContextObject(&locCtx);
            const QStringList qmlFiles = {
                QStringLiteral(SOURCE_DIR "/contents/ui/configAppearance.qml"),
                QStringLiteral(SOURCE_DIR "/contents/ui/configLyrics.qml"),
                QStringLiteral(SOURCE_DIR "/contents/ui/LyricPopup.qml"),
                QStringLiteral(SOURCE_DIR "/contents/ui/SongLyricsWindow.qml")
            };
            for (const QString &qmlPath : qmlFiles) {
                QQmlComponent comp(&qmlEngine, QUrl::fromLocalFile(qmlPath));
                check(QStringLiteral("v1.12 qml compile: %1").arg(QFileInfo(qmlPath).fileName()).toUtf8().constData(),
                      comp.status() == QQmlComponent::Ready);
                if (comp.status() != QQmlComponent::Ready) {
                    std::fprintf(stderr, "QML error in %s: %s\n", qPrintable(qmlPath), qPrintable(comp.errorString()));
                }
            }

            // 5. Magnolia lrc.red regression: line after instrumental break with inline x-bg backing vocals
            //    must display both main lyric and backing vocals (not backing-only) with fadeTransition enabled.
            {
                LrcApplet magWidget(nullptr, KPluginMetaData(), {});
                magWidget.m_showBackingVocals = true;
                magWidget.m_fadeTransition = true;
                magWidget.m_wordStyle = 5;
                magWidget.m_positionValid = true;
                magWidget.m_positionClock.invalidate();

                const QByteArray magnoliaTtml = R"xml(
<tt xmlns="http://www.w3.org/ns/ttml" xmlns:lrc="http://lrc.red/lyric-ttml-internal" xmlns:ttm="http://www.w3.org/ns/ttml#metadata" lrc:timing="Word" xml:lang="en">
  <body dur="3:01.812">
    <div begin="0.000" end="1.749"><p begin="0.000" end="1.749" lrc:key="L1"><span begin="0.000" end="0.425">Yo</span> <span begin="0.425" end="0.820">Pi'erre,</span> <span begin="0.820" end="0.927">you</span> <span begin="0.927" end="1.117">wanna</span> <span begin="1.117" end="1.260">come</span> <span begin="1.260" end="1.397">out</span> <span begin="1.397" end="1.749">here?</span></p></div>
    <div begin="5.641" end="11.962">
      <p begin="5.641" end="8.938" lrc:key="L2"><span begin="5.641" end="5.854">In</span> <span begin="5.854" end="6.022">New</span> <span begin="6.022" end="6.222">York</span> <span begin="6.222" end="6.393">I</span> <span begin="6.393" end="6.683">Milly</span> <span begin="6.683" end="7.148">Rock,</span> <span begin="7.422" end="7.609">hide</span> <span begin="7.609" end="7.790">it</span> <span begin="7.790" end="7.974">in</span> <span begin="7.974" end="8.158">my</span> <span begin="8.158" end="8.572">sock</span> <span ttm:role="x-bg"><span begin="7.065" end="7.401">(Rock,</span> <span begin="8.461" end="8.938">sock)</span></span></p>
      <p begin="8.938" end="11.962" lrc:key="L3"><span begin="8.938" end="9.289">Runnin'</span> <span begin="9.289" end="9.438">from</span> <span begin="9.438" end="9.654">an</span> <span begin="9.654" end="10.005">opp,</span> <span begin="10.388" end="10.638">then</span> <span begin="10.638" end="10.806">I</span> <span begin="10.806" end="10.990">shoot</span> <span begin="10.990" end="11.174">at</span> <span begin="11.174" end="11.557">opp</span> <span ttm:role="x-bg"><span begin="10.079" end="10.453">(Opp,</span> <span begin="11.506" end="11.962">opp)</span></span></p>
    </div>
  </body>
</tt>)xml";
                Lyrics magLyrics;
                check("magnolia regression: TTML parsed", TtmlParser::parseTtml(magnoliaTtml, &magLyrics) && magLyrics.lines.size() == 3);
                magWidget.m_lyrics = magLyrics;
                magWidget.m_wordSynced = true;

                QStringList signalOrder;
                QObject::connect(&magWidget, &LrcApplet::textChanged, [&]() { signalOrder << QStringLiteral("text"); });
                QObject::connect(&magWidget, &LrcApplet::backingChanged, [&]() { signalOrder << QStringLiteral("backing"); });
                QObject::connect(&magWidget, &LrcApplet::activeChanged, [&]() { signalOrder << QStringLiteral("active"); });
                QObject::connect(&magWidget, &LrcApplet::lineIndexChanged, [&]() { signalOrder << QStringLiteral("lineIndex"); });

                QQmlEngine magEngine;
                magEngine.rootContext()->setContextProperty(QStringLiteral("Plasmoid"), &magWidget);
                QQmlComponent magComp(&magEngine);
                magComp.setData(QByteArrayLiteral(R"qml(
                    import QtQuick
                    Item {
                        id: root
                        readonly property string lyricText: Plasmoid.text
                        readonly property bool showBackingVocals: Plasmoid.showBackingVocals
                        readonly property string backingText: (showBackingVocals && Plasmoid.backingText) ? Plasmoid.backingText : ""
                        readonly property bool hasPrimaryLyrics: !Plasmoid.pauseHidden && Plasmoid.active && lyricText.length > 0
                        readonly property bool hasBackingLyrics: !Plasmoid.pauseHidden && Plasmoid.active && showBackingVocals && backingText.length > 0
                        readonly property bool hasLyrics: hasPrimaryLyrics || hasBackingLyrics

                        property string displayedLyric: ""
                        property string displayedBacking: ""
                        property int displayedLineIndex: -1
                        property bool lineFadeTriggered: false

                        function syncDisplayedState() {
                            root.displayedLyric = Plasmoid.text ? Plasmoid.text : "";
                            root.displayedBacking = (root.showBackingVocals && Plasmoid.backingText) ? Plasmoid.backingText : "";
                            root.displayedLineIndex = Plasmoid.lineIndex;
                        }
                        function clearDisplayedState() {
                            root.displayedLyric = "";
                            root.displayedBacking = "";
                            root.displayedLineIndex = -1;
                        }

                        Connections {
                            target: Plasmoid
                            function onLineIndexChanged() {
                                if (Plasmoid.lineIndex < 0) {
                                    root.clearDisplayedState();
                                    return;
                                }
                                if (Plasmoid.lineIndex === root.displayedLineIndex) {
                                    return;
                                }
                                const hadDisplayedContent = (root.displayedLyric.length > 0 || root.displayedBacking.length > 0);
                                const hasNewContent = (root.lyricText.length > 0 || root.backingText.length > 0);
                                if (!Plasmoid.fadeTransition || !root.hasLyrics || !hasNewContent) {
                                    root.syncDisplayedState();
                                } else if (!hadDisplayedContent) {
                                    root.syncDisplayedState();
                                } else {
                                    root.lineFadeTriggered = true;
                                }
                            }
                        }

                        Connections {
                            target: root
                            function onLyricTextChanged() {
                                if (!Plasmoid.active || !Plasmoid.fadeTransition) {
                                    root.syncDisplayedState();
                                } else if (root.displayedLineIndex >= 0
                                    && Plasmoid.lineIndex === root.displayedLineIndex
                                    && root.displayedLyric !== root.lyricText) {
                                    root.syncDisplayedState();
                                }
                            }
                            function onBackingTextChanged() {
                                if (Plasmoid.fadeTransition && root.displayedLineIndex >= 0 && Plasmoid.lineIndex !== root.displayedLineIndex) {
                                    return;
                                }
                                root.displayedBacking = root.backingText;
                            }
                            function onHasLyricsChanged() {
                                if (!root.hasLyrics) {
                                    root.clearDisplayedState();
                                } else {
                                    root.syncDisplayedState();
                                }
                            }
                        }
                    }
                )qml"), QUrl());
                QScopedPointer<QObject> magRoot(magComp.create());
                check("magnolia regression: QML harness created", !magRoot.isNull());

                if (magRoot) {
                    // L1 active
                    magWidget.m_positionBaseMs = 500;
                    magWidget.updateWord();
                    check("magnolia regression: L1 displayed",
                          magRoot->property("displayedLyric").toString() == QStringLiteral("Yo Pi'erre, you wanna come out here?")
                              && magRoot->property("displayedBacking").toString().isEmpty());

                    // Instrumental break (3.89s gap >= 2.5s; at 3500ms >= 1749 + 1200 display clears)
                    magWidget.m_positionBaseMs = 3500;
                    magWidget.updateWord();
                    check("magnolia regression: break clears display",
                          !magWidget.m_active
                              && magRoot->property("displayedLyric").toString().isEmpty()
                              && magRoot->property("displayedBacking").toString().isEmpty());

                    // L2 starts after break with both main lyric and inline x-bg backing vocals
                    signalOrder.clear();
                    magWidget.m_positionBaseMs = 5800;
                    magWidget.updateWord();
                    const int textSigIdx = signalOrder.indexOf(QStringLiteral("text"));
                    const int backingSigIdx = signalOrder.indexOf(QStringLiteral("backing"));
                    const int activeSigIdx = signalOrder.indexOf(QStringLiteral("active"));
                    const int lineSigIdx = signalOrder.indexOf(QStringLiteral("lineIndex"));
                    check("magnolia regression: text/backing emitted before active/lineIndex",
                          textSigIdx >= 0 && backingSigIdx >= 0 && activeSigIdx >= 0 && lineSigIdx >= 0
                              && textSigIdx < activeSigIdx && backingSigIdx < activeSigIdx && activeSigIdx < lineSigIdx);
                    check("magnolia regression: L2 shows BOTH main lyric and backing vocals after break",
                          magRoot->property("displayedLyric").toString() == QStringLiteral("In New York I Milly Rock, hide it in my sock")
                              && magRoot->property("displayedBacking").toString() == QStringLiteral("(Rock, sock)")
                              && magRoot->property("displayedLineIndex").toInt() == 1);

                    // L2 -> L3 normal fade transition does not leak L3 text/backing before fade midpoint
                    magRoot->setProperty("lineFadeTriggered", false);
                    magWidget.m_positionBaseMs = 9100;
                    magWidget.updateWord();
                    check("magnolia regression: L2->L3 keeps L2 during fade-out and triggers fade animation",
                          magRoot->property("lineFadeTriggered").toBool()
                              && magRoot->property("displayedLyric").toString() == QStringLiteral("In New York I Milly Rock, hide it in my sock")
                              && magRoot->property("displayedBacking").toString() == QStringLiteral("(Rock, sock)"));
                }
            }
        }

        widget.m_watchedService.clear();
        return failures ? 1 : 0;
    }
};
int main(int argc, char **argv)
{
    QTemporaryDir runtime;
    qputenv("PATH", runtime.path().toUtf8());
    qputenv("XDG_RUNTIME_DIR", runtime.path().toUtf8());
    qputenv("XDG_CONFIG_HOME", runtime.path().toUtf8());
    qputenv("XDG_CACHE_HOME", runtime.path().toUtf8());
    qputenv("XDG_DATA_HOME", runtime.path().toUtf8());
    qputenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent-plasma-lrc-test-bus");
    qunsetenv("SPICY_LYRICS_SECRET_KEY");
    QApplication app(argc, argv);
    return LrcAppletSyncTest::run();
}
