"""板端硬件回归。请在独立网络命名空间运行，工作目录和二进制名见 edgevision/README.md。"""
from contextlib import contextmanager
import json
from pathlib import Path
import socket
import subprocess
import sys
import time
from urllib.error import HTTPError, URLError
from urllib.request import urlopen

from check_gateway import check, connect, frame

LED = Path("/sys/class/leds/work")


@contextmanager
def app(name, *args):
    with open(Path(name).name + ".test.log", "wb") as log:
        with subprocess.Popen([name, *args], stdout=log, stderr=subprocess.STDOUT) as proc:
            try:
                yield proc
            finally:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(6)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        raise
                check(proc.returncode == 0, f"{name} exited {proc.returncode}")


def get(path):
    for _ in range(60):
        try:
            with urlopen("http://127.0.0.1:" + path, timeout=2) as response:
                return response.read()
        except HTTPError as err:
            if err.code != 503:
                raise
        except URLError:
            pass
        time.sleep(.1)
    raise RuntimeError(path)


def set_led(mode):
    result = json.loads(get("8088/api/led?mode=" + mode))
    check(result["success"] and result["mode"] == mode, result)


def check_led():
    try:
        set_led("alarm")
        levels = []
        for _ in range(25):
            levels.append(int((LED / "brightness").read_text()))
            time.sleep(.02)
        check(min(levels) == 0 and max(levels) > 0, "LED did not blink")
        print("RPC LED min/max:", min(levels), max(levels))
        for mode in ("off", "on"):
            set_led(mode)
            check((int((LED / "brightness").read_text()) > 0) == (mode == "on"), mode)
        try:
            set_led("bad")
        except HTTPError as err:
            check(err.code == 400, err)
        else:
            raise AssertionError("invalid LED mode accepted")
    finally:
        set_led("heartbeat")
    check("[heartbeat]" in (LED / "trigger").read_text(), "LED not restored")
    check(not Path("/tmp/edgevision_led_alarm.pid").exists(), "blink PID left behind")


def main(cam, dashboard_args):
    check("[heartbeat]" in (LED / "trigger").read_text(), "expected idle heartbeat LED")
    with app("./rpc"):
        check_led()
        for exe in ("./gateway", "./gimbal"):
            with app(exe, cam), connect() as a, connect() as b:
                a.settimeout(8)
                b.settimeout(8)
                first = [frame(a), frame(b)]
                rpc_id = json.loads(get("8088/api/vision"))["frame_id"]
                print(exe, first, "RPC", rpc_id)
                check(rpc_id >= min(first) > 0, "stale frame")
                for client in (a, b):
                    ids = [frame(client) for _ in range(30)]
                    check(ids == sorted(set(ids)), "out of order")
    with app("./preview", cam):
        data = get("8080/snapshot")
        check(data[:2] == b"\xff\xd8" and data[-2:] == b"\xff\xd9", "invalid JPEG")
        print("preview JPEG bytes", len(data))
    with app("./build/edgevision_dashboard", "--cam", cam, *dashboard_args):
        a = json.loads(get("8090/api/stats"))
        time.sleep(.5)
        b = json.loads(get("8090/api/stats"))
        check(b["frame_id"] > a["frame_id"] and a["video"] == cam, "dashboard stuck")
        print("dashboard", a["frame_id"], b["frame_id"])
    # 连接后不发请求，直到进程退出。覆盖 accept 后阻塞在 recv 的情形。
    for exe in ("./gimbal", "./preview"):
        with app(exe, cam) as proc:
            get("8080/snapshot")
            with socket.create_connection(("127.0.0.1", 8080), timeout=2):
                time.sleep(.2)
                proc.terminate()
                proc.wait(6)
        print("idle HTTP peer + SIGTERM", exe, "PASS")
    print("PASS")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2:])
