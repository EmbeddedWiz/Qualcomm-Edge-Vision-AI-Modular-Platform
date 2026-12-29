#pragma once

// Gallery of persistent person identities for OSNet ReID.
//
// ByteTrack's tracking id dies with the track; this registry is the layer
// above it that survives a track loss and can re-attach the same person to
// the same Object ID — but only when the embedding similarity is high
// enough. Three verdicts, and the middle one is a refusal by design:
//   Matched    cosine >= matchThreshold        -> known Object ID;
//   Uncertain  uncertainThreshold..match       -> new ID, but flagged;
//   New        below uncertainThreshold        -> new ID.
//
// An embedding match NEVER proves identity; it is a similarity score. The
// Uncertain band exists so the caller can display "?" instead of claiming
// a match. Qt-free, thread-safe: the FrameBus worker observes, the GUI
// snapshots.

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "evision/inference/OsnetEncoder.h"

namespace evision::inference {

/// Which representation a gallery entry keeps for matching.
///
/// Ema — the production representation: one vector per Object ID, updated
///       by an exponential moving average. Unchanged and still the default;
///       the whole M5 path and its offline S0 parity depend on it.
/// MultiImage — an EXPERIMENTAL alternative: up to `prototypesPerId`
///       immutable L2-normalized embeddings per Object ID (views at
///       different times/angles). A new view is appended, never blended, so
///       no single vector has to represent every appearance of a person.
///       The gallery-scoring contract (match band, TTL, cap, LRU) is shared
///       with EMA; only the per-entry similarity differs.
/// V3 — the identity gallery: images per identity with admission
///       triggers (novelty, pose geometry, illumination), provisional
///       identities that adopt an existing entry instead of minting a new
///       ID, per-frame uniqueness, track hysteresis and orphan absorption.
///       Every identity is bound to one image source (`sourceId`).
enum class GalleryMode : std::uint8_t { Ema = 0, MultiImage = 1, V3 = 2 };

struct ReIdConfig {
    /// Cosine at or above which an observation re-attaches to a known ID.
    float matchThreshold = 0.65f;
    /// Cosine at or above which the best candidate is "similar but not
    /// enough": the observation gets a new ID and the refusal flag.
    float uncertainThreshold = 0.55f;
    /// Entries not re-observed for this long are dropped.
    std::int64_t ttlMs = 60000;
    /// Gallery cap; the least recently seen entry is evicted beyond it.
    int maxObjects = 64;
    /// Weight of the new embedding in the centroid EMA (0..1). Ema only.
    float centroidAlpha = 0.6f;

    // ---- MultiImage mode (EXPERIMENTAL; ignored when mode == Ema) ----
    GalleryMode galleryMode = GalleryMode::Ema;
    /// Immutable prototypes kept per Object ID (bounded per-identity
    /// memory). 8 was the best trade-off in the cyclic-video experiment.
    int prototypesPerId = 8;
    /// Entry similarity = mean of the best `scoreTopK` prototype cosines.
    /// 1 = plain max (the cheaper reference).
    int scoreTopK = 2;
    /// An embedding whose cosine to a stored prototype is >= 1 - noveltyCos
    /// is a duplicate view: it refreshes the prototype timestamp instead of
    /// being admitted. Keeps the gallery diverse at a fixed K.
    float noveltyCos = 0.02f;
    /// Minimum crop quality (0..1) for a NEW prototype. <= 0 disables the
    /// gate. Matching still accepts any quality: a poor crop may re-attach
    /// a known person, it just must not define them.
    float qualityGate = 0.5f;
    /// Score prefilter: when the gallery is larger than this, the expensive
    /// top-K score runs on the N best entries by max-prototype cosine.
    /// 0 disables the prefilter (full scan). 16 recommended at cap 500.
    int scorePrefilter = 16;
    /// Recent-activity window used by the GUI statistics ("hot" entries)
    /// and documented as the active/inactive boundary. Eviction stays pure
    /// LRU (it is already monotonic in lastSeenMs).
    std::int64_t activeWindowMs = 120000;

    /// Lifecycle claims: one Object ID has at most one live Track ID owner.
    /// OFF by default — observe() then behaves exactly as the plain gallery
    /// (any live track may match any gallery entry). Validated by the
    /// offline replay; do not flip the default before acceptance.
    bool lifecycleClaims = false;
    /// REACTIVATED claim is provisional for this long (revalidation window).
    std::int64_t revalDeadlineMs = 2000;

    // ---- V3 identity gallery (ignored when mode != V3) ----
    /// Images kept per identity. A view is admitted only for a reason
    /// (novelty / pose geometry / illumination), never on a timer.
    int viewsPerId = 32;
    /// Two identities merge only when their galleries are mutually this
    /// similar (mean of the top-2 pairwise prototype cosines).
    float v3MergeCos = 0.92f;
    /// An observation scores below this against the nearest stored view of
    /// the matched identity: the view carries new appearance information.
    float v3AdmitNovelty = 0.85f;
    /// Relative aspect-ratio change that admits a view (standing ->
    /// crouching / shoelace / leaning), when the cosine is in the band.
    float v3GeometryDelta = 0.25f;
    /// Relative brightness change that admits a view (shadow / half shade).
    float v3LumaDelta = 0.20f;
    /// Minimum gap between two admissions of one identity.
    std::int64_t v3AdmitCooldownMs = 2000;
    /// Clean observations collected before a new identity is minted. Until
    /// then observe() reports objectId 0 — no ID without evidence.
    int v3ProvisionalObs = 3;
    /// Adoption of an existing identity is allowed before the full evidence
    /// window so short tracks still re-attach. The gate tightens as evidence
    /// shrinks: one clean frame must be a full match, two may use the
    /// two-observation gate, and the grey band requires the whole window
    /// (short tracks otherwise lose their identity, and loose early
    /// adoption merges different people). On the 12-loop MOT20 bench the
    /// 0.76 single-frame gate beat 0.85 on both axes (fewer extra IDs and
    /// fewer unlabelled persons).
    float v3AdoptSingleObsCos = 0.76f;
    /// Cosine for adopting on two clean observations. Below `matchThreshold`
    /// it spends some grey band to keep short tracks labelled: on the
    /// 12-loop bench 0.70 cut unlabelled persons 63 -> 54 for one extra ID,
    /// while 0.66 collapsed (extra IDs 7 -> 24), so stay above that cliff.
    float v3AdoptTwoObsCos = 0.70f;
    /// A provisional identity is confirmed after this much time (or after
    /// `v3ProvisionalObs` observations), so the UI can stop marking it "?".
    std::int64_t v3PromoteAfterMs = 2000;
    /// Orphan-provisional absorption sweep period.
    std::int64_t v3MergeIntervalMs = 5000;
    /// Hard memory budget for embeddings + thumbnails across all sources.
    std::uint64_t v3MemoryBudgetBytes = 96ull * 1024ull * 1024ull;
    /// Gallery statistics flag the budget as tight above this ratio.
    float v3MemoryWarnRatio = 0.8f;
    /// Score multiplier for a dirty crop (edge-clipped / overlapping /
    /// degenerate): it may still re-attach a known person, but a dirty
    /// observation is never learned.
    float v3DirtyMatchWeight = 0.5f;
};

/// Per-observation context for the V3 gallery. Qt-free on purpose: the
/// registry lives below the GUI and must not depend on QImage.
struct ReIdObservation {
    int trackId = 0;
    /// Image source session (core::Frame::sourceId). Identities never
    /// match or learn across sources.
    std::uint64_t sourceId = 0;
    /// Monotonic per-frame token (the caller's frame counter). Used for the
    /// per-frame uniqueness rule and the co-visibility history; 0 disables
    /// both (each call is its own frame).
    std::uint64_t frameToken = 0;
    /// Crop quality 0..1 (confidence x size); gates NEW views.
    float quality = 1.0f;
    /// Box aspect ratio w/h; <= 0 = unknown (geometry trigger disabled).
    float aspect = 0.0f;
    /// Mean crop brightness 0..1; < 0 = unknown (illumination trigger off).
    float luma = -1.0f;
    /// False for edge-clipped, overlapping or degenerate crops: they may
    /// match, they never learn.
    bool clean = true;
};

/// Lifecycle feed for the ownership policy. Mirrors the events
/// `repeat_bench` derives from the tracker snapshot (same diff rules), so
/// production and the offline replay see the identical sequence.
enum class TrackLifecycle {
    New,          // track appeared in the buffer
    Activated,    // Tentative -> Tracked
    Reactivated,  // Lost -> Tracked; the claim becomes provisional
    Lost,         // the claim stays reserved (recovery lifecycle)
    Removed,      // the track is gone; its claims are released
};

/// Ownership counters. All zero while `lifecycleClaims` is off.
struct ReIdOwnershipStats {
    /// Decisions whose best candidate was held by another live track.
    int refusals = 0;
    /// ... of which the blocked similarity was >= matchThreshold.
    int highCosineRefusals = 0;
    /// Claims replaced (normal path when the old owner is dead/expired).
    int takeovers = 0;
    /// Claim taken from another LIVE owner. By construction 0.
    int violations = 0;
    /// Cap could not evict: every gallery entry was claimed.
    int overCapKeeps = 0;
    /// Claims held right now.
    int claims = 0;
};

/// MultiImage gallery counters. The gallery never drops an identity without
/// counting it: every TTL drop, every cap eviction, every cap hit that could
/// not evict (claims), and every mode-change reset is reported here.
/// All zero when the mode is Ema except `modeChanges`/`resets`.
struct ReIdGalleryStats {
    /// Entries dropped by the TTL sweep.
    int evictedTtl = 0;
    /// Entries evicted by the capacity sweep (LRU).
    int evictedCap = 0;
    /// prune() found the gallery over the cap but nothing evictable.
    int overCapKeeps = 0;
    /// New prototypes admitted (including the first one of an entry).
    int admitted = 0;
    /// Near-duplicate views that refreshed a prototype instead of adding.
    int refreshed = 0;
    /// Views meeting the novelty test but failing the quality gate.
    int qualityRejects = 0;
    /// Views that replaced a slot at K (weakest prototype).
    int replaced = 0;
    /// observe() calls scored in MultiImage mode.
    int scored = 0;
    /// Score-prefilter runs (gallery larger than scorePrefilter).
    int prefiltered = 0;
    /// Gallery entries dropped because the mode changed.
    int modeResets = 0;
    /// setConfig() calls that switched galleryMode.
    int modeChanges = 0;

    // ---- V3 identity gallery counters (all zero outside V3) ----
    /// Provisional identities minted (created after evidence).
    int v3ProvisionalCreated = 0;
    /// Provisional identities confirmed.
    int v3Promoted = 0;
    /// Provisional identities absorbed into a confirmed identity, or
    /// erased as stale after their track attached elsewhere.
    int v3Reclaimed = 0;
    /// Provisional+provisional gallery merges.
    int v3Merged = 0;
    /// Views admitted by the novelty / geometry / illumination triggers.
    int v3Admitted = 0;
    /// Near-duplicate views that only refreshed a timestamp.
    int v3Refreshed = 0;
    /// Dirty observations: matched sometimes, never learned.
    int v3Dirty = 0;
    /// Admissions skipped by the per-identity cooldown.
    int v3Cooldown = 0;
    /// Entries evicted to stay inside the memory budget.
    int v3BudgetEvictions = 0;
    /// Identities currently held (all sources).
    int identities = 0;
    /// Embeddings + thumbnails currently held, bytes.
    std::uint64_t bytes = 0;
    /// True when bytes >= configured budget x warn ratio.
    bool budgetWarn = false;
};

enum class ReIdVerdict {
    New,
    Matched,
    Uncertain,
};

struct ReIdResult {
    /// Persistent Object ID (>= 1). Same value across track losses.
    int objectId = 0;
    ReIdVerdict verdict = ReIdVerdict::New;
    /// Best cosine against the gallery before this observation (0 for New).
    float similarity = 0.0f;
    /// Object ID of the best candidate (0 when the gallery was empty).
    int candidateId = 0;
    /// Times the Object ID has been observed, including this one.
    int observations = 1;
    /// V3: the identity is provisional — not yet confirmed; the UI marks it.
    bool provisional = false;
    /// V3: index of the admitted/refreshed view in the identity gallery
    /// (the slot a thumbnail attaches to), -1 when nothing changed.
    int viewIndex = -1;
};

/// One (Object ID, cosine) pair measured against the gallery before a
/// decision. Bench-only trace payload.
struct ReIdCandidate {
    int objectId = 0;
    float similarity = 0.0f;
};

/// Bench-only trace of one observe() decision. The gallery state used for
/// the decision is `candidates` (pruned, sorted by similarity, before any
/// update), so an offline replay can check its own S0 reproduction against
/// production. The callback runs on the observing (worker) thread while
/// the registry mutex is held: it must not call back into the registry.
struct ReIdObservationTrace {
    std::int64_t nowMs = 0;
    int trackId = 0;
    std::vector<ReIdCandidate> candidates;
    ReIdResult result;
};

using ReIdTraceFn = std::function<void(const ReIdObservationTrace&)>;

/// Read-only view of one gallery entry for the GUI table.
struct ReIdObjectInfo {
    int objectId = 0;
    std::int64_t lastSeenMs = 0;
    std::int64_t firstSeenMs = 0;
    int observations = 0;
    int lastTrackId = 0;
    /// Similarity of the observation that created/updated the entry.
    float lastSimilarity = 0.0f;
    /// True when the entry was created inside the Uncertain band.
    bool uncertainOrigin = false;
    /// MultiImage/V3: views currently held (0 in Ema mode).
    int prototypes = 0;
    /// MultiImage: mean admission quality of the prototypes (0 in Ema).
    float meanQuality = 0.0f;
    /// V3: the identity has not been confirmed yet (shown as "?").
    bool provisional = false;
    /// V3: identities absorbed into this one (gallery merges).
    int merges = 0;
    /// V3: the image-source session that owns this identity.
    std::uint64_t sourceId = 0;
    /// V3: bytes held by this identity (embeddings + thumbnails).
    std::uint64_t bytes = 0;
};

class ReIdRegistry {
public:
    ReIdRegistry() = default;
    explicit ReIdRegistry(const ReIdConfig& config) : m_cfg(config) {}

    void setConfig(const ReIdConfig& config);
    [[nodiscard]] ReIdConfig config() const;

    /// Compare `embedding` (L2-normalized) with the gallery at time
    /// `nowMs` (steady clock, ms). Mutates the gallery.
    /// `quality` (0..1) is the crop-quality score used by the MultiImage
    /// admission gate; ignored by Ema and by matching in both modes.
    /// Callers that have no detector context may omit it.
    ReIdResult observe(const std::array<float, kOsnetEmbeddingSize>& embedding,
                       std::int64_t nowMs, int trackId = 0,
                       float quality = 1.0f);

    /// V3-aware entry point. Same gallery as above, plus the per-observation
    /// context V3 needs: the image source (partition), the frame token
    /// (per-frame uniqueness), the crop geometry/illumination and the
    /// cleanliness flag (learning gate). In V3 mode `objectId == 0` means
    /// "no evidence yet": the track's observations are still being
    /// accumulated and no identity may be shown. Other modes ignore the
    /// context and behave exactly like observe().
    ReIdResult observe(const std::array<float, kOsnetEmbeddingSize>& embedding,
                       const ReIdObservation& observation,
                       std::int64_t nowMs);

    /// V3 periodic maintenance: TTL, provisional promotion, orphan
    /// absorption, duplicate merge and the memory-budget sweep. Cheap when
    /// called from the GUI timer; other modes just prune.
    void tick(std::int64_t nowMs);

    /// Bytes currently held by the gallery (embeddings + thumbnails).
    [[nodiscard]] std::uint64_t galleryBytes() const;

    /// Attach an encoded thumbnail to an admitted view (V3). The registry
    /// stores and accounts the bytes; encoding stays on the caller side.
    /// No-op for an unknown identity or view index.
    void setViewThumbnail(int objectId, int viewIndex,
                          std::vector<std::uint8_t> jpeg);

    /// V3 defaults for the owner's objective (zero new IDs on replay,
    /// maximum classified figures): 2 h TTL, 512 identities, 0.76/0.66
    /// match bands. Other fields keep this struct's defaults.
    [[nodiscard]] static ReIdConfig v3Defaults();

    /// Drop entries older than the TTL and enforce the cap.
    void prune(std::int64_t nowMs);

    /// Gallery snapshot ordered by Object ID.
    [[nodiscard]] std::vector<ReIdObjectInfo> snapshot(std::int64_t nowMs) const;

    /// True when `objectId` is still alive at `nowMs`.
    [[nodiscard]] bool contains(int objectId, std::int64_t nowMs) const;

    [[nodiscard]] std::size_t size() const;
    void clear();
    /// Drop ownership state only (claims, track life states and
    /// counters). The gallery survives — used when the tracker resets and
    /// its ids are re-issued from 1, so old claims cannot leak onto new
    /// tracks. Equivalent to REMOVED for every known track.
    void resetOwnership();

    /// Bench instrumentation: install an optional decision trace. Empty
    /// by default; production never sets it, so behaviour is unchanged.
    void setTraceHook(ReIdTraceFn fn);

    /// Lifecycle feed. Ignored unless `lifecycleClaims` is on.
    /// Same-thread order as the replay: for a frame, call this after the
    /// tracker update and before that frame's observe() calls.
    void onTrackLifecycle(int trackId, TrackLifecycle event,
                          std::int64_t nowMs);

    /// Ownership counters snapshot.
    [[nodiscard]] ReIdOwnershipStats ownershipStats() const;

    /// MultiImage gallery counters snapshot.
    [[nodiscard]] ReIdGalleryStats galleryStats() const;

    /// True when `trackId` may attach to `objectId`: no claim, own claim,
    /// or the claim's owner is no longer live. Always true with the
    /// feature off — callers may use it unconditionally (memo painting).
    [[nodiscard]] bool ownsObject(int objectId, int trackId,
                                  std::int64_t nowMs) const;

private:
    /// One immutable gallery view. L2-normalized, never blended into an
    /// average: a prototype is exactly the embedding it was admitted from.
    struct Prototype {
        std::array<float, kOsnetEmbeddingSize> v{};
        /// Crop quality at admission (see ReIdConfig::qualityGate).
        float quality = 0.0f;
        /// Last time this view was observed (duplicate refresh or slot).
        std::int64_t lastMs = 0;
        /// V3: crop geometry at admission (w/h); <= 0 unknown.
        float aspect = 0.0f;
        /// V3: mean crop luma at admission; < 0 unknown.
        float luma = -1.0f;
        /// V3: encoded thumbnail (JPEG, ~64x128); empty until the caller
        /// attaches one. Counted by the memory budget.
        std::vector<std::uint8_t> thumb;
    };

    struct Entry {
        int objectId = 0;
        std::array<float, kOsnetEmbeddingSize> centroid{};  // Ema prefilter in V3
        std::vector<Prototype> prototypes;                  // MultiImage/V3 views
        std::int64_t firstSeenMs = 0;
        std::int64_t lastSeenMs = 0;
        int observations = 0;
        int lastTrackId = 0;
        float lastSimilarity = 0.0f;
        bool uncertainOrigin = false;
        /// V3: identity partition — one image source owns the gallery.
        std::uint64_t sourceId = 0;
        /// V3: not yet confirmed; hidden from the person count until
        /// promoted (or absorbed).
        bool provisional = false;
        /// V3: identities absorbed into this one.
        int merges = 0;
        /// V3: last view admission (anti-flood cooldown).
        std::int64_t lastAdmitMs = 0;
        /// V3: set when the bound track rebinds away — the merge sweep then
        /// re-checks this identity as a duplicate suspect.
        bool rebindSuspect = false;
    };

    enum class ClaimStatus : std::uint8_t {
        Active,       // live owner
        Recovery,     // owner is Lost; still reserved
        Provisional,  // owner reactivated; reserved until deadlineMs
    };
    struct Claim {
        int trackId = 0;
        ClaimStatus status = ClaimStatus::Active;
        std::int64_t deadlineMs = 0;
        std::int64_t sinceMs = 0;
        std::int64_t lastSeenMs = 0;
    };

    Entry* bestMatch(const std::array<float, kOsnetEmbeddingSize>& embedding,
                     float* similarity);
    void pruneLocked(std::int64_t nowMs);

    // ---- MultiImage helpers (all under m_mutex) ----
    /// Best prototype cosine of one entry (prefilter score).
    float maxProtoScoreLocked(const Entry& e,
                              const std::array<float, kOsnetEmbeddingSize>& emb) const;
    /// Entry score: mean of the top `scoreTopK` prototype cosines.
    float entryScoreLocked(const Entry& e,
                           const std::array<float, kOsnetEmbeddingSize>& emb) const;
    /// Full-scan or prefiltered best entry. Increments the score counters.
    Entry* bestMatchMultiLocked(const std::array<float, kOsnetEmbeddingSize>& emb,
                                float* similarity);
    /// Admission policy: refresh a near-duplicate view, gate by quality,
    /// append under K, replace the weakest prototype at K. Immutable: an
    /// admission never blends an existing prototype.
    void admitLocked(Entry& e, const std::array<float, kOsnetEmbeddingSize>& emb,
                     std::int64_t nowMs, float quality);
    /// observe() body for GalleryMode::MultiImage.
    ReIdResult observeMultiLocked(
        const std::array<float, kOsnetEmbeddingSize>& embedding,
        std::int64_t nowMs, int trackId, float quality);
    /// Replay claim_live(): reservation counts until REMOVED, a provisional
    /// deadline passes, or (unknown owner state) the TTL backstop expires.
    [[nodiscard]] bool claimLiveLocked(int objectId,
                                       std::int64_t nowMs) const;
    void takeClaimLocked(int objectId, int trackId, std::int64_t nowMs);

    // ---- V3 identity gallery helpers (all under m_mutex) ----
    struct V3Scored {
        Entry* entry = nullptr;
        float score = 0.0f;
    };
    [[nodiscard]] Entry* entryByIdLocked(int objectId);
    /// Rebuild the entry centroid as the normalized mean of its views
    /// (V3 prefilter score); O(views x 512), admission-time only.
    static void v3RecomputeCentroidLocked(Entry& e);
    /// Source-filtered candidates sorted by score. Dirty observations scale
    /// every score by v3DirtyMatchWeight (they may match, never learn).
    std::vector<V3Scored> v3ScoreLocked(
        const std::array<float, kOsnetEmbeddingSize>& emb,
        std::uint64_t sourceId, bool dirty);
    /// Mean of the top-2 prototype cosines of `a`'s views against `b`'s.
    [[nodiscard]] float top2ScoreLocked(const Entry& a,
                                        const Entry& b) const;
    /// observe() body for GalleryMode::V3.
    ReIdResult observeV3Locked(
        const std::array<float, kOsnetEmbeddingSize>& embedding,
        const ReIdObservation& obs, std::int64_t nowMs);
    /// Bind a track to an identity (2 agreeing observations required for a
    /// fresh binding; see the hysteresis rules in the spec).
    void v3BindLocked(int trackId, Entry& e, float score,
                      std::uint64_t sourceId, std::int64_t nowMs);
    /// Admission policy for a matched identity: novelty / geometry /
    /// illumination triggers, clean + quality gate, cooldown, 32-view cap.
    /// Returns the admitted/refreshed view index, -1 when nothing changed.
    int v3LearnLocked(Entry& e,
                      const std::array<float, kOsnetEmbeddingSize>& emb,
                      const ReIdObservation& obs, std::int64_t nowMs);
    /// Mint a provisional identity from a median embedding.
    Entry& v3CreateEntryLocked(
        const std::array<float, kOsnetEmbeddingSize>& median,
        const ReIdObservation& obs, float similarity, std::int64_t nowMs);
    /// Periodic body: TTL, promotion, orphan absorption, merge, budget.
    void v3TickLocked(std::int64_t nowMs);
    /// Pairwise duplicate sweep (provisional suspects, never co-visible).
    void v3MergeSweepLocked(std::int64_t nowMs);
    /// Union of views (cap respected) and counters; `dst` survives.
    void v3AbsorbLocked(Entry& dst, const Entry& src);
    void v3EraseEntryLocked(int objectId);
    void v3EnforceBudgetLocked(std::int64_t nowMs);
    [[nodiscard]] std::uint64_t v3BytesLocked() const;
    /// Record this frame's assignment and the resulting co-visibility pairs
    /// (those identities can never be merged into one another).
    void v3RecordAssignmentLocked(int objectId, int trackId);
    [[nodiscard]] static std::uint64_t pairKey(int a, int b);

    struct V3Pending {
        std::uint64_t sourceId = 0;
        std::vector<std::array<float, kOsnetEmbeddingSize>> embs;
        float aspect = 0.0f;
        float luma = -1.0f;
        std::int64_t firstMs = 0;
        std::int64_t lastMs = 0;
    };
    struct V3Binding {
        int identityId = 0;
        float score = 0.0f;
        int agreeStreak = 0;      // consecutive observations agreeing
        int lastCandidate = 0;    // previous best candidate id
        int challengeStreak = 0;  // consecutive challenges to identityId
        std::uint64_t sourceId = 0;
        std::int64_t lastMs = 0;
    };

    mutable std::mutex m_mutex;
    ReIdConfig m_cfg;
    std::vector<Entry> m_entries;
    int m_nextId = 1;
    ReIdTraceFn m_trace;   // null in production; bench-only

    // Ownership state (consulted only when lifecycleClaims is on).
    std::map<int, int> m_lifeState;      // trackId -> 0 Tentative, 1 Tracked, 2 Lost
    std::map<int, Claim> m_claims;       // objectId -> live owner
    ReIdOwnershipStats m_ownStats;

    // MultiImage counters (cumulative; never reset silently).
    ReIdGalleryStats m_gallery;

    // V3 state (consulted only in GalleryMode::V3).
    std::map<int, V3Pending> m_v3Pending;   // trackId -> evidence buffer
    std::map<int, V3Binding> m_v3Binding;   // trackId -> identity
    std::uint64_t m_v3FrameToken = 0;
    std::map<int, int> m_v3FrameAssign;     // identityId -> trackId, this frame
    std::set<std::uint64_t> m_v3CoVisible;  // identity pairs seen together
    std::int64_t m_v3LastMergeMs = 0;
};

} // namespace evision::inference
