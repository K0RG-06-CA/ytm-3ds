#include "net/worker.hpp"
#include "net/ytm_api.hpp"

#include <algorithm>
#include <cstdio>

namespace ytm {

namespace {
constexpr size_t kWorkerStackSize = 96 * 1024;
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
    m_cancel.store(false);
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
    m_cancel.store(true);
    LightEvent_Signal(&m_wakeEvent);
    if (m_thread) {
        threadJoin(m_thread, U64_MAX);
        threadFree(m_thread);
        m_thread = nullptr;
    }
    LightLock_Lock(&m_lock);
    m_jobs.clear();
    m_results.clear();
    m_progressText.clear();
    LightLock_Unlock(&m_lock);
    m_busy.store(false);
}

uint32_t NetWorker::enqueue(NetJob job) {
    uint32_t seq = m_nextSeq.fetch_add(1);
    job.seq = seq;

    LightLock_Lock(&m_lock);
    // Q8: Deduplicate pending StreamTrack, FetchCover, and FetchLyrics jobs
    if (job.type == NetJobType::StreamTrack ||
        job.type == NetJobType::FetchCover ||
        job.type == NetJobType::FetchLyrics) {
        m_jobs.erase(std::remove_if(m_jobs.begin(), m_jobs.end(),
                                    [&](const NetJob& j) { return j.type == job.type; }),
                     m_jobs.end());
    }
    m_jobs.push_back(std::move(job));
    LightLock_Unlock(&m_lock);

    LightEvent_Signal(&m_wakeEvent);
    return seq;
}

void NetWorker::cancelAll() {
    m_cancel.store(true);
    LightLock_Lock(&m_lock);
    m_jobs.clear();
    LightLock_Unlock(&m_lock);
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
            m_cancel.store(false);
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
    }
    m_busy.store(false);
    setProgressText("");
}

void NetWorker::executeJob(const NetJob& job) {
    NetResult res;
    res.type = job.type;
    res.seq = job.seq;
    res.query = job.query;
    res.title = job.title;
    res.track = job.track;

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
            res.tracks = YtmApi::searchSongs(job.query, &res.error);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::FetchHomeFeed: {
            setProgressText("Loading Home feed...");
            res.tracks = YtmApi::fetchHomeFeed(&res.error);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::FetchLibraryPlaylists: {
            setProgressText("Loading playlists...");
            res.playlists = YtmApi::fetchLibraryPlaylists(&res.error);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::FetchPlaylistTracks: {
            setProgressText("Loading " + job.title + "...");
            res.tracks = YtmApi::fetchPlaylistTracks(job.query, &res.error);
            res.ok = res.error.empty();
            break;
        }
        case NetJobType::StreamTrack: {
            setProgressText("Buffering " + job.track.title + "...");
            res.ok = YtmApi::downloadTrack(res.track, false, &m_cancel, &res.error,
                                           makeProgressCb("Buffering"));
            res.cancelled = m_cancel.load();
            break;
        }
        case NetJobType::DownloadTrack: {
            setProgressText("Downloading " + job.track.title + "...");
            res.ok = YtmApi::downloadTrack(res.track, true, &m_cancel, &res.error,
                                           makeProgressCb("DL"));
            res.cancelled = m_cancel.load();
            break;
        }
        case NetJobType::DownloadPlaylist: {
            setProgressText("Loading " + job.title + "...");
            auto tracks = YtmApi::fetchPlaylistTracks(job.query, &res.error);
            res.totalCount = static_cast<int>(tracks.size());
            if (!res.error.empty() || tracks.empty()) {
                res.ok = false;
                break;
            }
            int saved = 0;
            for (size_t i = 0; i < tracks.size(); ++i) {
                if (m_stop.load() || m_cancel.load()) {
                    res.cancelled = true;
                    break;
                }
                std::string pfx = "DL " + std::to_string(i + 1) + "/" + std::to_string(tracks.size());
                setProgressText(pfx + ": " + tracks[i].title);
                std::string dlErr;
                if (YtmApi::downloadTrack(tracks[i], true, &m_cancel, &dlErr, makeProgressCb(pfx))) {
                    ++saved;
                }
            }
            res.savedCount = saved;
            res.ok = (saved > 0) || !res.cancelled;
            break;
        }
        case NetJobType::FetchCover: {
            // Silent background fetch (don't overwrite active toast)
            res.coverPath = YtmApi::fetchThumbnailToCache(job.track);
            res.ok = !res.coverPath.empty();
            break;
        }
        case NetJobType::FetchLyrics: {
            res.lyrics = YtmApi::fetchSyncedLyrics(job.track);
            res.ok = !res.lyrics.empty();
            break;
        }
        default:
            break;
    }

    LightLock_Lock(&m_lock);
    m_results.push_back(std::move(res));
    LightLock_Unlock(&m_lock);
}

} // namespace ytm
