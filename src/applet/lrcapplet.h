/*
 * SPDX-FileCopyrightText: 2026 pirkov
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <Plasma/Applet>

#include <QDateTime>
#include <QElapsedTimer>
#include <QProcess>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

#include <optional>

#include "spicylyrics.h"
#include "lrcparser.h"
#include "lyricspipelinemanager.h"
#include "spicylyricsprovider.h"
#include "lrclibprovider.h"
#include "amllprovider.h"
#include "lrcredprovider.h"
#include "kugouprovider.h"
#include "neteaseprovider.h"
#include "unisonprovider.h"
#include "qqmusicprovider.h"
#include "localprovider.h"
#include "customprovider.h"
#include "lyricselection.h"

class QDBusPendingCallWatcher;
class LrclibClient;
class CandidateSearchController;

/**
 * Panel widget showing the lyric line that is currently being sung.
 *
 * Two sources are used. lrc_tty(1) is asked for the current line on a timer,
 * the way lrc_tty --lines 1 --raw does it, and covers every MPRIS player
 * through lrclib.net. When the player is the Spotify desktop client its track
 * id is known, so the Spicy Lyrics API is asked as well: it answers with
 * community-made word-level syncs, which also lets the word being sung right
 * now be highlighted.
 *
 * A bit of MPRIS/DBus bookkeeping is done on the side to figure out which
 * player is worth talking to, where playback is, and what the tooltip shows.
 */
class LrcApplet : public Plasma::Applet
{
    Q_OBJECT

public:
    static constexpr qint64 kAudioLeadCompensationMs = 90;

    // State coming from lrc_tty
    Q_PROPERTY(QString text READ text NOTIFY textChanged)
    Q_PROPERTY(QString fullLyrics READ fullLyrics NOTIFY lyricsChanged)
    Q_PROPERTY(bool active READ isActive NOTIFY activeChanged)
    Q_PROPERTY(bool available READ isAvailable NOTIFY availableChanged)
    Q_PROPERTY(QString error READ error NOTIFY availableChanged)

    // Word-level state, empty when the source has no word timings
    Q_PROPERTY(QString word READ word NOTIFY wordChanged)
    Q_PROPERTY(int wordStart READ wordStart NOTIFY wordChanged)
    Q_PROPERTY(int wordEnd READ wordEnd NOTIFY wordChanged)
    Q_PROPERTY(int sungEnd READ sungEnd NOTIFY wordChanged)
    Q_PROPERTY(double wordProgress READ wordProgress NOTIFY wordProgressChanged)
    Q_PROPERTY(bool wordSynced READ isWordSynced NOTIFY lyricsChanged)
    Q_PROPERTY(bool showBackingVocals READ showBackingVocals NOTIFY settingsChanged)
    Q_PROPERTY(QString backingText READ backingText NOTIFY backingChanged)
    Q_PROPERTY(int backingWordStart READ backingWordStart NOTIFY backingChanged)
    Q_PROPERTY(int backingWordEnd READ backingWordEnd NOTIFY backingChanged)
    Q_PROPERTY(int backingSungEnd READ backingSungEnd NOTIFY backingChanged)
    Q_PROPERTY(int lineIndex READ lineIndex NOTIFY lineIndexChanged)
    Q_PROPERTY(bool hasLyrics READ hasLyrics NOTIFY lyricsChanged)
    Q_PROPERTY(bool isStaticLyrics READ isStaticLyrics NOTIFY lyricsChanged)
    Q_PROPERTY(bool hasReadableLyrics READ hasReadableLyrics NOTIFY lyricsChanged)
    Q_PROPERTY(bool isIntro READ isIntro NOTIFY lineIndexChanged)
    Q_PROPERTY(bool isBreak READ isBreak NOTIFY lineIndexChanged)

    // Who the lyrics came from, required to be shown when the API is used
    Q_PROPERTY(QString attribution READ attribution NOTIFY lyricsChanged)
    Q_PROPERTY(QString attributionUrl READ attributionUrl NOTIFY lyricsChanged)
    Q_PROPERTY(QString provider READ provider NOTIFY lyricsChanged)
    Q_PROPERTY(QString providerUrl READ providerUrl NOTIFY lyricsChanged)
    Q_PROPERTY(QVariantList contributors READ contributors NOTIFY lyricsChanged)
    Q_PROPERTY(QString attributionHtml READ attributionHtml NOTIFY lyricsChanged)
    Q_PROPERTY(bool fromSpicyLyrics READ fromSpicyLyrics NOTIFY lyricsChanged)
    Q_PROPERTY(QString activeProviderId READ activeProviderId NOTIFY lyricsChanged)
    Q_PROPERTY(QStringList providerOrder READ providerOrder NOTIFY providerOrderChanged)
    Q_PROPERTY(qint64 lyricsValidUntilMs READ lyricsValidUntilMs NOTIFY lyricsChanged)
    /// Whether the API source can be used at all, i.e. it is on and has a key.
    Q_PROPERTY(bool spicyConfigured READ isSpicyConfigured NOTIFY settingsChanged)
    // Why the API did not provide the line, so that the tooltip can say it
    // instead of blaming the API for a track it simply does not have.
    Q_PROPERTY(bool apiHasNoTimings READ apiHasNoTimings NOTIFY lyricsChanged)
    Q_PROPERTY(bool apiUnreachable READ apiUnreachable NOTIFY lyricsChanged)
    Q_PROPERTY(QString apiError READ apiError NOTIFY lyricsChanged)
    /// True when the track has no Spotify id, so the API was never asked about it.
    Q_PROPERTY(bool apiHasNoTrackId READ apiHasNoTrackId NOTIFY lyricsChanged)
    Q_PROPERTY(bool hasSpotifyTrackId READ hasSpotifyTrackId NOTIFY lyricsChanged)
    Q_PROPERTY(bool isSpotify READ isSpotify NOTIFY playerChanged)

    // Player information coming from MPRIS
    Q_PROPERTY(QString player READ player NOTIFY playerChanged)
    Q_PROPERTY(bool hasPlayer READ hasPlayer NOTIFY playerChanged)
    Q_PROPERTY(QVariantList availablePlayers READ availablePlayers NOTIFY availablePlayersChanged)
    Q_PROPERTY(QString trackInfo READ trackInfo NOTIFY trackInfoChanged)
    Q_PROPERTY(QString trackTitle READ trackTitle NOTIFY trackInfoChanged)
    Q_PROPERTY(QString trackArtist READ trackArtist NOTIFY trackInfoChanged)
    Q_PROPERTY(QString trackAlbum READ trackAlbum NOTIFY trackInfoChanged)
    Q_PROPERTY(QString artUrl READ artUrl NOTIFY trackInfoChanged)
    Q_PROPERTY(qint64 trackDurationMs READ trackDurationMs NOTIFY trackInfoChanged)
    Q_PROPERTY(qint64 playbackPositionMs READ playbackPositionMs NOTIFY playbackPositionChanged)
    Q_PROPERTY(bool playing READ isPlaying NOTIFY playingChanged)
    Q_PROPERTY(bool canGoNext READ canGoNext NOTIFY playerControlsChanged)
    Q_PROPERTY(bool canGoPrevious READ canGoPrevious NOTIFY playerControlsChanged)
    Q_PROPERTY(bool canPlayPause READ canPlayPause NOTIFY playerControlsChanged)
    Q_PROPERTY(bool canSeek READ canSeek NOTIFY playerControlsChanged)
    Q_PROPERTY(bool hasShuffle READ hasShuffle NOTIFY playerControlsChanged)
    Q_PROPERTY(bool shuffle READ shuffle NOTIFY playerControlsChanged)
    Q_PROPERTY(bool hasLoopStatus READ hasLoopStatus NOTIFY playerControlsChanged)
    Q_PROPERTY(QString loopStatus READ loopStatus NOTIFY playerControlsChanged)
    Q_PROPERTY(bool searchingLyrics READ isSearchingLyrics NOTIFY searchingLyricsChanged)

    // Configuration, mirrored here so that QML does not need to deal with
    // KConfigPropertyMap at all.
    Q_PROPERTY(QString placeholderText READ placeholderText NOTIFY settingsChanged)
    Q_PROPERTY(int maxCharacters READ maxCharacters NOTIFY settingsChanged)
    Q_PROPERTY(bool showTimestamp READ showTimestamp NOTIFY settingsChanged)
    Q_PROPERTY(bool showIcon READ showIcon NOTIFY settingsChanged)
    Q_PROPERTY(bool showTrackInfo READ showTrackInfo NOTIFY settingsChanged)
    Q_PROPERTY(QString attributionLayout READ attributionLayout NOTIFY settingsChanged)
    /// 0 marks the current word with an underline, 1 with bold.
    Q_PROPERTY(int wordStyle READ wordStyle NOTIFY settingsChanged)
    /// Milliseconds the lyrics are shifted by, for syncs that run early or late.
    Q_PROPERTY(int lyricOffset READ lyricOffset NOTIFY settingsChanged)
    /// Seconds to wait before hiding lyrics when paused (0 = never hide).
    Q_PROPERTY(int pauseHideDelay READ pauseHideDelay NOTIFY settingsChanged)
    /// Whether to smoothly fade transitions between lyric lines.
    Q_PROPERTY(bool fadeTransition READ fadeTransition NOTIFY settingsChanged)
    /// Left click action on the panel: 0 for popup, 1 for play/pause.
    Q_PROPERTY(int clickAction READ clickAction NOTIFY settingsChanged)
    /// Middle click action on the panel: 0 for none, 1 for play/pause, 2 for next.
    Q_PROPERTY(int middleClickAction READ middleClickAction NOTIFY settingsChanged)
    /// Mouse wheel action on the panel: 0 none, 1 volume, 2 prev/next, 3 offset ±50ms.
    Q_PROPERTY(int wheelAction READ wheelAction NOTIFY settingsChanged)
    /// Custom font family and scale percentage for panel lyrics.
    Q_PROPERTY(QString panelFontFamily READ panelFontFamily NOTIFY settingsChanged)
    Q_PROPERTY(int panelFontScale READ panelFontScale NOTIFY settingsChanged)
    /// Text alignment in panel: 0 for center, 1 for left.
    Q_PROPERTY(int textAlignment READ textAlignment NOTIFY settingsChanged)
    /// Custom color for sung word highlight, empty for system accent.
    Q_PROPERTY(QString customHighlightColor READ customHighlightColor NOTIFY settingsChanged)
    /// Semicolon-separated list of artist - title pairs to ignore lyrics for.
    Q_PROPERTY(QString blacklistedTracks READ blacklistedTracks NOTIFY settingsChanged)
    /// Whether the current playing track is blacklisted.
    Q_PROPERTY(bool isCurrentTrackBlacklisted READ isCurrentTrackBlacklisted NOTIFY trackBlacklistChanged)
    /// Whether lyrics are temporarily hidden because playback has been paused for pauseHideDelay seconds.
    Q_PROPERTY(bool pauseHidden READ isPauseHidden NOTIFY pauseHiddenChanged)
    /// Whether to display note symbol during intros and instrumental pauses.
    Q_PROPERTY(bool showNoteDuringPauses READ showNoteDuringPauses NOTIFY settingsChanged)
    /// Whether to show blurred album art glow behind the popup player card.
    Q_PROPERTY(bool popupBlurBackground READ popupBlurBackground NOTIFY settingsChanged)
    /// Whether to round corners in the popup player and lyric cards.
    Q_PROPERTY(bool popupRoundedCorners READ popupRoundedCorners NOTIFY settingsChanged)
    /// Whether lyrics for the current track have been discarded for this playback.
    Q_PROPERTY(bool isLyricsDiscarded READ isLyricsDiscarded NOTIFY lyricsDiscardedChanged)
    Q_PROPERTY(bool isManualCandidateSelected READ isManualCandidateSelected NOTIFY manualCandidateSelectedChanged)
    Q_PROPERTY(QObject *candidateController READ candidateControllerObj CONSTANT)
    Q_PROPERTY(QString songKey READ songKey NOTIFY songPreferencesChanged)
    Q_PROPERTY(int songLyricOffset READ songLyricOffset NOTIFY songPreferencesChanged)
    Q_PROPERTY(bool hasSongPreferences READ hasSongPreferences NOTIFY songPreferencesChanged)
    Q_PROPERTY(bool hasImportedLyrics READ hasImportedLyrics NOTIFY songPreferencesChanged)

public:
    explicit LrcApplet(QObject *parent, const KPluginMetaData &data, const QVariantList &args);
    ~LrcApplet() override;

    void configChanged() override;
    void constraintsEvent(Constraints constraints) override;

    bool showTimestamp() const
    {
        return m_showTimestamp;
    }

    bool isSpicyExpired() const
    {
        if (!m_fromSpicy) {
            return false;
        }
        if (m_lyrics.validUntilMs <= 0) {
            return true;
        }
        return QDateTime::currentMSecsSinceEpoch() >= m_lyrics.validUntilMs;
    }

    bool isDiscardedSpicyExpired() const
    {
        if (!m_discardedFromSpicy) {
            return false;
        }
        if (m_discardedLyrics.validUntilMs <= 0) {
            return true;
        }
        return QDateTime::currentMSecsSinceEpoch() >= m_discardedLyrics.validUntilMs;
    }

    QString text() const
    {
        if (isSpicyExpired()) {
            return QString();
        }
        return m_text;
    }
    /// Why lrc_tty could not be run, empty when everything is fine.
    QString error() const
    {
        return m_error;
    }
    /// The word being sung right now, empty when there are no word timings.
    QString word() const
    {
        if (isSpicyExpired()) {
            return QString();
        }
        return m_word;
    }
    /// Where that word starts inside text().
    int wordStart() const
    {
        if (isSpicyExpired()) {
            return 0;
        }
        return m_wordStart;
    }
    /// Where that word ends inside text().
    int wordEnd() const
    {
        if (isSpicyExpired()) {
            return 0;
        }
        return m_wordEnd;
    }
    /// Cumulative character end offset of words sung so far within line.
    int sungEnd() const
    {
        if (isSpicyExpired()) {
            return 0;
        }
        return m_sungEnd;
    }
    /// How far through that word playback is, 0.0 to 1.0.
    double wordProgress() const
    {
        if (isSpicyExpired()) {
            return 0.0;
        }
        return m_wordProgress;
    }
    bool isWordSynced() const
    {
        if (isSpicyExpired()) {
            return false;
        }
        return m_wordSynced;
    }
    bool showBackingVocals() const
    {
        return m_showBackingVocals;
    }
    QString backingText() const
    {
        if (isSpicyExpired() || !m_showBackingVocals || m_pauseHidden) {
            return QString();
        }
        return m_backingText;
    }
    int backingWordStart() const
    {
        if (isSpicyExpired() || !m_showBackingVocals || m_pauseHidden) {
            return 0;
        }
        return m_backingWordStart;
    }
    int backingWordEnd() const
    {
        if (isSpicyExpired() || !m_showBackingVocals || m_pauseHidden) {
            return 0;
        }
        return m_backingWordEnd;
    }
    int backingSungEnd() const
    {
        if (isSpicyExpired() || !m_showBackingVocals || m_pauseHidden) {
            return 0;
        }
        return m_backingSungEnd;
    }
    int lineIndex() const
    {
        return m_lineIndex;
    }
    bool hasLyrics() const
    {
        return !isSpicyExpired() && m_lyrics.isUsable();
    }
    bool isStaticLyrics() const
    {
        return !isSpicyExpired() && m_lyrics.isStatic();
    }
    bool hasReadableLyrics() const
    {
        return !isSpicyExpired() && m_lyrics.hasReadableText();
    }
    bool isIntro() const
    {
        return !m_pauseHidden && !m_lyricsDiscarded && hasLyrics() && !m_lyrics.lines.isEmpty() && m_positionMs < m_lyrics.lines.first().startMs;
    }
    bool isBreak() const
    {
        return !m_pauseHidden && !m_lyricsDiscarded && hasLyrics() && !m_lyrics.lines.isEmpty() && m_lineIndex < 0 && !isIntro() && m_positionMs <= m_lyrics.lines.last().endMs;
    }
    QString fullLyrics() const;
    QString attribution() const;
    QString attributionUrl() const;
    QString provider() const;
    QString providerUrl() const;
    QVariantList contributors() const;
    QString attributionHtml() const;
    bool fromSpicyLyrics() const
    {
        if (isSpicyExpired()) {
            return false;
        }
        return m_fromSpicy;
    }
    qint64 lyricsValidUntilMs() const
    {
        if (!m_fromSpicy || isSpicyExpired()) {
            return 0;
        }
        return m_lyrics.validUntilMs;
    }
    bool isSpicyConfigured() const
    {
        return m_spicy->isEnabled();
    }
    /// The API has the track, but only text without timings.
    bool apiHasNoTimings() const
    {
        return m_missingReason == MissingReason::Unsynced;
    }
    /// No answer at all: no network, key rejected, rate limited.
    /// No Spotify track id means the API was never asked, which is a different
    /// thing from it having answered that it does not know the track.
    bool apiHasNoTrackId() const
    {
        return m_spotifyTrackId.isEmpty();
    }
    bool hasSpotifyTrackId() const
    {
        return !m_spotifyTrackId.isEmpty();
    }
    bool isSpotify() const;

    bool apiUnreachable() const
    {
        return m_missingReason == MissingReason::Unreachable;
    }
    QString apiError() const;

    bool isActive() const
    {
        if (isSpicyExpired()) {
            return false;
        }
        return m_active;
    }
    bool isAvailable() const
    {
        return m_available;
    }
    QString player() const
    {
        return m_player;
    }
    bool hasPlayer() const
    {
        return !m_watchedService.isEmpty();
    }
    QString trackInfo() const
    {
        return m_trackInfo;
    }
    QString trackTitle() const
    {
        return m_trackTitle;
    }
    QString trackArtist() const
    {
        return m_trackArtist;
    }
    QString trackAlbum() const
    {
        return m_trackAlbum;
    }
    QString artUrl() const
    {
        return m_artUrl;
    }
    qint64 trackDurationMs() const
    {
        return m_trackLengthUs > 0 ? m_trackLengthUs / 1000 : 0;
    }
    qint64 playbackPositionMs() const;
    bool isPlaying() const
    {
        return !m_playingKnown || m_playing;
    }
    bool canGoNext() const
    {
        return !m_watchedService.isEmpty() && m_canControl && m_canGoNext;
    }
    bool canGoPrevious() const
    {
        return !m_watchedService.isEmpty() && m_canControl && m_canGoPrevious;
    }
    bool canPlayPause() const
    {
        return !m_watchedService.isEmpty() && m_canControl && (isPlaying() ? m_canPause : m_canPlay);
    }
    bool canSeek() const
    {
        return !m_watchedService.isEmpty() && m_canControl && m_canSeek && m_trackLengthUs > 0;
    }
    bool hasShuffle() const
    {
        return !m_watchedService.isEmpty() && m_canControl && m_hasShuffle;
    }
    bool shuffle() const
    {
        return m_shuffle;
    }
    bool hasLoopStatus() const
    {
        return !m_watchedService.isEmpty() && m_canControl && m_hasLoopStatus;
    }
    QString loopStatus() const
    {
        return m_loopStatus;
    }
    bool isSearchingLyrics() const
    {
        return m_searchingLyrics;
    }

    QString placeholderText() const;
    int maxCharacters() const;
    bool showIcon() const;
    bool showTrackInfo() const;
    /// Attribution layout in panel ("Right" or "Below")
    QString attributionLayout() const;
    int wordStyle() const;
    int lyricOffset() const;
    int pauseHideDelay() const
    {
        return m_pauseHideDelay;
    }
    bool fadeTransition() const
    {
        return m_fadeTransition;
    }
    int clickAction() const
    {
        return m_clickAction;
    }
    int middleClickAction() const
    {
        return m_middleClickAction;
    }
    int wheelAction() const
    {
        return m_wheelAction;
    }
    QString panelFontFamily() const { return m_panelFontFamily; }
    int panelFontScale() const { return m_panelFontScale; }
    QVariantList availablePlayers() const;
    int textAlignment() const
    {
        return m_textAlignment;
    }
    QString customHighlightColor() const
    {
        return m_customHighlightColor;
    }
    QString blacklistedTracks() const
    {
        return m_blacklistedTracks;
    }
    bool isCurrentTrackBlacklisted() const;
    bool isPauseHidden() const
    {
        return m_pauseHidden;
    }
    bool showNoteDuringPauses() const
    {
        return m_showNoteDuringPauses;
    }
    bool popupBlurBackground() const
    {
        return m_popupBlurBackground;
    }
    bool popupRoundedCorners() const
    {
        return m_popupRoundedCorners;
    }
    bool isLyricsDiscarded() const
    {
        return m_lyricsDiscarded;
    }

    Q_INVOKABLE void togglePlayPause();
    Q_INVOKABLE void nextTrack();
    Q_INVOKABLE void previousTrack();
    Q_INVOKABLE void seekToPosition(qint64 positionMs);
    Q_INVOKABLE qint64 currentPlaybackPositionMs() const;
    Q_INVOKABLE void syncPosition();
    Q_INVOKABLE void toggleShuffle();
    Q_INVOKABLE void cycleLoopStatus();
    Q_INVOKABLE void raisePlayer();
    Q_INVOKABLE void adjustVolume(double delta);
    Q_INVOKABLE void selectPlayer(const QString &playerName);
    Q_INVOKABLE int nudgeSongOffset(int deltaMs);
    Q_INVOKABLE QString exportLyricsToFile(const QUrl &fileUrl, int offsetMs = 0) const;
    Q_INVOKABLE void copyCurrentLine();
    Q_INVOKABLE void toggleBlacklistCurrentTrack();
    Q_INVOKABLE QStringList blacklistedTrackList() const;
    Q_INVOKABLE void addBlacklistTrack(const QString &track);
    Q_INVOKABLE void removeBlacklistTrack(const QString &track);
    Q_INVOKABLE void clearBlacklist();
    Q_INVOKABLE void discardCurrentLyrics();
    Q_INVOKABLE void restoreCurrentLyrics();
    Q_INVOKABLE void toggleDiscardCurrentLyrics();
    QStringList providerOrder() const;
    QString activeProviderId() const { return m_activeProviderId; }
    Q_INVOKABLE QVariantList providers() const;
    Q_INVOKABLE void setProviderEnabled(const QString &id, bool enabled);
    Q_INVOKABLE void moveProviderUp(int index);
    Q_INVOKABLE void moveProviderDown(int index);
    Q_INVOKABLE QVariantMap diagnosticData() const;
    Q_INVOKABLE QString diagnosticReport() const;
    Q_INVOKABLE void copyDiagnosticReport();
    Q_INVOKABLE void clearCache();
    Q_INVOKABLE void retryLyricsSearch();
    Q_INVOKABLE void openChooseMatchWindow();
    Q_INVOKABLE void useAutomaticSelection();
    Q_INVOKABLE void rememberSongLyrics(const QString &songKey, int offsetMs);
    Q_INVOKABLE void forgetSongLyrics();
    Q_INVOKABLE QVariantMap previewLrcImport(const QUrl &file, const QString &songKey);
    Q_INVOKABLE QString saveLrcImport(const QString &songKey, int offsetMs);
    Q_INVOKABLE void cancelLrcImport();
    Q_INVOKABLE void removeImportedLyrics();
    bool isManualCandidateSelected() const { return m_manualCandidateSelected; }
    QObject *candidateControllerObj() const;
    QString songKey() const { return m_songKey; }
    int songLyricOffset() const { return m_songOffsetMs.value_or(m_lyricOffset); }
    bool hasSongPreferences() const { return m_songOffsetMs.has_value() || !m_savedCandidateId.isEmpty(); }
    bool hasImportedLyrics() const;

Q_SIGNALS:
    void textChanged();
    void activeChanged();
    void availableChanged();
    void wordChanged();
    void wordProgressChanged();
    void backingChanged();
    void lineIndexChanged();
    void lyricsChanged();
    void manualCandidateSelectedChanged();
    void playerChanged();
    void availablePlayersChanged();
    void trackInfoChanged();
    void playingChanged();
    void playbackPositionChanged();
    void playerControlsChanged();
    void searchingLyricsChanged();
    void settingsChanged();
    void trackBlacklistChanged();
    void lyricsDiscardedChanged();
    void pauseHiddenChanged();
    void providerOrderChanged();
    void songPreferencesChanged();

public Q_SLOTS:
    /// Forget everything we know and ask lrc_tty right away.
    void refresh();

private Q_SLOTS:
    void onPlayerPropertiesChanged(const QString &interfaceName, const QVariantMap &changed, const QStringList &invalidated);
    void onAnyPlayerPropertiesChanged(const QString &interfaceName, const QVariantMap &changed, const QStringList &invalidated);
    void onPlayerSeeked(qint64 positionUs);
    void onPlayerPropertiesFetched();
    void onPlayerListFetched();
    void onServiceOwnerChanged(const QString &name, const QString &oldOwner, const QString &newOwner);
    void onPipelineResolved(quint64 generation, const Lyrics &lyrics, const QString &providerId);
    void onPipelineStaticResolved(quint64 generation, const Lyrics &lyrics, const QString &providerId);
    void onPipelineAllFailed(quint64 generation, MissingReason lastReason);
    void onPipelineLookupFinished(quint64 generation);
    void onSpicyLoaded(const QString &trackId, const Lyrics &lyrics);
    void onSpicyMissing(const QString &trackId, MissingReason reason);
    void onLrclibLoaded(const QString &requestKey, const Lyrics &lyrics);
    void onLrclibMissing(const QString &requestKey);
    void onCandidateLyricsLoaded(const Lyrics &lyrics, const QString &providerId, const QString &candidateId = {});
    void onRememberedMatchFinished(const Lyrics &lyrics, const QString &providerId, const QString &candidateId);
    void onCandidateLyricsFailed(const QString &errorMessage);
    void onPositionFetched();
    void onPauseTimeout();
    void onLyricsExpired();
    void onProvisionalTimeout();
    /// Whether the reported position differs from ours by more than a seek.
    bool positionJumped(qint64 reportedMs) const;
    void updateWord();
    /// Drops the word highlight, with a signal only if there was one.
    void clearWordHighlight();
    void clearBacking();
    void setBackingState(const QString &text, int start, int end, int sungEnd = 0);
    void setLineIndex(int index);

private:
    friend class LrcAppletSyncTest;
    friend class LrcBenchmark;

    void startPolling();
    void poll();
    void onProcessFinished();
    void onProcessFailedToStart();

    void setText(const QString &text);
    void setActive(bool active);
    void setAvailable(bool available);
    void setError(const QString &error);
    void setPlaying(bool playing, bool known);
    void setTrackInfo(const QString &trackInfo);
    void setPlayer(const QString &player);
    void updateSearchingLyricsState();

    /// Called when the watched player reports a new Metadata map.
    void applyMetadata(const QVariantMap &metadata);
    /// Asks MPRIS for Position, and interpolates from there.
    void requestPosition();
    /// Forces an unthrottled MPRIS Position read that snaps without smoothing lag.
    void requestFreshPosition();
    TrackMetadata currentTrackMetadata() const;
    void requestLyrics(bool restoreRememberedMatch = true);
    void startAutomaticLyrics(const TrackMetadata &meta);
    void commitPipelineLyrics(quint64 generation, const Lyrics &lyrics, const QString &providerId);
    void clearPendingProvisional();
    QString sessionLyricsCacheKey(const TrackMetadata &meta) const;
    void storeSessionLyrics(const TrackMetadata &meta, const Lyrics &lyrics, const QString &providerId, bool fromSpicy);
    void storeSessionLyricsMissing(const TrackMetadata &meta, MissingReason reason);
    bool restoreSessionLyrics(const TrackMetadata &meta);
    void invalidateSessionLyrics(const TrackMetadata &meta);
    void clearSessionLyricsCache();
    void clearUserPausePin();
    void resetManualMatch();
    bool applyCandidateLyrics(const Lyrics &lyrics, const QString &providerId, const QString &candidateId);
    bool updateSongContext();
    void readSongPreferences();
    void forgetSavedMatch();
    void requestSpicyLyrics();
    void fetchLrcLyrics(bool rawFallback = false);
    void clearLyrics();
    void clearRenderedLyrics();
    void armExpiryTimer();
    void handleLyricsExpired();
    void resetTrackPosition(bool isTrackTransition);
    void saveSyncState() const;
    bool restoreSyncState(const QString &rawTrackId, const QString &title, const QString &artist, qint64 *outGaplessLeadMs) const;
    /// Takes the previous track's line, track name and API lyrics off the panel.
    void clearDisplay();
    /// Safely terminates and detaches any running lrc_tty process.
    void cancelProcess();

    /// Looks at the bus and at the scores, and moves on if something else is
    /// more likely to be the music. Runs even while nothing is playing.
    void considerPlayerSwitch();
    /// Asks every candidate what it is playing, and reorders them by how much
    /// that looks like music.
    void probeCandidates();
    void sortCandidatesByScore();
    /// Player names the user does not want to hear from.
    QStringList ignoredPlayers() const;

    /// Players to ask, in order of preference.
    QStringList playerCandidates();
    /// The candidates a locked name stands for, or all of them when nothing is locked.
    QStringList matchingPlayers(const QStringList &players) const;
    void refreshPlayerCandidates();
    void invalidatePlayerCandidates();

    void watchPlayer();
    void unwatchPlayer();
    void detachPlayer();
    void requestPlayerProperties();
    void applyPlayerProperties(const QVariantMap &properties, const QStringList &invalidated);

    QString setting(const QString &key, const QString &defaultValue = QString()) const;
    int intSetting(const QString &key, int defaultValue) const;
    bool boolSetting(const QString &key, bool defaultValue) const;
    /// API key from SPICY_LYRICS_SECRET_KEY, or from the widget config.
    QString spicyKeySetting() const;
    void readSettings();

    QTimer m_timer;
    QTimer m_watchdog;
    /// Fast enough for a word highlight to look like a highlight.
    QTimer m_wordTimer;
    /// Asks the bus who is playing, independently of whether anything plays.
    QTimer m_busTimer;
    /// Clears displayed lyrics after the player has remained paused for pauseHideDelay seconds.
    QTimer m_pauseTimer;
    /// Dedicated timer for Spicy Lyrics API expiry deadline.
    QTimer m_expiryTimer;
    /// Short holdback window for provisional Line results while better/Syllable providers are in flight.
    QTimer m_provisionalTimer;
    QProcess *m_process;
    LyricsPipelineManager *m_pipeline;
    LocalProvider *m_localProvider;
    UnisonProvider *m_unisonProvider;
    LrcRedProvider *m_lrcredProvider;
    NeteaseProvider *m_neteaseProvider;
    KugouProvider *m_kugouProvider;
    QqMusicProvider *m_qqmusicProvider;
    AmllProvider *m_amllProvider;
    SpicyLyricsProvider *m_spicyProvider;
    LrclibProvider *m_lrclibProvider;
    CustomProvider *m_customProvider;
    SpicyLyrics *m_spicy;
    LrclibClient *m_lrclib;
    QString m_activeProviderId;
    QString m_providerOrderConfig;
    QString m_disabledProvidersConfig;
    QString m_localFolderConfig;
    QString m_customUrlConfig;
    QString m_customHeadersConfig;
    void saveProviderConfig();

    QString m_text;
    QString m_error;
    QString m_player;
    QString m_trackInfo;
    // Raw artist and title as the player reports them, used to build the lookup.
    QString m_trackArtist;
    QString m_trackTitle;
    QString m_trackAlbum;
    QString m_artUrl;
    QString m_trackUrl;
    TrackMetadata m_lastSearchRawMeta;
    TrackMetadata m_lastSearchNormalizedMeta;
    /// Track length as MPRIS reports it: microseconds.
    qint64 m_trackLengthUs;
    /// The id was made up by a browser for a media session of a web page.
    bool m_webPageSession;
    /// Whether to hand lrc_tty the cleaned artist and title, or what the player said.
    bool m_useCleanedLookup;
    /// Whether the query that is running passed the cleaned artist and title.
    bool m_lastLookupWasCleaned;
    QString m_watchedService;
    QDBusPendingCallWatcher *m_propertyWatcher;
    QDBusPendingCallWatcher *m_namesWatcher;
    QDBusPendingCallWatcher *m_positionWatcher;
 
    /// The player the widget is locked to, empty for automatic choice.
    QString m_configuredPlayer;
    /// The player to prefer while it is playing, empty for none.
    QString m_preferredPlayer;
    QString m_placeholderText;
    int m_pollInterval;
    int m_maxCharacters;
    bool m_showTimestamp;
    bool m_showIcon;
    bool m_showTrackInfo;
    QString m_attributionLayout;
    int m_wordStyle;
    int m_lyricOffset;
    bool m_pauseWhenIdle;
    int m_pauseHideDelay;
    bool m_fadeTransition;
    int m_clickAction;
    int m_middleClickAction;
    int m_wheelAction = 0;
    QString m_panelFontFamily;
    int m_panelFontScale = 100;
    int m_textAlignment;
    QString m_customHighlightColor;
    QString m_blacklistedTracks;
    void saveBlacklist();
    void handleCurrentTrackBlacklisted();
    bool isTrackBlacklisted(const QString &artist, const QString &title) const;

    QString m_spicyKey;
    bool m_useSpicy;

    QStringList m_candidates;
    /// Every MPRIS name on the bus, before the lock is applied.
    QStringList m_busPlayers;
    /// How much each player looks like a music player, see musicScore().
    QHash<QString, int> m_playerScores;
    /// Whether each player on the bus says it is playing right now.
    QHash<QString, bool> m_playerPlaying;
    /// Normalized track signature per probed player to avoid proxy ping-pong on identical tracks.
    QHash<QString, QString> m_playerTrackSignatures;
    /// Tracks explicit widget-UI pause so background/paused players do not steal focus.
    bool m_userPausePending = false;
    QString m_userPausePendingPlayer;
    QElapsedTimer m_userPausePendingTimer;
    QString m_userPausedPlayer;
    QSet<QString> m_playingAtUserPause;
    QString m_manualSelectedPlayer;
    quint64 m_staticFallbackGen = 0;
    /// Pending GetAll calls of probeCandidates().
    QList<QDBusPendingCallWatcher *> m_probeWatchers;
    QElapsedTimer m_candidatesTimer;

    /// Whether anyone on the bus has been asked what it is playing yet.
    bool m_probed;
    /// Whether the properties of the player just picked are still on their way.
    bool m_awaitingState;
    int m_candidateIndex;

    bool m_active;
    bool m_available;
    bool m_playing;
    bool m_playingKnown;
    bool m_started;
    bool m_pauseHidden = false;
    bool m_pendingUnpauseReveal = false;

    struct PendingProvisionalLyrics {
        quint64 generation = 0;
        Lyrics lyrics;
        QString providerId;
        bool active = false;
    };
    PendingProvisionalLyrics m_pendingProvisional;

    struct SessionLyricsEntry {
        QString key;
        Lyrics lyrics;
        QString providerId;
        bool fromSpicy = false;
        bool found = false;
        MissingReason missingReason = MissingReason::NotFound;
        qint64 cachedAtMs = 0;
    };
    static constexpr int kMaxSessionLyricsCacheEntries = 48;
    static constexpr qint64 kSessionNegativeCacheTtlMs = 5LL * 60 * 1000;
    QList<SessionLyricsEntry> m_sessionLyricsCache;

    // Word-level lyrics of the current track
    Lyrics m_lyrics;
    QString m_spotifyTrackId;
    QString m_mprisTrackId;
    QString m_lrclibKey;
    bool m_lyricsLookupDone;
    QString m_word;
    int m_wordStart;
    int m_wordEnd;
    double m_wordProgress;
    bool m_wordSynced;
    bool m_fromSpicy;
    bool m_fetchingFromSpicy;
    bool m_fetchingLrc;
    MissingReason m_missingReason;

    qint64 m_positionMs;
    qint64 m_positionBaseMs;
    qint64 m_lastAcceptedMprisPositionMs = 0;
    qint64 m_lastRawMprisPositionUs = 0;
    qint64 m_prevTrackLastPositionMs = 0;
    qint64 m_prevTrackRemainingAtWrapMs = 0;
    qint64 m_lastLookupDurationMs = 0;
    QElapsedTimer m_mprisMeasurementTimer;
    qint64 m_gaplessLeadMs = 0;
    double m_playbackRate = 1.0;
    bool m_snapNextPositionFetch = false;
    bool m_fastDriftCorrection = false;
    QElapsedTimer m_positionClock;
    qint64 currentClockElapsedMs() const
    {
        return (m_playing && m_positionClock.isValid())
            ? qRound64(static_cast<double>(m_positionClock.elapsed()) * m_playbackRate)
            : 0LL;
    }
    /// Rate limits asking the player for its position again.
    QElapsedTimer m_positionRetries;
    /// Rate limits checking a known position against the player.
    QElapsedTimer m_positionChecks;
    /// Rate limits periodic sync-state disk writes during steady playback.
    QElapsedTimer m_lastSyncStateSaveTimer;
    /// Measures D-Bus IPC round-trip latency to compensate transit delay.
    QElapsedTimer m_positionFetchTimer;
    /// Tracks when an explicit MPRIS Seeked signal was last received.
    QElapsedTimer m_recentSeekTimer;
    /// Tracks when the previous track's playhead naturally reached the end right before Metadata changed.
    QElapsedTimer m_prevTrackNaturalEndTimer;
    /// Monotonic generation counter to invalidate asynchronous fetches across track changes.
    quint64 m_lookupGeneration = 0;
    quint64 m_processGeneration = 0;
    quint64 m_expiryGeneration = 0;
    int m_expiryRetryCount = 0;
    bool m_positionValid;
    bool m_trackJustChanged = false;
    bool m_manualSkipPending = false;
    bool m_repeatTrack = false;
    bool m_canControl = true;
    bool m_canPlay = true;
    bool m_canPause = true;
    bool m_canGoNext = true;
    bool m_canGoPrevious = true;
    bool m_canSeek = false;
    bool m_hasShuffle = false;
    bool m_shuffle = false;
    bool m_hasLoopStatus = false;
    QString m_loopStatus;
    bool m_searchingLyrics = false;
    int m_trackChangeRetries = 0;
    int m_zeroPositionPolls = 0;
    int m_lineIndex;
    /// Where the word search starts inside the current line.
    int m_wordCursor;
    bool m_showBackingVocals = false;
    QString m_backingText;
    int m_backingWordStart = 0;
    int m_backingWordEnd = 0;
    int m_sungEnd = 0;
    int m_backingSungEnd = 0;
    bool m_showNoteDuringPauses = false;
    bool m_popupBlurBackground = true;
    bool m_popupRoundedCorners = true;
    bool m_lyricsDiscarded = false;
    Lyrics m_discardedLyrics;
    bool m_discardedFromSpicy = false;
    QString m_discardedActiveProviderId;

    struct ProjectedLine
    {
        QString mainText;
        QVector<QPair<int, int>> mainWordOffsets;

        struct BgPhrase {
            QString text;
            qint64 startMs = 0;
            qint64 endMs = 0;
            QVector<QPair<int, int>> wordOffsets;
        };
        QVector<BgPhrase> bgPhrases;
    };
    static ProjectedLine projectLineForSeparateRendering(const LyricLine &line);
    quint64 m_lyricsRevision = 0;
    quint64 m_renderedLyricsRevision = 0;
    ProjectedLine m_cachedProjectedLine;
    int m_cachedProjectedLineIndex = -1;
    quint64 m_cachedProjectedRevision = 0;
    QString m_cachedProjectedLineText;
    int m_cachedProjectedWordCount = -1;
    qint64 m_cachedProjectedStartMs = -1;

    CandidateSearchController *m_candidateController = nullptr;
    bool m_manualCandidateSelected = false;
    quint64 m_candidateLookupGeneration = 0;
    QString m_currentCandidateId;
    QString m_songKey;
    QString m_savedProviderId;
    QString m_savedCandidateId;
    std::optional<int> m_songOffsetMs;
    QString m_importSongKey;
    QByteArray m_importSource;
};
