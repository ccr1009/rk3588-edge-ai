"""板端真实摄像头回归。以独立网络命名空间运行，参数为正式程序、故障程序、设备。"""
import argparse
import contextlib
import os
import socket
import struct
import subprocess
import time

ADDR = ("127.0.0.1", 9000)


def check(value, reason):
    if not value:
        raise RuntimeError(reason)


def connect(timeout=10):
    end = time.monotonic() + timeout
    while True:
        try:
            return socket.create_connection(ADDR, timeout=2)
        except ConnectionRefusedError:
            if time.monotonic() >= end:
                raise
            time.sleep(.01)


def frame(client):
    data = client.recv(248, socket.MSG_WAITALL)
    check(len(data) == 248, "incomplete detection frame")
    seq, count = struct.unpack_from("<II", data)
    check(count <= 10, "invalid bbox_count")
    return seq


@contextlib.contextmanager
def launch(binary, camera, **env):
    with subprocess.Popen([binary, camera], env={**os.environ, **env},
                          stdout=subprocess.DEVNULL) as child:
        try:
            yield child
        finally:
            if child.poll() is None:
                child.terminate()
                try:
                    child.wait(8)
                except subprocess.TimeoutExpired:
                    child.kill()
                    raise


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("gateway")
    p.add_argument("fault")
    p.add_argument("camera")
    args = p.parse_args()
    with socket.socket() as busy:
        busy.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        busy.bind(ADDR)
        busy.listen()
        with launch(args.gateway, args.camera) as proc:
            check(proc.wait(8) == 1, "bind failure must exit 1")
    with launch(args.gateway, "/dev/video-does-not-exist") as proc:
        check(proc.wait(8) == 1, "camera failure must exit 1")
    with launch(args.fault, args.camera, TEST_FAIL_INIT="1") as proc:
        check(proc.wait(8) == 1, "init failure must exit 1")
    with launch(args.fault, args.camera) as proc, connect() as client:
        client.settimeout(8)
        try:
            data = client.recv(248)
        except ConnectionResetError:
            data = b""
        check(not data and proc.wait(8) == 1, "inference error leaked as a detection")
    print("PASS bind, camera, init, inference (zero bytes on failure)")
    with launch(args.gateway, args.camera) as proc, connect() as a, connect() as b, connect() as slow:
        slow.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1024)
        ids = [[], []]
        for i in range(150):
            for history, client in zip(ids, (a, b)):
                seq = frame(client)
                check(not history or seq > history[-1], "non-monotonic stream")
                history.append(seq)
            if i % 15 == 0:
                with connect() as probe:
                    probe.settimeout(.3)
                    check(frame(probe) >= min(h[-1] for h in ids), "stale probe frame")
        check(len(set(ids[0]) & set(ids[1])) >= 140, "streams did not share frames")
        proc.terminate()
        check(proc.wait(8) == 0, "SIGTERM failed")
        print("PASS concurrent streams, stalled peer, 10 short probes, SIGTERM",
              [(len(h), h[0], h[-1]) for h in ids])


if __name__ == "__main__":
    main()
