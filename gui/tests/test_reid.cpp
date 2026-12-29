// ReID gallery semantics + OSNet preprocessing.
//
// The registry and the input preparation are the two pieces that
// can be proven without the NPU: every identity decision (match / refusal /
// TTL / cap / id stability) and the exact pixel mapping the HTP sees.
// The real HTP load is exercised separately when the board stages the
// artifact (EVISION_OSNET_MODEL + EVISION_QNN_ROOT); otherwise it skips.

#include <QTest>

#include "evision/inference/OsnetEncoder.h"
#include "evision/inference/ReIdRegistry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

using evision::inference::GalleryMode;
using evision::inference::ReIdConfig;
using evision::inference::ReIdGalleryStats;
using evision::inference::ReIdObjectInfo;
using evision::inference::ReIdOwnershipStats;
using evision::inference::ReIdRegistry;
using evision::inference::ReIdResult;
using evision::inference::ReIdVerdict;
using evision::inference::TrackLifecycle;
using Embedding = std::array<float, evision::inference::kOsnetEmbeddingSize>;

namespace {

// Unit vector along `axis`, mixed with e0 by cos(angle). Both inputs are
// L2-normalized, so the registry's plain dot product is their cosine.
Embedding unit(float e0, float e1)
{
    Embedding v{};
    v[0] = e0;
    v[1] = e1;
    return v;
}

Embedding axis(int i)
{
    Embedding v{};
    v[std::size_t(i)] = 1.0f;
    return v;
}

const Embedding kBase = unit(1.0f, 0.0f);       // person A, first sight
const Embedding kSameA = unit(0.90f, 0.43589f); // cos 0.90 with A
const Embedding kDoubt = unit(0.60f, 0.80f);    // cos 0.60 with A

// Production defaults + the lifecycle-claims ownership policy, exactly the
// configuration the replay validated.
ReIdConfig claimsConfig()
{
    ReIdConfig cfg;
    cfg.lifecycleClaims = true;
    return cfg;
}

Embedding mix3(float a0, float a1, float a2)
{
    Embedding v{};
    v[0] = a0;
    v[1] = a1;
    v[2] = a2;
    return v;
}

// Unit vector ~sqrt(1-eps^2)*e0 + eps*e_{i+1}: pairwise cosine is exactly
// 1-eps^2, which lets a test grow a K-prototype cluster deterministically.
Embedding clusterView(int i, float eps)
{
    Embedding v{};
    v[0] = std::sqrt(1.0f - eps * eps);
    v[std::size_t(i + 1)] = eps;
    return v;
}

// The experimental Multi-Image configuration from the task brief. Prefilter
// is disabled so the decisions are exactly the reference-bench semantics.
ReIdConfig migConfig()
{
    ReIdConfig cfg;
    cfg.galleryMode = GalleryMode::MultiImage;
    cfg.matchThreshold = 0.76f;
    cfg.uncertainThreshold = 0.66f;
    cfg.prototypesPerId = 8;
    cfg.scoreTopK = 2;
    cfg.noveltyCos = 0.02f;
    cfg.qualityGate = 0.5f;
    cfg.maxObjects = 500;
    cfg.ttlMs = 7200000;
    cfg.scorePrefilter = 0;
    return cfg;
}

} // namespace

class TestReId : public QObject {
    Q_OBJECT
private slots:
    void registryMatchesSamePerson();
    void registryRefusesDoubtfulResemblance();
    void registryExpiresAfterTtl();
    void registryReattachesAfterTrackLoss();
    void registryCapsOldest();
    void registrySnapshotReportsCounts();
    void registryClearResetsIds();
    void emaReferenceSequenceUnchanged();

    // Experimental Multi-Image Gallery (MIG). Same tests run against the
    // exact combined configuration from the task brief; the production EMA
    // path above must stay untouched.
    void migDefaultModeIsEma();
    void migTopTwoScoring();
    void migAdmissionAndDuplicateRefresh();
    void migQualityGate();
    void migReplacesWeakestAtK();
    void migUncertainBand();
    void migSimilarIdentitiesStaySeparate();
    void migMultipleTracksOneObject();
    void migNoUnrelatedSharing();
    void migTtlExpiry();
    void migLruEvictionAtCapacity();
    void migModeSwitchResetsGallery();

    // Lifecycle claims — feature-flag behaviour, exact
    // semantics of the validated offline replay (audit/reid_sim.py).
    void claimsOffKeepsM5Behaviour();
    void claimsRejectForeignLiveOwner();
    void claimsRejectionIsNeverConfirmed();
    void claimsActivatedKeepsReservation();
    void claimsLostReservesDuringRecovery();
    void claimsReactivatedProvisionalExpires();
    void claimsRemovedReleasesObject();
    void claimsSurviveGalleryTtl();
    void claimsBlockLruEviction();
    void claimsResetDropsOwnership();
    void claimsTrackResetInvalidatesStale();

    void prepareInputChannelOrder();
    void prepareInputBilinearCenter();
    void prepareInputStrideAndClamp();
    void prepareInputNeonMatchesScalar();

    void osnetLoadsOnHtp();
};

void TestReId::registryMatchesSamePerson()
{
    ReIdRegistry reg;
    const ReIdResult first = reg.observe(kBase, 0, 7);
    QCOMPARE(first.verdict, ReIdVerdict::New);
    QCOMPARE(first.objectId, 1);
    QCOMPARE(first.observations, 1);

    const ReIdResult again = reg.observe(kSameA, 500, 9);
    QCOMPARE(again.verdict, ReIdVerdict::Matched);
    QCOMPARE(again.objectId, 1); // same person, same persistent id
    QCOMPARE(again.observations, 2);
    QCOMPARE(again.candidateId, 1);
    QVERIFY(again.similarity > 0.8f);
}

void TestReId::registryRefusesDoubtfulResemblance()
{
    ReIdRegistry reg;
    reg.observe(kBase, 0, 1);

    // In the refusal band [uncertain, match): a NEW object, but the origin
    // is flagged so the UI can say "uncertain" instead of claiming a match.
    const ReIdResult doubt = reg.observe(kDoubt, 100, 2);
    QCOMPARE(doubt.verdict, ReIdVerdict::Uncertain);
    QCOMPARE(doubt.objectId, 2);
    QCOMPARE(doubt.candidateId, 1);
    QVERIFY(doubt.similarity >= 0.55f && doubt.similarity < 0.65f);

    // Far below the band: a plain new observation, no candidate claim.
    const ReIdResult other = reg.observe(axis(2), 200, 3);
    QCOMPARE(other.verdict, ReIdVerdict::New);
    QCOMPARE(other.objectId, 3);
    QCOMPARE(other.candidateId, 1); // best match is still A; verdict says no
}

void TestReId::registryExpiresAfterTtl()
{
    ReIdConfig cfg;
    cfg.ttlMs = 1000;
    ReIdRegistry reg;
    reg.setConfig(cfg);

    reg.observe(kBase, 0, 1);
    QVERIFY(reg.contains(1, 1000));
    QVERIFY(!reg.contains(1, 1001));
    QVERIFY(reg.snapshot(1001).empty());

    // After expiry the same person gets a fresh id: identity was not kept.
    const ReIdResult re = reg.observe(kBase, 1001, 2);
    QCOMPARE(re.objectId, 2);
    QCOMPARE(re.verdict, ReIdVerdict::New);
}

void TestReId::registryReattachesAfterTrackLoss()
{
    // The whole point of ReID: ByteTrack loses the track, ReID restores the
    // persistent Object ID from the gallery.
    ReIdRegistry reg;
    const ReIdResult box1 = reg.observe(kBase, 0, 17);
    // Track 17 dies; 3 s later the person is detected again under track 42.
    const ReIdResult box2 = reg.observe(kSameA, 3000, 42);

    QCOMPARE(box1.objectId, box2.objectId);
    QCOMPARE(box2.verdict, ReIdVerdict::Matched);

    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(3000);
    QCOMPARE(int(gallery.size()), 1);
    QCOMPARE(gallery[0].observations, 2);
    QCOMPARE(gallery[0].lastTrackId, 42);
}

void TestReId::registryCapsOldest()
{
    ReIdConfig cfg;
    cfg.maxObjects = 2;
    ReIdRegistry reg;
    reg.setConfig(cfg);

    reg.observe(kBase, 0, 1);
    reg.observe(axis(1), 10, 2);
    reg.observe(axis(2), 20, 3); // third, mutually dissimilar

    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(30);
    QCOMPARE(int(gallery.size()), 2);
    QCOMPARE(gallery[0].objectId, 2); // id 1 (oldest) was evicted
    QCOMPARE(gallery[1].objectId, 3);
}

void TestReId::registrySnapshotReportsCounts()
{
    ReIdRegistry reg;
    const ReIdResult first = reg.observe(kBase, 100, 7);
    QCOMPARE(first.objectId, 1);
    QCOMPARE(first.similarity, 0.0f); // first sight has no candidate

    reg.observe(kSameA, 200, 9);
    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(200);
    QCOMPARE(int(gallery.size()), 1);
    QCOMPARE(gallery[0].objectId, 1);
    QCOMPARE(gallery[0].observations, 2);
    QCOMPARE(gallery[0].lastTrackId, 9);
    QVERIFY(gallery[0].lastSimilarity > 0.8f);
    QCOMPARE(gallery[0].firstSeenMs, 100);
    QCOMPARE(gallery[0].lastSeenMs, 200);
}

void TestReId::registryClearResetsIds()
{
    ReIdRegistry reg;
    reg.observe(kBase, 0, 1);
    reg.observe(axis(1), 10, 2);
    QCOMPARE(int(reg.size()), 2);

    reg.clear();
    QCOMPARE(int(reg.size()), 0);
    const ReIdResult fresh = reg.observe(kBase, 20, 3);
    QCOMPARE(fresh.objectId, 1);
}

// Pinned EMA reference sequence. The full S0 parity gate is the offline
// replay over recorded dumps (zero mismatches); this unit test catches any
// drift of the EMA path (centroid update, thresholds, counters) in ctest.
void TestReId::emaReferenceSequenceUnchanged()
{
    ReIdRegistry reg;   // production defaults: EMA, alpha 0.6, 0.65/0.55
    const ReIdResult a = reg.observe(kBase, 0, 7);
    QCOMPARE(a.verdict, ReIdVerdict::New);
    QCOMPARE(a.objectId, 1);
    QCOMPARE(a.similarity, 0.0f);
    QCOMPARE(a.candidateId, 0);

    const ReIdResult b = reg.observe(kSameA, 500, 9);
    QCOMPARE(b.verdict, ReIdVerdict::Matched);
    QCOMPARE(b.objectId, 1);
    QCOMPARE(b.candidateId, 1);
    QCOMPARE(b.observations, 2);
    QVERIFY(std::abs(b.similarity - 0.9f) < 1e-4f);

    // Centroid after the EMA update: normalized(0.4*e0 + 0.6*kSameA), i.e.
    // cos(centroid, e1) ~= 0.268 — far below the uncertain band.
    const ReIdResult c = reg.observe(axis(1), 1000, 11);
    QCOMPARE(c.objectId, 2);
    QCOMPARE(c.verdict, ReIdVerdict::New);
    QCOMPARE(c.candidateId, 1);
    QVERIFY(c.similarity > 0.2f && c.similarity < 0.35f);

    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(1000);
    QCOMPARE(int(gallery.size()), 2);
    QCOMPARE(gallery[0].objectId, 1);
    QCOMPARE(gallery[0].observations, 2);
    QCOMPARE(gallery[1].objectId, 2);
    QCOMPARE(gallery[1].observations, 1);
    QCOMPARE(gallery[0].prototypes, 0);   // EMA keeps a centroid only
}

// ------------------------------------------------------------------ //
// Experimental Multi-Image Gallery (MIG).
// Defaults must remain EMA; every MIG decision happens inside the registry.
// ------------------------------------------------------------------ //

void TestReId::migDefaultModeIsEma()
{
    const ReIdConfig def;
    QVERIFY(def.galleryMode == GalleryMode::Ema);
    QCOMPARE(def.prototypesPerId, 8);
    QCOMPARE(def.scoreTopK, 2);

    ReIdRegistry reg;   // default-constructed = production EMA
    reg.observe(kBase, 0, 7);
    const ReIdResult r = reg.observe(kSameA, 500, 9);
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    QCOMPARE(r.objectId, 1);
    QVERIFY(r.similarity > 0.8f);
    QCOMPARE(reg.snapshot(500)[0].prototypes, 0);
    QCOMPARE(reg.galleryStats().modeChanges, 0);
    QCOMPARE(reg.galleryStats().scored, 0);
}

void TestReId::migTopTwoScoring()
{
    ReIdRegistry reg(migConfig());
    const Embedding a = axis(0);
    // cos(a,b) = 0.9, cos(a,c) = 0.9, cos(b,c) = 0.8.
    const Embedding b = mix3(0.9f, 0.43589f, 0.0f);
    const Embedding c = mix3(0.9f, -0.02294f, 0.43529f);

    QCOMPARE(reg.observe(a, 0, 1).objectId, 1);
    ReIdResult r = reg.observe(b, 1000, 1);   // one prototype: plain max
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    QCOMPARE(r.objectId, 1);
    QVERIFY(std::abs(r.similarity - 0.9f) < 0.01f);

    r = reg.observe(c, 2000, 1);   // top-2 = (0.9 + 0.8) / 2 = 0.85
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    QVERIFY(std::abs(r.similarity - 0.85f) < 0.01f);
    QCOMPARE(reg.snapshot(2000)[0].prototypes, 3);

    // Back to the first view: (1.0 + 0.9)/2 = 0.95 — not the max (1.0) and
    // not the mean of all three (0.933): the score is exactly top-2.
    r = reg.observe(a, 3000, 2);
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    QCOMPARE(r.objectId, 1);
    QVERIFY(std::abs(r.similarity - 0.95f) < 0.005f);
}

void TestReId::migAdmissionAndDuplicateRefresh()
{
    ReIdRegistry reg(migConfig());
    reg.observe(kBase, 0, 1);

    // Near-identical view: refreshes the stored prototype, does not add.
    const ReIdResult dup = reg.observe(kBase, 1000, 1);
    QCOMPARE(dup.verdict, ReIdVerdict::Matched);
    QVERIFY(dup.similarity > 0.999f);
    ReIdGalleryStats st = reg.galleryStats();
    QCOMPARE(st.admitted, 1);
    QCOMPARE(st.refreshed, 1);
    QCOMPARE(reg.snapshot(1000)[0].prototypes, 1);

    // A genuinely new view is admitted exactly once; repeating it only
    // refreshes the newly stored prototype.
    const Embedding b = mix3(0.9f, 0.43589f, 0.0f);
    QCOMPARE(reg.observe(b, 2000, 1).objectId, 1);
    QCOMPARE(reg.observe(b, 3000, 1).objectId, 1);
    st = reg.galleryStats();
    QCOMPARE(st.admitted, 2);
    QCOMPARE(st.refreshed, 2);
    QCOMPARE(reg.snapshot(3000)[0].prototypes, 2);
}

void TestReId::migQualityGate()
{
    ReIdRegistry reg(migConfig());
    reg.observe(kBase, 0, 1, 0.9f);

    const Embedding b = mix3(0.9f, 0.43589f, 0.0f);
    // Matching ignores quality: the poor crop still re-attaches the person.
    ReIdResult r = reg.observe(b, 1000, 1, 0.4f);
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    QCOMPARE(r.objectId, 1);
    // ... but it must not define them: no prototype was admitted.
    QCOMPARE(reg.snapshot(1000)[0].prototypes, 1);
    QCOMPARE(reg.galleryStats().qualityRejects, 1);

    // The same view above the gate is admitted.
    r = reg.observe(b, 2000, 1, 0.6f);
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    QCOMPARE(reg.snapshot(2000)[0].prototypes, 2);
    QCOMPARE(reg.galleryStats().admitted, 2);
}

void TestReId::migReplacesWeakestAtK()
{
    ReIdConfig cfg = migConfig();
    cfg.prototypesPerId = 8;
    ReIdRegistry reg(cfg);

    // First view seeds the identity with a poor quality (creation is not
    // gated: the crop that minted the ID is the identity's first view).
    reg.observe(clusterView(0, 0.4f), 0, 1, 0.3f);
    for (int i = 1; i < 8; ++i) {
        const ReIdResult r =
            reg.observe(clusterView(i, 0.4f), i * 1000, 1, 0.9f);
        QCOMPARE(r.verdict, ReIdVerdict::Matched);
        QCOMPARE(r.objectId, 1);
    }
    std::vector<ReIdObjectInfo> gal = reg.snapshot(8000);
    QCOMPARE(gal[0].prototypes, 8);
    // (0.3 + 7 * 0.9) / 8 = 0.825
    QVERIFY(std::abs(gal[0].meanQuality - 0.825f) < 1e-4f);

    // The ninth view matches and the gallery is full: the weakest
    // prototype (quality 0.3) is replaced, never averaged in.
    const ReIdResult r = reg.observe(clusterView(8, 0.4f), 9000, 1, 0.95f);
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    gal = reg.snapshot(9000);
    QCOMPARE(gal[0].prototypes, 8);
    // (7 * 0.9 + 0.95) / 8 = 0.90625
    QVERIFY(std::abs(gal[0].meanQuality - 0.90625f) < 1e-3f);
    QCOMPARE(reg.galleryStats().replaced, 1);
}

void TestReId::migUncertainBand()
{
    ReIdRegistry reg(migConfig());
    reg.observe(kBase, 0, 1);

    const Embedding q = unit(0.70f, 0.71414f);   // cos 0.70 with e0
    const ReIdResult r = reg.observe(q, 1000, 2);
    QCOMPARE(r.verdict, ReIdVerdict::Uncertain);
    QCOMPARE(r.objectId, 2);        // a new ID, not a confirmation
    QCOMPARE(r.candidateId, 1);     // the doubtful resemblance is reported
    QVERIFY(std::abs(r.similarity - 0.70f) < 0.01f);
    QCOMPARE(int(reg.snapshot(1000).size()), 2);
}

void TestReId::migSimilarIdentitiesStaySeparate()
{
    ReIdRegistry reg(migConfig());
    QCOMPARE(reg.observe(kBase, 0, 1).objectId, 1);

    // A different person whose embedding is similar (cos 0.70): below the
    // 0.76 match band, so a separate identity is created.
    const Embedding b = unit(0.70f, 0.71414f);
    QCOMPARE(reg.observe(b, 1000, 2).objectId, 2);

    // A view of B (cos 0.983 with B, 0.819 with A) attaches to B: the
    // entry score picks the right identity, not the most similar single
    // vector of the wrong one.
    const Embedding b2 = unit(0.81915f, 0.57358f);
    const ReIdResult r = reg.observe(b2, 2000, 3);
    QCOMPARE(r.verdict, ReIdVerdict::Matched);
    QCOMPARE(r.objectId, 2);
    QCOMPARE(int(reg.snapshot(2000).size()), 2);
}

void TestReId::migMultipleTracksOneObject()
{
    ReIdRegistry reg(migConfig());
    const ReIdResult a = reg.observe(kBase, 0, 17);
    // Track 17 dies; the person returns under track 42 and keeps the
    // Object ID — Track ID and Object ID stay separate by construction.
    const ReIdResult b = reg.observe(kSameA, 3000, 42);
    QCOMPARE(b.verdict, ReIdVerdict::Matched);
    QCOMPARE(b.objectId, a.objectId);

    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(3000);
    QCOMPARE(int(gallery.size()), 1);
    QCOMPARE(gallery[0].observations, 2);
    QCOMPARE(gallery[0].lastTrackId, 42);
}

void TestReId::migNoUnrelatedSharing()
{
    ReIdRegistry reg(migConfig());
    QCOMPARE(reg.observe(axis(0), 0, 1).objectId, 1);
    const ReIdResult b = reg.observe(axis(5), 1000, 2);
    QVERIFY(b.verdict != ReIdVerdict::Matched);
    QCOMPARE(b.objectId, 2);

    // No accidental sharing: each query keeps returning its own ID.
    QCOMPARE(reg.observe(axis(0), 2000, 1).objectId, 1);
    QCOMPARE(reg.observe(axis(5), 3000, 2).objectId, 2);
    QCOMPARE(int(reg.snapshot(3000).size()), 2);
}

void TestReId::migTtlExpiry()
{
    ReIdConfig cfg = migConfig();
    cfg.ttlMs = 1000;
    ReIdRegistry reg(cfg);

    reg.observe(kBase, 0, 1);
    QVERIFY(reg.contains(1, 1000));
    QVERIFY(!reg.contains(1, 1001));
    QVERIFY(reg.snapshot(1001).empty());

    // TTL is applied BEFORE matching: the expired identity cannot match.
    const ReIdResult fresh = reg.observe(kBase, 1001, 2);
    QCOMPARE(fresh.verdict, ReIdVerdict::New);
    QCOMPARE(fresh.objectId, 2);
    QVERIFY(reg.galleryStats().evictedTtl >= 1);
}

void TestReId::migLruEvictionAtCapacity()
{
    ReIdConfig cfg = migConfig();
    cfg.maxObjects = 2;
    ReIdRegistry reg(cfg);

    reg.observe(axis(0), 0, 1);
    reg.observe(axis(5), 1000, 2);
    reg.observe(axis(10), 2000, 3);   // over cap: oldest (id 1) evicted

    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(2000);
    QCOMPARE(int(gallery.size()), 2);
    QCOMPARE(gallery[0].objectId, 2);
    QCOMPARE(gallery[1].objectId, 3);
    QVERIFY(reg.galleryStats().evictedCap >= 1);
}

void TestReId::migModeSwitchResetsGallery()
{
    ReIdRegistry reg;   // EMA
    reg.observe(kBase, 0, 1);
    QCOMPARE(int(reg.size()), 1);

    // Switching representation drops entries of the other mode, visibly.
    reg.setConfig(migConfig());
    QCOMPARE(int(reg.size()), 0);
    QCOMPARE(reg.galleryStats().modeChanges, 1);
    QCOMPARE(reg.galleryStats().modeResets, 1);

    reg.observe(kBase, 1000, 1);
    QCOMPARE(reg.snapshot(1000)[0].prototypes, 1);

    const ReIdConfig ema;   // back to the production defaults
    reg.setConfig(ema);
    QCOMPARE(int(reg.size()), 0);
    QCOMPARE(reg.galleryStats().modeChanges, 2);
}

// ------------------------------------------------------------------ //
// Lifecycle claims. The contract is the validated offline replay
// (audit/reid_sim.py): one Object ID, at most one live Track ID
// owner; claims reserve through NEW/ACTIVATED/LOST, become provisional on
// REACTIVATED (2000 ms), are released only by REMOVED/clear/reset, and a
// blocked association is recorded and never confirmed silently.
// ------------------------------------------------------------------ //

void TestReId::claimsOffKeepsM5Behaviour()
{
    ReIdRegistry reg;   // feature off (default): plain ReID path untouched
    const ReIdResult a = reg.observe(kBase, 0, 7);
    QCOMPARE(a.objectId, 1);

    const ReIdResult b = reg.observe(kSameA, 100, 9);
    QCOMPARE(b.verdict, ReIdVerdict::Matched);   // any track may match
    QCOMPARE(b.objectId, 1);

    const ReIdOwnershipStats st = reg.ownershipStats();
    QCOMPARE(st.claims, 0);
    QCOMPARE(st.refusals, 0);
    QCOMPARE(st.violations, 0);
    QVERIFY(reg.ownsObject(1, 999, 100));   // nothing is ever refused

    reg.onTrackLifecycle(7, TrackLifecycle::Lost, 200);   // ignored
    QCOMPARE(reg.ownershipStats().claims, 0);
}

void TestReId::claimsRejectForeignLiveOwner()
{
    ReIdRegistry reg(claimsConfig());
    const ReIdResult a = reg.observe(kBase, 0, 7);
    QCOMPARE(a.objectId, 1);
    reg.onTrackLifecycle(7, TrackLifecycle::New, 0);
    reg.onTrackLifecycle(7, TrackLifecycle::Activated, 0);

    // A second simultaneously live track sees the same person. The best
    // candidate belongs to track 7: the association is refused.
    const ReIdResult b = reg.observe(kSameA, 100, 9);
    QCOMPARE(b.verdict, ReIdVerdict::Uncertain);   // never Matched
    QCOMPARE(b.objectId, 2);                       // not object 1
    QCOMPARE(b.candidateId, 1);                    // blocked best reported
    QVERIFY(b.similarity > 0.8f);

    const ReIdOwnershipStats st = reg.ownershipStats();
    QCOMPARE(st.refusals, 1);
    QCOMPARE(st.highCosineRefusals, 1);   // 0.90 >= matchThreshold
    QCOMPARE(st.takeovers, 0);
    QCOMPARE(st.violations, 0);
    QCOMPARE(st.claims, 2);

    QVERIFY(reg.ownsObject(1, 7, 100));      // owner
    QVERIFY(!reg.ownsObject(1, 9, 100));     // foreign live claim
    QVERIFY(reg.ownsObject(2, 9, 100));      // own claim
    QVERIFY(!reg.ownsObject(2, 7, 100));
}

void TestReId::claimsRejectionIsNeverConfirmed()
{
    ReIdRegistry reg(claimsConfig());
    reg.observe(kBase, 0, 7);
    const ReIdResult r = reg.observe(kSameA, 100, 9);
    QVERIFY(r.verdict != ReIdVerdict::Matched);

    // The refusal creates a new entry, flagged at its origin: the blocked
    // resemblance is visible, the identity is NOT confirmed.
    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(100);
    QCOMPARE(int(gallery.size()), 2);
    QCOMPARE(gallery[1].objectId, 2);
    QVERIFY(gallery[1].uncertainOrigin);
    QVERIFY(gallery[1].lastSimilarity > 0.8f);
    QCOMPARE(gallery[1].lastTrackId, 9);
}

void TestReId::claimsActivatedKeepsReservation()
{
    ReIdRegistry reg(claimsConfig());
    reg.observe(kBase, 0, 7);
    reg.onTrackLifecycle(7, TrackLifecycle::New, 0);
    reg.onTrackLifecycle(7, TrackLifecycle::Activated, 50);

    const ReIdResult b = reg.observe(kSameA, 100, 9);
    QCOMPARE(b.objectId, 2);   // still reserved for track 7
    QCOMPARE(reg.ownershipStats().refusals, 1);
}

void TestReId::claimsLostReservesDuringRecovery()
{
    ReIdRegistry reg(claimsConfig());
    reg.observe(kBase, 0, 7);
    reg.onTrackLifecycle(7, TrackLifecycle::New, 0);
    reg.onTrackLifecycle(7, TrackLifecycle::Activated, 10);
    reg.onTrackLifecycle(7, TrackLifecycle::Lost, 1000);

    // LOST does not release: the reservation follows the owner through
    // its recovery lifecycle (claims are not a timeout policy).
    const ReIdResult b = reg.observe(kSameA, 2000, 9);
    QCOMPARE(b.verdict, ReIdVerdict::Uncertain);
    QCOMPARE(b.objectId, 2);
    QCOMPARE(reg.ownershipStats().refusals, 1);
    QVERIFY(!reg.ownsObject(1, 9, 2000));
}

void TestReId::claimsReactivatedProvisionalExpires()
{
    ReIdRegistry reg(claimsConfig());   // revalDeadlineMs = 2000
    reg.observe(kBase, 0, 7);
    reg.onTrackLifecycle(7, TrackLifecycle::New, 0);
    reg.onTrackLifecycle(7, TrackLifecycle::Activated, 10);
    reg.onTrackLifecycle(7, TrackLifecycle::Lost, 1000);
    reg.onTrackLifecycle(7, TrackLifecycle::Reactivated, 1500);   // to 3500

    const ReIdResult during = reg.observe(kSameA, 3000, 9);
    QCOMPARE(during.verdict, ReIdVerdict::Uncertain);   // provisional holds
    QCOMPARE(during.objectId, 2);
    QCOMPARE(during.candidateId, 1);

    // One ms past the deadline the claim is no longer live: another track
    // may take the object over. The takeover is counted, not a violation.
    const ReIdResult after = reg.observe(kSameA, 3501, 10);
    QCOMPARE(after.verdict, ReIdVerdict::Matched);
    QCOMPARE(after.objectId, 1);
    QCOMPARE(after.candidateId, 2);   // absolute best was track 9's entry

    const ReIdOwnershipStats st = reg.ownershipStats();
    QCOMPARE(st.takeovers, 1);
    QCOMPARE(st.violations, 0);
    QCOMPARE(st.refusals, 2);   // object 1 at 3000, object 2 at 3501
    QCOMPARE(st.highCosineRefusals, 2);
}

void TestReId::claimsRemovedReleasesObject()
{
    ReIdRegistry reg(claimsConfig());
    reg.observe(kBase, 0, 7);
    reg.onTrackLifecycle(7, TrackLifecycle::New, 0);
    reg.onTrackLifecycle(7, TrackLifecycle::Activated, 10);
    reg.onTrackLifecycle(7, TrackLifecycle::Lost, 1000);
    reg.onTrackLifecycle(7, TrackLifecycle::Removed, 1500);

    // REMOVED is the only lifecycle event that releases a claim.
    const ReIdResult b = reg.observe(kSameA, 2000, 9);
    QCOMPARE(b.verdict, ReIdVerdict::Matched);
    QCOMPARE(b.objectId, 1);

    const ReIdOwnershipStats st = reg.ownershipStats();
    QCOMPARE(st.takeovers, 0);   // the claim was gone, not taken over
    QCOMPARE(st.refusals, 0);
    QCOMPARE(st.claims, 1);      // track 9 now owns object 1
}

void TestReId::claimsSurviveGalleryTtl()
{
    ReIdConfig cfg = claimsConfig();
    cfg.ttlMs = 1000;
    ReIdRegistry reg(cfg);
    reg.observe(kBase, 0, 7);

    // The gallery entry expires exactly as in the replay (attributes are
    // cache); the claim record is ownership and is not TTL-evicted.
    reg.prune(5000);
    QCOMPARE(int(reg.size()), 0);
    QCOMPARE(reg.ownershipStats().claims, 1);

    // The dead Object ID is not silently re-issued: with the gallery
    // empty, a fresh observation gets a brand-new ID.
    const ReIdResult b = reg.observe(kBase, 5000, 9);
    QCOMPARE(b.verdict, ReIdVerdict::New);
    QCOMPARE(b.objectId, 2);
    QCOMPARE(reg.ownershipStats().claims, 2);
}

void TestReId::claimsBlockLruEviction()
{
    ReIdRegistry reg(claimsConfig());
    reg.observe(kBase, 0, 7);      // object 1, owned by track 7
    reg.observe(axis(1), 10, 9);   // object 2, owned by track 9

    // Shrink the cap under live ownership: the replay computes the
    // protected set from the live claims and then prunes, so both entries
    // survive and the over-cap keep is counted.
    ReIdConfig cfg = claimsConfig();
    cfg.maxObjects = 1;
    reg.setConfig(cfg);
    reg.prune(20);
    QCOMPARE(int(reg.size()), 2);
    QVERIFY(reg.ownershipStats().overCapKeeps >= 1);

    // Once ownership is released, the normal LRU cap applies again.
    reg.resetOwnership();
    reg.prune(21);
    QCOMPARE(int(reg.size()), 1);
    const std::vector<ReIdObjectInfo> gallery = reg.snapshot(21);
    QCOMPARE(gallery[0].objectId, 2);   // the older id 1 is evicted
}

void TestReId::claimsResetDropsOwnership()
{
    ReIdRegistry reg(claimsConfig());
    reg.observe(kBase, 0, 7);
    reg.onTrackLifecycle(7, TrackLifecycle::Lost, 100);
    QCOMPARE(reg.ownershipStats().claims, 1);

    // clear(): gallery AND ownership restart from scratch.
    reg.clear();
    QCOMPARE(int(reg.size()), 0);
    QCOMPARE(reg.ownershipStats().claims, 0);
    const ReIdResult b = reg.observe(kBase, 200, 9);
    QCOMPARE(b.objectId, 1);
    QCOMPARE(b.verdict, ReIdVerdict::New);
    QCOMPARE(reg.ownershipStats().refusals, 0);

    // Disabling the feature drops stale ownership as well: re-enabling it
    // later must not resurrect claims from a previous run.
    ReIdConfig off;
    reg.setConfig(off);
    QCOMPARE(reg.ownershipStats().claims, 0);
    reg.setConfig(claimsConfig());
    QCOMPARE(reg.ownershipStats().claims, 0);
}

void TestReId::claimsTrackResetInvalidatesStale()
{
    ReIdRegistry reg(claimsConfig());
    reg.observe(kBase, 0, 7);
    reg.onTrackLifecycle(7, TrackLifecycle::Activated, 10);

    // ByteTrack reset re-issues track ids from 1 while the gallery
    // survives: old ownership must not leak onto the new ids.
    reg.resetOwnership();
    QCOMPARE(int(reg.size()), 1);
    QCOMPARE(reg.ownershipStats().claims, 0);

    // A NEW track that happens to reuse id 1 matches without violation.
    const ReIdResult b = reg.observe(kSameA, 100, 1);
    QCOMPARE(b.verdict, ReIdVerdict::Matched);
    QCOMPARE(b.objectId, 1);
    const ReIdOwnershipStats st = reg.ownershipStats();
    QCOMPARE(st.violations, 0);
    QCOMPARE(st.takeovers, 0);
    QCOMPARE(st.claims, 1);
}

// ------------------------------------------------------------------ //
// OSNet preprocessing: BGRA32 source -> planar RGB NCHW uint8, bilinear.
// ------------------------------------------------------------------ //

void TestReId::prepareInputChannelOrder()
{
    // 2x2 BGRA32 image, one distinct color per pixel; crop == output size,
    // so sampling is exact (fx = fy = 0) and the mapping is a pure copy.
    // Memory order per pixel is B,G,R,A.
    const std::uint8_t img[16] = {
        10, 20, 30, 255, // (0,0) B=10 G=20 R=30
        40, 50, 60, 255, // (1,0) B=40 G=50 R=60
        70, 80, 90, 255, // (0,1) B=70 G=80 R=90
        100, 110, 120, 255}; // (1,1) B=100 G=110 R=120

    std::vector<std::uint8_t> out(3 * 2 * 2, 0);
    evision::inference::OsnetEncoder::prepareInput(
        img, 2, 2, /*bytesPerLine=*/8, 0, 0, 2, 2, 2, 2, out.data());

    // Plane 0 = R, plane 1 = G, plane 2 = B; row-major within a plane.
    const std::uint8_t expectR[4] = {30, 60, 90, 120};
    const std::uint8_t expectG[4] = {20, 50, 80, 110};
    const std::uint8_t expectB[4] = {10, 40, 70, 100};
    for (int i = 0; i < 4; ++i) {
        QCOMPARE(int(out[i]), int(expectR[i]));
        QCOMPARE(int(out[4 + i]), int(expectG[i]));
        QCOMPARE(int(out[8 + i]), int(expectB[i]));
    }
}

void TestReId::prepareInputBilinearCenter()
{
    const std::uint8_t img[16] = {
        10, 20, 30, 255, 40, 50, 60, 255,
        70, 80, 90, 255, 100, 110, 120, 255};

    // 2x2 -> 1x1: the single sample lands at the crop centre (0.5, 0.5),
    // the mean of the four pixels.
    std::vector<std::uint8_t> out(3, 0);
    evision::inference::OsnetEncoder::prepareInput(
        img, 2, 2, 8, 0, 0, 2, 2, 1, 1, out.data());
    QCOMPARE(int(out[0]), 75); // R
    QCOMPARE(int(out[1]), 65); // G
    QCOMPARE(int(out[2]), 55); // B
}

void TestReId::prepareInputStrideAndClamp()
{
    // Stride 12 > width*4: the padding bytes must never be read. Crop is a
    // single pixel, so the result is that pixel regardless of the tail.
    const std::uint8_t img[24] = {
        10, 20, 30, 255, 40, 50, 60, 255, 9, 9, 9, 9,
        70, 80, 90, 255, 100, 110, 120, 255, 8, 8, 8, 8};

    std::vector<std::uint8_t> out(3, 0);
    evision::inference::OsnetEncoder::prepareInput(
        img, 2, 2, 12, 1, 0, 1, 1, 1, 1, out.data());
    QCOMPARE(int(out[0]), 60);
    QCOMPARE(int(out[1]), 50);
    QCOMPARE(int(out[2]), 40);

    // A crop fully outside the image produces black, not garbage
    // (1x1 output = 3 bytes, one per channel).
    std::vector<std::uint8_t> black(3, 7);
    evision::inference::OsnetEncoder::prepareInput(
        img, 2, 2, 12, 10, 10, 4, 4, 1, 1, black.data());
    QVERIFY(std::all_of(black.begin(), black.end(),
                        [](std::uint8_t v) { return v == 0; }));

    // Null source with a valid destination clears the destination.
    evision::inference::OsnetEncoder::prepareInput(
        nullptr, 0, 0, 0, 0, 0, 0, 0, 1, 1, black.data());
    QCOMPARE(int(black[0]), 0);
}

void TestReId::prepareInputNeonMatchesScalar()
{
    // Same geometry through both implementations on a deterministic
    // pseudo-random crop: the accelerated path may round
    // differently (fixed point + NEON vertical blend), but no pixel may
    // move by more than one 8-bit step and the field must stay
    // near-identical.
    const int W = 96, H = 72, stride = W * 4;
    std::vector<std::uint8_t> img(std::size_t(stride) * H);
    std::uint32_t s = 12345u;
    for (auto& b : img) {
        s = s * 1664525u + 1013904223u;
        b = std::uint8_t(s >> 24);
    }
    const int outW = 128, outH = 256;
    std::vector<std::uint8_t> ref(3 * outW * outH, 0);
    std::vector<std::uint8_t> fast(3 * outW * outH, 0);
    evision::inference::OsnetEncoder::prepareInputScalar(
        img.data(), W, H, stride, 6, 4, 84, 60, outW, outH, ref.data());
    evision::inference::OsnetEncoder::prepareInputNeon(
        img.data(), W, H, stride, 6, 4, 84, 60, outW, outH, fast.data());

    int maxDiff = 0;
    double sumDiff = 0.0;
    double dot = 0.0, normRef = 0.0, normFast = 0.0;
    for (std::size_t i = 0; i < ref.size(); ++i) {
        const int d = std::abs(int(ref[i]) - int(fast[i]));
        maxDiff = std::max(maxDiff, d);
        sumDiff += d;
        const double a = ref[i];
        const double b = fast[i];
        dot += a * b;
        normRef += a * a;
        normFast += b * b;
    }
    QVERIFY2(maxDiff <= 1,
             qPrintable(QStringLiteral("max pixel diff %1").arg(maxDiff)));
    QVERIFY(sumDiff / double(ref.size()) < 0.5);
    const double cosine = dot / std::sqrt(normRef * normFast);
    QVERIFY2(cosine > 0.9999,
             qPrintable(QStringLiteral("cosine %1").arg(cosine)));
}

void TestReId::osnetLoadsOnHtp()
{
    const char* model = std::getenv("EVISION_OSNET_MODEL");
    const char* root = std::getenv("EVISION_QNN_ROOT");
    if (!model || !*model || !root || !*root)
        QSKIP("set EVISION_OSNET_MODEL and EVISION_QNN_ROOT to run the "
              "on-device OSNet check");

    evision::inference::OsnetConfig cfg;
    cfg.qnnRoot = root;
    evision::inference::OsnetEncoder enc;
    std::string err;
    QVERIFY2(enc.load(model, cfg, &err), err.c_str());
    QVERIFY(enc.loaded());
    QVERIFY(enc.npuActive());
    QVERIFY2(enc.backendDescription().find("HTP")
                 != std::string::npos,
             enc.backendDescription().c_str());

    // Feed a flat synthetic crop: the embedding must come back normalized.
    const int w = 128, h = 256;
    std::vector<std::uint8_t> img(std::size_t(w) * h * 4, 128);
    std::array<float, evision::inference::kOsnetEmbeddingSize> emb{};
    QVERIFY2(enc.embedCrop(img.data(), w, h, w * 4, 0, 0, w, h, &emb, &err),
             err.c_str());

    double norm = 0.0;
    for (float v : emb)
        norm += double(v) * v;
    QVERIFY(std::abs(std::sqrt(norm) - 1.0) < 1e-3);
}

QTEST_GUILESS_MAIN(TestReId)
#include "test_reid.moc"
