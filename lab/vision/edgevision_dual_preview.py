#!/usr/bin/env python3
"""启动双路检测进程，并把最新的检测图通过本机 HTTP 提供给浏览器。"""

import argparse
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import signal
import subprocess
from tempfile import TemporaryDirectory
import time
from urllib.parse import urlsplit


# ── 网页 → 两路画面分别轮询，离线时清除旧图 ──
PAGE = """<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>EdgeVision 双路检测</title>
<style>
:root { color-scheme: dark; font: 16px/1.45 system-ui, sans-serif; background: #101418; color: #edf4fa; }
main { width: min(1440px, calc(100% - 40px)); margin: 38px auto; }
h1 { margin: 0 0 25px; font-size: clamp(24px, 4vw, 34px); }
.views { display: grid; grid-template-columns: repeat(auto-fit, minmax(min(100%, 420px), 1fr)); gap: 18px; }
.camera { overflow: hidden; border: 1px solid #34404b; border-radius: 12px; background: #18222c; }
header { display: flex; align-items: center; justify-content: space-between; gap: 10px; padding: 13px 16px; }
h2 { font-size: 1rem; margin: 0; }
code, output { font-size: .84rem; color: #a9bbc9; }
output[data-live] { color: #86e5b4; }
.viewport { aspect-ratio: 4 / 3; display: grid; place-items: center; background: #0a0e13; color: #a9bbc9; }
img { width: 100%; height: 100%; object-fit: contain; }
[hidden] { display: none !important; }
.rotate-81 #cam81 img { transform: rotate(180deg); }
</style>
</head>
<body>
<main>
<h1>EdgeVision 双路检测</h1>
<div class="views">
<section class="camera" id="cam81" data-url="/cam/81.jpg">
  <header><h2>相机 A <code>/dev/video81</code></h2><output>等待画面</output></header>
  <div class="viewport"><img alt="相机 A 检测画面" hidden><span>等待板端画面</span></div>
</section>
<section class="camera" id="cam83" data-url="/cam/83.jpg">
  <header><h2>相机 B <code>/dev/video83</code></h2><output>等待画面</output></header>
  <div class="viewport"><img alt="相机 B 检测画面" hidden><span>等待板端画面</span></div>
</section>
</div>
</main>
<script>
for (const camera of document.querySelectorAll(".camera")) {
    const img = camera.querySelector("img");
    const status = camera.querySelector("output");
    const placeholder = camera.querySelector(".viewport span");
    let currentUrl;
    let etag;  // 让服务器判断本次 JPEG 是否已经见过
    async function refresh() {
        const started = performance.now();
        const controller = new AbortController();
        const timer = setTimeout(() => controller.abort(), 1500);
        try {
            const response = await fetch(camera.dataset.url, {
                cache: "no-store", signal: controller.signal,
                headers: etag ? { "If-None-Match": etag } : {},
            });
            if (response.status === 304) return;  // 还是同一张图，等下一次发布
            if (!response.ok) throw new Error("No frame");
            etag = response.headers.get("ETag");
            const nextUrl = URL.createObjectURL(await response.blob());
            img.src = nextUrl;
            img.hidden = false;
            placeholder.hidden = true;
            status.textContent = "实时";
            status.setAttribute("data-live", "");
            if (currentUrl) URL.revokeObjectURL(currentUrl);
            currentUrl = nextUrl;
        } catch {
            etag = undefined;  // 相机恢复时重新取一张完整图
            img.hidden = true;
            placeholder.hidden = false;
            status.textContent = "等待画面";
            status.removeAttribute("data-live");
        } finally {
            clearTimeout(timer);
            setTimeout(refresh, Math.max(0, __POLL_MS__ - (performance.now() - started)));
        }
    }
    refresh();
}
</script>
</body>
</html>
"""
FRAMES = {"/cam/81.jpg": "cam81_live.jpg", "/cam/83.jpg": "cam83_live.jpg"}


# ── HTTP 请求 → 只提供页面和两张新鲜的 JPEG ──
class PreviewServer(ThreadingHTTPServer):
    def __init__(self, port, frames_dir, rotate_81=False, fps=20):
        self.frames_dir = frames_dir
        page = PAGE.replace("<body>", '<body class="rotate-81">') if rotate_81 else PAGE
        self.page = page.replace("__POLL_MS__", str(1000 // (fps * 2))).encode("utf-8")
        super().__init__(("127.0.0.1", port), PreviewHandler)  # 电脑通过 SSH 转发访问


class PreviewHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"  # 两路轮询复用 SSH 转发中的 HTTP 连接
    disable_nagle_algorithm = True  # JPEG 响应头后紧接图像数据
    timeout = 5

    def do_GET(self):
        path = urlsplit(self.path).path
        if path == "/":
            self.send_content(200, "text/html; charset=utf-8", self.server.page)
            return

        filename = FRAMES.get(path)
        if filename is None:
            self.send_content(404, "text/plain; charset=utf-8", b"Not found")
            return

        try:
            with (self.server.frames_dir / filename).open("rb") as frame:
                status = os.fstat(frame.fileno())
                if time.time() - status.st_mtime > 2.0:
                    self.send_content(503, "text/plain; charset=utf-8", b"Waiting for frame")
                    return
                etag = f'"{status.st_ino:x}-{status.st_mtime_ns:x}-{status.st_size:x}"'
                if self.headers.get("If-None-Match") == etag:
                    self.send_content(304, "image/jpeg", b"", etag=etag)
                    return
                body = frame.read()
        except FileNotFoundError:
            self.send_content(503, "text/plain; charset=utf-8", b"Waiting for frame")
            return
        self.send_content(200, "image/jpeg", body, etag=etag)

    def send_content(self, status, content_type, body, *, etag=None):
        try:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            if status != 304:
                self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            if etag is not None:
                self.send_header("ETag", etag)
            self.end_headers()
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass  # 浏览器关闭或超时只影响当前请求

    def log_message(self, format, *args):
        pass  # 轮询时每秒有多条请求，不写重复访问日志


# ── 启动 HTTP 和检测 → 退出时回收检测子进程 ──
def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--binary", type=Path, default=Path(__file__).with_name("edgevision_dual_camera"))
    parser.add_argument("--port", type=int, default=8091)
    parser.add_argument("--fps", type=int, choices=range(1, 31), default=20, help="每路预览发布目标帧率")
    parser.add_argument("--rotate-81", action="store_true", help="将相机 A 的画面旋转 180°")
    args = parser.parse_args()
    binary = args.binary.resolve()
    if not binary.is_file() or not os.access(binary, os.X_OK):
        parser.error(f"检测程序不存在或不可执行: {binary}")

    # 板端优先用内存文件系统，避免预览不断写入 eMMC。
    memory_dir = Path("/dev/shm")
    with TemporaryDirectory(prefix="edgevision-", dir=memory_dir if memory_dir.is_dir() else None) as directory:
        with PreviewServer(args.port, Path(directory), args.rotate_81, args.fps) as server:
            def stop_server(signum, frame):
                raise KeyboardInterrupt

            signal.signal(signal.SIGTERM, stop_server)
            with subprocess.Popen([str(binary), "--preview", directory, str(args.fps)], start_new_session=True) as worker:
                server.timeout = 0.5
                print(f"EdgeVision preview: http://127.0.0.1:{server.server_port}", flush=True)
                try:
                    while worker.poll() is None:
                        server.handle_request()  # 每次等待有上限，定期检查检测进程
                except KeyboardInterrupt:
                    pass
                finally:
                    if worker.poll() is None:
                        worker.terminate()
                        try:
                            worker.wait(timeout=4)
                        except subprocess.TimeoutExpired:
                            worker.kill()
                            worker.wait()
            return worker.returncode


if __name__ == "__main__":
    raise SystemExit(main())
