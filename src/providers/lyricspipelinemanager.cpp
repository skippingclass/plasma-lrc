/*
 * SPDX-FileCopyrightText: 2026 pirkov
 *
 * SPDX-License-Identifier: MIT
 */

#include "lyricspipelinemanager.h"
#include "trackname.h"
#include "providerdefaults.h"

#include <QDir>
#include <QStandardPaths>
#include <QTimer>

LyricsPipelineManager::LyricsPipelineManager(QObject *parent)
    : QObject(parent)
{
    m_providerOrder = ProviderDefaults::order();

    m_deadlineTimer = new QTimer(this);
    m_deadlineTimer->setSingleShot(true);
    connect(m_deadlineTimer, &QTimer::timeout, this, &LyricsPipelineManager::onLookupDeadline);
}

LyricsPipelineManager::~LyricsPipelineManager()
{
    cancel();
}

void LyricsPipelineManager::registerProvider(LyricsProvider *provider)
{
    if (!provider || m_providers.contains(provider)) {
        return;
    }
    m_providers.append(provider);
    connect(provider, &LyricsProvider::lyricsLoaded, this, &LyricsPipelineManager::onProviderLoaded);
    connect(provider, &LyricsProvider::staticLyricsAvailable, this, &LyricsPipelineManager::onProviderStaticAvailable);
    connect(provider, &LyricsProvider::lyricsFailed, this, &LyricsPipelineManager::onProviderFailed);

    if (!m_providerOrder.contains(provider->id())) {
        m_providerOrder.append(provider->id());
    }
}

LyricsProvider *LyricsPipelineManager::provider(const QString &id) const
{
    for (LyricsProvider *p : m_providers) {
        if (p->id() == id) {
            return p;
        }
    }
    return nullptr;
}

void LyricsPipelineManager::setProviderOrder(const QStringList &order)
{
    QStringList filtered;
    for (const QString &id : order) {
        if (!filtered.contains(id)) {
            filtered.append(id);
        }
    }
    for (LyricsProvider *p : m_providers) {
        if (!filtered.contains(p->id())) {
            filtered.append(p->id());
        }
    }
    m_providerOrder = filtered;
}

bool LyricsPipelineManager::isProviderEnabled(const QString &id) const
{
    LyricsProvider *p = provider(id);
    return p ? p->isEnabled() : false;
}

void LyricsPipelineManager::setProviderEnabled(const QString &id, bool enabled)
{
    LyricsProvider *p = provider(id);
    if (p) {
        p->setEnabled(enabled);
    }
}

QString LyricsPipelineManager::currentProviderId() const
{
    for (const auto &cand : m_candidates) {
        if (cand.inFlight && cand.provider) {
            return cand.provider->id();
        }
    }
    return m_bestProviderId;
}

bool LyricsPipelineManager::hasPotentialUpgrade(const QString &providerId, LyricsType quality) const
{
    if (!m_isLookupActive || quality == LyricsType::Syllable) {
        return false;
    }
    int resolvedPriority = -1;
    for (const auto &cand : m_candidates) {
        if (cand.provider && cand.provider->id() == providerId) {
            resolvedPriority = cand.priority;
            break;
        }
    }
    if (resolvedPriority < 0) {
        return false;
    }
    for (const auto &cand : m_candidates) {
        if (cand.completed || !cand.provider || cand.provider->id() == providerId) {
            continue;
        }
        const bool canWord = cand.provider->capabilities().testFlag(LyricsProvider::Capability::WordSync);
        if (canWord || cand.priority < resolvedPriority) {
            return true;
        }
    }
    return false;
}

void LyricsPipelineManager::invalidateCaches(const TrackMetadata &meta)
{
    for (LyricsProvider *p : m_providers) {
        if (p) {
            p->invalidateCache(meta);
        }
    }
}

void LyricsPipelineManager::clearAllCaches()
{
    for (LyricsProvider *p : m_providers) {
        if (p) {
            p->clearAllCaches();
        }
    }

    // Sweep root applet cache directory loose files (e.g. sync state)
    const QString commonCacheDir = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/plasma-lrc");
    QDir rootDir(commonCacheDir);
    if (rootDir.exists()) {
        const QFileInfoList files = rootDir.entryInfoList(QDir::Files | QDir::NoDotAndDotDot);
        for (const QFileInfo &fi : files) {
            QFile::remove(fi.absoluteFilePath());
        }
    }

    // Sweep legacy plasmashell locations if any remain
    const QString legacyBase = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (!legacyBase.isEmpty()) {
        const QString legacyAmll = legacyBase + QStringLiteral("/amll");
        if (QDir(legacyAmll).exists()) {
            QDir(legacyAmll).removeRecursively();
        }
        const QString legacyLrcRed = legacyBase + QStringLiteral("/lrcred");
        if (QDir(legacyLrcRed).exists()) {
            QDir(legacyLrcRed).removeRecursively();
        }
    }
}

void LyricsPipelineManager::requestLyrics(const TrackMetadata &meta, quint64 generation)
{
    cancel();

    m_currentGeneration = generation;
    m_currentMeta = meta;
    m_lastReason = MissingReason::NotFound;
    m_hasEmittedResult = false;
    m_bestQuality = LyricsType::None;
    m_bestPriority = -1;
    m_bestProviderId.clear();
    m_bestStaticLyrics = Lyrics();
    m_bestStaticPriority = -1;
    m_bestStaticProviderId.clear();

    m_searchVariants = generateSearchVariants(meta);
    m_currentVariantIndex = 0;
    m_attemptedVariants.clear();
    const TrackMetadata firstMeta = m_searchVariants.isEmpty() ? meta : m_searchVariants.first();
    const QString varDesc = firstMeta.artist.isEmpty() ? firstMeta.title : QStringLiteral("%1 — %2").arg(firstMeta.artist, firstMeta.title);
    m_attemptedVariants.append(varDesc);

    // Build candidate list based on user priority order and initialize diagnostics
    m_providerDiagnostics.clear();
    int priority = 0;
    for (const QString &id : m_providerOrder) {
        LyricsProvider *p = provider(id);
        if (!p) {
            continue;
        }
        ProviderDiagnostic diag;
        diag.id = p->id();
        diag.displayName = p->displayName();
        diag.priority = priority;
        diag.cacheUsage = QStringLiteral("None");
        diag.syncQuality = QStringLiteral("None");

        if (!p->isEnabled()) {
            diag.status = QStringLiteral("disabled");
            diag.rejectionReason = QStringLiteral("Disabled in settings");
        } else if (!p->canHandle(meta)) {
            diag.status = QStringLiteral("skipped");
            if (p->capabilities().testFlag(LyricsProvider::Capability::RequiresSpotifyId) && meta.spotifyTrackId.isEmpty()) {
                diag.rejectionReason = QStringLiteral("Missing Spotify track ID");
            } else if (p->id() == QLatin1String("local") && meta.url.isEmpty()) {
                diag.rejectionReason = QStringLiteral("No local file URL");
            } else {
                diag.rejectionReason = QStringLiteral("Cannot handle track");
            }
        } else {
            diag.status = QStringLiteral("pending");
            diag.rejectionReason.clear();

            CandidateEntry entry;
            entry.provider = p;
            entry.priority = priority;
            entry.inFlight = false;
            entry.completed = false;
            m_candidates.append(entry);
        }
        ++priority;
        m_providerDiagnostics.insert(p->id(), diag);
    }

    for (LyricsProvider *p : m_providers) {
        if (!p || m_providerDiagnostics.contains(p->id())) {
            continue;
        }
        ProviderDiagnostic diag;
        diag.id = p->id();
        diag.displayName = p->displayName();
        diag.priority = priority++;
        diag.cacheUsage = QStringLiteral("None");
        diag.syncQuality = QStringLiteral("None");

        if (!p->isEnabled()) {
            diag.status = QStringLiteral("disabled");
            diag.rejectionReason = QStringLiteral("Disabled in settings");
        } else if (!p->canHandle(meta)) {
            diag.status = QStringLiteral("skipped");
            diag.rejectionReason = QStringLiteral("Cannot handle track");
        } else {
            diag.status = QStringLiteral("pending");
        }
        m_providerDiagnostics.insert(p->id(), diag);
    }

    if (m_candidates.isEmpty()) {
        const quint64 gen = m_currentGeneration;
        const MissingReason reason = m_lastReason;
        Q_EMIT allFailed(gen, reason);
        if (gen == m_currentGeneration) {
            Q_EMIT lookupFinished(gen);
        }
        return;
    }

    m_isLookupActive = true;
    if (m_deadlineTimer && m_lookupTimeoutMs > 0) {
        m_deadlineTimer->start(m_lookupTimeoutMs);
    }

    pumpQueue();
}

void LyricsPipelineManager::cancel()
{
    if (m_deadlineTimer) {
        m_deadlineTimer->stop();
    }

    m_isLookupActive = false;

    for (LyricsProvider *p : m_providers) {
        if (p) {
            p->cancel();
        }
    }

    for (CandidateEntry &cand : m_candidates) {
        if (!cand.provider) continue;
        auto &diag = m_providerDiagnostics[cand.provider->id()];
        if (diag.status == QLatin1String("searching")) {
            diag.status = QStringLiteral("cancelled");
            diag.rejectionReason = QStringLiteral("Search cancelled");
        } else if (diag.status == QLatin1String("pending")) {
            diag.status = QStringLiteral("skipped");
            diag.rejectionReason = QStringLiteral("Search cancelled");
        }
    }

    m_candidates.clear();
    m_hasEmittedResult = false;
    m_bestQuality = LyricsType::None;
    m_bestPriority = -1;
    m_bestProviderId.clear();
    m_bestStaticLyrics = Lyrics();
    m_bestStaticPriority = -1;
    m_bestStaticProviderId.clear();
    m_lastReason = MissingReason::NotFound;
}

void LyricsPipelineManager::pruneIrrelevantCandidates()
{
    if (!m_isLookupActive) {
        return;
    }

    for (int i = 0; i < m_candidates.size(); ++i) {
        CandidateEntry &cand = m_candidates[i];
        if (cand.completed) {
            continue;
        }

        const bool canWord = cand.provider &&
            cand.provider->capabilities().testFlag(LyricsProvider::Capability::WordSync);

        bool irrelevant = false;

        if (m_hasEmittedResult) {
            if (m_bestQuality == LyricsType::Syllable) {
                if (cand.priority >= m_bestPriority) {
                    irrelevant = true;
                } else if (!canWord) {
                    irrelevant = true;
                }
            } else if (m_bestQuality == LyricsType::Line) {
                if (cand.priority > m_bestPriority && !canWord) {
                    irrelevant = true;
                }
            }
        }

        if (irrelevant) {
            if (cand.inFlight) {
                if (cand.provider) {
                    cand.provider->cancel();
                    auto &diag = m_providerDiagnostics[cand.provider->id()];
                    diag.status = QStringLiteral("cancelled");
                    diag.rejectionReason = QStringLiteral("Superseded by higher quality/priority result");
                }
                cand.inFlight = false;
            } else {
                if (cand.provider) {
                    auto &diag = m_providerDiagnostics[cand.provider->id()];
                    diag.status = QStringLiteral("skipped");
                    diag.rejectionReason = QStringLiteral("Superseded before starting");
                }
            }
            cand.completed = true;
        }
    }
}

void LyricsPipelineManager::finishLookup()
{
    if (!m_isLookupActive) {
        return;
    }

    if (m_deadlineTimer) {
        m_deadlineTimer->stop();
    }

    const quint64 gen = m_currentGeneration;
    const bool hadResult = m_hasEmittedResult;
    const MissingReason lastReason = m_lastReason;

    m_isLookupActive = false;

    for (CandidateEntry &cand : m_candidates) {
        if (!cand.provider) continue;
        auto &diag = m_providerDiagnostics[cand.provider->id()];
        if (cand.inFlight) {
            cand.provider->cancel();
            diag.status = QStringLiteral("cancelled");
            diag.rejectionReason = hadResult ? QStringLiteral("Superseded by selected provider") : QStringLiteral("Search deadline reached");
        } else if (diag.status == QLatin1String("pending")) {
            diag.status = QStringLiteral("skipped");
            diag.rejectionReason = hadResult ? QStringLiteral("Superseded before starting") : QStringLiteral("Search deadline reached");
        }
        cand.inFlight = false;
        cand.completed = true;
    }

    if (!m_bestProviderId.isEmpty()) {
        auto &selected = m_providerDiagnostics[m_bestProviderId];
        selected.status = QStringLiteral("selected");
        selected.syncQuality = m_bestQuality == LyricsType::Syllable ? QStringLiteral("Syllable") : QStringLiteral("Line");
        selected.rejectionReason.clear();
    }

    const Lyrics staticFallback = m_bestStaticLyrics;
    const QString staticProviderId = m_bestStaticProviderId;
    m_bestStaticLyrics = Lyrics();
    m_bestStaticPriority = -1;
    m_bestStaticProviderId.clear();

    if (!hadResult) {
        if (staticFallback.isStatic() && !staticProviderId.isEmpty()) {
            Q_EMIT staticLyricsResolved(gen, staticFallback, staticProviderId);
        }
        if (gen == m_currentGeneration) {
            Q_EMIT allFailed(gen, lastReason);
        }
    }
    if (gen == m_currentGeneration) {
        Q_EMIT lookupFinished(gen);
    }
}

void LyricsPipelineManager::onLookupDeadline()
{
    if (!m_isLookupActive) {
        return;
    }
    finishLookup();
}

void LyricsPipelineManager::pumpQueue()
{
    if (m_pumping || !m_isLookupActive) {
        return;
    }
    m_pumping = true;

    while (m_isLookupActive) {
        const quint64 gen = m_currentGeneration;
        pruneIrrelevantCandidates();

        int inFlightCount = 0;
        int pendingIndex = -1;

        for (int i = 0; i < m_candidates.size(); ++i) {
            if (m_candidates[i].inFlight) {
                ++inFlightCount;
            } else if (!m_candidates[i].completed && pendingIndex == -1) {
                pendingIndex = i;
            }
        }

        if (inFlightCount == 0 && pendingIndex == -1) {
            const bool canUpgradeToWord = (m_bestQuality != LyricsType::Syllable);
            if ((!m_hasEmittedResult || canUpgradeToWord) && m_currentVariantIndex + 1 < m_searchVariants.size()) {
                ++m_currentVariantIndex;
                const TrackMetadata nextMeta = m_searchVariants.at(m_currentVariantIndex);
                const QString nextDesc = nextMeta.artist.isEmpty() ? nextMeta.title : QStringLiteral("%1 — %2").arg(nextMeta.artist, nextMeta.title);
                m_attemptedVariants.append(nextDesc);

                for (auto &cand : m_candidates) {
                    if (cand.provider && !cand.timedOut && cand.provider->isEnabled()
                        && cand.provider->capabilities().testFlag(LyricsProvider::Capability::SearchByTitleArtist)
                        && cand.provider->canHandle(nextMeta)) {
                        if (m_hasEmittedResult && m_bestQuality == LyricsType::Line
                            && !cand.provider->capabilities().testFlag(LyricsProvider::Capability::WordSync)) {
                            continue;
                        }
                        cand.completed = false;
                        cand.inFlight = false;
                        auto &diag = m_providerDiagnostics[cand.provider->id()];
                        diag.status = QStringLiteral("pending");
                    }
                }
                continue;
            }
            finishLookup();
            continue;
        }

        if (inFlightCount < m_maxConcurrentLookups && pendingIndex != -1) {
            CandidateEntry &cand = m_candidates[pendingIndex];
            cand.inFlight = true;
            cand.attemptToken = ++m_nextAttemptToken;
            LyricsProvider *p = cand.provider;
            const TrackMetadata effectiveMeta = (m_currentVariantIndex < m_searchVariants.size())
                ? m_searchVariants.at(m_currentVariantIndex) : m_currentMeta;

            if (p) {
                auto &diag = m_providerDiagnostics[p->id()];
                diag.status = QStringLiteral("searching");
                diag.attemptedQuery = effectiveMeta.artist.isEmpty() ? effectiveMeta.title : QStringLiteral("%1 — %2").arg(effectiveMeta.artist, effectiveMeta.title);
                diag.rejectionReason.clear();
            }

            if (m_providerTimeoutMs > 0) {
                QTimer::singleShot(m_providerTimeoutMs, this,
                                   [this, gen, token = cand.attemptToken, id = p->id()] {
                    onProviderTimeout(gen, token, id);
                });
            }
            p->requestLyrics(effectiveMeta, gen);
            continue;
        }

        break;
    }

    m_pumping = false;
}

void LyricsPipelineManager::onProviderTimeout(quint64 generation, quint64 token, const QString &providerId)
{
    if (!m_isLookupActive || generation != m_currentGeneration) {
        return;
    }
    for (auto &candidate : m_candidates) {
        if (!candidate.provider || candidate.provider->id() != providerId
            || !candidate.inFlight || candidate.attemptToken != token) {
            continue;
        }
        // Retire the attempt before abort(), which may emit a synchronous failure.
        candidate.inFlight = false;
        candidate.completed = true;
        candidate.timedOut = true;
        LyricsProvider *p = candidate.provider;
        auto &diag = m_providerDiagnostics[providerId];
        diag.status = QStringLiteral("failed");
        diag.rejectionReason = QStringLiteral("Provider search time budget exceeded (%1 ms)").arg(m_providerTimeoutMs);
        m_lastReason = MissingReason::Unreachable;
        p->cancel();
        if (m_isLookupActive && generation == m_currentGeneration) {
            pumpQueue();
        }
        return;
    }
}

void LyricsPipelineManager::onProviderLoaded(quint64 generation, const Lyrics &lyrics, const QString &providerId)
{
    if (generation != m_currentGeneration || !m_isLookupActive) {
        return;
    }

    CandidateEntry *foundCand = nullptr;
    for (auto &cand : m_candidates) {
        if (cand.provider && cand.provider->id() == providerId) {
            foundCand = &cand;
            break;
        }
    }

    if (!foundCand || !foundCand->inFlight) {
        return;
    }

    foundCand->inFlight = false;
    foundCand->completed = true;

    auto &diag = m_providerDiagnostics[providerId];
    if (foundCand->provider) {
        const QString cache = foundCand->provider->cacheUsage(generation);
        if (!cache.isEmpty()) {
            diag.cacheUsage = cache;
        }
    }

    if (!lyrics.isUsable()) {
        diag.status = QStringLiteral("failed");
        diag.syncQuality = (lyrics.type == LyricsType::Static ? QStringLiteral("Unsynced") : QStringLiteral("None"));
        diag.rejectionReason = (lyrics.type == LyricsType::Static ? QStringLiteral("Unsynced lyrics") : QStringLiteral("Empty or invalid lyrics"));
        m_lastReason = MissingReason::NotFound;
        pumpQueue();
        return;
    }

    const LyricsType quality = lyrics.type;
    const int candPrio = foundCand->priority;
    diag.syncQuality = (quality == LyricsType::Syllable ? QStringLiteral("Syllable") : QStringLiteral("Line"));

    bool accept = false;
    if (!m_hasEmittedResult) {
        accept = true;
    } else {
        if (quality == LyricsType::Syllable && m_bestQuality != LyricsType::Syllable) {
            accept = true;
        } else if (quality == m_bestQuality) {
            if (candPrio < m_bestPriority) {
                accept = true;
            }
        }
    }

    if (accept) {
        m_hasEmittedResult = true;
        m_bestQuality = quality;
        m_bestPriority = candPrio;
        m_bestProviderId = providerId;

        if (quality == LyricsType::Syllable) {
            diag.status = QStringLiteral("selected");
        } else {
            diag.status = QStringLiteral("provisional");
        }

        const quint64 gen = m_currentGeneration;
        Q_EMIT lyricsResolved(gen, lyrics, providerId);

        if (gen != m_currentGeneration || !m_isLookupActive) {
            return;
        }
    } else {
        diag.status = QStringLiteral("skipped");
        diag.rejectionReason = QStringLiteral("Lower quality or priority than current selection");
    }

    pumpQueue();
}

void LyricsPipelineManager::onProviderStaticAvailable(quint64 generation, const Lyrics &lyrics, const QString &providerId)
{
    if (generation != m_currentGeneration || !m_isLookupActive || !lyrics.isStatic()) {
        return;
    }
    int candPrio = -1;
    for (const auto &cand : m_candidates) {
        if (cand.provider && cand.provider->id() == providerId) {
            candPrio = cand.priority;
            break;
        }
    }
    if (candPrio < 0) {
        return;
    }
    if (!m_bestStaticLyrics.isStatic() || candPrio < m_bestStaticPriority) {
        m_bestStaticLyrics = lyrics;
        m_bestStaticPriority = candPrio;
        m_bestStaticProviderId = providerId;
    }
}

void LyricsPipelineManager::onProviderFailed(quint64 generation, MissingReason reason, const QString &providerId)
{
    if (generation != m_currentGeneration || !m_isLookupActive) {
        return;
    }

    CandidateEntry *foundCand = nullptr;
    for (auto &cand : m_candidates) {
        if (cand.provider && cand.provider->id() == providerId) {
            foundCand = &cand;
            break;
        }
    }

    if (!foundCand || !foundCand->inFlight) {
        return;
    }

    foundCand->inFlight = false;
    foundCand->completed = true;
    m_lastReason = reason;

    auto &diag = m_providerDiagnostics[providerId];
    diag.status = QStringLiteral("failed");
    diag.syncQuality = (reason == MissingReason::Unsynced ? QStringLiteral("Unsynced") : QStringLiteral("None"));
    if (foundCand->provider) {
        const QString cache = foundCand->provider->cacheUsage(generation);
        if (!cache.isEmpty()) {
            diag.cacheUsage = cache;
        }
        const QString specReason = foundCand->provider->confirmedRejectionReason(generation);
        if (!specReason.isEmpty()) {
            diag.rejectionReason = specReason;
        }
    }
    if (diag.rejectionReason.isEmpty()) {
        if (reason == MissingReason::SizeLimitExceeded) {
            diag.rejectionReason = QStringLiteral("Response size limit exceeded (max 8 MiB)");
        } else if (reason == MissingReason::Unsynced) {
            diag.rejectionReason = QStringLiteral("Unsynced lyrics");
        } else if (reason == MissingReason::NotFound) {
            diag.rejectionReason = QStringLiteral("Not found in provider database");
        } else {
            diag.rejectionReason = QStringLiteral("Network or server error (no details available)");
        }
    }

    pumpQueue();
}

QList<LyricsPipelineManager::ProviderDiagnostic> LyricsPipelineManager::providerDiagnostics() const
{
    QList<ProviderDiagnostic> result;
    for (const QString &id : m_providerOrder) {
        if (m_providerDiagnostics.contains(id)) {
            result.append(m_providerDiagnostics.value(id));
        }
    }
    for (auto it = m_providerDiagnostics.constBegin(); it != m_providerDiagnostics.constEnd(); ++it) {
        if (!m_providerOrder.contains(it.key())) {
            result.append(it.value());
        }
    }
    return result;
}
