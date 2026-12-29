#include "evision/tracking/ByteTracker.h"

#include "Assignment.h"
#include "KalmanFilterXYAH.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

// Line-by-line port of yolox/tracker/byte_tracker.py (ByteTrack, MIT).
// Stage numbering matches the upstream comments so the two can be diffed:
//   1. high-score association (tracked + lost pool),
//   2. low-score association (extends tracked, rest go LOST),
//   3. unconfirmed (1-frame) tracks against the remaining high dets,
//   4. new tracks above det_thresh,
//   5. lost-buffer expiry, list rebuild, duplicate suppression.

namespace evision::tracking {
namespace {

using detail::KalmanFilterXYAH;
using detail::Mat8;
using detail::Vec4;
using detail::Vec8;

struct Box { double x1 = 0, y1 = 0, x2 = 0, y2 = 0; };

struct STrack {
    Rect init;                 // _tlwh: detection that started the track
    Vec8 mean{};
    Mat8 cov{};
    bool filtered = false;     // Kalman initialised
    float score = 0.0f;
    int classId = -1;
    bool activated = false;    // is_activated (2nd match confirms)
    TrackState state = TrackState::Tentative;   // ByteTrack "New"
    int id = 0;
    int startFrame = 0;
    int frameId = 0;
    int trackletLen = 0;
    std::deque<Point> trail;

    Rect tlwh() const
    {
        if (!filtered)
            return init;
        const Vec4 v = detail::xyahToTlwh(mean);
        return {v[0], v[1], v[2], v[3]};
    }

    Box tlbr() const
    {
        const Rect r = tlwh();
        return {r.x, r.y, r.x + r.w, r.y + r.h};
    }

    void pushTrail(int keep)
    {
        const Rect r = tlwh();
        trail.push_back({float(r.x + r.w / 2.0), float(r.y + r.h / 2.0)});
        while (int(trail.size()) > keep)
            trail.pop_front();
    }

    void predict(const KalmanFilterXYAH& kf)
    {
        // A lost track must not extrapolate height (upstream: state !=
        // Tracked -> mean_state[7] = 0).
        Vec8 m = mean;
        if (state != TrackState::Tracked)
            m[7] = 0.0;
        Vec8 outMean;
        Mat8 outCov;
        kf.predict(m, cov, outMean, outCov);
        mean = outMean;
        cov = outCov;
    }

    void activate(const KalmanFilterXYAH& kf, int fid, int& nextId, int keep)
    {
        id = ++nextId;
        const Vec4 z = detail::tlwhToXyah(init.x, init.y, init.w, init.h);
        kf.initiate(z, mean, cov);
        filtered = true;
        trackletLen = 0;
        state = TrackState::Tracked;
        if (fid == 1)
            activated = true;
        frameId = fid;
        startFrame = fid;
        pushTrail(keep);
    }

    void reActivate(const STrack& det, int fid, const KalmanFilterXYAH& kf,
                    int keep)
    {
        const Vec4 z =
            detail::tlwhToXyah(det.init.x, det.init.y, det.init.w, det.init.h);
        Vec8 outMean;
        Mat8 outCov;
        kf.update(mean, cov, z, outMean, outCov);
        mean = outMean;
        cov = outCov;
        trackletLen = 0;
        state = TrackState::Tracked;
        activated = true;
        frameId = fid;
        score = det.score;
        classId = det.classId;
        pushTrail(keep);
    }

    void update(const STrack& det, int fid, const KalmanFilterXYAH& kf,
                int keep)
    {
        frameId = fid;
        ++trackletLen;
        const Vec4 z =
            detail::tlwhToXyah(det.init.x, det.init.y, det.init.w, det.init.h);
        Vec8 outMean;
        Mat8 outCov;
        kf.update(mean, cov, z, outMean, outCov);
        mean = outMean;
        cov = outCov;
        state = TrackState::Tracked;
        activated = true;
        score = det.score;
        classId = det.classId;
        pushTrail(keep);
    }
};

double boxIou(const Box& a, const Box& b)
{
    const double iw = std::min(a.x2, b.x2) - std::max(a.x1, b.x1);
    const double ih = std::min(a.y2, b.y2) - std::max(a.y1, b.y1);
    if (!(iw > 0.0) || !(ih > 0.0))
        return 0.0;
    const double inter = iw * ih;
    const double uni = (a.x2 - a.x1) * (a.y2 - a.y1)
                       + (b.x2 - b.x1) * (b.y2 - b.y1) - inter;
    return uni > 0.0 ? inter / uni : 0.0;
}

struct MatchResult {
    std::vector<std::pair<int, int>> matches;
    std::vector<int> unmatchedRows;
    std::vector<int> unmatchedCols;
};

// ByteTrack matching: cost = 1 - IoU, optionally fused with the detection
// score (1 - IoU*score, i.e. fuse_score()), then linear_assignment(thresh).
MatchResult associate(const std::vector<STrack*>& tracks,
                      const std::vector<STrack>& dets, double thresh,
                      bool fuseScore)
{
    MatchResult r;
    const int rows = int(tracks.size());
    const int cols = int(dets.size());
    if (rows == 0 || cols == 0) {
        for (int i = 0; i < rows; ++i)
            r.unmatchedRows.push_back(i);
        for (int j = 0; j < cols; ++j)
            r.unmatchedCols.push_back(j);
        return r;
    }
    std::vector<std::vector<double>> cost(
        size_t(rows), std::vector<double>(size_t(cols), 1.0));
    for (int i = 0; i < rows; ++i) {
        const Box tb = tracks[size_t(i)]->tlbr();
        for (int j = 0; j < cols; ++j) {
            const double iou = boxIou(tb, dets[size_t(j)].tlbr());
            cost[size_t(i)][size_t(j)] =
                fuseScore ? 1.0 - iou * double(dets[size_t(j)].score)
                          : 1.0 - iou;
        }
    }
    r.matches = detail::linearAssignment(cost, thresh);
    std::vector<char> rowUsed(size_t(rows), 0);
    std::vector<char> colUsed(size_t(cols), 0);
    for (const auto& m : r.matches) {
        rowUsed[size_t(m.first)] = 1;
        colUsed[size_t(m.second)] = 1;
    }
    for (int i = 0; i < rows; ++i)
        if (!rowUsed[size_t(i)])
            r.unmatchedRows.push_back(i);
    for (int j = 0; j < cols; ++j)
        if (!colUsed[size_t(j)])
            r.unmatchedCols.push_back(j);
    return r;
}

// remove_duplicate_stracks(): near-identical tracked/lost pair, keep the
// older track (larger frame_id - start_frame wins, upstream keeps == a).
void removeDuplicates(std::deque<STrack>& a, std::deque<STrack>& b)
{
    std::set<int> dropA;
    std::set<int> dropB;
    for (size_t i = 0; i < a.size(); ++i)
        for (size_t j = 0; j < b.size(); ++j) {
            if (boxIou(a[i].tlbr(), b[j].tlbr()) <= 0.85)
                continue;   // upstream: pdist = 1 - IoU < 0.15
            const int ta = a[i].frameId - a[i].startFrame;
            const int tb = b[j].frameId - b[j].startFrame;
            if (ta > tb)
                dropB.insert(int(j));
            else
                dropA.insert(int(i));
        }
    if (dropA.empty() && dropB.empty())
        return;
    std::deque<STrack> keptA;
    for (size_t i = 0; i < a.size(); ++i)
        if (!dropA.count(int(i)))
            keptA.push_back(std::move(a[i]));
    std::deque<STrack> keptB;
    for (size_t j = 0; j < b.size(); ++j)
        if (!dropB.count(int(j)))
            keptB.push_back(std::move(b[j]));
    a = std::move(keptA);
    b = std::move(keptB);
}

} // namespace

struct ByteTracker::Impl {
    KalmanFilterXYAH kf;
    std::deque<STrack> tracked;
    std::deque<STrack> lost;
    std::set<int> removedIds;   // retired ids: never re-issued, never revived
    int frameId = 0;
    std::uint64_t lastSeq = 0;
    bool hasUpdate = false;
    int nextId = 0;
    std::uint64_t frameCount = 0;

    void clear()
    {
        tracked.clear();
        lost.clear();
        removedIds.clear();
        frameId = 0;
        lastSeq = 0;
        hasUpdate = false;
        nextId = 0;
        frameCount = 0;
    }
};

ByteTracker::ByteTracker(Config config)
    : d(std::make_unique<Impl>()), m_config(config)
{
}

ByteTracker::~ByteTracker() = default;

void ByteTracker::reset()
{
    d->clear();
}

void ByteTracker::setConfig(const Config& config)
{
    std::lock_guard<std::mutex> lock(m_configMutex);
    m_config = config;
}

Config ByteTracker::config() const
{
    std::lock_guard<std::mutex> lock(m_configMutex);
    return m_config;
}

std::vector<Track> ByteTracker::update(const std::vector<Detection>& input,
                                       std::uint64_t frameSequence,
                                       std::int64_t timestampMs)
{
    Config cfg;
    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        cfg = m_config;
    }
    Impl& s = *d;
    ++s.frameCount;

    // Real timeline: the inference skips frames, so the motion model is
    // stepped once per MISSING source frame (capped — a long pause must not
    // replay thousands of steps).
    int delta = 1;
    if (s.hasUpdate && frameSequence > s.lastSeq)
        delta = int(std::min<std::uint64_t>(frameSequence - s.lastSeq, 120));
    s.lastSeq = frameSequence;
    s.hasUpdate = true;
    s.frameId += std::max(delta, 1);
    const int fid = s.frameId;
    const int keep = std::max(cfg.trailLength, 2);
    const int fps = cfg.fps > 0 ? cfg.fps : 30;
    const int maxTimeLost = int(double(fps) / 30.0 * double(cfg.trackBuffer));
    const float detThresh = cfg.highThreshold + 0.1f;

    // Detections in ByteTrack's shape. Boxes are already source pixels
    // (no letterbox rescale); degenerate boxes are not tracks.
    std::vector<STrack> dets;
    dets.reserve(input.size());
    for (const Detection& in : input) {
        if (!(in.box.w > 1.0) || !(in.box.h > 1.0))
            continue;
        if (!std::isfinite(in.box.x) || !std::isfinite(in.box.y)
            || !std::isfinite(in.score))
            continue;
        STrack t;
        t.init = in.box;
        t.score = in.score;
        t.classId = in.classId;
        dets.push_back(t);
    }

    std::vector<STrack> high;
    std::vector<STrack> low;
    for (const STrack& t : dets) {
        if (t.score > cfg.highThreshold)
            high.push_back(t);
        else if (t.score > cfg.lowThreshold && t.score < cfg.highThreshold)
            low.push_back(t);
    }

    // Upstream splits the lists before association: unconfirmed (1-frame)
    // tracks are NOT part of strack_pool — they are only matched in stage 3.
    // Putting them in the pool made a stage-1 match get re-judged (and
    // marked removed) by stage 3.
    std::vector<STrack*> pool;
    std::vector<STrack*> unconfirmed;
    pool.reserve(s.tracked.size() + s.lost.size());
    for (STrack& t : s.tracked) {
        if (!t.activated)
            unconfirmed.push_back(&t);
        else
            pool.push_back(&t);
    }
    for (STrack& t : s.lost)
        pool.push_back(&t);

    // One predictive step per elapsed source frame.
    for (int step = 0; step < std::max(delta, 1); ++step)
        for (STrack* t : pool)
            t->predict(s.kf);

    std::vector<STrack*> activated;
    std::vector<STrack*> refound;
    std::vector<STrack*> newlyLost;

    // Stage 1: high-score detections, tracked + lost pool.
    const MatchResult first =
        associate(pool, high, cfg.matchThreshold, cfg.fuseScore);
    for (const auto& m : first.matches) {
        STrack* track = pool[size_t(m.first)];
        if (track->state == TrackState::Tracked) {
            track->update(high[size_t(m.second)], fid, s.kf, keep);
            activated.push_back(track);
        } else {
            track->reActivate(high[size_t(m.second)], fid, s.kf, keep);
            refound.push_back(track);
        }
    }

    // Stage 2: low-score detections; unmatched tracked tracks go LOST
    // (threshold 0.5, no score fusion — upstream constants).
    std::vector<STrack*> restTracked;
    for (int i : first.unmatchedRows)
        if (pool[size_t(i)]->state == TrackState::Tracked)
            restTracked.push_back(pool[size_t(i)]);
    const MatchResult second = associate(restTracked, low, 0.5, false);
    for (const auto& m : second.matches) {
        STrack* track = restTracked[size_t(m.first)];
        if (track->state == TrackState::Tracked) {
            track->update(low[size_t(m.second)], fid, s.kf, keep);
            activated.push_back(track);
        } else {
            track->reActivate(low[size_t(m.second)], fid, s.kf, keep);
            refound.push_back(track);
        }
    }
    for (int i : second.unmatchedRows) {
        STrack* track = restTracked[size_t(i)];
        if (track->state != TrackState::Lost) {
            track->state = TrackState::Lost;
            newlyLost.push_back(track);
        }
    }

    // Stage 3: unconfirmed tracks against what stage 1 did not explain
    // (threshold 0.7, score fusion).
    std::vector<STrack> remaining;
    for (int i : first.unmatchedCols)
        remaining.push_back(high[size_t(i)]);
    const MatchResult third =
        associate(unconfirmed, remaining, 0.7, cfg.fuseScore);
    for (const auto& m : third.matches) {
        STrack* track = unconfirmed[size_t(m.first)];
        track->update(remaining[size_t(m.second)], fid, s.kf, keep);
        activated.push_back(track);
    }
    for (int i : third.unmatchedRows) {
        STrack* track = unconfirmed[size_t(i)];
        track->state = TrackState::Removed;
        s.removedIds.insert(track->id);
    }

    // Stage 4: new tracks above det_thresh (= high + 0.1).
    std::deque<STrack> fresh;
    for (int i : third.unmatchedCols) {
        if (remaining[size_t(i)].score < detThresh)
            continue;
        fresh.push_back(remaining[size_t(i)]);
        STrack& track = fresh.back();
        track.activate(s.kf, fid, s.nextId, keep);
        activated.push_back(&track);
    }

    // Stage 5: lost-buffer expiry.
    for (STrack& t : s.lost)
        if (fid - t.frameId > maxTimeLost) {
            t.state = TrackState::Removed;
            s.removedIds.insert(t.id);
        }

    // Rebuild: tracked = still-tracked + activated + re-found, by id.
    std::set<int> seen;
    std::deque<STrack> tracked;
    auto takeTracked = [&](STrack* t) {
        if (t == nullptr || t->state != TrackState::Tracked)
            return;
        if (!seen.insert(t->id).second)
            return;
        tracked.push_back(*t);
    };
    for (STrack& t : s.tracked)
        takeTracked(&t);
    for (STrack* t : activated)
        takeTracked(t);
    for (STrack* t : refound)
        takeTracked(t);

    std::deque<STrack> lost;
    std::set<int> lostSeen;
    auto takeLost = [&](const STrack& t) {
        if (t.state != TrackState::Lost)
            return;
        if (seen.count(t.id) || s.removedIds.count(t.id))
            return;
        if (!lostSeen.insert(t.id).second)
            return;
        lost.push_back(t);
    };
    for (const STrack& t : s.lost)
        takeLost(t);
    for (STrack* t : newlyLost)
        takeLost(*t);

    removeDuplicates(tracked, lost);

    s.tracked = std::move(tracked);
    s.lost = std::move(lost);

    std::vector<Track> out;
    out.reserve(s.tracked.size());
    for (const STrack& t : s.tracked) {
        if (!t.activated && !cfg.reportTentative)
            continue;
        Track o;
        o.trackId = t.id;
        o.box = t.tlwh();
        o.score = t.score;
        o.classId = t.classId;
        o.state = t.activated ? TrackState::Tracked : TrackState::Tentative;
        o.frameSequence = frameSequence;
        o.timestampMs = timestampMs;
        o.trail.assign(t.trail.begin(), t.trail.end());
        out.push_back(std::move(o));
    }
    return out;
}

Stats ByteTracker::stats() const
{
    Stats st;
    st.tracked = int(d->tracked.size());
    st.lost = int(d->lost.size());
    st.removed = int(d->removedIds.size());
    st.nextId = d->nextId;
    st.frames = d->frameCount;
    for (const STrack& t : d->tracked)
        if (!t.activated)
            ++st.tentative;
    return st;
}

std::vector<TrackInfo> ByteTracker::trackInfos() const
{
    // Phase 8A: update() emits only Tracked/Tentative rows; the Lost
    // buffer is invisible outside. This snapshot exposes both so the
    // harness can write exact lifecycle events instead of guessing from
    // object appearances.
    std::vector<TrackInfo> out;
    out.reserve(d->tracked.size() + d->lost.size());
    for (const STrack& t : d->tracked) {
        TrackInfo info;
        info.trackId = t.id;
        info.state = t.activated ? TrackState::Tracked : TrackState::Tentative;
        info.startFrame = t.startFrame;
        info.lastFrameId = t.frameId;
        out.push_back(info);
    }
    for (const STrack& t : d->lost) {
        TrackInfo info;
        info.trackId = t.id;
        info.state = TrackState::Lost;
        info.startFrame = t.startFrame;
        info.lastFrameId = t.frameId;
        out.push_back(info);
    }
    return out;
}

} // namespace evision::tracking
