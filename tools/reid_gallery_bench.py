#!/usr/bin/env python3
"""Offline identity-gallery experiment on a repeat_bench dump.

Bench-only tool. It never touches production code: it replays the exact
embedding stream recorded by `evision_repeat_bench --dump PREFIX` through
several gallery policies and reports the same proxy metrics for each.

Inputs (all produced by one bench run):

  PREFIX.reid.csv  one row per embedding decision, in production order
  PREFIX.emb.bin   512 float32 LE per decision (L2-normalized)
  PREFIX.life.csv  Track lifecycle events (kept for reference)
  RUN.csv          the P/O rows of the same run (--out): per-frame boxes,
                   track ids, phases and the production Object ID

Policies replayed on the same stream:

  ema            production ReIdRegistry (single EMA centroid, alpha 0.6)
  mig            multi-image gallery: immutable prototypes, max cosine
  mig-top2       same gallery, score = mean of the two best prototypes
  mig-quality    gallery with crop-quality gated admission + eviction
  mig-confirm    gallery plus a two-observation confirmation for new IDs

Every policy shares match/uncertain thresholds, TTL and cap unless a
variant name says otherwise. "Same person" is a PROXY throughout: the
same clip is looped, so a box at the same within-loop position in
consecutive loops is taken as the same person. These are relative A/B
numbers, not ground-truth accuracy.

No numpy install is performed here; the board already provides it.

Usage:
  python3 tools/reid_gallery_bench.py PREFIX --run RUN.csv
  python3 tools/reid_gallery_bench.py PREFIX --run RUN.csv \
      --from-cpp DECISIONS.csv[,MORE.csv]

`--from-cpp` scores decision files written by `evision_reid_replay
--decisions` (the production C++ registry) with the same annotation and
metrics, so the C++ EMA and MIG runs are compared on identical frames.
"""

import argparse
import csv
import math
import os
import sys
from collections import defaultdict

import numpy as np

K = 512


# ---------------------------------------------------------------- #
# dump loading
# ---------------------------------------------------------------- #
def load_reid(path):
    """PREFIX.reid.csv:
    idx,loop,seq,tsMs,monoMs,trackId,phase,conf,
    cropX,cropY,cropW,cropH,objectId,verdict,sim,candidateId,
    bestId,bestSim,secondId,secondSim,gallerySize,
    otherHolderTrackId,memoObjectId
    """
    rows = []
    with open(path, newline="", encoding="utf-8") as f:
        for line in f:
            p = line.rstrip("\n").split(",")
            if len(p) < 23 or not p[0].isdigit():
                continue
            rows.append(dict(
                idx=int(p[0]), loop=int(p[1]), seq=int(p[2]),
                ts=int(p[3]), mono=int(p[4]), tid=int(p[5]),
                phase=p[6], conf=float(p[7]),
                cx=int(p[8]), cy=int(p[9]), cw=int(p[10]), ch=int(p[11]),
                oid=int(p[12]), verdict=int(p[13]), sim=float(p[14]),
                cand=int(p[15]), best=int(p[16]), bestSim=float(p[17]),
                second=int(p[18]), secondSim=float(p[19]),
                gsize=int(p[20]), other=int(p[21]), memo=int(p[22])))
    return rows


def load_cpp_decisions(path, rows):
    """Decisions written by `evision_reid_replay --mode s0|mig --decisions`.

    Columns: idx,loop,seq,track,oid,verdict,sim,cand. idx is the row index
    into PREFIX.reid.csv, so the stream is scored with the identical
    annotation/metrics code used for the Python policies — the A/B is on the
    same frames, not on a re-implementation.
    """
    decisions = []
    with open(path, newline="", encoding="utf-8") as f:
        r = csv.reader(f)
        next(r, None)   # header
        for rec in r:
            if not rec or len(rec) < 8:
                continue
            idx = int(rec[0])
            if (idx >= len(rows) or rows[idx]["loop"] != int(rec[1])
                    or rows[idx]["seq"] != int(rec[2])
                    or rows[idx]["tid"] != int(rec[3])):
                raise SystemExit("%s: row %d does not line up with the dump"
                                 % (path, idx))
            verdict = int(rec[5])
            decisions.append(dict(oid=int(rec[4]), verdict=verdict,
                                  sim=float(rec[6]),
                                  created=verdict != 1, row=idx))
    if len(decisions) != len(rows):
        raise SystemExit("%s: %d decisions, dump has %d"
                         % (path, len(decisions), len(rows)))
    return decisions


def load_embs(path, n):
    raw = np.fromfile(path, dtype="<f4")
    if raw.size != n * K:
        raise SystemExit("emb.bin size %d != %d events x %d"
                         % (raw.size, n, K))
    return raw.reshape(n, K).astype(np.float32)


def load_frames(path):
    """P/O rows of the run: per-frame boxes with the production Object ID.

    O,loop,frameSeq,trackId,phase,conf,reIdObjectId,reIdState,sim,x,y,w,h
    """
    frames = defaultdict(list)   # (loop, seq) -> rows
    with open(path, newline="", encoding="utf-8-sig") as f:
        for r in csv.reader(f):
            if not r or r[0] != "O" or len(r) < 13:
                continue
            frames[(int(r[1]), int(r[2]))].append(dict(
                loop=int(r[1]), seq=int(r[2]), tid=int(r[3]),
                phase=r[4], conf=float(r[5]), oid=int(r[6]),
                state=r[7], sim=float(r[8]),
                x=float(r[9]), y=float(r[10]),
                w=float(r[11]), h=float(r[12])))
    return frames


def iou(a, b):
    ax0, ay0 = a["x"], a["y"]
    ax1, ay1 = ax0 + a["w"], ay0 + a["h"]
    bx0, by0 = b["x"], b["y"]
    bx1, by1 = bx0 + b["w"], by0 + b["h"]
    iw = min(ax1, bx1) - max(ax0, bx0)
    ih = min(ay1, by1) - max(ay0, by0)
    if iw <= 0 or ih <= 0:
        return 0.0
    inter = iw * ih
    uni = a["w"] * a["h"] + b["w"] * b["h"] - inter
    return inter / uni if uni > 0 else 0.0


# ---------------------------------------------------------------- #
# galleries
# ---------------------------------------------------------------- #
class EmaGallery:
    """Verbatim production ReIdRegistry::observe (claims off)."""

    def __init__(self, cfg):
        self.cfg = cfg
        self.entries = []      # oid, cent, first, last, obs, lastTid, lastSim, unc
        self.next_id = 1

    def prune(self, now):
        ttl = self.cfg["ttl"]
        self.entries = [e for e in self.entries if now - e["last"] <= ttl]
        cap = max(1, self.cfg["cap"])
        while len(self.entries) > cap:
            i = min(range(len(self.entries)),
                    key=lambda k: self.entries[k]["last"])
            del self.entries[i]

    def score(self, emb):
        """(best entry, best sim) with the production strict '>' scan."""
        best, best_sim = None, -1.0
        for e in self.entries:
            s = float(np.float32(np.dot(e["cent"], emb)))
            if s > best_sim:
                best, best_sim = e, s
        return best, best_sim

    def observe(self, emb, now, tid):
        cfg = self.cfg
        self.prune(now)
        best, sim = self.score(emb)
        has = best is not None
        if has and sim >= cfg["match"]:
            a = np.float32(min(max(cfg["alpha"], 0.0), 1.0))
            c = (np.float32(1.0) - a) * best["cent"] + a * emb
            n = math.sqrt(float(np.sum(c.astype(np.float64) ** 2)))
            if n >= 1e-9:
                c = (c * np.float32(1.0 / n)).astype(np.float32)
            best.update(cent=c.astype(np.float32), last=now,
                        obs=best["obs"] + 1, lastTid=tid, lastSim=sim)
            return dict(oid=best["oid"], verdict=1, sim=sim, created=False)
        e = dict(oid=self.next_id, cent=emb.copy(), first=now, last=now,
                 obs=1, lastTid=tid, lastSim=sim if has else 0.0,
                 unc=bool(has and sim >= cfg["uncertain"]))
        self.next_id += 1
        self.entries.append(e)
        self.prune(now)
        return dict(oid=e["oid"], verdict=2 if e["unc"] else 0,
                    sim=e["lastSim"], created=True)


class MigGallery:
    """Multi-image identity gallery.

    One entry owns a small set of immutable prototypes (crops embedded at
    different times / views). The similarity of an entry is the best
    prototype score; a genuinely new view is appended as a prototype
    instead of being blended into an average. That is the structural
    difference from the EMA centroid: no single vector has to represent
    every view of a person.
    """

    def __init__(self, cfg, topk=1, quality=False, margin=0.0):
        self.cfg = cfg
        self.topk = topk
        self.quality = quality
        self.margin = margin
        self.entries = []      # oid, prots[{v,q,last}], mat, first, last, ...
        self.next_id = 1

    def prune(self, now):
        ttl = self.cfg["ttl"]
        self.entries = [e for e in self.entries if now - e["last"] <= ttl]
        cap = max(1, self.cfg["cap"])
        while len(self.entries) > cap:
            i = min(range(len(self.entries)),
                    key=lambda k: self.entries[k]["last"])
            del self.entries[i]

    def entry_score(self, e, emb):
        sims = e["mat"].dot(emb)
        if self.topk <= 1 or len(sims) == 1:
            return float(sims.max())
        take = np.sort(sims)[-self.topk:]
        return float(np.float32(take.sum() / len(take)))

    def score(self, emb):
        """(best entry, best entry sim, second best entry sim)."""
        best, best_sim, second_sim = None, -1.0, -1.0
        for e in self.entries:
            s = self.entry_score(e, emb)
            if s > best_sim:
                second_sim, best, best_sim = best_sim, e, s
            elif s > second_sim:
                second_sim = s
        return best, best_sim, second_sim

    def accepts(self, sim, second):
        if sim < self.cfg["match"]:
            return False
        return self.margin <= 0.0 or second < 0.0 or sim - second >= self.margin

    def match(self, e, emb, now, tid, q, sim):
        self._append(e, emb, now, q)
        e.update(last=now, obs=e["obs"] + 1, lastTid=tid, lastSim=sim)
        return dict(oid=e["oid"], verdict=1, sim=sim, created=False)

    def create(self, emb, now, tid, q, sim, has, prots=None):
        prot_list = prots if prots else [dict(v=emb.copy(), q=q, last=now)]
        e = dict(oid=self.next_id, prots=prot_list,
                 mat=np.stack([p["v"] for p in prot_list]),
                 first=prot_list[0]["last"], last=now,
                 obs=len(prot_list), lastTid=tid,
                 lastSim=sim if has else 0.0,
                 unc=bool(has and sim >= self.cfg["uncertain"]))
        self.next_id += 1
        self.entries.append(e)
        self.prune(now)
        return dict(oid=e["oid"], verdict=2 if e["unc"] else 0,
                    sim=e["lastSim"], created=True)

    def _rebuild(self, e):
        e["mat"] = np.stack([p["v"] for p in e["prots"]])

    def _append(self, e, emb, now, q):
        prots = e["prots"]
        sims = e["mat"].dot(emb)
        near = float(sims.max())
        if near >= 1.0 - self.cfg["novelty"]:
            # Duplicate snapshot of a stored view: refresh its timestamp.
            prots[int(np.argmax(sims))]["last"] = now
            return
        if self.quality and q < self.cfg["qgate"]:
            return
        if len(prots) < self.cfg["k"]:
            prots.append(dict(v=emb.copy(), q=q, last=now))
            self._rebuild(e)
            return
        # Bounded per-ID memory: replace the weakest prototype.
        if self.quality:
            i = min(range(len(prots)),
                    key=lambda k: (prots[k]["q"], prots[k]["last"]))
        else:
            i = min(range(len(prots)), key=lambda k: prots[k]["last"])
        prots[i] = dict(v=emb.copy(), q=q, last=now)
        self._rebuild(e)

    def observe(self, emb, now, tid, q=1.0):
        self.prune(now)
        best, sim, second = self.score(emb)
        has = best is not None
        if has and self.accepts(sim, second):
            return self.match(best, emb, now, tid, q, sim)
        return self.create(emb, now, tid, q, sim, has)


class ConfirmingGallery:
    """Multi-image gallery with a two-observation confirmation.

    A brand-new identity is created only after the same track produced two
    observations that agree with each other (and that match nothing in the
    gallery). A one-off false crop therefore cannot mint an Object ID; the
    cost is that a genuinely new person stays unlabeled for one embedding
    period.
    """

    def __init__(self, cfg, inner):
        self.cfg = cfg
        self.inner = inner
        self.pending = {}      # (loop, tid) -> dict(emb, q, ts)
        self.expire = cfg.get("confirmWindowMs", 5000)

    def observe(self, emb, now, tid, q=1.0, key=None):
        self.inner.prune(now)
        best, sim, second = self.inner.score(emb)
        has = best is not None
        if has and self.inner.accepts(sim, second):
            self.pending.pop(key, None)
            return self.inner.match(best, emb, now, tid, q, sim)
        prev = self.pending.get(key)
        agree = (prev is not None and now - prev["ts"] <= self.expire
                 and float(np.float32(np.dot(prev["emb"], emb)))
                 >= self.cfg["uncertain"])
        if not agree:
            self.pending[key] = dict(emb=emb.copy(), q=q, ts=now)
            return dict(oid=0, verdict=0, sim=sim if has else 0.0,
                        created=False, pending=True)
        # Confirmed: insert with both observations as separate prototypes.
        self.pending.pop(key, None)
        prots = [dict(v=prev["emb"], q=prev["q"], last=prev["ts"]),
                 dict(v=emb.copy(), q=q, last=now)]
        return self.inner.create(emb, now, tid, q, sim, has, prots=prots)


# ---------------------------------------------------------------- #
# replay
# ---------------------------------------------------------------- #
def quality(row):
    """Crop-quality proxy available in the dump: size and detector score."""
    side = min(row["cw"], row["ch"]) / 48.0
    return float(row["conf"] * min(1.0, max(0.1, side)))


BASE = dict(match=0.65, uncertain=0.55, ttl=60000, cap=64, alpha=0.6,
            k=8, novelty=0.02, qgate=0.5, confirmWindowMs=5000)


def make_policy(name):
    cfg = dict(BASE)
    if name == "ema":
        return name, EmaGallery(cfg), cfg
    if name == "ema-ttl15":
        cfg["ttl"] = 15000
        return name, EmaGallery(cfg), cfg
    if name == "ema-ttl2h":
        cfg["ttl"] = 7200000
        return name, EmaGallery(cfg), cfg
    if name == "ema-cap500":
        cfg["cap"] = 500
        return name, EmaGallery(cfg), cfg
    if name == "mig":
        return name, MigGallery(cfg), cfg
    if name == "mig-top2":
        return name, MigGallery(cfg, topk=2), cfg
    if name == "mig-quality":
        return name, MigGallery(cfg, quality=True), cfg
    if name == "mig-confirm":
        return name, ConfirmingGallery(cfg, MigGallery(cfg)), cfg
    if name == "mig-margin":
        return name, MigGallery(cfg, margin=0.02), cfg
    if name == "mig-margin01":
        return name, MigGallery(cfg, margin=0.01), cfg
    if name == "mig-margin03":
        return name, MigGallery(cfg, margin=0.03), cfg
    if name == "mig-margin500":
        cfg["cap"] = 500
        return name, MigGallery(cfg, margin=0.02), cfg
    if name == "mig-q-margin":
        return name, MigGallery(cfg, quality=True, margin=0.02), cfg
    if name == "mig-q-margin500":
        cfg["cap"] = 500
        return name, MigGallery(cfg, quality=True, margin=0.02), cfg
    if name == "mig-k4":
        cfg["k"] = 4
        return name, MigGallery(cfg), cfg
    if name == "mig-k16":
        cfg["k"] = 16
        return name, MigGallery(cfg), cfg
    if name == "mig-ttl2h":
        cfg["ttl"] = 7200000
        return name, MigGallery(cfg), cfg
    if name == "mig-cap500":
        cfg["cap"] = 500
        return name, MigGallery(cfg), cfg
    raise SystemExit("unknown policy " + name)


def replay(rows, embs, policy):
    decisions = []
    for i, row in enumerate(rows):
        emb = embs[i]
        q = quality(row)
        if isinstance(policy, ConfirmingGallery):
            key = (row["loop"], row["tid"])
            r = policy.observe(emb, row["mono"], row["tid"], q, key)
        elif isinstance(policy, MigGallery):
            r = policy.observe(emb, row["mono"], row["tid"], q)
        else:
            r = policy.observe(emb, row["mono"], row["tid"])
        r["row"] = i
        decisions.append(r)
    return decisions


# ---------------------------------------------------------------- #
# per-frame annotation and metrics
# ---------------------------------------------------------------- #
def annotate(frames, rows, decisions):
    """Project each policy decision onto the per-frame O rows.

    Production paints a memo of the last decision of a track until the
    next one, so a decision at sequence s applies to later frames of the
    same track. Mirrors that: per (loop, tid), forward fill.
    """
    per_track = defaultdict(list)   # (loop, tid) -> [(seq, oid, sim, verdict)]
    for row, dec in zip(rows, decisions):
        per_track[(row["loop"], row["tid"])].append(
            (row["seq"], dec["oid"], dec["sim"], dec["verdict"]))
    for v in per_track.values():
        v.sort(key=lambda t: t[0])
    out = {}
    pointer = defaultdict(int)
    for key in sorted(frames):
        for fr in frames[key]:
            tk = (fr["loop"], fr["tid"])
            seqs = per_track.get(tk)
            oid = sim = 0
            verdict = -1
            if seqs:
                p = pointer[tk]
                while p + 1 < len(seqs) and seqs[p + 1][0] <= fr["seq"]:
                    p += 1
                pointer[tk] = p
                if seqs[p][0] <= fr["seq"]:
                    _, oid, sim, verdict = seqs[p]
            out[(fr["loop"], fr["seq"], fr["tid"])] = (oid, sim, verdict)
    return out


def metrics(frames, rows, decisions, ann):
    loops = sorted({k[0] for k in frames})
    obj_ids = {d["oid"] for d in decisions if d["oid"] > 0}
    created = [d for d in decisions if d["created"] and d["oid"] > 0]
    new_by_loop = defaultdict(int)
    for d, row in zip(decisions, rows):
        if d["created"] and d["oid"] > 0:
            new_by_loop[row["loop"]] += 1

    # Duplicate frames: one Object ID on 2+ tracked boxes that are not the
    # same box (production counts Tracked tracks only).
    dup_frames = 0
    for key in sorted(frames):
        by_oid = defaultdict(list)
        for fr in frames[key]:
            oid = ann[(fr["loop"], fr["seq"], fr["tid"])][0]
            if oid > 0 and fr["phase"] == "tracked":
                by_oid[oid].append(fr)
        hard = False
        for frs in by_oid.values():
            if len(frs) < 2:
                continue
            for a in range(len(frs)):
                for b in range(a + 1, len(frs)):
                    if iou(frs[a], frs[b]) < 0.5:
                        hard = True
                        break
                if hard:
                    break
            if hard:
                break
        if hard:
            dup_frames += 1

    # Cross-loop re-attachment proxy: same within-loop position, IoU >= 0.5.
    # frameSequence is cumulative across loops, so compare positions modulo
    # the loop's first sequence number.
    loop_base = {}
    for key in sorted(frames):
        base = loop_base.get(key[0])
        loop_base[key[0]] = key[1] if base is None else min(base, key[1])
    by_loop = defaultdict(list)
    for key in sorted(frames):
        for fr in frames[key]:
            if fr["phase"] == "tracked":
                by_loop[key[0]].append(fr)
    reco = {}
    split_rows = 0
    same_sims, diff_sims = [], []
    for L in loops[1:]:
        pairs = same = 0
        prev = by_loop[L - 1]
        for fr in by_loop[L]:
            fr_rel = fr["seq"] - loop_base[L]
            best_iou, best_fr = 0.0, None
            for pf in prev:
                if abs((pf["seq"] - loop_base[L - 1]) - fr_rel) <= 3:
                    v = iou(fr, pf)
                    if v > best_iou:
                        best_iou, best_fr = v, pf
            if best_iou < 0.5:
                continue
            pairs += 1
            o1 = ann[(fr["loop"], fr["seq"], fr["tid"])][0]
            o2 = ann[(best_fr["loop"], best_fr["seq"], best_fr["tid"])][0]
            sim1 = ann[(fr["loop"], fr["seq"], fr["tid"])][1]
            if o1 > 0 and o1 == o2:
                same += 1
                same_sims.append(sim1)
            elif o1 > 0 and o2 > 0:
                split_rows += 1
                diff_sims.append(sim1)
        reco[L] = (pairs, same)

    # Identity switches under a living track (memo changes).
    switches = 0
    tracks = defaultdict(list)
    for key in sorted(frames):
        for fr in frames[key]:
            if fr["phase"] in ("tracked", "tentative"):
                oid = ann[(fr["loop"], fr["seq"], fr["tid"])][0]
                if oid > 0:
                    tracks[(fr["loop"], fr["tid"])].append(oid)
    for v in tracks.values():
        for a, b in zip(v, v[1:]):
            if a != b:
                switches += 1

    # Recovery proxy: same grid cell, an absence of >= 30 frames, and the
    # ID is the same before and after the gap (intra-loop occlusion/exit).
    cell = defaultdict(list)     # (loop, cell) -> [(seq, oid)]
    for key in sorted(frames):
        for fr in frames[key]:
            oid = ann[(fr["loop"], fr["seq"], fr["tid"])][0]
            if oid > 0:
                c = (int(fr["x"] + fr["w"] / 2) // 64,
                     int(fr["y"] + fr["h"] / 2) // 64)
                cell[(fr["loop"], c)].append((fr["seq"], oid))
    gaps = same_gap = 0
    for v in cell.values():
        v.sort()
        for i in range(1, len(v)):
            if v[i][0] - v[i - 1][0] >= 30:
                gaps += 1
                if v[i][1] == v[i - 1][1]:
                    same_gap += 1

    active_rows = sum(1 for key in frames for fr in frames[key])
    labeled = sum(1 for key in frames for fr in frames[key]
                  if ann[(fr["loop"], fr["seq"], fr["tid"])][0] > 0)
    matched = [d["sim"] for d in decisions if d["verdict"] == 1]

    def mean(v):
        return float(np.mean(v)) if v else 0.0

    return dict(
        oids=len(obj_ids), created=len(created),
        new_by_loop=[new_by_loop.get(L, 0) for L in loops],
        loops=loops, dup_frames=dup_frames,
        reco=reco, split_rows=split_rows,
        switches=switches, gaps=gaps, same_gap=same_gap,
        active_rows=active_rows, labeled=labeled,
        matched_sim=mean(matched), matched_n=len(matched),
        same_sim=mean(same_sims), diff_sim=mean(diff_sims),
        same_n=len(same_sims), diff_n=len(diff_sims))


def print_policy_line(name, m, nframes):
    dup_pct = 100.0 * m["dup_frames"] / max(1, nframes)
    cov = 100.0 * m["labeled"] / max(1, m["active_rows"])
    gap = (100.0 * m["same_gap"] / m["gaps"]) if m["gaps"] else 0.0
    print("%-15s %4d %4d %5d %5.1f%% %6d %6.1f%% %5.1f%%  %s"
          % (name, m["oids"], m["created"], m["dup_frames"], dup_pct,
             m["switches"], gap, cov, fmt_reco(m["reco"], m["loops"])))
    print("                new/loop %s  matched-sim %.3f (n=%d)  "
          "cross-loop sim same %.3f (n=%d) / diff %.3f (n=%d)"
          % (m["new_by_loop"], m["matched_sim"], m["matched_n"],
             m["same_sim"], m["same_n"], m["diff_sim"], m["diff_n"]))
    sys.stdout.flush()


def fmt_reco(reco, loops):
    parts = []
    for L in loops[1:]:
        pairs, same = reco[L]
        parts.append("%.1f" % (100.0 * same / pairs if pairs else 0.0))
    return "/".join(parts)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("prefix", help="dump prefix (PREFIX.reid.csv, PREFIX.emb.bin)")
    ap.add_argument("--run", required=True, help="P/O CSV of the same run")
    ap.add_argument("--from-cpp", default="",
                    help="score decisions files written by "
                         "evision_reid_replay (comma-separated) instead of "
                         "running the Python policies")
    ap.add_argument("--policies", default="ema,mig,mig-top2,mig-quality,"
                                         "mig-confirm,mig-margin,mig-q-margin,"
                                         "mig-k4,mig-k16,ema-ttl15,ema-ttl2h,"
                                         "mig-ttl2h,ema-cap500,mig-cap500")
    args = ap.parse_args()

    rows = load_reid(args.prefix + ".reid.csv")
    embs = load_embs(args.prefix + ".emb.bin", len(rows))
    frames = load_frames(args.run)
    print("events=%d loops=%d frames=%d" %
          (len(rows), len({r["loop"] for r in rows}),
           sum(len(v) for v in frames.values())))
    sys.stdout.flush()

    print("policy          oids new  dupF  dup%%  switch gaps%%  cover  "
          "reco% (per loop)")
    if args.from_cpp:
        for path in args.from_cpp.split(","):
            label = os.path.splitext(os.path.basename(path))[0]
            decisions = load_cpp_decisions(path, rows)
            ann = annotate(frames, rows, decisions)
            print_policy_line(label, metrics(frames, rows, decisions, ann),
                              len(frames))
        return
    for name in args.policies.split(","):
        name, policy, cfg = make_policy(name)
        decisions = replay(rows, embs, policy)
        if name == "ema":
            bad = 0
            for d, row in zip(decisions, rows):
                if (d["oid"] != row["oid"] or d["verdict"] != row["verdict"]
                        or abs(d["sim"] - row["sim"]) > 1e-4):
                    bad += 1
            print("S0 parity vs production dump: %d mismatches of %d"
                  % (bad, len(rows)))
        ann = annotate(frames, rows, decisions)
        print_policy_line(name, metrics(frames, rows, decisions, ann),
                          len(frames))

    print("\nmemory per identity (512-d float32):")
    print("  EMA centroid            %d B" % (K * 4))
    print("  MIG K=8 prototypes      %d B" % (K * 4 * 8))
    print("  500 IDs EMA / MIG       %.2f MB / %.2f MB"
          % (500 * K * 4 / 1e6, 500 * K * 4 * 8 / 1e6))


if __name__ == "__main__":
    main()
