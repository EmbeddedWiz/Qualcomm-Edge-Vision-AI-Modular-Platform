// ReID v3 — identity gallery with images.
//
// The gallery is Qt-free, so every v3 rule that does not need a crop can be
// proven here: evidence before an ID, adoption of a grey-band resemblance,
// per-frame uniqueness, provisional promotion, admissions (novelty /
// geometry / illumination) and their anti-flood, dirty crops never learned,
// the 32-view cap, source isolation, TTL and the byte budget, and orphan
// reclamation after a track rebinds. The crop-dependent half (thumbnails,
// luma/aspect measurement) is exercised on the board.

#include <QTest>

#include "evision/inference/ReIdRegistry.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

using evision::inference::GalleryMode;
using evision::inference::ReIdConfig;
using evision::inference::ReIdObjectInfo;
using evision::inference::ReIdObservation;
using evision::inference::ReIdRegistry;
using evision::inference::ReIdResult;
using evision::inference::ReIdVerdict;
using Embedding = std::array<float, evision::inference::kOsnetEmbeddingSize>;

namespace {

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

const Embedding kA = unit(1.0f, 0.0f);            // person A, frontal
const Embedding kB = axis(1);                    // a different, orthogonal person
const Embedding kNovelA = unit(0.70f, 0.71414f); // cos 0.70 with A

// v3 defaults with the two knobs tests need deterministic: exact decisions
// (no prefilter) and admissions in the same millisecond.
ReIdConfig v3Config()
{
    ReIdConfig cfg = ReIdRegistry::v3Defaults();
    cfg.scorePrefilter = 0;
    cfg.v3AdmitCooldownMs = 0;
    return cfg;
}

ReIdObservation makeObs(int track, std::uint64_t source, std::uint64_t frame,
                        bool clean = true, float quality = 1.0f,
                        float aspect = 0.0f, float luma = -1.0f)
{
    ReIdObservation o;
    o.trackId = track;
    o.sourceId = source;
    o.frameToken = frame;
    o.quality = quality;
    o.aspect = aspect;
    o.luma = luma;
    o.clean = clean;
    return o;
}

struct Clock {
    std::int64_t nowMs = 0;
    std::uint64_t frame = 0;
};

// Feed `count` observations of one embedding for one track, each in its own
// frame; returns the last decision.
ReIdResult feed(ReIdRegistry& reg, const Embedding& e, int track,
                std::uint64_t source, int count, Clock& clock,
                bool clean = true, std::int64_t step = 33)
{
    ReIdResult r;
    for (int i = 0; i < count; ++i) {
        clock.nowMs += step;
        ++clock.frame;
        r = reg.observe(e, makeObs(track, source, clock.frame, clean),
                        clock.nowMs);
    }
    return r;
}

} // namespace

class TestReIdV3 : public QObject {
    Q_OBJECT
private slots:
    void defaultsMatchTheOwnerObjective();
    void pendingNeedsThreeCleanObservations();
    void pendingDirtyCropsNeverMint();
    void legacyObserveUsesDefaults();
    void adoptionReusesIdenticalIdentity();
    void earlyAdoptionLadder();
    void blockedBestNeverBorrowsGreyBand();
    void perFrameUniquenessKeepsOneTrackPerIdentity();
    void provisionalPromotesAfterWindow();
    void noveltyAdmitsAndDuplicateRefreshes();
    void dirtyCropNeverLearns();
    void viewCapEvictsWeakest();
    void sourceIsolationKeepsPartitions();
    void ttlAndByteAccounting();
    void budgetEvictsUnderLimit();
    void orphanProvisionalAbsorbedAfterRebind();
};

void TestReIdV3::defaultsMatchTheOwnerObjective()
{
    const ReIdConfig cfg = ReIdRegistry::v3Defaults();
    QCOMPARE(cfg.galleryMode, GalleryMode::V3);
    QCOMPARE(cfg.matchThreshold, 0.76f);
    QCOMPARE(cfg.uncertainThreshold, 0.66f);
    QCOMPARE(cfg.ttlMs, std::int64_t(7200000));
    QCOMPARE(cfg.maxObjects, 512);
    QCOMPARE(cfg.viewsPerId, 32);
    QCOMPARE(cfg.v3MemoryBudgetBytes, std::uint64_t(96ull * 1024ull * 1024ull));
    QCOMPARE(cfg.v3ProvisionalObs, 3);
}

void TestReIdV3::pendingNeedsThreeCleanObservations()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    const ReIdResult first = feed(reg, kA, 7, 1, 1, clock);
    QCOMPARE(first.objectId, 0);   // no ID without evidence
    QCOMPARE(int(reg.size()), 0);

    const ReIdResult second = feed(reg, kA, 7, 1, 1, clock);
    QCOMPARE(second.objectId, 0);

    const ReIdResult third = feed(reg, kA, 7, 1, 1, clock);
    QVERIFY(third.objectId >= 1);
    QVERIFY(third.provisional);
    QCOMPARE(third.verdict, ReIdVerdict::New);
    QCOMPARE(int(reg.size()), 1);
    QCOMPARE(reg.galleryStats().v3ProvisionalCreated, 1);
}

void TestReIdV3::pendingDirtyCropsNeverMint()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    ReIdResult r;
    for (int i = 0; i < 5; ++i)
        r = feed(reg, kA, 5, 1, 1, clock, false /* dirty */);
    QCOMPARE(r.objectId, 0);
    QCOMPARE(int(reg.size()), 0);
}

void TestReIdV3::legacyObserveUsesDefaults()
{
    // The pending buffer uses firstMs == 0 as "empty", so the clock must
    // start away from zero — real timestamps are mono-milliseconds.
    ReIdRegistry reg(v3Config());
    ReIdResult r = reg.observe(kA, 100, 3);
    QCOMPARE(r.objectId, 0);
    r = reg.observe(kA, 200, 3);
    QCOMPARE(r.objectId, 0);
    r = reg.observe(kA, 300, 3);
    QVERIFY(r.objectId >= 1);
}

void TestReIdV3::adoptionReusesIdenticalIdentity()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    const ReIdResult a = feed(reg, kA, 1, 1, 3, clock);
    const int idA = a.objectId;
    QVERIFY(idA >= 1);

    // A second track of the same person: the pending evidence adopts the
    // existing identity instead of minting a shadow one.
    const ReIdResult b = feed(reg, kA, 2, 1, 3, clock);
    QCOMPARE(b.objectId, idA);
    QCOMPARE(b.verdict, ReIdVerdict::Matched);
    QCOMPARE(int(reg.size()), 1);
    QCOMPARE(reg.galleryStats().v3ProvisionalCreated, 1);
}

void TestReIdV3::earlyAdoptionLadder()
{
    Clock clock;

    // One clean frame adopts only when it is near-identical (>= 0.85):
    // a loose early match would merge two different people.
    {
        ReIdRegistry reg(v3Config());
        const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;
        const Embedding kNear = unit(0.90f, 0.43589f);   // cos 0.90 with A
        const ReIdResult one = feed(reg, kNear, 2, 1, 1, clock);
        QCOMPARE(one.objectId, idA);
        QCOMPARE(one.verdict, ReIdVerdict::Matched);
    }

    // A full match (0.80) is not enough on one frame when the single-frame
    // gate is strict (0.85), but is adopted on the second: the ladder
    // tightens as evidence shrinks.
    {
        ReIdConfig cfg = v3Config();
        cfg.v3AdoptSingleObsCos = 0.85f;
        ReIdRegistry reg(cfg);
        const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;
        const Embedding kGrey = unit(0.80f, 0.60f);      // cos 0.80 with A
        QCOMPARE(feed(reg, kGrey, 2, 1, 1, clock).objectId, 0);
        QCOMPARE(int(reg.size()), 1);                    // nothing minted
        QCOMPARE(feed(reg, kGrey, 2, 1, 1, clock).objectId, idA);
    }
}

void TestReIdV3::blockedBestNeverBorrowsGreyBand()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;
    const int idB = feed(reg, kB, 2, 1, 3, clock).objectId;
    QVERIFY(idA >= 1);
    QVERIFY(idB >= 1);

    // Scores 0.72 against A (the best) and 0.694 against B: while A is
    // painted by its own track, a free B is only a grey-band resemblance.
    const Embedding kMix = unit(0.72f, 0.69397f);
    ReIdResult r;
    for (int i = 0; i < 3; ++i) {
        clock.nowMs += 33;
        ++clock.frame;
        reg.observe(kA, makeObs(1, 1, clock.frame), clock.nowMs);
        if (i < 2)
            reg.observe(kB, makeObs(3, 1, clock.frame), clock.nowMs);
        r = reg.observe(kMix, makeObs(5, 1, clock.frame), clock.nowMs);
    }
    // The third observation may not fall back to B in the grey band just
    // because A is busy: no identity is better than a wrong one.
    QCOMPARE(r.objectId, 0);
    QCOMPARE(int(reg.size()), 2);   // and nothing was minted either

    // Once A is free, the full evidence window adopts it.
    clock.nowMs += 33;
    ++clock.frame;
    r = reg.observe(kMix, makeObs(5, 1, clock.frame), clock.nowMs);
    QCOMPARE(r.objectId, idA);
}

void TestReIdV3::perFrameUniquenessKeepsOneTrackPerIdentity()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;
    QCOMPARE(feed(reg, kA, 2, 1, 3, clock).objectId, idA);   // both bound

    // Same frame, both tracks: only one may paint the identity.
    clock.nowMs += 33;
    ++clock.frame;
    const ReIdResult one =
        reg.observe(kA, makeObs(1, 1, clock.frame), clock.nowMs);
    const ReIdResult two =
        reg.observe(kA, makeObs(2, 1, clock.frame), clock.nowMs);
    QCOMPARE(one.objectId, idA);
    QCOMPARE(two.objectId, 0);
}

void TestReIdV3::provisionalPromotesAfterWindow()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;
    const std::int64_t now = clock.nowMs + 2001;
    reg.tick(now);

    const auto snap = reg.snapshot(now);
    QCOMPARE(int(snap.size()), 1);
    QCOMPARE(snap[0].objectId, idA);
    QVERIFY(!snap[0].provisional);
    QVERIFY(reg.galleryStats().v3Promoted >= 1);
}

void TestReIdV3::noveltyAdmitsAndDuplicateRefreshes()
{
    ReIdConfig cfg = v3Config();
    cfg.viewsPerId = 32;
    ReIdRegistry reg(cfg);
    Clock clock;

    const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;

    const ReIdResult novel = feed(reg, kNovelA, 1, 1, 1, clock);
    QCOMPARE(novel.objectId, idA);
    auto stats = reg.galleryStats();
    QCOMPARE(stats.v3Admitted, 1);   // the novel view; creation is not an admission
    QCOMPARE(stats.v3Refreshed, 0);

    const ReIdResult duplicate = feed(reg, kNovelA, 1, 1, 1, clock);
    QCOMPARE(duplicate.objectId, idA);
    stats = reg.galleryStats();
    QCOMPARE(stats.v3Admitted, 1);   // nothing new
    QVERIFY(stats.v3Refreshed >= 1);
    QCOMPARE(reg.snapshot(clock.nowMs)[0].prototypes, 2);
}

void TestReIdV3::dirtyCropNeverLearns()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;

    const ReIdResult dirty = feed(reg, kNovelA, 1, 1, 1, clock, false);
    QCOMPARE(dirty.objectId, idA);   // still bound, may re-attach
    QCOMPARE(reg.snapshot(clock.nowMs)[0].prototypes, 1);
    QVERIFY(reg.galleryStats().v3Dirty >= 1);
}

void TestReIdV3::viewCapEvictsWeakest()
{
    ReIdConfig cfg = v3Config();
    cfg.viewsPerId = 2;
    ReIdRegistry reg(cfg);
    Clock clock;

    feed(reg, kA, 1, 1, 3, clock);
    feed(reg, axis(1), 1, 1, 1, clock);
    feed(reg, axis(2), 1, 1, 1, clock);
    feed(reg, axis(3), 1, 1, 1, clock);

    const auto snap = reg.snapshot(clock.nowMs);
    QCOMPARE(int(snap.size()), 1);
    QCOMPARE(snap[0].prototypes, 2);   // capped, weakest view replaced
    QVERIFY(reg.galleryStats().replaced >= 1);
}

void TestReIdV3::sourceIsolationKeepsPartitions()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;
    const int idB = feed(reg, kA, 2, 2, 3, clock).objectId;
    QVERIFY(idA >= 1);
    QVERIFY(idB >= 1);
    QVERIFY(idB != idA);             // source 2 never adopts source 1
    QCOMPARE(int(reg.size()), 2);

    // Returning to source 1 re-attaches its own identity, no new ID.
    const ReIdResult back = feed(reg, kA, 3, 1, 3, clock);
    QCOMPARE(back.objectId, idA);
    QCOMPARE(int(reg.size()), 2);

    const auto snap = reg.snapshot(clock.nowMs);
    for (const ReIdObjectInfo& info : snap) {
        if (info.objectId == idA)
            QCOMPARE(info.sourceId, std::uint64_t(1));
        if (info.objectId == idB)
            QCOMPARE(info.sourceId, std::uint64_t(2));
    }
}

void TestReIdV3::ttlAndByteAccounting()
{
    ReIdConfig cfg = v3Config();
    cfg.ttlMs = 1000;
    ReIdRegistry reg(cfg);
    Clock clock;

    const int idA = feed(reg, kA, 1, 1, 3, clock).objectId;
    const std::uint64_t bytes0 = reg.galleryBytes();
    QVERIFY(bytes0 > 2000);          // one 512-d float view plus overhead

    reg.setViewThumbnail(idA, 0, std::vector<std::uint8_t>(1000, 0x5a));
    QVERIFY(reg.galleryBytes() >= bytes0 + 1000);
    QCOMPARE(reg.snapshot(clock.nowMs)[0].bytes >= bytes0 + 1000, true);

    reg.tick(clock.nowMs + 2000);
    QCOMPARE(int(reg.size()), 0);
    QCOMPARE(reg.galleryBytes(), std::uint64_t(0));
    QVERIFY(reg.galleryStats().evictedTtl >= 1);
}

void TestReIdV3::budgetEvictsUnderLimit()
{
    ReIdConfig cfg = v3Config();
    cfg.v3MemoryBudgetBytes = 4096;   // room for roughly one view
    ReIdRegistry reg(cfg);
    Clock clock;

    feed(reg, kA, 1, 1, 3, clock);
    const int idB = feed(reg, kB, 2, 1, 3, clock).objectId;
    QVERIFY(idB >= 1);
    QCOMPARE(int(reg.size()), 2);

    reg.tick(clock.nowMs);
    QVERIFY(reg.galleryStats().v3BudgetEvictions >= 1);
    QVERIFY(reg.galleryBytes() <= cfg.v3MemoryBudgetBytes);
    QCOMPARE(int(reg.size()), 1);
}

void TestReIdV3::orphanProvisionalAbsorbedAfterRebind()
{
    ReIdRegistry reg(v3Config());
    Clock clock;

    // Shadow identity of the A person created by track 9...
    const int idP = feed(reg, kA, 9, 1, 3, clock).objectId;
    QVERIFY(idP >= 1);
    // ...and the real B person, created by track 1 (orthogonal embedding).
    const int idA = feed(reg, kB, 1, 1, 3, clock).objectId;
    QVERIFY(idA >= 1);
    QVERIFY(idP != idA);
    QCOMPARE(int(reg.size()), 2);
    // Give the real identity the evidence to be promoted by observation
    // count, so the shadow is the only provisional left at tick time.
    feed(reg, kB, 1, 1, 2, clock);

    // Track 9 now shows the B person: the bound shadow scores ~0, the
    // challenger wins twice, so the binding moves to the real identity.
    QCOMPARE(feed(reg, kB, 9, 1, 1, clock).objectId, idP);
    QCOMPARE(feed(reg, kB, 9, 1, 1, clock).objectId, idA);

    // Inside the promotion window the shadow is still provisional and is
    // absorbed into the identity its track now points at.
    const std::int64_t now = clock.nowMs + 100;
    reg.tick(now);
    QCOMPARE(int(reg.size()), 1);
    const auto snap = reg.snapshot(now);
    QCOMPARE(int(snap.size()), 1);
    QCOMPARE(snap[0].objectId, idA);
    QVERIFY(snap[0].merges >= 1);
    QVERIFY(!snap[0].provisional);
    QVERIFY(reg.galleryStats().v3Reclaimed >= 1);
}

QTEST_GUILESS_MAIN(TestReIdV3)
#include "test_reid_v3.moc"
