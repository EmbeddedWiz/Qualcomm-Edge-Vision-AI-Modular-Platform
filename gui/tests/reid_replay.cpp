// Phase 9 (S2 lifecycle claims): offline replay of a Phase 8A dump through
// the PRODUCTION ReIdRegistry — not a re-implementation.
//
// What it proves, on the same dumped embedding stream:
//   1. S0 parity: with `lifecycleClaims` off the registry reproduces every
//      dumped decision (verdict / Object ID / similarity / candidateId) and
//      the per-frame annotation of the recorded run CSV.
//   2. S2 parity: with the flag on it reproduces `audit/reid_sim.py`
//      (claims="life", reval=2000) decision-for-decision and counter-for-
//      counter. The Python tool is the validated reference; this tool drives
//      the C++ code the application actually ships.
//
// 3. MultiImage gallery: the same stream through the experimental MultiImage
//    gallery with the exact combined configuration, printing its counters
//    and per-decision latency, and writing a decisions file the Python
//    metrics scorer can compare against the EMA run.
//
// Usage:
//   evision_reid_replay --dump PREFIX --csv RUN.csv
//                        [--emit OUT.csv] [--ref PYTHON_EMIT.csv]
//                        [--decisions OUT.csv] [--prefilter N]
//                        [--mode s0|s2|mig|both]
//
// Exit code 0 only when every requested gate passes.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "evision/inference/ReIdRegistry.h"

namespace {

using evision::inference::GalleryMode;
using evision::inference::ReIdConfig;
using evision::inference::ReIdObservation;
using evision::inference::ReIdRegistry;
using evision::inference::ReIdVerdict;
using evision::inference::TrackLifecycle;
using Embedding = std::array<float, evision::inference::kOsnetEmbeddingSize>;

struct ReIdRow {
    int idx = 0, loop = 0, seq = 0;
    std::int64_t ts = 0, mono = 0;
    int tid = 0;
    std::string phase;
    float conf = 0.0f;
    int cx = 0, cy = 0, cw = 0, ch = 0;
    int oid = 0, verdict = 0;
    float sim = 0.0f;
    int cand = 0, best = 0, gsize = 0, other = 0, memo = 0;
    float bestSim = 0.0f;
};

struct LifeRow {
    int loop = 0, seq = 0;
    std::int64_t ts = 0;
    std::string event;
    int tid = 0, state = 0;
};

struct ORow {
    int loop = 0, seq = 0, track = 0;
    std::string phase;
    int oid = 0;
    int type = 0;   // ObjectType; older dumps omit the column (Person assumed)
};

struct Decision {
    int oid = 0;
    int verdict = 0;   // 0 New, 1 Matched, 2 Uncertain
    float sim = 0.0f;
    int cand = 0;
};

std::vector<std::string> split(const std::string& line)
{
    std::vector<std::string> parts;
    std::string cur;
    for (char c : line) {
        if (c == ',') {
            parts.push_back(cur);
            cur.clear();
        } else if (c != '\r') {
            cur.push_back(c);
        }
    }
    parts.push_back(cur);
    return parts;
}

bool loadReid(const std::string& path, std::vector<ReIdRow>* rows)
{
    std::ifstream in(path);
    if (!in)
        return false;
    std::string line;
    std::getline(in, line);   // header
    while (std::getline(in, line)) {
        const auto p = split(line);
        if (p.size() < 23)
            continue;
        ReIdRow r;
        r.idx = std::stoi(p[0]);
        r.loop = std::stoi(p[1]);
        r.seq = std::stoi(p[2]);
        r.ts = std::stoll(p[3]);
        r.mono = std::stoll(p[4]);
        r.tid = std::stoi(p[5]);
        r.phase = p[6];
        r.conf = std::stof(p[7]);
        r.cx = std::stoi(p[8]);
        r.cy = std::stoi(p[9]);
        r.cw = std::stoi(p[10]);
        r.ch = std::stoi(p[11]);
        r.oid = std::stoi(p[12]);
        r.verdict = std::stoi(p[13]);
        r.sim = std::stof(p[14]);
        r.cand = std::stoi(p[15]);
        r.best = std::stoi(p[16]);
        r.bestSim = std::stof(p[17]);
        r.gsize = std::stoi(p[20]);
        rows->push_back(r);
    }
    return true;
}

bool loadLife(const std::string& path, std::vector<LifeRow>* rows)
{
    std::ifstream in(path);
    if (!in)
        return false;
    std::string line;
    std::getline(in, line);
    while (std::getline(in, line)) {
        const auto p = split(line);
        if (p.size() < 8)
            continue;
        LifeRow r;
        r.loop = std::stoi(p[0]);
        r.seq = std::stoi(p[1]);
        r.ts = std::stoll(p[2]);
        r.event = p[3];
        r.tid = std::stoi(p[4]);
        r.state = std::stoi(p[5]);
        rows->push_back(r);
    }
    return true;
}

bool loadEmbs(const std::string& path, std::size_t n,
              std::vector<Embedding>* out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::vector<float> raw(n * evision::inference::kOsnetEmbeddingSize);
    in.read(reinterpret_cast<char*>(raw.data()),
            std::streamsize(raw.size() * sizeof(float)));
    if (std::size_t(in.gcount()) != raw.size() * sizeof(float))
        return false;
    out->resize(n);
    for (std::size_t i = 0; i < n; ++i)
        std::memcpy((*out)[i].data(), raw.data()
                        + i * evision::inference::kOsnetEmbeddingSize,
                    evision::inference::kOsnetEmbeddingSize * sizeof(float));
    return true;
}

bool loadRunCsv(const std::string& path, std::vector<ORow>* rows)
{
    std::ifstream in(path);
    if (!in)
        return false;
    std::string line;
    while (std::getline(in, line)) {
        const auto p = split(line);
        if (p.empty() || p[0].size() != 1)
            continue;
        if (p[0] == "O" && p.size() >= 8) {
            ORow r;
            r.loop = std::stoi(p[1]);
            r.seq = std::stoi(p[2]);
            r.track = std::stoi(p[3]);
            r.phase = p[4];
            r.oid = std::stoi(p[6]);
            if (p.size() > 13)
                r.type = std::stoi(p[13]);
            rows->push_back(r);
        }
    }
    return true;
}

bool claimsEvent(const std::string& name, TrackLifecycle* out)
{
    if (name == "NEW") {
        *out = TrackLifecycle::New;
    } else if (name == "ACTIVATED") {
        *out = TrackLifecycle::Activated;
    } else if (name == "REACTIVATED") {
        *out = TrackLifecycle::Reactivated;
    } else if (name == "LOST") {
        *out = TrackLifecycle::Lost;
    } else if (name == "REMOVED") {
        *out = TrackLifecycle::Removed;
    } else {
        return false;
    }
    return true;
}

std::vector<LifeRow> sortedLife(const std::vector<LifeRow>& life)
{
    std::vector<LifeRow> out;
    for (const LifeRow& l : life) {
        TrackLifecycle kind{};
        if (claimsEvent(l.event, &kind))
            out.push_back(l);
    }
    std::stable_sort(out.begin(), out.end(),
                     [](const LifeRow& a, const LifeRow& b) {
                         return a.loop != b.loop ? a.loop < b.loop
                                                 : a.seq < b.seq;
                     });
    return out;
}

// Same driver as reid_sim.simulate(): lifecycle events of a frame are
// applied BEFORE that frame's decisions, stamped with the decision's
// mono time; then observe() runs in dump order.
//
// Observation context for one dumped decision. The dump carries the box and
// the confidence but not the source or overlap flags; replay therefore treats
// the stream as a single source of clean crops. `frameToken` groups the
// decisions of one (loop, seq) frame, which is what v3 per-frame uniqueness
// keys on.
ReIdObservation replayObs(const ReIdRow& ev)
{
    ReIdObservation o;
    o.trackId = ev.tid;
    o.sourceId = 1;
    o.frameToken = (std::uint64_t(std::uint32_t(ev.loop)) << 32)
                   | std::uint64_t(std::uint32_t(ev.seq));
    const float side = static_cast<float>(std::min(ev.cw, ev.ch)) / 48.0f;
    o.quality = ev.conf * std::clamp(side, 0.1f, 1.0f);
    o.aspect = ev.ch > 0 ? static_cast<float>(ev.cw) / float(ev.ch) : 0.0f;
    o.luma = -1.0f;
    o.clean = true;
    return o;
}

// `quality` mirrors the production formula (confidence × crop-size factor);
// the EMA path ignores it, the MultiImage admission gate uses it. `us`, when
// given, receives the per-decision observe() time in microseconds. With
// `tickEveryEvent` the registry's periodic sweep (promotion, reclamation,
// merge, budget) runs on the decision clock, as the consumer will call it.
std::vector<Decision> replay(const std::vector<ReIdRow>& events,
                             const std::vector<Embedding>& embs,
                             const std::vector<LifeRow>& life,
                             ReIdRegistry* reg,
                             std::vector<double>* us = nullptr,
                             bool tickEveryEvent = false)
{
    std::vector<Decision> out(events.size());
    if (us)
        us->assign(events.size(), 0.0);
    std::size_t lp = 0;
    for (std::size_t i = 0; i < events.size(); ++i) {
        const ReIdRow& ev = events[i];
        while (lp < life.size()
               && (life[lp].loop < ev.loop
                   || (life[lp].loop == ev.loop && life[lp].seq <= ev.seq))) {
            TrackLifecycle kind{};
            claimsEvent(life[lp].event, &kind);
            reg->onTrackLifecycle(life[lp].tid, kind, ev.mono);
            ++lp;
        }
        if (tickEveryEvent)
            reg->tick(ev.mono);
        const auto t0 = std::chrono::steady_clock::now();
        const auto r = reg->observe(embs[i], replayObs(ev), ev.mono);
        if (us) {
            const auto t1 = std::chrono::steady_clock::now();
            (*us)[i] = std::chrono::duration<double, std::micro>(t1 - t0)
                           .count();
        }
        Decision d;
        d.oid = r.objectId;
        d.sim = r.similarity;
        d.cand = r.candidateId;
        d.verdict = r.verdict == ReIdVerdict::Matched
                        ? 1
                        : (r.verdict == ReIdVerdict::Uncertain ? 2 : 0);
        out[i] = d;
    }
    return out;
}

// Compact decision stream for the Python metrics consumer: keeps the keys
// the scorer needs (loop/seq/track) plus the gallery verdict.
void writeDecisions(const std::string& path,
                    const std::vector<ReIdRow>& events,
                    const std::vector<Decision>& dec)
{
    std::ofstream out(path);
    out << "idx,loop,seq,track,oid,verdict,sim,cand\n";
    for (std::size_t i = 0; i < dec.size(); ++i) {
        char sim[32];
        std::snprintf(sim, sizeof(sim), "%.8f", dec[i].sim);
        out << i << "," << events[i].loop << "," << events[i].seq << ","
            << events[i].tid << "," << dec[i].oid << "," << dec[i].verdict
            << "," << sim << "," << dec[i].cand << "\n";
    }
}

double percentile(std::vector<double> v, double p)
{
    if (v.empty())
        return 0.0;
    std::sort(v.begin(), v.end());
    const double pos = p * double(v.size() - 1);
    const auto lo = std::size_t(pos);
    const auto hi = std::min(lo + 1, v.size() - 1);
    const double f = pos - double(lo);
    return v[lo] * (1.0 - f) + v[hi] * f;
}

// Python build_annotations(): per frame, decisions first (memo update),
// then the remaining tracked boxes take the memo value (60 s TTL).
std::map<long long, int> buildAnnotations(const std::vector<ReIdRow>& events,
                                          const std::vector<Decision>& dec,
                                          const std::vector<ORow>& oRows)
{
    std::map<std::pair<int, int>, std::vector<std::size_t>> evByFrame;
    for (std::size_t i = 0; i < events.size(); ++i)
        evByFrame[{events[i].loop, events[i].seq}].push_back(i);

    std::map<std::pair<int, int>, std::vector<const ORow*>> rowsByFrame;
    std::vector<std::pair<int, int>> order;
    for (const ORow& o : oRows) {
        if (o.phase != "tracked")
            continue;
        const auto key = std::make_pair(o.loop, o.seq);
        if (!rowsByFrame.count(key))
            order.push_back(key);
        rowsByFrame[key].push_back(&o);
    }

    std::map<int, int> memo;
    std::map<int, std::int64_t> memoLast;
    std::map<long long, int> ann;
    auto key3 = [](int loop, int seq, int tid) {
        return (static_cast<long long>(loop) << 40)
               | (static_cast<long long>(seq) << 20)
               | static_cast<long long>(tid);
    };
    for (const auto& frame : order) {
        bool hasNow = false;
        std::int64_t frameNow = 0;
        const auto it = evByFrame.find(frame);
        if (it != evByFrame.end()) {
            for (std::size_t i : it->second) {
                const ReIdRow& ev = events[i];
                frameNow = hasNow ? std::max(frameNow, ev.mono) : ev.mono;
                hasNow = true;
                if (dec[i].oid > 0) {
                    memo[ev.tid] = dec[i].oid;
                    memoLast[ev.tid] = ev.mono;
                    ann[key3(frame.first, frame.second, ev.tid)] =
                        dec[i].oid;
                } else {
                    ann[key3(frame.first, frame.second, ev.tid)] = 0;
                }
            }
        }
        for (const ORow* o : rowsByFrame[frame]) {
            const long long k = key3(frame.first, frame.second, o->track);
            if (ann.count(k))
                continue;
            // The production memo paints person boxes only; a class-agnostic
            // tracker can hand the same track a non-person detection for a
            // stretch of frames, which blanks the painted Object ID.
            int oid = 0;
            if (o->type == 0) {
                const auto m = memo.find(o->track);
                if (m != memo.end())
                    oid = m->second;
                if (oid && hasNow
                    && frameNow - memoLast[o->track] > 60000)
                    oid = 0;
            }
            ann[k] = oid;
        }
    }
    return ann;
}

struct EmitFile {
    std::map<std::string, long long> stats;
    std::vector<Decision> decisions;
};

bool loadEmit(const std::string& path, EmitFile* out)
{
    std::ifstream in(path);
    if (!in)
        return false;
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("# ", 0) == 0) {
            const std::string body = line.substr(2);
            const auto sp = body.find(' ');
            if (sp != std::string::npos) {
                const std::string k = body.substr(0, sp);
                try {
                    out->stats[k] = std::stoll(body.substr(sp + 1));
                } catch (...) {
                }
            }
            continue;
        }
        const auto p = split(line);
        if (p.size() < 5 || p[0] == "idx")
            continue;
        Decision d;
        d.oid = std::stoi(p[1]);
        d.verdict = std::stoi(p[2]);
        d.sim = std::stof(p[3]);
        d.cand = std::stoi(p[4]);
        out->decisions.push_back(d);
    }
    return true;
}

void writeEmit(const std::string& path,
               const std::vector<Decision>& dec,
               const std::map<std::string, long long>& stats)
{
    std::ofstream out(path);
    out << "# policy " << (stats.count("claims") ? "S2" : "S0") << "\n";
    for (const auto& kv : stats)
        out << "# " << kv.first << " " << kv.second << "\n";
    out << "idx,oid,verdict,sim,cand\n";
    for (std::size_t i = 0; i < dec.size(); ++i) {
        char sim[32];
        std::snprintf(sim, sizeof(sim), "%.8f", dec[i].sim);
        out << i << "," << dec[i].oid << "," << dec[i].verdict << ","
            << sim << "," << dec[i].cand << "\n";
    }
}

int compareDecisions(const std::vector<Decision>& mine,
                     const std::vector<Decision>& ref,
                     const std::vector<ReIdRow>& events,
                     const char* label, bool verbose)
{
    if (mine.size() != ref.size()) {
        std::printf("%s: decision count %zu != %zu\n", label, mine.size(),
                    ref.size());
        return 1;
    }
    int bad = 0, shown = 0;
    float maxD = 0.0f;
    for (std::size_t i = 0; i < mine.size(); ++i) {
        const float ds = std::fabs(mine[i].sim - ref[i].sim);
        maxD = std::max(maxD, ds);
        const bool mismatch = mine[i].oid != ref[i].oid
                              || mine[i].verdict != ref[i].verdict
                              || mine[i].cand != ref[i].cand || ds > 1e-3f;
        if (mismatch) {
            ++bad;
            if (verbose && shown < 20) {
                std::printf("  mismatch idx=%d tid=%d ref=oid %d verdict %d "
                            "sim %.5f cand %d  mine=oid %d verdict %d "
                            "sim %.5f cand %d\n",
                            int(i), events[i].tid, ref[i].oid,
                            ref[i].verdict, ref[i].sim, ref[i].cand,
                            mine[i].oid, mine[i].verdict, mine[i].sim,
                            mine[i].cand);
                ++shown;
            }
        }
    }
    std::printf("%s: %d / %zu decision mismatches (max |dsim| %.6f)\n",
                label, bad, mine.size(), double(maxD));
    return bad;
}

} // namespace

int main(int argc, char** argv)
{
    std::string dump, csv, emit, ref, decisions, mode = "both";
    int prefilter = 16;
    // v3 tunables for the acceptance sweep; negative keeps v3Defaults().
    float v3SingleCos = -1.0f;
    float v3TwoCos = -1.0f;
    int v3Provisional = -1;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string {
            return i + 1 < argc ? argv[++i] : std::string();
        };
        if (a == "--dump")
            dump = next();
        else if (a == "--csv")
            csv = next();
        else if (a == "--emit")
            emit = next();
        else if (a == "--decisions")
            decisions = next();
        else if (a == "--ref")
            ref = next();
        else if (a == "--prefilter")
            prefilter = std::stoi(next());
        else if (a == "--v3-single-cos")
            v3SingleCos = std::stof(next());
        else if (a == "--v3-two-cos")
            v3TwoCos = std::stof(next());
        else if (a == "--v3-provisional")
            v3Provisional = std::stoi(next());
        else if (a == "--mode")
            mode = next();
        else {
            std::printf(
                "usage: %s --dump PREFIX --csv RUN.csv [--emit OUT] "
                "[--decisions OUT] [--ref PY] [--prefilter N] "
                "[--v3-single-cos F] [--v3-two-cos F] [--v3-provisional N] "
                "[--mode s0|s2|mig|v3|both]\n",
                argv[0]);
            return 2;
        }
    }
    if (dump.empty() || csv.empty()) {
        std::printf("--dump and --csv are required\n");
        return 2;
    }

    std::vector<ReIdRow> events;
    std::vector<LifeRow> life;
    std::vector<Embedding> embs;
    std::vector<ORow> oRows;
    if (!loadReid(dump + ".reid.csv", &events)
        || !loadLife(dump + ".life.csv", &life)
        || !loadEmbs(dump + ".emb.bin", events.size(), &embs)
        || !loadRunCsv(csv, &oRows)) {
        std::printf("could not load the dump at prefix %s\n", dump.c_str());
        return 1;
    }
    const auto lifeSorted = sortedLife(life);
    std::printf("events=%zu tracked_rows=", events.size());
    {
        std::size_t n = 0;
        for (const ORow& o : oRows)
            n += o.phase == "tracked" ? 1 : 0;
        std::printf("%zu life=%zu\n", n, lifeSorted.size());
    }

    int failures = 0;
    const bool doS0 = mode == "s0" || mode == "both";
    const bool doS2 = mode == "s2" || mode == "both";
    const bool doMig = mode == "mig";
    const bool doV3 = mode == "v3";

    if (doS0) {
        ReIdRegistry reg;   // M5 defaults, claims off
        std::vector<double> us;
        const auto dec = replay(events, embs, lifeSorted, &reg, &us);
        if (!decisions.empty())
            writeDecisions(decisions, events, dec);

        int badVerdict = 0, badOid = 0, badCand = 0, badSim = 0;
        float maxD = 0.0f;
        for (std::size_t i = 0; i < events.size(); ++i) {
            if (dec[i].verdict != events[i].verdict)
                ++badVerdict;
            if (dec[i].oid != events[i].oid)
                ++badOid;
            if (dec[i].cand != events[i].cand)
                ++badCand;
            const float ds = std::fabs(dec[i].sim - events[i].sim);
            maxD = std::max(maxD, ds);
            if (ds > 1e-3f)
                ++badSim;
        }
        const auto ann = buildAnnotations(events, dec, oRows);
        int annBad = 0, annTotal = 0, annShown = 0;
        for (const ORow& o : oRows) {
            if (o.phase != "tracked")
                continue;
            ++annTotal;
            const long long k = (static_cast<long long>(o.loop) << 40)
                                | (static_cast<long long>(o.seq) << 20)
                                | static_cast<long long>(o.track);
            const auto it = ann.find(k);
            const int a = it == ann.end() ? 0 : it->second;
            if (a != o.oid) {
                ++annBad;
                if (annShown < 15) {
                    std::printf("  ann mismatch loop=%d seq=%d track=%d "
                                "csv=%d replay=%d\n",
                                o.loop, o.seq, o.track, o.oid, a);
                    ++annShown;
                }
            }
        }
        std::printf("== S0 parity gate (production ReIdRegistry) ==\n");
        std::printf("verdict mismatches      : %d\n", badVerdict);
        std::printf("objectId mismatches     : %d\n", badOid);
        std::printf("similarity mismatches   : %d (max |delta| %.6f)\n",
                    badSim, double(maxD));
        std::printf("candidateId mismatches  : %d\n", badCand);
        std::printf("CSV annotation mismatches: %d / %d tracked rows\n",
                    annBad, annTotal);
        const bool ok = badVerdict == 0 && badOid == 0 && badSim == 0
                        && badCand == 0 && annBad == 0;
        std::printf("GATE                    : %s\n",
                    ok ? "PASS" : "FAIL");
        failures += ok ? 0 : 1;

        // Same measurement as the MIG path: per-observe wall time, so the
        // two galleries are compared on identical embeddings with one timer.
        std::vector<double> s = us;
        std::sort(s.begin(), s.end());
        const auto pct = [&s](double p) {
            if (s.empty())
                return 0.0;
            return s[std::size_t(p * double(s.size() - 1))];
        };
        std::printf("observe latency us (EMA): p50 %.1f  p95 %.1f  p99 %.1f"
                    "  max %.1f\n",
                    pct(0.50), pct(0.95), pct(0.99),
                    s.empty() ? 0.0 : s.back());
    }

    if (doS2) {
        ReIdConfig cfg;
        cfg.lifecycleClaims = true;
        ReIdRegistry reg(cfg);
        const auto dec = replay(events, embs, lifeSorted, &reg);
        const auto st = reg.ownershipStats();
        long long oids = 0;
        for (const Decision& d : dec)
            oids = std::max(oids, static_cast<long long>(d.oid));

        std::map<std::string, long long> stats;
        stats["claims"] = 1;
        stats["events"] = static_cast<long long>(events.size());
        stats["oids"] = oids;
        stats["claims_end"] = st.claims;
        stats["refusals"] = st.refusals;
        stats["refuse_high"] = st.highCosineRefusals;
        stats["takeovers"] = st.takeovers;
        stats["violations"] = st.violations;
        stats["over_cap_keeps"] = st.overCapKeeps;

        std::printf("== S2 replay (claims on) ==\n");
        for (const auto& kv : stats)
            std::printf("%-16s: %lld\n", kv.first.c_str(), kv.second);

        // Self-check: a dump produced with claims ON carries its own S2
        // decisions; the replay must reproduce them exactly. On a claims-OFF
        // dump (Phase 8A) these comparisons are expected to differ and are
        // therefore only printed, not gated — use --ref for that case.
        int selfVerdict = 0, selfOid = 0, selfCand = 0, selfSim = 0;
        for (std::size_t i = 0; i < events.size(); ++i) {
            selfVerdict += dec[i].verdict != events[i].verdict ? 1 : 0;
            selfOid += dec[i].oid != events[i].oid ? 1 : 0;
            selfCand += dec[i].cand != events[i].cand ? 1 : 0;
            selfSim += std::fabs(dec[i].sim - events[i].sim) > 1e-3f ? 1 : 0;
        }
        const auto ann = buildAnnotations(events, dec, oRows);
        int selfAnn = 0, selfAnnTotal = 0;
        for (const ORow& o : oRows) {
            if (o.phase != "tracked")
                continue;
            ++selfAnnTotal;
            const long long k = (static_cast<long long>(o.loop) << 40)
                                | (static_cast<long long>(o.seq) << 20)
                                | static_cast<long long>(o.track);
            const auto it = ann.find(k);
            const int a = it == ann.end() ? 0 : it->second;
            selfAnn += a != o.oid ? 1 : 0;
        }
        std::printf("vs dump rows            : verdict %d, oid %d, sim %d, "
                    "cand %d, annotation %d / %d\n",
                    selfVerdict, selfOid, selfSim, selfCand, selfAnn,
                    selfAnnTotal);

        if (!emit.empty()) {
            writeEmit(emit, dec, stats);
            std::printf("wrote %s\n", emit.c_str());
        }
        if (!ref.empty()) {
            EmitFile py;
            if (!loadEmit(ref, &py)) {
                std::printf("could not load reference emit %s\n",
                            ref.c_str());
                ++failures;
            } else {
                failures += compareDecisions(dec, py.decisions, events,
                                             "S2 vs python", true) == 0
                                ? 0
                                : 1;
                for (const char* k : {"oids", "claims_end", "refusals",
                                      "refuse_high", "takeovers",
                                      "violations"}) {
                    if (!py.stats.count(k))
                        continue;
                    const long long mine = stats.count(k) ? stats[k] : -1;
                    if (mine != py.stats[k]) {
                        std::printf("S2 stat %s: mine %lld ref %lld\n", k,
                                    mine, py.stats[k]);
                        ++failures;
                    }
                }
            }
        }
    }

    if (doMig) {
        // The exact combined configuration under test. Values are
        // experimental — the reference Python bench validated the semantics;
        // this block drives the production registry on the same stream.
        ReIdConfig cfg;
        cfg.galleryMode = GalleryMode::MultiImage;
        cfg.prototypesPerId = 8;
        cfg.scoreTopK = 2;
        cfg.matchThreshold = 0.76f;
        cfg.uncertainThreshold = 0.66f;
        cfg.qualityGate = 0.5f;
        cfg.noveltyCos = 0.02f;
        cfg.maxObjects = 500;
        cfg.ttlMs = 7200000;
        cfg.activeWindowMs = 120000;
        cfg.scorePrefilter = prefilter;
        ReIdRegistry reg(cfg);
        std::vector<double> us;
        const auto dec = replay(events, embs, lifeSorted, &reg, &us);
        const auto gs = reg.galleryStats();
        if (!decisions.empty())
            writeDecisions(decisions, events, dec);

        long long oids = 0, nMatched = 0, nNew = 0, nUncertain = 0;
        std::map<int, long long> newPerLoop;
        for (std::size_t i = 0; i < dec.size(); ++i) {
            oids = std::max(oids, static_cast<long long>(dec[i].oid));
            if (dec[i].verdict == 1) {
                ++nMatched;
            } else if (dec[i].verdict == 2) {
                ++nUncertain;
            } else {
                ++nNew;
                ++newPerLoop[events[i].loop];
            }
        }

        std::printf("== MIG replay (MultiImage, K=8, top-2, match .76, "
                    "uncertain .66, qgate .5, novelty .02, cap 500, "
                    "ttl 2h, prefilter %d) ==\n",
                    prefilter);
        std::printf("events                  : %zu\n", dec.size());
        std::printf("object ids              : %lld\n", oids);
        std::printf("new (verdict New)       : %lld\n", nNew);
        std::printf("matched                 : %lld\n", nMatched);
        std::printf("uncertain               : %lld\n", nUncertain);
        std::printf("evicted_ttl             : %d\n", gs.evictedTtl);
        std::printf("evicted_cap             : %d\n", gs.evictedCap);
        std::printf("over_cap_keeps          : %d\n", gs.overCapKeeps);
        std::printf("admitted                : %d\n", gs.admitted);
        std::printf("refreshed               : %d\n", gs.refreshed);
        std::printf("quality_rejects         : %d\n", gs.qualityRejects);
        std::printf("replaced                : %d\n", gs.replaced);
        std::printf("scored                  : %d\n", gs.scored);
        std::printf("prefiltered             : %d\n", gs.prefiltered);
        for (const auto& kv : newPerLoop)
            std::printf("new in loop %d           : %lld\n", kv.first,
                        kv.second);
        if (!us.empty()) {
            const double mx = *std::max_element(us.begin(), us.end());
            std::printf("observe latency us      : p50 %.1f  p95 %.1f  p99 %.1f  "
                        "max %.1f\n",
                        percentile(us, 0.50), percentile(us, 0.95),
                        percentile(us, 0.99), mx);
        }
        if (!decisions.empty())
            std::printf("wrote %s\n", decisions.c_str());
    }

    if (doV3) {
        // v3 acceptance defaults: match .76, uncertain .66,
        // TTL 2 h, 512 identities, 32 views, 96 MiB. Only the score
        // prefilter follows the CLI so the scan budget matches MIG.
        ReIdConfig cfg = ReIdRegistry::v3Defaults();
        cfg.scorePrefilter = prefilter;
        if (v3SingleCos >= 0.0f)
            cfg.v3AdoptSingleObsCos = v3SingleCos;
        if (v3TwoCos >= 0.0f)
            cfg.v3AdoptTwoObsCos = v3TwoCos;
        if (v3Provisional > 0)
            cfg.v3ProvisionalObs = v3Provisional;
        ReIdRegistry reg(cfg);
        std::vector<double> us;
        // The consumer ticks once per frame; replay does the same on the
        // decision clock so promotion/reclamation/merge actually run.
        const auto dec = replay(events, embs, lifeSorted, &reg, &us, true);
        const auto gs = reg.galleryStats();
        if (!decisions.empty())
            writeDecisions(decisions, events, dec);

        // "New" must mean an identity that did not exist before: a decision
        // with no ID yet (waiting for evidence) is not a creation.
        long long oids = 0, nMatched = 0, nUncertain = 0, nPending = 0;
        long long newAfterFirstLoop = 0;
        const int firstLoop = events.empty() ? 0 : events.front().loop;
        int lastLoop = firstLoop;
        std::map<int, std::set<int>> idsByLoop;
        std::map<int, long long> createdPerLoop;
        std::map<int, int> firstLoopOfId;
        for (std::size_t i = 0; i < dec.size(); ++i) {
            const int loop = events[i].loop;
            lastLoop = loop;
            oids = std::max(oids, static_cast<long long>(dec[i].oid));
            if (dec[i].oid > 0) {
                idsByLoop[loop].insert(dec[i].oid);
                if (firstLoopOfId.emplace(dec[i].oid, loop).second) {
                    ++createdPerLoop[loop];
                    if (loop > firstLoop)
                        ++newAfterFirstLoop;
                }
            }
            if (dec[i].verdict == 1) {
                ++nMatched;
            } else if (dec[i].verdict == 2) {
                ++nUncertain;
            } else if (dec[i].oid == 0) {
                ++nPending;
            }
        }
        const long long newGate = std::max(0, lastLoop - firstLoop);

        std::printf("== v3 replay (identity gallery, match .76, uncertain "
                    ".66, ttl 2h, 512 ids, 32 views, 96 MiB, prefilter %d, "
                    "single-obs %.3f, two-obs %.3f, provisional %d) ==\n",
                    prefilter, double(cfg.v3AdoptSingleObsCos),
                    double(cfg.v3AdoptTwoObsCos), cfg.v3ProvisionalObs);
        std::printf("events                  : %zu\n", dec.size());
        std::printf("object ids (max)        : %lld\n", oids);
        std::printf("identities created      : %lld\n",
                    static_cast<long long>(firstLoopOfId.size()));
        std::printf("new after loop 0        : %lld (gate <= %lld)\n",
                    newAfterFirstLoop, newGate);
        std::printf("matched                 : %lld\n", nMatched);
        std::printf("uncertain               : %lld\n", nUncertain);
        std::printf("pending (no id yet)     : %lld\n", nPending);
        std::printf("provisional created     : %d\n", gs.v3ProvisionalCreated);
        std::printf("promoted                : %d\n", gs.v3Promoted);
        std::printf("reclaimed               : %d\n", gs.v3Reclaimed);
        std::printf("merged                  : %d\n", gs.v3Merged);
        std::printf("admitted                : %d\n", gs.v3Admitted);
        std::printf("refreshed               : %d\n", gs.v3Refreshed);
        std::printf("dirty                   : %d\n", gs.v3Dirty);
        std::printf("cooldown                : %d\n", gs.v3Cooldown);
        std::printf("budget evictions        : %d\n", gs.v3BudgetEvictions);
        std::printf("identities (end)        : %d\n", gs.identities);
        std::printf("gallery bytes           : %llu\n",
                    static_cast<unsigned long long>(gs.bytes));
        for (const auto& kv : createdPerLoop)
            std::printf("created in loop %d      : %lld\n", kv.first,
                        kv.second);
        for (const auto& kv : idsByLoop)
            std::printf("ids active in loop %d   : %zu\n", kv.first,
                        kv.second.size());
        if (!us.empty()) {
            const double mx = *std::max_element(us.begin(), us.end());
            std::printf("observe latency us      : p50 %.1f  p95 %.1f  "
                        "p99 %.1f  max %.1f\n",
                        percentile(us, 0.50), percentile(us, 0.95),
                        percentile(us, 0.99), mx);
        }
        if (!decisions.empty())
            std::printf("wrote %s\n", decisions.c_str());
        failures += newAfterFirstLoop <= newGate ? 0 : 1;
    }

    std::printf("%s\n", failures == 0 ? "REPLAY OK" : "REPLAY FAILED");
    return failures == 0 ? 0 : 1;
}
