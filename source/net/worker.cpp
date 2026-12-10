#include "net/worker.hpp"
#include "net/ytm_api.hpp"
#include "storage/sd_library.hpp"
#include "ui/cover_art.hpp"

#include <algorithm>
#include <cstdio>

namespace ytm {

namespace {
constexpr size_t kWorkerStackSize = 96 * 1024;
constexpr size_t kMaxQueuedJobs = 64;
} // namespace

NetWorker::NetWorker() {
    LightLock_Init(&m_lock);
    LightEvent_Init(&m_wakeEvent, RESET_ONESHOT);
}

NetWorker::~NetWorker() {
    stop();
}

bool NetWorker::start() {
    if (m_started.load()) return true;
    m_stop.store(false);
    m_busy.store(false);

    s32 prio = 0x30;
    if (R_FAILED(svcGetThreadPriority(&prio, CUR_THREAD_HANDLE))) {
        prio = 0x30;
    }
    // Run slightly below main UI thread priority so 60 FPS rendering and audio stay smooth
    s32 workerPrio = std::min<s32>(0x3F, prio + 2);
    m_thread = threadCreate(NetWorker::threadEntry, this, kWorkerStackSize, workerPrio, -2, false);
    if (!m_thread) return false;
    m_started.store(true);
    return true;
}

void NetWorker::stop() {
    if (!m_started.exchange(false)) return;
    m_stop.store(true);
    LightLock_Lock(&m_lock);
    cancelLocked(false);
    LightLock_Unlock(&m_lock);
    LightEvent_Signal(&m_wakeEvent);
    if (m_thread) {
        // Cancel was signalled above (HTTP xfer abort + scan checks), so the
        // worker exits promptly. Join in bounded slices; never free the
        // handle while the thread may still run.
        bool joined = false;
        for (int i = 0; i < 120 && !joined; ++i) {
            joined = R_SUCCEEDED(threadJoin(m_thread, 250ULL * 1000ULL * 1000ULL));
        }
        if (!joined) {
            // Timed out: restore started state so a retry (destructor or an
            // explicit second stop) can rejoin. Never free the handle or
            // clear state a live thread may still touch.
            m_started.store(true);
            setProgressText("Worker stop timed out");
            m_busy.store(false);
            return;
        }
        threadFree(m_thread);
        m_thread = nullptr;
    }
    LightLock_Lock(&m_lock);
    m_jobs.clear();
    m_results.clear();
    m_progressText.clear();
    m_runningCancel.reset();
    m_runningType = NetJobType::None;
    m_runningJob = NetJob();
    m_hasRunningJob = false;
    LightLock_Unlock(&m_lock);
    m_busy.store(false);
}

namespace {

bool sameJobKey(const NetJob& a, const NetJob& b) {
    if (a.type != b.type) return false;
    switch (a.type) {
        case NetJobType::StreamTrack:
        case NetJobType::DownloadTrack:
        case NetJobType::FetchCover:
        case NetJobType::DecodeCover:
        case NetJobType::FetchLyrics:
            return a.track.id == b.track.id;
        case NetJobType::SearchSongs:
        case NetJobType::FetchPlaylistTracks:
        case NetJobType::DownloadPlaylist:
            return a.query == b.query;
        default:
            return true; // singleton jobs (Home, Library, SD scan, cache size)
    }
}

} // namespace

uint32_t NetWorker::enqueue(NetJob job) {
    if (!m_started.load()) return 0;
    uint32_t seq = m_nextSeq.fetch_add(1);
    job.seq = seq;
    if (!job.cancelFlag) job.cancelFlag = std::make_shared<std::atomic<bool>>(false);

    LightLock_Lock(&m_lock);
    if (m_stop.load()) {
        LightLock_Unlock(&m_lock);
        return 0;
    }
    job.generation = m_generation;
    // Coalesce an identical job that is already running (non-stream types):
    // return its seq so the caller awaits the single in-flight result.
    // Never coalesce onto a cancelled or stale-generation job.
    if (job.type != NetJobType::StreamTrack && m_hasRunningJob &&
        sameJobKey(m_runningJob, job) &&
        m_runningJob.generation == m_generation &&
        !(m_runningCancel && m_runningCancel->load())) {
        uint32_t runningSeq = m_runningJob.seq;
        LightLock_Unlock(&m_lock);
        return runningSeq;
    }
    // Reject when full BEFORE any side effect (no cancel, no dedup drops)
    // unless this enqueue would itself dedup a queued job.
    bool wouldDedup = false;
    for (const auto& q : m_jobs) {
        if (sameJobKey(q, job)) { wouldDedup = true; break; }
    }
    if (!wouldDedup && m_jobs.size() >= kMaxQueuedJobs) {
        // A stream may evict one queued bulk/cleanup job to make room.
        bool evicted = false;
        if (job.type == NetJobType::StreamTrack) {
            for (auto it = m_jobs.begin(); it != m_jobs.end(); ++it) {
                if (it->type == NetJobType::ScanSdLibrary ||
                    it->type == NetJobType::FetchCacheSize ||
                    it->type == NetJobType::ClearCache ||
                    it->type == NetJobType::DownloadPlaylist) {
                    if (it->cancelFlag) it->cancelFlag->store(true);
                    NetResult evictedRes;
                    evictedRes.type = it->type;
                    evictedRes.seq = it->seq;
                    evictedRes.generation = it->generation;
                    evictedRes.cancelled = true;
                    m_results.push_back(std::move(evictedRes));
                    m_jobs.erase(it);
                    evicted = true;
                    break;
                }
            }
        }
        if (!evicted) {
            LightLock_Unlock(&m_lock);
            return 0;
        }
    }
    // Rapid skipping: a new StreamTrack cancels the running StreamTrack and
    // any cooperative bulk job blocking the single worker.
    if (job.type == NetJobType::StreamTrack && m_runningCancel) {
        if (m_runningType == NetJobType::StreamTrack ||
            m_runningType == NetJobType::DownloadPlaylist ||
            m_runningType == NetJobType::DownloadTrack ||
            m_runningType == NetJobType::ScanSdLibrary ||
            m_runningType == NetJobType::FetchCacheSize ||
            m_runningType == NetJobType::ClearCache) {
            m_runningCancel->store(true);
        }
    }
    // Deduplicate queued jobs by type + key for every job type. A new
    // StreamTrack supersedes ALL queued streams, not only same-track ones.
    for (auto it = m_jobs.begin(); it != m_jobs.end();) {
        if (sameJobKey(*it, job) ||
            (job.type == NetJobType::StreamTrack && it->type == NetJobType::StreamTrack)) {
            it->cancelFlag->store(true);
            if (it->type == NetJobType::StreamTrack) {
                NetResult dropped;
                dropped.type = it->type;
                dropped.seq = it->seq;
                dropped.cancelled = true;
                dropped.track = it->track;
                dropped.query = it->query;
                dropped.title = it->title;
                m_results.push_back(std::move(dropped));
            }
            it = m_jobs.erase(it);
        } else {
            ++it;
        }
    }
    if (job.type == NetJobType::StreamTrack) {
        // Priority lane: buffering jumps ahead of queued scans/cache work.
        m_jobs.push_front(std::move(job));
    } else {
        m_jobs.push_back(std::move(job));
    }
    LightLock_Unlock(&m_lock);

    LightEvent_Signal(&m_wakeEvent);
    return seq;
}

void NetWorker::cancelLocked(bool emitResults) {
    ++m_generation;
    // Purge completed non-stream results so the next poll cannot apply
    // work that finished before this cancel (sign-out, suspend, HOME).
    m_results.erase(std::remove_if(m_results.begin(), m_results.end(),
                                   [](const NetResult& r) {
                                       return r.type != NetJobType::StreamTrack;
                                   }),
                    m_results.end());
    if (m_runningCancel) m_runningCancel->store(true);
    for (auto& j : m_jobs) {
        if (j.cancelFlag) j.cancelFlag->store(true);
        if (emitResults && j.type == NetJobType::StreamTrack) {
            NetResult dropped;
            dropped.type = j.type;
            dropped.seq = j.seq;
            dropped.cancelled = true;
            dropped.track = j.track;
            dropped.query = j.query;
            dropped.title = j.title;
            m_results.push_back(std::move(dropped));
        }
    }
    m_jobs.clear();
}

void NetWorker::cancelAll() {
    LightLock_Lock(&m_lock);
    cancelLocked(true);
    LightLock_Unlock(&m_lock);
    LightEvent_Signal(&m_wakeEvent);
}

void NetWorker::cancelStreamOnly() {
    LightLock_Lock(&m_lock);
    if (m_runningType == NetJobType::StreamTrack && m_runningCancel) {
        m_runningCancel->store(true);
    }
    for (auto it = m_jobs.begin(); it != m_jobs.end();) {
        if (it->type == NetJobType::StreamTrack) {
            if (it->cancelFlag) it->cancelFlag->store(true);
            NetResult dropped;
            dropped.type = it->type;
            dropped.seq = it->seq;
            dropped.cancelled = true;
            dropped.track = it->track;
            dropped.query = it->query;
            dropped.title = it->title;
            m_results.push_back(std::move(dropped));
            it = m_jobs.erase(it);
        } else {
            ++it;
        }
    }
    LightLock_Unlock(&m_lock);
    LightEvent_Signal(&m_wakeEvent);
}

std::string NetWorker::progressText() const {
    LightLock_Lock(&m_lock);
    std::string copy = m_progressText;
    LightLock_Unlock(&m_lock);
    return copy;
}

std::vector<NetResult> NetWorker::takeResults() {
    std::vector<NetResult> out;
    LightLock_Lock(&m_lock);
    out.swap(m_results);
    uint32_t gen = m_generation;
    out.erase(std::remove_if(out.begin(), out.end(),
                             [gen](const NetResult& r) {
                                 return r.type != NetJobType::StreamTrack && r.generation != gen;
                             }),
              out.end());
    LightLock_Unlock(&m_lock);
    return out;
}

void NetWorker::setProgressText(const std::string& text) {
    LightLock_Lock(&m_lock);
    m_progressText = text;
    LightLock_Unlock(&m_lock);
}

void NetWorker::threadEntry(void* arg) {
    static_cast<NetWorker*>(arg)->workerLoop();
}

void NetWorker::workerLoop() {
    while (!m_stop.load()) {
        NetJob job;
        bool hasJob = false;

        LightLock_Lock(&m_lock);
        if (!m_jobs.empty()) {
            job = std::move(m_jobs.front());
            m_jobs.pop_front();
            hasJob = true;
            if (!job.cancelFlag) job.cancelFlag = std::make_shared<std::atomic<bool>>(false);
            m_runningCancel = job.cancelFlag;
            m_runningType = job.type;
            m_runningJob = job;
            m_hasRunningJob = true;
        }
        LightLock_Unlock(&m_lock);

        if (!hasJob) {
            m_busy.store(false);
            setProgressText("");
            LightEvent_Wait(&m_wakeEvent);
            continue;
        }

        m_busy.store(true);
        executeJob(job);
        LightLock_Lock(&m_lock);
        m_runningCancel.reset();
        m_runningType = NetJobType::None;
        m_runningJob = NetJob();
        m_hasRunningJob = false;
        LightLock_Unlock(&m_lock);
    }
    m_busy.store(false);
    setProgressText("");
}

void NetWorker::executeJob(const NetJob& job) {
    NetResult res;
    res.type = job.type;
    res.seq = job.seq;
    res.generation = job.generation;
    res.query = job.query;
    res.title = job.title;
    res.track = job.track;

    std::atomic<bool>* cancelPtr = job.cancelFlag ? job.cancelFlag.get() : nullptr;

    auto makeProgressCb = [&](const std::string& prefix) {
        return [this, prefix](size_t now, size_t total) {
            char buf[96];
            if (total > 0) {
                int pct = static_cast<int>((static_cast<uint64_t>(now) * 100ULL) / total);
                pct = std::max(0, std::min(100, pct));
                snprintf(buf, sizeof(buf), "%s %d%% (%.1f MB) [B cancel]",
                         prefix.c_str(), pct, static_cast<double>(now) / (1024.0 * 1024.0));
            } else if (now > 0) {
                snprintf(buf, sizeof(buf), "%s %.1f MB [B cancel]",
                         prefix.c_str(), static_cast<double>(now) / (1024.0 * 1024.0));
            } else {
                snprintf(buf, sizeof(buf), "%s... [B cancel]", prefix.c_str());
            }
            setProgressText(buf);
        };
    };

    switch (job.type) {
        case NetJobType::SearchSongs: {
            setProgressText("Searching \"" + job.query + "\"...");
            res.tracks = YtmApi::searchSongs(job.query, &res.error, cancelPtr);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::FetchHomeFeed: {
            setProgressText("Loading Home feed...");
            res.tracks = YtmApi::fetchHomeFeed(&res.error, cancelPtr);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::FetchLibraryPlaylists: {
            setProgressText("Loading playlists...");
            res.playlists = YtmApi::fetchLibraryPlaylists(&res.error, cancelPtr);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::FetchPlaylistTracks: {
            setProgressText("Loading " + job.title + "...");
            res.tracks = YtmApi::fetchPlaylistTracks(job.query, &res.error, cancelPtr);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::StreamTrack: {
            setProgressText("Buffering " + job.track.title + "...");
            res.ok = YtmApi::downloadTrack(res.track, false, cancelPtr, &res.error,
                                           makeProgressCb("Buffering"));
            res.cancelled = cancelPtr && cancelPtr->load();
            break;
        }
        case NetJobType::DownloadTrack: {
            setProgressText("Downloading " + job.track.title + "...");
            res.ok = YtmApi::downloadTrack(res.track, true, cancelPtr, &res.error,
                                           makeProgressCb("DL"));
            res.cancelled = cancelPtr && cancelPtr->load();
            break;
        }
        case NetJobType::DownloadPlaylist: {
            setProgressText("Loading " + job.title + "...");
            auto tracks = YtmApi::fetchPlaylistTracks(job.query, &res.error, cancelPtr);
            res.totalCount = static_cast<int>(tracks.size());
            if (!res.error.empty() || tracks.empty()) {
                res.ok = false;
                break;
            }
            int saved = 0;
            for (size_t i = 0; i < tracks.size(); ++i) {
                if (m_stop.load() || (cancelPtr && cancelPtr->load())) {
                    res.cancelled = true;
                    break;
                }
                std::string pfx = "DL " + std::to_string(i + 1) + "/" + std::to_string(tracks.size());
                setProgressText(pfx + ": " + tracks[i].title);
                std::string dlErr;
                if (YtmApi::downloadTrack(tracks[i], true, cancelPtr, &dlErr, makeProgressCb(pfx))) {
                    ++saved;
                }
            }
            res.savedCount = saved;
            res.ok = (saved > 0) || !res.cancelled;
            break;
        }
        case NetJobType::FetchCover: {
            // Silent background fetch (don't overwrite active toast).
            // Decode here so the main thread only uploads the texture.
            res.coverPath = YtmApi::fetchThumbnailToCache(job.track, cancelPtr);
            res.ok = !res.coverPath.empty() &&
                     CoverArt::decodeJpegFileToRgb(res.coverPath, res.imageRgb, res.imageW, res.imageH);
            break;
        }
        case NetJobType::DecodeCover: {
            bool got = false;
            if (!job.track.localPath.empty() && job.track.format == AudioFormat::Mp3) {
                got = CoverArt::decodeMp3CoverToRgb(job.track.localPath, res.imageRgb, res.imageW, res.imageH);
            }
            if (!got && !job.track.id.empty()) {
                std::string cachedJpg = std::string(SdLibrary::kCacheDir) + "/" +
                                        SdLibrary::sanitizeFilename(job.track.id) + ".jpg";
                got = CoverArt::decodeJpegFileToRgb(cachedJpg, res.imageRgb, res.imageW, res.imageH);
                if (got) res.coverPath = cachedJpg;
            }
            res.ok = got;
            break;
        }
        case NetJobType::FetchLyrics: {
            res.lyrics = YtmApi::fetchSyncedLyrics(job.track, cancelPtr);
            res.ok = !res.lyrics.empty();
            break;
        }
        case NetJobType::ScanSdLibrary: {
            res.tracks = SdLibrary::scanLocalTracks(cancelPtr);
            res.cacheBytes = SdLibrary::getCacheSizeBytes(cancelPtr);
            res.ok = !(cancelPtr && cancelPtr->load());
            break;
        }
        case NetJobType::FetchCacheSize: {
            res.cacheBytes = SdLibrary::getCacheSizeBytes(cancelPtr);
            res.ok = !(cancelPtr && cancelPtr->load());
            break;
        }
        case NetJobType::ClearCache: {
            res.savedCount = SdLibrary::clearCache(cancelPtr);
            res.ok = !(cancelPtr && cancelPtr->load());
            break;
        }
        default:
            break;
    }

    if (cancelPtr && cancelPtr->load()) res.cancelled = true;

    LightLock_Lock(&m_lock);
    // Stale-generation results (cancelled while running) are dropped for
    // non-stream types so late completions cannot overwrite newer lists.
    // StreamTrack always reports so the UI clears its buffering state.
    if (job.generation == m_generation || job.type == NetJobType::StreamTrack) {
        m_results.push_back(std::move(res));
    }
    LightLock_Unlock(&m_lock);
}

} // namespace ytm
