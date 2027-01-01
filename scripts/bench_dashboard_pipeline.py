#!/usr/bin/env python3
"""板端 highway_traffic.mp4 对照测试。在工程根目录运行，建议用独立网络命名空间。"""
import argparse
import hashlib
import json
import math
import os
from pathlib import Path
import statistics
import subprocess
import time


SERVICES = "edgevision edgevision-dashboard edgevision-dashboard-cam gimbal-tracker edgevision-preview voice-gateway".split()


def check_board():
    state = subprocess.run(["systemctl", "is-active", *SERVICES], stdout=subprocess.PIPE, text=True)
    if len(state.stdout.splitlines()) != len(SERVICES) or any(
            s not in ("inactive", "failed") for s in state.stdout.splitlines()):
        raise RuntimeError("board no longer idle")
    temp = int(Path("/sys/class/thermal/thermal_zone0/temp").read_text()) / 1000
    if temp >= 80:
        raise RuntimeError(f"thermal guard: {temp}")
    return temp


def summarize(path, mode, count, warmup):
    """使用发布间隔计算吞吐。对照摘要只包含应当确定的字段。"""
    times = {k: [] for k in (
        "latency_ms", "capture_ms", "preprocess_ms", "copy_ms", "input_wait_ms",
        "npu_ms", "decode_ms", "postprocess_ms", "track_ms", "draw_ms",
        "encode_wait_ms", "encode_ms", "publish_ms", "interval_ms")}
    digest = hashlib.sha256()
    previous = 0
    i = 0
    with path.open() as src:
        for i, line in enumerate(src, 1):
            row = json.loads(line)
            s = row["stats"]
            epoch, seq = divmod(i - 1, 267)
            ids = [d["track_id"] for d in s["dets"] if d["track_id"] is not None]
            low = s.get("low_tracks", [])
            ids.extend(d["track_id"] for d in low)
            if s.get("low_matches", 0) != len(low) or len(ids) > s["active_tracks"]:
                raise ValueError(f"{path}: frame {i} invalid track count")
            if (row["mode"] != mode or s.get("pipeline", "serial") != mode
                    or s["frame_id"] != i or s["source_seq"] != seq
                    or s["loop_index"] != epoch or s["epoch"] != epoch
                    or s["tracker_reset"] or (seq == 0 and s["active_tracks"])
                    or len(set(ids)) != len(ids) or not s["jpeg_bytes"]
                    or row["published_ms"] <= previous):
                raise ValueError(f"{path}: frame {i} failed validation")
            stable = [s[k] for k in ("frame_id", "epoch", "source_seq", "objects_total",
                                     "objects_3d", "active_tracks", "dropped_cross_class", "dets")]
            if "low_tracks" in s:
                stable.append(low)
            digest.update(json.dumps(stable, sort_keys=True).encode())
            row["interval_ms"] = row["published_ms"] - previous
            previous = row["published_ms"]
            if i > warmup:
                for key, values in times.items():
                    values.append(row[key] if key in row else s[key])
    if i != count:
        raise ValueError(f"{path}: {i} frames, expected {count}")
    result = {"mode": mode, "frames": count, "warmup": warmup,
              "fps": 1000 / statistics.mean(times["interval_ms"]), "digest": digest.hexdigest()}
    for key, values in times.items():
        values.sort()
        result[key] = dict(p50=statistics.median(values),
                           p95=values[math.ceil(.95 * len(values)) - 1], maximum=values[-1])
    return result


def run(args, prefix, mode, media=None, npu=None):
    path = args.output / (prefix + ".jsonl")
    cmd = [str(args.binary), "--port", str(args.port), "--video", "data/videos/highway_traffic.mp4",
           "--model", "data/models/yolov8n_dflfree_rk3588_i8.rknn", "--width", "1920",
           "--height", "1080", "--quality", "92", "--tracker", "byte" if media else "greedy", "--pipeline", mode,
           "--metrics-log", str(path), "--max-frames", str(args.frames)]
    if media:
        check_board()
        decoder, prep = media.split("-")
        cmd.extend(["--decoder", decoder, "--preprocess", prep])
    if npu:
        io, core = npu.split("-")
        cmd.extend(["--npu-io", io, "--npu-core", core])
    samples = []
    next_check = 0
    with (args.output / (prefix + ".log")).open("x") as out:
        proc = subprocess.Popen(cmd, stdout=out, stderr=subprocess.STDOUT)
        start = time.monotonic()
        peak = 0
        try:
            while proc.poll() is None:
                elapsed = time.monotonic() - start
                if elapsed > 30 + args.frames / 5:
                    raise TimeoutError(prefix)
                try:
                    fields = Path(f"/proc/{proc.pid}/stat").read_text().rsplit(")", 1)[1].split()
                    peak = max(peak, int(fields[21]))
                    if media:
                        if elapsed >= next_check:
                            temperature = check_board()
                            next_check += 5
                        samples.append((elapsed, int(fields[11]) + int(fields[12]), temperature))
                except (FileNotFoundError, ProcessLookupError):
                    break
                time.sleep(.25)
            code = proc.wait(timeout=5)
            if code:
                raise subprocess.CalledProcessError(code, cmd)
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
    result = summarize(path, mode, args.frames, args.warmup)
    if npu:
        run_ms = []
        with path.open() as src:
            for line in src:
                stats = json.loads(line)["stats"]
                if stats["npu_io"] != io or stats["npu_core"] != core:
                    raise ValueError(f"{prefix}: unexpected RKNN backend")
                run_ms.append(stats["rknn_run_ms"])
        result.update(npu=npu, rknn_run_p50=statistics.median(run_ms[args.warmup:]))
    if media:
        with path.open() as src:
            for line in src:
                stats = json.loads(line)["stats"]
                if (stats.get("decoder", "opencv") != decoder or stats.get("preprocess", "cpu") != prep
                        or stats["tracker"] != "byte"):
                    raise ValueError(f"{prefix}: unexpected media backend")
        if len(samples) < 2:
            raise ValueError("increase frame count for CPU sampling")
        cpu = (samples[-1][1] - samples[0][1]) / os.sysconf("SC_CLK_TCK")
        result.update(media=media, cpu_cores=cpu/(samples[-1][0]-samples[0][0]),
                      max_temp_c=max(s[2] for s in samples))
    result["affinity"] = sorted(os.sched_getaffinity(0))
    result["sampled_peak_rss_mib"] = peak * os.sysconf("SC_PAGE_SIZE") / 2**20
    (args.output / (prefix + ".json")).write_text(json.dumps(result, indent=2) + "\n")
    print(prefix, round(result["fps"], 3), "FPS", result["latency_ms"], flush=True)
    return result["digest"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="新建结果目录")
    parser.add_argument("--binary", type=Path, default=Path("build/edgevision_dashboard"))
    parser.add_argument("--frames", type=int, default=600)
    parser.add_argument("--warmup", type=int, default=100)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--port", type=int, default=18090)
    group = parser.add_mutually_exclusive_group()
    group.add_argument("--npu", action="store_true", help="固定 MPP/center，比较 RKNN 内存与核配置")
    group.add_argument("--media", action="store_true", help="固定 async + byte，比较解码与预处理组合")
    args = parser.parse_args()
    if not 0 < args.warmup < args.frames or args.rounds < 1:
        parser.error("require 0 < warmup < frames and rounds >= 1")
    args.output.mkdir()
    digests = set()
    if args.npu:
        modes = ["float-auto", "prealloc-auto", "int8-auto", "dma-auto", "int8-all"]
        for i in range(args.rounds):
            offset = (2*i) % len(modes)
            for npu in modes[offset:] + modes[:offset]:
                digests.add(run(args, f"{i + 1}-{npu}", "async", "mpp-center", npu))
        if len(digests) != 1:
            raise ValueError("RKNN detection or tracking mismatch")
        print("RKNN matching digest", digests.pop())
        return
    if args.media:
        modes = ["opencv-cpu", "mpp-cpu", "mpp-center", "opencv-center", "opencv-rga", "mpp-rga"]
        for i in range(args.rounds):
            offset = (2*i) % len(modes)
            for media in modes[offset:] + modes[:offset]:
                digest = run(args, f"{i + 1}-{media}", "async", media)
                if not media.endswith("-rga"):
                    digests.add(digest)
        if len(digests) != 1:
            raise ValueError("CPU/center detection or tracking mismatch")
        print("CPU/center matching digest", digests.pop())
        return
    for i in range(args.rounds):
        for mode in (("serial", "async") if i % 2 == 0 else ("async", "serial")):
            digests.add(run(args, f"{i + 1}-{mode}", mode))
    if len(digests) != 1:
        raise ValueError("serial/async output mismatch, inspect frame logs")
    print("Matching output digest", digests.pop())


if __name__ == "__main__":
    main()
