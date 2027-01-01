#!/usr/bin/env python3
"""核验 --track-log，按段统计同号空档。可选 --gt 需 SciPy 和逐帧人工标注。

标注每帧一行 JSON，frame_id 从 1 开始。cars 是可见 car 列表，每项有 id 和
box=[x1,y1,x2,y2]（输出画布像素）。occluded 是该帧完全遮挡的 GT ID 列表。
只评估给定时间窗，不将轨迹自身的空档当成真实车辆换号。
"""
import argparse
from collections import Counter
import json
import math
from pathlib import Path


def load(path, limit):
    rows = []
    with path.open(encoding="utf-8-sig") as f:
        for i, line in enumerate(f, 1):
            if limit and i > limit:
                break
            row = json.loads(line)
            if row["frame_id"] != i:
                raise ValueError(f"{path} missing or reordered frame {i}")
            rows.append(row)
    if not rows or (limit and len(rows) != limit):
        raise ValueError(f"{path} incomplete log")
    return rows


def audit(rows):
    stages = Counter()
    last, gaps, counts = {}, [], []
    low_runs, pending = [], {}
    previous = set()
    epoch, seq, time_ms = -1, -1, 0
    for r in rows:
        if r["epoch"] != epoch:
            if r["epoch"] != epoch + 1:
                raise ValueError("unexpected epoch")
            epoch, seq, time_ms = r["epoch"], -1, 0
            previous.clear()
        seq += 1
        if r["seq"] != seq or r["t_ms"] < time_ms or r["reset"]:
            raise ValueError(f"timeline/reset at {r['frame_id']}")
        time_ms = r["t_ms"]
        current = set()
        counts.append(len(r["cars"]))
        for c in r["cars"]:
            stage, identity = c["stage"], c["id"]
            high = c["score"] >= r["high"]
            if (stage not in ("high", "low", "created", "unused")
                    or high != (stage in ("high", "created"))
                    or (identity is None) != (stage in ("created", "unused"))
                    or (not high and c["score"] < r["low"])
                    or (stage == "low" and (not r["use_low"] or identity not in previous))):
                raise ValueError(f"invalid association at {r['frame_id']}")
            stages[stage] += 1
            if identity is None:
                continue
            if identity in current or seq == 0:
                raise ValueError(f"duplicate or premature ID at {r['frame_id']}")
            current.add(identity)
            key = epoch, identity
            frame = r["frame_id"]
            # 低分段必须紧接前一帧的确认 ID。仅紧邻下一帧重新高分才算连续接回。
            if stage == "low":
                if key not in pending:
                    pending[key] = dict(epoch=epoch, id=identity, start=frame, ends_high=False)
                    low_runs.append(pending[key])
                pending[key]["end"] = frame
            elif key in pending:
                run = pending.pop(key)
                run["ends_high"] = frame == run["end"] + 1
            if key in last and last[key]+1 < frame:
                gaps.append(dict(epoch=epoch, id=identity, start=last[key]+1, end=frame-1))
            last[key] = frame
        previous = current
    return dict(frames=len(rows), confirmed_ids=len(last), stages=dict(stages),
                candidates_p95=sorted(counts)[math.ceil(.95*len(counts))-1],
                low_run_count=len(low_runs), back_to_high=sum(r["ends_high"] for r in low_runs),
                bridged_frames=sum(r["end"]-r["start"]+1 for r in low_runs if r["ends_high"]),
                low_runs=low_runs,
                gap_count=len(gaps), gap_frames=sum(g["end"]-g["start"]+1 for g in gaps),
                one_frame_gaps=sum(g["start"] == g["end"] for g in gaps), gaps=gaps)


def iou(a, b):
    w = max(0, min(a[2], b[2])-max(a[0], b[0]))
    h = max(0, min(a[3], b[3])-max(a[1], b[1]))
    total = (a[2]-a[0])*(a[3]-a[1]) + (b[2]-b[0])*(b[3]-b[1])
    return w*h / (total-w*h)


def evaluate(rows, truth):
    from scipy.optimize import linear_sum_assignment
    if len(rows) != len(truth):
        raise ValueError("annotation length differs from track log")
    visible = matched = recovered = opportunities = 0
    switches = []
    last, before_hide = {}, {}
    for row, gt in zip(rows, truth):
        det = [d for d in row["cars"] if d["id"] is not None]
        cars = gt["cars"]
        visible += len(cars)
        hidden = set(gt.get("occluded", []))
        ids = {c["id"] for c in cars}
        if len(ids) != len(cars) or hidden & ids:
            raise ValueError(f"ambiguous GT at {gt['frame_id']}")
        if row["seq"] == 0:
            last.clear()
            before_hide.clear()
        # 对完全遮挡前后紧邻的两个可见帧判定恢复；遮挡前须已匹配。
        for key in hidden:
            if key in last and last[key][0] == row["frame_id"] - 1:
                before_hide[key] = last[key][2]
        now = {}
        if det and cars:
            for c in cars:
                x1, y1, x2, y2 = c["box"]
                if not (x2 > x1 and y2 > y1):
                    raise ValueError("invalid GT box")
            overlaps = [[iou(c["box"], d["box"]) for d in det] for c in cars]
            # 低于门槛的边罚分超过整张矩阵能节省的代价，优先最大匹配数。
            cost = [[1-v if v >= .5 else len(cars)+1 for v in line] for line in overlaps]
            for a, b in zip(*linear_sum_assignment(cost)):
                if overlaps[a][b] >= .5:
                    now[cars[a]["id"]] = det[b]["id"]
        matched += len(now)
        for key in list(before_hide):
            if key in hidden:
                continue
            if key in ids:
                opportunities += 1
                recovered += now.get(key) == before_hide[key]
            del before_hide[key]
        for key, identity in now.items():
            if key in last and row["t_ms"] - last[key][1] <= 1000 and identity != last[key][2]:
                switches.append(dict(frame=row["frame_id"], gt=key, old=last[key][2], new=identity))
            last[key] = row["frame_id"], row["t_ms"], identity
    return dict(visible=visible, matched=matched, coverage=matched/visible if visible else None,
                switches=switches, switches_per_1000=1000*len(switches)/visible if visible else None,
                recoveries=recovered, opportunities=opportunities,
                recovery_rate=recovered/opportunities if opportunities else None)


def candidates(rows):
    return [(r["epoch"], r["seq"], r["t_ms"], r["high"],
             [(c["index"], c["box"], c["score"]) for c in r["cars"]]) for r in rows]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", type=Path)
    parser.add_argument("--frames", type=int, help="只看前 N 帧")
    parser.add_argument("--gt", type=Path)
    args = parser.parse_args()
    if args.frames is not None and args.frames <= 0:
        parser.error("--frames must be positive")
    truth = load(args.gt, args.frames) if args.gt else None
    reference = None
    result = {}
    for path in args.logs:
        rows = load(path, args.frames)
        stats = audit(rows)
        current = candidates(rows)
        if reference is not None and current != reference:
            raise ValueError(f"{path}: candidates differ, check input and low threshold")
        reference = current
        if truth is not None:
            stats["gt"] = evaluate(rows, truth)
        result[str(path)] = stats
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
