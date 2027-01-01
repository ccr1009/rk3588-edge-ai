#!/usr/bin/env python3
"""RK3588 实验机专用。独立网络下使用本地 MJPEG 客户端做持续收流测试。"""
import argparse
import http.client
import json
import os
from pathlib import Path
import signal
import statistics
import subprocess
import time
from urllib.request import urlopen

from bench_dashboard_pipeline import check_board, summarize


def dma_usage(pid):
    """只统计此进程可见、含 size 和导出器信息的 DMA-BUF，按 inode 去重。"""
    buffers = {}
    for path in Path(f"/proc/{pid}/fdinfo").iterdir():
        try:
            fields = dict(line.split(":", 1) for line in path.read_text().splitlines() if ":" in line)
            if "exp_name" in fields and "size" in fields and "ino" in fields:
                buffers[int(fields["ino"])] = int(fields["size"])
        except (FileNotFoundError, ProcessLookupError, ValueError):
            continue
    if not buffers:
        return {}
    return dict(dmabuf_count=len(buffers), dmabuf_mib=sum(buffers.values()) / 2**20)


def monitor(proc, folder, duration):
    start = time.monotonic()
    while True:
        try:
            stream = urlopen("http://127.0.0.1:18090/stream", timeout=5)
            break
        except OSError:
            if proc.poll() is not None or time.monotonic() - start > 10:
                raise
            time.sleep(.05)
    start = time.monotonic()
    last = 0
    next_sample = 0
    next_report = 0
    ticks = os.sysconf("SC_CLK_TCK")
    with stream, (folder / "samples.jsonl").open("x") as samples, (folder / "client.txt").open("x") as frames:
        while time.monotonic() - start < duration:
            if stream.readline() != b"--frame\r\n":
                raise ValueError("missing boundary")
            headers = http.client.parse_headers(stream)
            fid, size = int(headers["X-Frame-Id"]), int(headers["Content-Length"])
            data = stream.read(size)
            if (fid <= last or len(data) != size or data[:2] != b"\xff\xd8"
                    or data[-2:] != b"\xff\xd9" or stream.read(2) != b"\r\n"):
                raise ValueError(f"bad JPEG or out of order: {fid}")
            last = fid
            print(fid, size, file=frames)
            if fid in (100, 267, 268, 30000, 54000):
                (folder / f"{fid}.jpg").write_bytes(data)
            now = time.monotonic() - start
            if now >= next_sample:
                fields = Path(f"/proc/{proc.pid}/stat").read_text().rsplit(")", 1)[1].split()
                row = dict(seconds=round(now, 3), fid=fid,
                           cpu_s=(int(fields[11]) + int(fields[12])) / ticks,
                           rss_mib=int(fields[21]) * os.sysconf("SC_PAGE_SIZE") / 2**20,
                           temp_c=check_board())
                row.update(dma_usage(proc.pid))
                print(json.dumps(row), file=samples, flush=True)
                next_sample += 5
                if now >= next_report:
                    print(row, flush=True)
                    next_report += 300


def resources(folder, duration):
    with (folder / "samples.jsonl").open() as f:
        samples = [json.loads(line) for line in f]
    first, last = samples[0], samples[-1]
    cpu = (last["cpu_s"] - first["cpu_s"]) / (last["seconds"] - first["seconds"])
    report = dict(cpu_cores=cpu, sampled_max_temp_c=max(s["temp_c"] for s in samples),
                  sampled_peak_rss_mib=max(s["rss_mib"] for s in samples))
    if all("dmabuf_mib" in s for s in samples):
        report.update(sampled_peak_dmabuf_mib=max(s["dmabuf_mib"] for s in samples),
                      sampled_peak_dmabuf_count=max(s["dmabuf_count"] for s in samples))
    if duration >= 1800:
        def rss(begin, end):
            return statistics.median(s["rss_mib"] for s in samples if begin <= s["seconds"] < end)
        report["rss_5_10_mib"] = rss(300, 600)
        report["rss_last5_mib"] = rss(duration - 300, duration)
        report["rss_delta_mib"] = report["rss_last5_mib"] - report["rss_5_10_mib"]
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="新建结果目录")
    parser.add_argument("--seconds", type=int, default=1800)
    parser.add_argument("--tracker", choices=["greedy", "byte"], default="greedy")
    parser.add_argument("--decoder", choices=["opencv", "mpp"], default="opencv")
    parser.add_argument("--preprocess", choices=["cpu", "center", "rga"], default="cpu")
    parser.add_argument("--npu-io", choices=["float", "prealloc", "int8", "dma"], default="float")
    parser.add_argument("--npu-core", choices=["auto", "0", "1", "2", "all"], default="auto")
    args = parser.parse_args()
    if args.seconds < 30:
        parser.error("至少采集 30 秒")
    duration, folder = args.seconds, args.folder
    folder.mkdir()
    check_board()
    path = folder / "metrics.jsonl"
    cmd = ["taskset", "-c", "4-7", "./build/edgevision_dashboard", "--port", "18090",
           "--video", "data/videos/highway_traffic.mp4",
           "--model", "data/models/yolov8n_dflfree_rk3588_i8.rknn",
           "--tracker", args.tracker, "--pipeline", "async", "--width", "1920", "--height",
           "1080", "--quality", "92", "--metrics-log", str(path)]
    if args.npu_io != "float" or args.npu_core != "auto":
        cmd.extend(["--npu-io", args.npu_io, "--npu-core", args.npu_core])
    if args.decoder != "opencv" or args.preprocess != "cpu":
        cmd.extend(["--decoder", args.decoder, "--preprocess", args.preprocess])
    with (folder / "app.log").open("x") as log:
        proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT)
        try:
            monitor(proc, folder, duration)
        finally:
            proc.send_signal(signal.SIGINT)
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
                raise
    if proc.returncode:
        raise RuntimeError(f"exit {proc.returncode}")
    with path.open() as f:
        sizes = [json.loads(line)["stats"]["jpeg_bytes"] for line in f]
    ids = []
    for line in (folder / "client.txt").read_text().splitlines():
        fid, size = map(int, line.split())
        if size != sizes[fid - 1]:
            raise ValueError(f"size mismatch {fid}")
        ids.append(fid)
    report = summarize(path, "async", len(sizes), 100)
    report.update(tracker=args.tracker, decoder=args.decoder, preprocess=args.preprocess,
                  npu_io=args.npu_io, npu_core=args.npu_core,
                  received=len(ids), first_id=ids[0], last_id=ids[-1],
                  skipped=ids[-1] - ids[0] + 1 - len(ids))
    report.update(resources(folder, duration))
    (folder / "summary.json").write_text(json.dumps(report, indent=2))
    print(report)
    if report.get("rss_delta_mib", 0) > 20:
        raise RuntimeError("RSS growth exceeded 20 MiB")


if __name__ == "__main__":
    main()
