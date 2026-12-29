#include "evision/inference/ReIdRegistry.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace evision::inference {
namespace {

// Both vectors are L2-normalized, so the dot product is the cosine.
float cosine(const std::array<float, kOsnetEmbeddingSize>& a,
             const std::array<float, kOsnetEmbeddingSize>& b)
{
    float sum = 0.0f;
    for (std::size_t i = 0; i < a.size(); ++i)
        sum += a[i] * b[i];
    return sum;
}

void normalize(std::array<float, kOsnetEmbeddingSize>* v)
{
    double norm = 0.0;
    for (float x : *v)
        norm += double(x) * x;
    norm = std::sqrt(norm);
    if (norm < 1e-9)
        return;
    const float inv = float(1.0 / norm);
    for (float& x : *v)
        x *= inv;
}

// V3 evidence consolidation: component-wise median of up to three clean
// observations (two -> mean). A median is robust against one bad crop among
// the three, which is exactly what the provisional buffer is for.
std::array<float, kOsnetEmbeddingSize> evidenceMedian(
    const std::vector<std::array<float, kOsnetEmbeddingSize>>& embs)
{
    std::array<float, kOsnetEmbeddingSize> out{};
    if (embs.empty())
        return out;
    if (embs.size() == 1) {
        out = embs.front();
        return out;
    }
    if (embs.size() == 2) {
        for (std::size_t i = 0; i < out.size(); ++i)
            out[i] = 0.5f * (embs[0][i] + embs[1][i]);
        return out;
    }
    for (std::size_t i = 0; i < out.size(); ++i) {
        const float a = embs[0][i];
        const float b = embs[1][i];
        const float c = embs[2][i];
        out[i] = std::max(std::min(a, b), std::min(std::max(a, b), c));
    }
    return out;
}

} // namespace

void ReIdRegistry::setConfig(const ReIdConfig& config)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (config.galleryMode != m_cfg.galleryMode) {
        // Entries hold the representation of exactly one mode (centroid or
        // prototypes). Carrying them over would compare the new mode
        // against a stale form, so the gallery is dropped — visibly and
        // counted, never silently. Claims refer to those object IDs too.
        ++m_gallery.modeChanges;
        m_gallery.modeResets += int(m_entries.size());
        m_entries.clear();
        m_claims.clear();
        m_lifeState.clear();
        m_v3Pending.clear();
        m_v3Binding.clear();
        m_v3FrameAssign.clear();
        m_v3CoVisible.clear();
        m_v3FrameToken = 0;
        m_v3LastMergeMs = 0;
    }
    m_cfg = config;
    if (!m_cfg.lifecycleClaims) {
        // Feature off: ownership state is not consulted; drop it so a
        // later re-enable cannot revive stale claims.
        m_claims.clear();
        m_lifeState.clear();
    }
}

ReIdConfig ReIdRegistry::config() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_cfg;
}

ReIdConfig ReIdRegistry::v3Defaults()
{
    ReIdConfig c;
    c.galleryMode = GalleryMode::V3;
    // Owner's objective: zero new IDs on replay, maximum classified
    // figures. The bands are wider than EMA on purpose — an uncertain
    // resemblance now adopts an existing identity instead of minting one.
    c.matchThreshold = 0.76f;
    c.uncertainThreshold = 0.66f;
    c.ttlMs = 7200000;      // 2 h, stated in the UI
    c.maxObjects = 512;
    return c;
}

ReIdRegistry::Entry* ReIdRegistry::bestMatch(
    const std::array<float, kOsnetEmbeddingSize>& embedding, float* similarity)
{
    Entry* best = nullptr;
    float bestSim = -1.0f;
    for (Entry& e : m_entries) {
        const float sim = cosine(e.centroid, embedding);
        if (sim > bestSim) {
            bestSim = sim;
            best = &e;
        }
    }
    if (similarity)
        *similarity = best ? bestSim : 0.0f;
    return best;
}

float ReIdRegistry::maxProtoScoreLocked(
    const Entry& e, const std::array<float, kOsnetEmbeddingSize>& emb) const
{
    float best = -1.0f;
    for (const Prototype& p : e.prototypes)
        best = std::max(best, cosine(p.v, emb));
    return best;
}

float ReIdRegistry::entryScoreLocked(
    const Entry& e, const std::array<float, kOsnetEmbeddingSize>& emb) const
{
    const int n = int(e.prototypes.size());
    if (n == 0)
        return -1.0f;
    const int k = std::clamp(m_cfg.scoreTopK, 1, n);
    if (k <= 1)
        return maxProtoScoreLocked(e, emb);
    // Mirrors the reference bench: ascending sort, mean of the k largest
    // accumulated in single precision so both sides agree bit-for-bit as
    // closely as float allows.
    std::array<float, 32> stackBuf{};
    std::vector<float> heapBuf;
    float* sims = stackBuf.data();
    if (n > int(stackBuf.size())) {
        heapBuf.resize(std::size_t(n));
        sims = heapBuf.data();
    }
    for (int i = 0; i < n; ++i)
        sims[i] = cosine(e.prototypes[std::size_t(i)].v, emb);
    std::sort(sims, sims + n);
    float sum = 0.0f;
    for (int i = n - k; i < n; ++i)
        sum += sims[i];
    return sum / float(k);
}

ReIdRegistry::Entry* ReIdRegistry::bestMatchMultiLocked(
    const std::array<float, kOsnetEmbeddingSize>& emb, float* similarity)
{
    ++m_gallery.scored;
    Entry* best = nullptr;
    float bestSim = -1.0f;
    const int n = int(m_entries.size());
    const int pre = m_cfg.scorePrefilter;
    if (n > 0 && pre > 0 && n > pre) {
        // Cheap pass: max prototype cosine per entry, then full top-K
        // rescoring of the N best. Approximate by design; the caller that
        // needs exact parity runs with scorePrefilter = 0.
        ++m_gallery.prefiltered;
        std::vector<std::pair<float, int>> order;
        order.reserve(std::size_t(n));
        for (int i = 0; i < n; ++i)
            order.emplace_back(
                maxProtoScoreLocked(m_entries[std::size_t(i)], emb), i);
        std::partial_sort(
            order.begin(), order.begin() + pre, order.end(),
            [](const std::pair<float, int>& a, const std::pair<float, int>& b) {
                if (a.first != b.first)
                    return a.first > b.first;
                return a.second < b.second;
            });
        for (int i = 0; i < pre; ++i) {
            Entry& e = m_entries[std::size_t(order[std::size_t(i)].second)];
            const float s = entryScoreLocked(e, emb);
            if (s > bestSim) {
                bestSim = s;
                best = &e;
            }
        }
    } else if (n > 0) {
        for (int i = 0; i < n; ++i) {
            Entry& e = m_entries[std::size_t(i)];
            const float s = entryScoreLocked(e, emb);
            if (s > bestSim) {
                bestSim = s;
                best = &e;
            }
        }
    }
    if (similarity)
        *similarity = best ? bestSim : 0.0f;
    return best;
}

void ReIdRegistry::admitLocked(
    Entry& e, const std::array<float, kOsnetEmbeddingSize>& emb,
    std::int64_t nowMs, float quality)
{
    if (e.prototypes.empty()) {
        e.prototypes.push_back(Prototype{emb, quality, nowMs});
        ++m_gallery.admitted;
        return;
    }
    // Nearest stored view: a near-identical embedding carries no new
    // appearance information, so it only refreshes that view's timestamp.
    int nearest = 0;
    float near = -1.0f;
    for (int i = 0; i < int(e.prototypes.size()); ++i) {
        const float s = cosine(e.prototypes[std::size_t(i)].v, emb);
        if (s > near) {
            near = s;
            nearest = i;
        }
    }
    if (near >= 1.0f - m_cfg.noveltyCos) {
        e.prototypes[std::size_t(nearest)].lastMs = nowMs;
        ++m_gallery.refreshed;
        return;
    }
    // Admission gate: a poor crop may re-attach a known person (matching
    // ignores quality), but it must not become part of who they are.
    if (m_cfg.qualityGate > 0.0f && quality < m_cfg.qualityGate) {
        ++m_gallery.qualityRejects;
        return;
    }
    const int k = std::max(1, m_cfg.prototypesPerId);
    if (int(e.prototypes.size()) < k) {
        e.prototypes.push_back(Prototype{emb, quality, nowMs});
        ++m_gallery.admitted;
        return;
    }
    // Bounded per-identity memory: replace the weakest prototype — lowest
    // admission quality first, oldest as the tie-break. With the quality
    // gate disabled the policy degenerates to oldest-first.
    int victim = 0;
    for (int i = 1; i < int(e.prototypes.size()); ++i) {
        const Prototype& c = e.prototypes[std::size_t(i)];
        const Prototype& v = e.prototypes[std::size_t(victim)];
        const bool weaker = m_cfg.qualityGate > 0.0f
                                ? (c.quality < v.quality
                                   || (c.quality == v.quality
                                       && c.lastMs < v.lastMs))
                                : (c.lastMs < v.lastMs);
        if (weaker)
            victim = i;
    }
    e.prototypes[std::size_t(victim)] = Prototype{emb, quality, nowMs};
    ++m_gallery.replaced;
}

ReIdResult ReIdRegistry::observeMultiLocked(
    const std::array<float, kOsnetEmbeddingSize>& embedding,
    std::int64_t nowMs, int trackId, float quality)
{
    // The TTL sweep already ran in observe().
    std::vector<ReIdCandidate> traceCandidates;
    std::vector<std::pair<Entry*, float>> scored;
    const bool claims = m_cfg.lifecycleClaims;

    // Claims need the full sorted list; the bench trace wants the same
    // scores. Production (claims off, trace null) takes the fast path.
    if (claims || m_trace) {
        scored.reserve(m_entries.size());
        for (Entry& e : m_entries)
            scored.emplace_back(&e, entryScoreLocked(e, embedding));
        ++m_gallery.scored;
        if (m_trace) {
            traceCandidates.reserve(scored.size());
            for (const auto& s : scored)
                traceCandidates.push_back({s.first->objectId, s.second});
            std::sort(traceCandidates.begin(), traceCandidates.end(),
                      [](const ReIdCandidate& a, const ReIdCandidate& b) {
                          return a.similarity > b.similarity;
                      });
        }
    }
    auto emitTrace = [&](const ReIdResult& r) {
        if (!m_trace)
            return;
        ReIdObservationTrace t;
        t.nowMs = nowMs;
        t.trackId = trackId;
        t.candidates = std::move(traceCandidates);
        t.result = r;
        m_trace(t);
    };

    Entry* best = nullptr;
    float bestSim = -1.0f;
    int fullBestId = 0;
    float fullBestSim = 0.0f;
    bool hasFull = false;

    if (!claims && !m_trace) {
        best = bestMatchMultiLocked(embedding, &bestSim);
    } else if (!claims) {
        for (const auto& s : scored) {
            if (s.second > bestSim) {
                bestSim = s.second;
                best = s.first;
            }
        }
        if (best == nullptr)
            bestSim = 0.0f;
    } else {
        std::stable_sort(scored.begin(), scored.end(),
                         [](const std::pair<Entry*, float>& a,
                            const std::pair<Entry*, float>& b) {
                             return a.second > b.second;
                         });
        if (!scored.empty()) {
            hasFull = true;
            fullBestId = scored.front().first->objectId;
            fullBestSim = scored.front().second;
            const auto ci = m_claims.find(fullBestId);
            if (ci != m_claims.end() && ci->second.trackId != trackId
                && claimLiveLocked(fullBestId, nowMs)) {
                ++m_ownStats.refusals;
                if (fullBestSim >= m_cfg.matchThreshold)
                    ++m_ownStats.highCosineRefusals;
            }
            for (const auto& c : scored) {
                const auto ci = m_claims.find(c.first->objectId);
                if (ci != m_claims.end() && ci->second.trackId != trackId
                    && claimLiveLocked(c.first->objectId, nowMs))
                    continue;
                best = c.first;
                bestSim = c.second;
                break;
            }
            if (best == nullptr)
                bestSim = 0.0f;
        }
    }
    const bool hasCandidate = best != nullptr;

    if (hasCandidate && bestSim >= m_cfg.matchThreshold) {
        // Known person: admit this view (or refresh a duplicate). The
        // prototypes themselves are never blended.
        admitLocked(*best, embedding, nowMs, quality);
        best->lastSeenMs = nowMs;
        best->observations += 1;
        best->lastTrackId = trackId;
        best->lastSimilarity = bestSim;
        if (claims)
            takeClaimLocked(best->objectId, trackId, nowMs);
        ReIdResult result;
        result.objectId = best->objectId;
        result.verdict = ReIdVerdict::Matched;
        result.similarity = bestSim;
        result.candidateId = claims ? fullBestId : best->objectId;
        result.observations = best->observations;
        emitTrace(result);
        return result;
    }

    // New Object ID: creation always seeds the first prototype (the crop
    // that minted the identity), exactly like the reference bench.
    const int candidateId = claims ? fullBestId
                                   : (hasCandidate ? best->objectId : 0);
    const float newSim = claims
                             ? (hasFull ? fullBestSim : 0.0f)
                             : (hasCandidate ? bestSim : 0.0f);
    const bool newHasCand = claims ? hasFull : hasCandidate;
    Entry entry;
    entry.objectId = m_nextId++;
    entry.firstSeenMs = nowMs;
    entry.lastSeenMs = nowMs;
    entry.observations = 1;
    entry.lastTrackId = trackId;
    entry.lastSimilarity = newSim;
    entry.uncertainOrigin =
        newHasCand && newSim >= m_cfg.uncertainThreshold;
    entry.prototypes.push_back(Prototype{embedding, quality, nowMs});
    ++m_gallery.admitted;
    m_entries.push_back(std::move(entry));
    pruneLocked(nowMs);
    if (claims)
        takeClaimLocked(m_entries.back().objectId, trackId, nowMs);

    ReIdResult result;
    result.objectId = m_entries.back().objectId;
    result.verdict = m_entries.back().uncertainOrigin ? ReIdVerdict::Uncertain
                                                      : ReIdVerdict::New;
    result.similarity = m_entries.back().lastSimilarity;
    result.candidateId = candidateId;
    result.observations = 1;
    emitTrace(result);
    return result;
}

void ReIdRegistry::pruneLocked(std::int64_t nowMs)
{
    const auto ttl = m_cfg.ttlMs;
    const std::size_t beforeTtl = m_entries.size();
    m_entries.erase(
        std::remove_if(m_entries.begin(), m_entries.end(),
                       [nowMs, ttl](const Entry& e) {
                           return nowMs - e.lastSeenMs > ttl;
                       }),
        m_entries.end());
    m_gallery.evictedTtl += int(beforeTtl - m_entries.size());
    // Cap: the least recently seen entries go first. An entry
    // whose claim is live is never evicted by the cap; if every entry is
    // claimed the gallery stays above maxObjects (replay S2 semantics).
    while (int(m_entries.size()) > std::max(1, m_cfg.maxObjects)) {
        auto oldest = m_entries.end();
        for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
            if (m_cfg.lifecycleClaims
                && claimLiveLocked(it->objectId, nowMs))
                continue;
            if (oldest == m_entries.end()
                || it->lastSeenMs < oldest->lastSeenMs)
                oldest = it;
        }
        if (oldest == m_entries.end()) {
            ++m_ownStats.overCapKeeps;
            ++m_gallery.overCapKeeps;
            break;
        }
        m_entries.erase(oldest);
        ++m_gallery.evictedCap;
    }
}

bool ReIdRegistry::claimLiveLocked(int objectId,
                                   std::int64_t nowMs) const
{
    const auto it = m_claims.find(objectId);
    if (it == m_claims.end())
        return false;
    const Claim& c = it->second;
    const auto st = m_lifeState.find(c.trackId);
    if (st != m_lifeState.end() && st->second == 3)
        return false;   // owner REMOVED (claims are deleted there as well)
    if (c.status == ClaimStatus::Provisional && nowMs > c.deadlineMs)
        return false;
    if (st == m_lifeState.end())
        return nowMs - c.lastSeenMs <= m_cfg.ttlMs;   // TTL backstop
    return true;
}

void ReIdRegistry::takeClaimLocked(int objectId, int trackId,
                                   std::int64_t nowMs)
{
    const auto it = m_claims.find(objectId);
    if (it != m_claims.end() && it->second.trackId != trackId) {
        // Replacing a stale/expired claim is the normal path; taking an
        // object from another LIVE owner would be an exclusivity breach.
        if (claimLiveLocked(objectId, nowMs))
            ++m_ownStats.violations;
        ++m_ownStats.takeovers;
    }
    Claim c;
    c.trackId = trackId;
    c.status = ClaimStatus::Active;
    c.deadlineMs = 0;
    c.sinceMs = nowMs;
    c.lastSeenMs = nowMs;
    m_claims[objectId] = c;
}

// ------------------------------------------------------------------ //
// V3 identity gallery
// ------------------------------------------------------------------ //

ReIdRegistry::Entry* ReIdRegistry::entryByIdLocked(int objectId)
{
    for (Entry& e : m_entries)
        if (e.objectId == objectId)
            return &e;
    return nullptr;
}

void ReIdRegistry::v3RecomputeCentroidLocked(Entry& e)
{
    if (e.prototypes.empty())
        return;
    std::array<float, kOsnetEmbeddingSize> sum{};
    for (const Prototype& p : e.prototypes)
        for (std::size_t i = 0; i < sum.size(); ++i)
            sum[i] += p.v[i];
    normalize(&sum);
    e.centroid = sum;
}

std::uint64_t ReIdRegistry::pairKey(int a, int b)
{
    if (a == b)
        return 0;
    const std::uint32_t lo = std::uint32_t(std::min(a, b));
    const std::uint32_t hi = std::uint32_t(std::max(a, b));
    return (std::uint64_t(hi) << 32) | std::uint64_t(lo);
}

std::vector<ReIdRegistry::V3Scored> ReIdRegistry::v3ScoreLocked(
    const std::array<float, kOsnetEmbeddingSize>& emb,
    std::uint64_t sourceId, bool dirty)
{
    std::vector<V3Scored> out;
    out.reserve(m_entries.size());
    for (Entry& e : m_entries) {
        if (e.sourceId != sourceId)
            continue;   // source partition: galleries never cross
        out.push_back({&e, cosine(e.centroid, emb)});
    }
    ++m_gallery.scored;
    const int pre = m_cfg.scorePrefilter;
    if (pre > 0 && int(out.size()) > pre) {
        ++m_gallery.prefiltered;
        std::partial_sort(
            out.begin(), out.begin() + pre, out.end(),
            [](const V3Scored& a, const V3Scored& b) {
                if (a.score != b.score)
                    return a.score > b.score;
                return a.entry->objectId < b.entry->objectId;
            });
        out.resize(std::size_t(pre));
    }
    for (V3Scored& s : out) {
        s.score = entryScoreLocked(*s.entry, emb);
        if (dirty)
            s.score *= m_cfg.v3DirtyMatchWeight;
    }
    std::sort(out.begin(), out.end(),
              [](const V3Scored& a, const V3Scored& b) {
                  if (a.score != b.score)
                      return a.score > b.score;
                  return a.entry->objectId < b.entry->objectId;
              });
    return out;
}

float ReIdRegistry::top2ScoreLocked(const Entry& a, const Entry& b) const
{
    if (a.prototypes.empty() || b.prototypes.empty())
        return -1.0f;
    float best1 = -1.0f;
    float best2 = -1.0f;
    for (const Prototype& pa : a.prototypes) {
        float best = -1.0f;
        for (const Prototype& pb : b.prototypes)
            best = std::max(best, cosine(pa.v, pb.v));
        if (best > best1) {
            best2 = best1;
            best1 = best;
        } else if (best > best2) {
            best2 = best;
        }
    }
    if (a.prototypes.size() < 2)
        return best1;
    return 0.5f * (best1 + best2);
}

void ReIdRegistry::v3BindLocked(int trackId, Entry& e, float score,
                                std::uint64_t sourceId, std::int64_t nowMs)
{
    if (trackId <= 0)
        return;
    V3Binding& b = m_v3Binding[trackId];
    b.identityId = e.objectId;
    b.score = score;
    b.agreeStreak = 1;
    b.lastCandidate = e.objectId;
    b.challengeStreak = 0;
    b.sourceId = sourceId;
    b.lastMs = nowMs;
}

int ReIdRegistry::v3LearnLocked(
    Entry& e, const std::array<float, kOsnetEmbeddingSize>& emb,
    const ReIdObservation& obs, std::int64_t nowMs)
{
    if (!obs.clean) {
        // Overlapped / edge-clipped / degenerate: may re-attach (handled by
        // the caller), never learned.
        ++m_gallery.v3Dirty;
        return -1;
    }
    if (m_cfg.qualityGate > 0.0f && obs.quality < m_cfg.qualityGate) {
        ++m_gallery.qualityRejects;
        return -1;
    }
    if (e.prototypes.empty()) {
        Prototype p;
        p.v = emb;
        p.quality = obs.quality;
        p.lastMs = nowMs;
        p.aspect = std::max(0.0f, obs.aspect);
        p.luma = obs.luma;
        e.prototypes.push_back(std::move(p));
        e.lastAdmitMs = nowMs;
        v3RecomputeCentroidLocked(e);
        ++m_gallery.v3Admitted;
        return 0;
    }
    int nearest = 0;
    float near = -2.0f;
    for (int i = 0; i < int(e.prototypes.size()); ++i) {
        const float s = cosine(e.prototypes[std::size_t(i)].v, emb);
        if (s > near) {
            near = s;
            nearest = i;
        }
    }
    const Prototype& nv = e.prototypes[std::size_t(nearest)];
    const bool novelty = near < m_cfg.v3AdmitNovelty;
    const bool inBand = near >= m_cfg.uncertainThreshold
                        && near < m_cfg.v3AdmitNovelty;
    const bool geometry = inBand && obs.aspect > 0.0f && nv.aspect > 0.0f
                          && std::fabs(obs.aspect - nv.aspect)
                                     / std::max(nv.aspect, 1e-3f)
                                 >= m_cfg.v3GeometryDelta;
    const bool illumination = inBand && obs.luma >= 0.0f && nv.luma >= 0.0f
                              && std::fabs(obs.luma - nv.luma)
                                     >= m_cfg.v3LumaDelta;
    if (!novelty && !geometry && !illumination) {
        // Duplicate-looking view: refresh the nearest view, add nothing.
        e.prototypes[std::size_t(nearest)].lastMs = nowMs;
        ++m_gallery.v3Refreshed;
        return nearest;
    }
    if (nowMs - e.lastAdmitMs < m_cfg.v3AdmitCooldownMs) {
        // Anti-flood: at most one admission per identity per cooldown.
        ++m_gallery.v3Cooldown;
        e.prototypes[std::size_t(nearest)].lastMs = nowMs;
        ++m_gallery.v3Refreshed;
        return nearest;
    }
    Prototype p;
    p.v = emb;
    p.quality = obs.quality;
    p.lastMs = nowMs;
    p.aspect = std::max(0.0f, obs.aspect);
    p.luma = obs.luma;
    const int cap = std::max(1, m_cfg.viewsPerId);
    int slot = -1;
    if (int(e.prototypes.size()) < cap) {
        e.prototypes.push_back(std::move(p));
        slot = int(e.prototypes.size()) - 1;
    } else {
        // Full: evict the lowest-value view — quality x recency x rarity.
        int victim = 0;
        float worst = std::numeric_limits<float>::max();
        for (int i = 0; i < int(e.prototypes.size()); ++i) {
            float meanCos = 0.0f;
            int count = 0;
            for (int j = 0; j < int(e.prototypes.size()); ++j) {
                if (i == j)
                    continue;
                meanCos += cosine(e.prototypes[std::size_t(i)].v,
                                  e.prototypes[std::size_t(j)].v);
                ++count;
            }
            if (count > 0)
                meanCos /= float(count);
            const float recency =
                m_cfg.ttlMs > 0
                    ? 1.0f
                          - std::clamp(float(nowMs
                                             - e.prototypes[std::size_t(i)].lastMs)
                                           / float(m_cfg.ttlMs),
                                       0.0f, 1.0f)
                    : 1.0f;
            const float value = e.prototypes[std::size_t(i)].quality
                                * (0.6f + 0.4f * recency)
                                * (0.5f + 0.5f * (1.0f - meanCos));
            if (value < worst) {
                worst = value;
                victim = i;
            }
        }
        e.prototypes[std::size_t(victim)] = std::move(p);
        slot = victim;
        ++m_gallery.replaced;
    }
    e.lastAdmitMs = nowMs;
    v3RecomputeCentroidLocked(e);
    ++m_gallery.v3Admitted;
    return slot;
}

ReIdRegistry::Entry& ReIdRegistry::v3CreateEntryLocked(
    const std::array<float, kOsnetEmbeddingSize>& median,
    const ReIdObservation& obs, float similarity, std::int64_t nowMs)
{
    Entry e;
    e.objectId = m_nextId++;
    e.centroid = median;
    Prototype p;
    p.v = median;
    p.quality = obs.quality;
    p.lastMs = nowMs;
    p.aspect = std::max(0.0f, obs.aspect);
    p.luma = obs.luma;
    e.prototypes.push_back(std::move(p));
    e.firstSeenMs = nowMs;
    e.lastSeenMs = nowMs;
    e.observations = 1;
    e.lastTrackId = obs.trackId;
    e.lastSimilarity = similarity;
    e.uncertainOrigin = similarity >= m_cfg.uncertainThreshold;
    e.sourceId = obs.sourceId;
    e.provisional = true;   // no person count until promoted
    e.lastAdmitMs = nowMs;
    ++m_gallery.v3ProvisionalCreated;
    m_entries.push_back(std::move(e));
    pruneLocked(nowMs);
    return m_entries.back();
}

void ReIdRegistry::v3RecordAssignmentLocked(int objectId, int trackId)
{
    const auto it = m_v3FrameAssign.find(objectId);
    if (it != m_v3FrameAssign.end() && it->second != trackId)
        return;
    m_v3FrameAssign[objectId] = trackId;
    for (const auto& kv : m_v3FrameAssign) {
        if (kv.first == objectId)
            continue;
        m_v3CoVisible.insert(pairKey(kv.first, objectId));
    }
}

std::uint64_t ReIdRegistry::v3BytesLocked() const
{
    std::uint64_t bytes = 0;
    for (const Entry& e : m_entries)
        for (const Prototype& p : e.prototypes)
            bytes += sizeof(Prototype) + p.thumb.size();
    return bytes;
}

void ReIdRegistry::v3EraseEntryLocked(int objectId)
{
    const auto it = std::find_if(m_entries.begin(), m_entries.end(),
                                 [objectId](const Entry& e) {
                                     return e.objectId == objectId;
                                 });
    if (it == m_entries.end())
        return;
    m_entries.erase(it);
    for (auto b = m_v3Binding.begin(); b != m_v3Binding.end();) {
        if (b->second.identityId == objectId)
            b = m_v3Binding.erase(b);
        else
            ++b;
    }
}

void ReIdRegistry::v3AbsorbLocked(Entry& dst, const Entry& src)
{
    const int cap = std::max(1, m_cfg.viewsPerId);
    for (const Prototype& p : src.prototypes) {
        if (int(dst.prototypes.size()) >= cap)
            break;
        float near = -2.0f;
        for (const Prototype& d : dst.prototypes)
            near = std::max(near, cosine(d.v, p.v));
        if (near >= m_cfg.v3AdmitNovelty)
            continue;   // duplicate view: carries nothing new
        dst.prototypes.push_back(p);
    }
    dst.merges += 1 + src.merges;
    dst.observations += src.observations;
    dst.firstSeenMs = std::min(dst.firstSeenMs, src.firstSeenMs);
    dst.lastSeenMs = std::max(dst.lastSeenMs, src.lastSeenMs);
    dst.lastAdmitMs = std::max(dst.lastAdmitMs, src.lastAdmitMs);
    if (!src.provisional)
        dst.provisional = false;
    v3RecomputeCentroidLocked(dst);
}

void ReIdRegistry::v3EnforceBudgetLocked(std::int64_t nowMs)
{
    const std::uint64_t budget = m_cfg.v3MemoryBudgetBytes;
    if (budget == 0)
        return;
    while (v3BytesLocked() > budget && !m_entries.empty()) {
        // Victim priority: unbound provisional, bound provisional, then
        // confirmed; oldest lastSeen wins inside a class.
        Entry* victim = nullptr;
        int victimClass = 99;
        for (Entry& e : m_entries) {
            bool bound = false;
            for (const auto& kv : m_v3Binding) {
                if (kv.second.identityId == e.objectId) {
                    bound = true;
                    break;
                }
            }
            const int cls = e.provisional ? (bound ? 1 : 0) : 2;
            if (victim == nullptr || cls < victimClass
                || (cls == victimClass && e.lastSeenMs < victim->lastSeenMs)) {
                victim = &e;
                victimClass = cls;
            }
        }
        if (victim == nullptr)
            break;
        const int id = victim->objectId;
        v3EraseEntryLocked(id);
        ++m_gallery.v3BudgetEvictions;
    }
    (void)nowMs;
}

void ReIdRegistry::v3MergeSweepLocked(std::int64_t nowMs)
{
    if (m_cfg.v3MergeIntervalMs <= 0)
        return;
    if (m_v3LastMergeMs == 0) {
        m_v3LastMergeMs = nowMs;
        return;
    }
    if (nowMs - m_v3LastMergeMs < m_cfg.v3MergeIntervalMs)
        return;
    m_v3LastMergeMs = nowMs;

    std::vector<int> suspects;
    for (const Entry& e : m_entries)
        if (e.provisional || e.rebindSuspect)
            suspects.push_back(e.objectId);

    for (int sid : suspects) {
        Entry* s = entryByIdLocked(sid);
        if (s == nullptr)
            continue;
        const int sId = s->objectId;
        const std::uint64_t src = s->sourceId;
        Entry* partner = nullptr;
        float partnerScore = -1.0f;
        for (Entry& t : m_entries) {
            if (&t == s || t.sourceId != src)
                continue;
            // Two people seen together are distinct by definition.
            if (m_v3CoVisible.count(pairKey(sId, t.objectId)))
                continue;
            if (!s->provisional && !s->rebindSuspect && !t.provisional)
                continue;   // confirmed pairs are never merged blind
            // Cheap centroid prefilter, then the mutual top-2 measure.
            if (cosine(s->centroid, t.centroid)
                < m_cfg.v3MergeCos - 0.10f)
                continue;
            const float score = std::min(top2ScoreLocked(*s, t),
                                         top2ScoreLocked(t, *s));
            if (score > partnerScore) {
                partnerScore = score;
                partner = &t;
            }
        }
        if (partner == nullptr || partnerScore < m_cfg.v3MergeCos) {
            s->rebindSuspect = false;
            continue;
        }
        const bool sOlder = s->firstSeenMs <= partner->firstSeenMs;
        const int olderId = sOlder ? sId : partner->objectId;
        const int youngerId = sOlder ? partner->objectId : sId;
        Entry* older = entryByIdLocked(olderId);
        Entry* younger = entryByIdLocked(youngerId);
        if (older == nullptr || younger == nullptr)
            continue;
        v3AbsorbLocked(*older, *younger);
        older->rebindSuspect = false;
        for (auto& kv : m_v3Binding)
            if (kv.second.identityId == youngerId)
                kv.second.identityId = olderId;
        v3EraseEntryLocked(youngerId);
        ++m_gallery.v3Merged;
    }
}

void ReIdRegistry::v3TickLocked(std::int64_t nowMs)
{
    pruneLocked(nowMs);

    // 1. Promotion: a provisional that survived the window (or gathered
    // enough observations) becomes a person.
    for (Entry& e : m_entries) {
        if (!e.provisional)
            continue;
        if (nowMs - e.firstSeenMs >= m_cfg.v3PromoteAfterMs
            || e.observations >= m_cfg.v3ProvisionalObs) {
            e.provisional = false;
            ++m_gallery.v3Promoted;
        }
    }

    // 2. Drop per-track state of dead tracks and evidence that never
    // completed.
    const std::int64_t bindStale =
        std::max<std::int64_t>(10000, 3 * m_cfg.v3PromoteAfterMs);
    for (auto it = m_v3Binding.begin(); it != m_v3Binding.end();) {
        if (nowMs - it->second.lastMs > bindStale)
            it = m_v3Binding.erase(it);
        else
            ++it;
    }
    for (auto it = m_v3Pending.begin(); it != m_v3Pending.end();) {
        if (nowMs - it->second.lastMs > bindStale)
            it = m_v3Pending.erase(it);
        else
            ++it;
    }

    // 3. Orphan reclamation: a provisional whose track now points at a
    // different identity was a shadow of that identity. Absorb it; if the
    // two were ever visible together they are different people, so the
    // shadow is erased instead (never merged into a person it coexisted
    // with).
    {
        std::vector<std::pair<int, int>> absorb;   // (dst, src)
        std::vector<int> erase;
        for (const Entry& p : m_entries) {
            if (!p.provisional)
                continue;
            const auto bi = m_v3Binding.find(p.lastTrackId);
            if (bi == m_v3Binding.end()) {
                if (nowMs - p.lastSeenMs > bindStale)
                    erase.push_back(p.objectId);
                continue;
            }
            if (bi->second.sourceId != p.sourceId)
                continue;
            const int dstId = bi->second.identityId;
            if (dstId == p.objectId)
                continue;
            if (m_v3CoVisible.count(pairKey(p.objectId, dstId)))
                erase.push_back(p.objectId);
            else
                absorb.emplace_back(dstId, p.objectId);
        }
        for (const auto& ab : absorb) {
            Entry* dst = entryByIdLocked(ab.first);
            Entry* src = entryByIdLocked(ab.second);
            if (dst == nullptr || src == nullptr)
                continue;
            const int srcId = src->objectId;
            v3AbsorbLocked(*dst, *src);
            for (auto& kv : m_v3Binding)
                if (kv.second.identityId == srcId)
                    kv.second.identityId = dst->objectId;
            v3EraseEntryLocked(srcId);
            ++m_gallery.v3Reclaimed;
        }
        for (int id : erase) {
            if (entryByIdLocked(id) == nullptr)
                continue;
            v3EraseEntryLocked(id);
            ++m_gallery.v3Reclaimed;
        }
    }

    // 4. Background duplicate sweep (adoption already prevents most).
    v3MergeSweepLocked(nowMs);

    // 5. Memory budget.
    v3EnforceBudgetLocked(nowMs);
}

void ReIdRegistry::onTrackLifecycle(int trackId, TrackLifecycle event,
                                    std::int64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.lifecycleClaims || trackId <= 0)
        return;
    switch (event) {
    case TrackLifecycle::New:
        // The exact tracker state is irrelevant for liveness (only the
        // Lost/REMOVED distinction is); 0 = Tentative, like the replay.
        m_lifeState[trackId] = 0;
        break;
    case TrackLifecycle::Activated:
        m_lifeState[trackId] = 1;
        break;
    case TrackLifecycle::Reactivated:
        m_lifeState[trackId] = 1;
        for (auto& kv : m_claims) {
            if (kv.second.trackId == trackId
                && (kv.second.status == ClaimStatus::Active
                    || kv.second.status == ClaimStatus::Recovery)) {
                kv.second.status = ClaimStatus::Provisional;
                kv.second.deadlineMs = nowMs + m_cfg.revalDeadlineMs;
            }
        }
        break;
    case TrackLifecycle::Lost:
        m_lifeState[trackId] = 2;
        for (auto& kv : m_claims) {
            if (kv.second.trackId == trackId
                && kv.second.status == ClaimStatus::Active)
                kv.second.status = ClaimStatus::Recovery;
        }
        break;
    case TrackLifecycle::Removed:
        m_lifeState.erase(trackId);
        for (auto it = m_claims.begin(); it != m_claims.end();) {
            if (it->second.trackId == trackId)
                it = m_claims.erase(it);
            else
                ++it;
        }
        break;
    }
}

ReIdResult ReIdRegistry::observe(
    const std::array<float, kOsnetEmbeddingSize>& embedding,
    std::int64_t nowMs, int trackId, float quality)
{
    ReIdObservation observation;
    observation.trackId = trackId;
    observation.quality = quality;
    return observe(embedding, observation, nowMs);
}

ReIdResult ReIdRegistry::observe(
    const std::array<float, kOsnetEmbeddingSize>& embedding,
    const ReIdObservation& observation, std::int64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    pruneLocked(nowMs);
    if (m_cfg.galleryMode == GalleryMode::V3)
        return observeV3Locked(embedding, observation, nowMs);

    // Ema and MultiImage ignore the V3-only context fields.
    const int trackId = observation.trackId;
    const float quality = observation.quality;
    if (m_cfg.galleryMode == GalleryMode::MultiImage)
        return observeMultiLocked(embedding, nowMs, trackId, quality);

    // Phase 8A: bench-only snapshot of the gallery state this decision is
    // based on. `m_trace` is null in production (no extra work, no change).
    std::vector<ReIdCandidate> traceCandidates;
    if (m_trace) {
        traceCandidates.reserve(m_entries.size());
        for (const Entry& e : m_entries)
            traceCandidates.push_back({e.objectId, cosine(e.centroid, embedding)});
        std::sort(traceCandidates.begin(), traceCandidates.end(),
                  [](const ReIdCandidate& a, const ReIdCandidate& b) {
                      return a.similarity > b.similarity;
                  });
    }
    auto emitTrace = [&](const ReIdResult& r) {
        if (!m_trace)
            return;
        ReIdObservationTrace t;
        t.nowMs = nowMs;
        t.trackId = trackId;
        t.candidates = std::move(traceCandidates);
        t.result = r;
        m_trace(t);
    };

    const bool claims = m_cfg.lifecycleClaims;

    // Decision candidate. With claims off this is plain bestMatch() — the
    // M5 path is untouched. With claims on the same scan is sorted exactly
    // like the offline replay (stable, cosine descending): the absolute
    // best feeds the refusal counter, the decision uses the best entry no
    // other live track owns.
    Entry* best = nullptr;
    float bestSim = -1.0f;
    int fullBestId = 0;
    float fullBestSim = 0.0f;
    bool hasFull = false;

    if (!claims) {
        best = bestMatch(embedding, &bestSim);
        hasFull = best != nullptr;
        fullBestId = hasFull ? best->objectId : 0;
        fullBestSim = hasFull ? bestSim : 0.0f;
    } else {
        struct Cand {
            Entry* entry;
            float sim;
        };
        std::vector<Cand> cands;
        cands.reserve(m_entries.size());
        for (Entry& e : m_entries)
            cands.push_back({&e, cosine(e.centroid, embedding)});
        std::stable_sort(cands.begin(), cands.end(),
                         [](const Cand& a, const Cand& b) {
                             return a.sim > b.sim;
                         });
        if (!cands.empty()) {
            hasFull = true;
            fullBestId = cands.front().entry->objectId;
            fullBestSim = cands.front().sim;
            const auto ci = m_claims.find(fullBestId);
            if (ci != m_claims.end() && ci->second.trackId != trackId
                && claimLiveLocked(fullBestId, nowMs)) {
                // Best match is held by another live track: a refusal,
                // not evidence of a new object.
                ++m_ownStats.refusals;
                if (fullBestSim >= m_cfg.matchThreshold)
                    ++m_ownStats.highCosineRefusals;
            }
            for (const Cand& c : cands) {
                const auto ci = m_claims.find(c.entry->objectId);
                if (ci != m_claims.end() && ci->second.trackId != trackId
                    && claimLiveLocked(c.entry->objectId, nowMs))
                    continue;   // owned by another live track
                best = c.entry;
                bestSim = c.sim;
                break;
            }
            if (best == nullptr)
                bestSim = 0.0f;
        }
    }
    const bool hasCandidate = best != nullptr;

    if (hasCandidate && bestSim >= m_cfg.matchThreshold) {
        // Known person: EMA-update the centroid so gradual appearance
        // changes (lighting, pose) stay inside the gallery.
        const float alpha = std::clamp(m_cfg.centroidAlpha, 0.0f, 1.0f);
        for (std::size_t i = 0; i < best->centroid.size(); ++i)
            best->centroid[i] = (1.0f - alpha) * best->centroid[i]
                                + alpha * embedding[i];
        normalize(&best->centroid);
        best->lastSeenMs = nowMs;
        best->observations += 1;
        best->lastTrackId = trackId;
        best->lastSimilarity = bestSim;
        if (claims)
            takeClaimLocked(best->objectId, trackId, nowMs);
        ReIdResult result;
        result.objectId = best->objectId;
        result.verdict = ReIdVerdict::Matched;
        result.similarity = bestSim;
        // Replay reports the absolute best as the candidate, even when it
        // was blocked and a lower-scoring entry was the actual match.
        result.candidateId = claims ? fullBestId : best->objectId;
        result.observations = best->observations;
        emitTrace(result);
        return result;
    }

    // New Object ID: either a genuinely new person, or a doubtful
    // resemblance that the registry refuses to confirm.
    // `best` dies on push_back (reallocation) — take the ids first.
    const int candidateId = claims ? fullBestId
                                   : (hasCandidate ? best->objectId : 0);
    const float newSim = claims
                             ? (hasFull ? fullBestSim : 0.0f)
                             : (hasCandidate ? bestSim : 0.0f);
    const bool newHasCand = claims ? hasFull : hasCandidate;
    Entry entry;
    entry.objectId = m_nextId++;
    entry.centroid = embedding;
    entry.firstSeenMs = nowMs;
    entry.lastSeenMs = nowMs;
    entry.observations = 1;
    entry.lastTrackId = trackId;
    entry.lastSimilarity = newSim;
    entry.uncertainOrigin =
        newHasCand && newSim >= m_cfg.uncertainThreshold;
    m_entries.push_back(entry);
    // Re-apply the cap now, not on the next observe: a burst of new
    // identities must not leave the gallery above maxObjects even for
    // one frame. The entry just pushed is the newest, so it survives.
    pruneLocked(nowMs);
    if (claims)
        takeClaimLocked(entry.objectId, trackId, nowMs);

    ReIdResult result;
    result.objectId = entry.objectId;
    result.verdict = entry.uncertainOrigin ? ReIdVerdict::Uncertain
                                           : ReIdVerdict::New;
    result.similarity = entry.lastSimilarity;
    result.candidateId = candidateId;
    result.observations = 1;
    emitTrace(result);
    return result;
}

ReIdResult ReIdRegistry::observeV3Locked(
    const std::array<float, kOsnetEmbeddingSize>& embedding,
    const ReIdObservation& obs, std::int64_t nowMs)
{
    ReIdResult result;
    result.observations = 1;

    // Per-frame scope: one identity per track and at most one track per
    // identity inside a frame. frameToken 0 = every call is its own frame.
    if (obs.frameToken == 0 || obs.frameToken != m_v3FrameToken) {
        m_v3FrameToken = obs.frameToken;
        m_v3FrameAssign.clear();
    }

    std::vector<ReIdCandidate> traceCandidates;
    const std::vector<V3Scored> scored =
        v3ScoreLocked(embedding, obs.sourceId, !obs.clean);
    if (m_trace) {
        traceCandidates.reserve(scored.size());
        for (const V3Scored& s : scored)
            traceCandidates.push_back({s.entry->objectId, s.score});
    }
    auto emitTrace = [&](const ReIdResult& r) {
        if (!m_trace)
            return;
        ReIdObservationTrace t;
        t.nowMs = nowMs;
        t.trackId = obs.trackId;
        t.candidates = std::move(traceCandidates);
        t.result = r;
        m_trace(t);
    };
    auto assignedToOther = [&](int id) {
        const auto it = m_v3FrameAssign.find(id);
        return it != m_v3FrameAssign.end() && it->second != obs.trackId;
    };

    const std::int64_t bindStale =
        std::max<std::int64_t>(10000, 3 * m_cfg.v3PromoteAfterMs);

    // ---- Bound track: sticky identity with hysteresis on rebinding ----
    if (obs.trackId > 0) {
        auto bi = m_v3Binding.find(obs.trackId);
        if (bi != m_v3Binding.end()) {
            Entry* bound = entryByIdLocked(bi->second.identityId);
            if (bound == nullptr || bound->sourceId != obs.sourceId
                || nowMs - bi->second.lastMs > bindStale) {
                m_v3Binding.erase(bi);
                bi = m_v3Binding.end();
            }
        }
        if (bi != m_v3Binding.end()) {
            V3Binding& b = bi->second;
            Entry* e = entryByIdLocked(b.identityId);
            const float boundScore = entryScoreLocked(*e, embedding)
                                     * (obs.clean ? 1.0f
                                                  : m_cfg.v3DirtyMatchWeight);
            // Challenger: best identity this frame that is not the bound one
            // and is not painted on another track.
            const V3Scored* challenger = nullptr;
            for (const V3Scored& s : scored) {
                if (s.entry->objectId == e->objectId)
                    continue;
                if (assignedToOther(s.entry->objectId))
                    continue;
                challenger = &s;
                break;
            }
            bool rebound = false;
            if (challenger != nullptr
                && challenger->score >= boundScore + 0.05f
                && challenger->score >= m_cfg.uncertainThreshold) {
                if (++b.challengeStreak >= 2)
                    rebound = true;
            } else {
                b.challengeStreak = 0;
            }
            if (rebound && challenger != nullptr) {
                // The old identity lost its track to a better-scoring one:
                // it is a duplicate suspect for the background sweep.
                if (e->provisional)
                    e->rebindSuspect = true;
                e = challenger->entry;
                b.identityId = e->objectId;
                b.score = challenger->score;
                b.agreeStreak = 1;
                b.lastCandidate = e->objectId;
                b.challengeStreak = 0;
                b.sourceId = obs.sourceId;
            }
            if (assignedToOther(e->objectId)) {
                // This frame already paints the identity on another track.
                emitTrace(result);
                return result;
            }
            const float score = rebound ? b.score : boundScore;
            e->lastSeenMs = nowMs;
            e->observations += 1;
            e->lastTrackId = obs.trackId;
            e->lastSimilarity = score;
            b.lastMs = nowMs;
            b.score = score;
            result.objectId = e->objectId;
            result.similarity = score;
            result.candidateId = challenger != nullptr
                                     ? challenger->entry->objectId
                                     : e->objectId;
            result.verdict = score >= m_cfg.matchThreshold
                                 ? ReIdVerdict::Matched
                                 : ReIdVerdict::Uncertain;
            result.provisional = e->provisional;
            result.observations = e->observations;
            result.viewIndex = v3LearnLocked(*e, embedding, obs, nowMs);
            v3RecordAssignmentLocked(e->objectId, obs.trackId);
            emitTrace(result);
            return result;
        }
    }

    // ---- Unbound track: try adoption first, then collect evidence ----
    // A track often lives only a few ReID cadence steps (the 12-loop dump
    // averages ~3.4 per loop), so adoption must not wait for the full
    // evidence window: re-seeing a known person from one clean frame at the
    // strict match threshold already reuses the identity. The evidence
    // window gates only MINTING a new identity.
    std::array<float, kOsnetEmbeddingSize> evidence = embedding;
    bool haveEvidence = obs.trackId <= 0;   // direct call (offline replay)
    bool enoughEvidence = true;
    float adoptGate = m_cfg.uncertainThreshold;
    if (obs.trackId > 0) {
        V3Pending& p = m_v3Pending[obs.trackId];
        if (p.sourceId != obs.sourceId || p.firstMs == 0) {
            p = V3Pending{};
            p.sourceId = obs.sourceId;
            p.firstMs = nowMs;
        }
        p.lastMs = nowMs;
        p.aspect = obs.aspect;
        p.luma = obs.luma;
        const int need = std::max(1, m_cfg.v3ProvisionalObs);
        if (obs.clean && obs.quality >= m_cfg.qualityGate
            && int(p.embs.size()) < need)
            p.embs.push_back(embedding);
        if (!p.embs.empty()) {
            evidence = evidenceMedian(p.embs);
            normalize(&evidence);
            haveEvidence = true;
            // Escalating adoption ladder: one frame must be a full match,
            // two may use the two-observation gate, and the grey band
            // requires the whole evidence window.
            if (p.embs.size() == 1)
                adoptGate = std::max(m_cfg.matchThreshold,
                                     m_cfg.v3AdoptSingleObsCos);
            else if (p.embs.size() == 2)
                adoptGate = std::max(m_cfg.uncertainThreshold,
                                     m_cfg.v3AdoptTwoObsCos);
            else
                adoptGate = m_cfg.uncertainThreshold;
        }
        enoughEvidence = int(p.embs.size()) >= need;
    }

    const std::vector<V3Scored> adoption =
        v3ScoreLocked(evidence, obs.sourceId, !obs.clean);
    const V3Scored* pick = nullptr;
    bool blockedAboveUncertain = false;
    for (const V3Scored& s : adoption) {
        if (!assignedToOther(s.entry->objectId)) {
            pick = &s;
            break;
        }
        if (s.score >= m_cfg.uncertainThreshold)
            blockedAboveUncertain = true;
    }
    const float bestScore = adoption.empty() ? 0.0f : adoption.front().score;
    // When the best resemblance is already painted on another track in this
    // frame, a weaker free identity must clear the strict match threshold:
    // filling the slot from the grey band let a duplicate track of one person
    // borrow a second person's ID and alternate O:3/O:4 across loops.
    const bool bestBlocked =
        !adoption.empty() && assignedToOther(adoption.front().entry->objectId);
    const float applyGate = bestBlocked
                                ? std::max(adoptGate, m_cfg.matchThreshold)
                                : adoptGate;

    if (pick != nullptr && haveEvidence && pick->score >= applyGate) {
        // Adoption: the resemblance is strong enough to reuse an identity —
        // exactly the case that used to mint a duplicate in the grey band.
        m_v3Pending.erase(obs.trackId);
        Entry* e = pick->entry;
        e->lastSeenMs = nowMs;
        e->observations += 1;
        e->lastTrackId = obs.trackId;
        e->lastSimilarity = pick->score;
        result.objectId = e->objectId;
        result.verdict = pick->score >= m_cfg.matchThreshold
                             ? ReIdVerdict::Matched
                             : ReIdVerdict::Uncertain;
        result.similarity = pick->score;
        result.candidateId = e->objectId;
        result.provisional = e->provisional;
        result.observations = e->observations;
        result.viewIndex = v3LearnLocked(*e, evidence, obs, nowMs);
        v3BindLocked(obs.trackId, *e, pick->score, obs.sourceId, nowMs);
        v3RecordAssignmentLocked(e->objectId, obs.trackId);
        emitTrace(result);
        return result;
    }
    if (blockedAboveUncertain) {
        // The plausible identity is already painted on another track in this
        // frame — wait for the next frame instead of minting a duplicate.
        result.similarity = bestScore;
        result.candidateId =
            adoption.empty() ? 0 : adoption.front().entry->objectId;
        emitTrace(result);
        return result;
    }
    if (!haveEvidence || !enoughEvidence
        || (!obs.clean && obs.trackId <= 0)) {
        // No ID without evidence: the track is being observed and its
        // pending buffer keeps accumulating, but no identity may be shown.
        result.similarity = bestScore;
        result.candidateId =
            adoption.empty() ? 0 : adoption.front().entry->objectId;
        emitTrace(result);
        return result;
    }
    // Genuinely new person: mint a provisional identity from the evidence.
    m_v3Pending.erase(obs.trackId);
    Entry& e = v3CreateEntryLocked(evidence, obs, bestScore, nowMs);
    result.objectId = e.objectId;
    result.verdict = ReIdVerdict::New;
    result.similarity = bestScore;
    result.candidateId =
        adoption.empty() ? 0 : adoption.front().entry->objectId;
    result.provisional = true;
    result.observations = 1;
    result.viewIndex = 0;
    v3BindLocked(obs.trackId, e, bestScore, obs.sourceId, nowMs);
    v3RecordAssignmentLocked(e.objectId, obs.trackId);
    emitTrace(result);
    return result;
}

void ReIdRegistry::tick(std::int64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_cfg.galleryMode == GalleryMode::V3)
        v3TickLocked(nowMs);
    else
        pruneLocked(nowMs);
}

std::uint64_t ReIdRegistry::galleryBytes() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return v3BytesLocked();
}

void ReIdRegistry::setViewThumbnail(int objectId, int viewIndex,
                                    std::vector<std::uint8_t> jpeg)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    Entry* e = entryByIdLocked(objectId);
    if (e == nullptr || viewIndex < 0
        || viewIndex >= int(e->prototypes.size()))
        return;
    e->prototypes[std::size_t(viewIndex)].thumb = std::move(jpeg);
}

void ReIdRegistry::setTraceHook(ReIdTraceFn fn)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_trace = std::move(fn);
}

void ReIdRegistry::prune(std::int64_t nowMs)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    pruneLocked(nowMs);
}

std::vector<ReIdObjectInfo>
ReIdRegistry::snapshot(std::int64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ReIdObjectInfo> out;
    out.reserve(m_entries.size());
    for (const Entry& e : m_entries) {
        if (nowMs - e.lastSeenMs > m_cfg.ttlMs)
            continue;
        ReIdObjectInfo info;
        info.objectId = e.objectId;
        info.firstSeenMs = e.firstSeenMs;
        info.lastSeenMs = e.lastSeenMs;
        info.observations = e.observations;
        info.lastTrackId = e.lastTrackId;
        info.lastSimilarity = e.lastSimilarity;
        info.uncertainOrigin = e.uncertainOrigin;
        info.prototypes = int(e.prototypes.size());
        if (!e.prototypes.empty()) {
            float q = 0.0f;
            for (const Prototype& p : e.prototypes)
                q += p.quality;
            info.meanQuality = q / float(e.prototypes.size());
        }
        info.provisional = e.provisional;
        info.merges = e.merges;
        info.sourceId = e.sourceId;
        for (const Prototype& p : e.prototypes)
            info.bytes += sizeof(Prototype) + p.thumb.size();
        out.push_back(info);
    }
    std::sort(out.begin(), out.end(),
              [](const ReIdObjectInfo& a, const ReIdObjectInfo& b) {
                  return a.objectId < b.objectId;
              });
    return out;
}

bool ReIdRegistry::contains(int objectId, std::int64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const Entry& e : m_entries) {
        if (e.objectId == objectId)
            return nowMs - e.lastSeenMs <= m_cfg.ttlMs;
    }
    return false;
}

std::size_t ReIdRegistry::size() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_entries.size();
}

void ReIdRegistry::clear()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_entries.clear();
    m_nextId = 1;
    m_claims.clear();
    m_lifeState.clear();
    m_ownStats = {};
    m_v3Pending.clear();
    m_v3Binding.clear();
    m_v3FrameAssign.clear();
    m_v3CoVisible.clear();
    m_v3FrameToken = 0;
    m_v3LastMergeMs = 0;
}

void ReIdRegistry::resetOwnership()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_claims.clear();
    m_lifeState.clear();
    m_ownStats = {};
}

ReIdOwnershipStats ReIdRegistry::ownershipStats() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ReIdOwnershipStats stats = m_ownStats;
    stats.claims = int(m_claims.size());
    return stats;
}

ReIdGalleryStats ReIdRegistry::galleryStats() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ReIdGalleryStats stats = m_gallery;
    // Live gauges are derived from the current gallery, not accumulated:
    // they must be accurate on every poll (UI footer, memory budget).
    stats.identities = int(m_entries.size());
    stats.bytes = v3BytesLocked();
    stats.budgetWarn =
        m_cfg.v3MemoryBudgetBytes > 0
        && double(stats.bytes)
               >= double(m_cfg.v3MemoryBudgetBytes)
                      * double(m_cfg.v3MemoryWarnRatio);
    return stats;
}

bool ReIdRegistry::ownsObject(int objectId, int trackId,
                              std::int64_t nowMs) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.lifecycleClaims)
        return true;
    const auto it = m_claims.find(objectId);
    if (it == m_claims.end())
        return true;
    if (it->second.trackId == trackId)
        return true;
    return !claimLiveLocked(objectId, nowMs);
}

} // namespace evision::inference
