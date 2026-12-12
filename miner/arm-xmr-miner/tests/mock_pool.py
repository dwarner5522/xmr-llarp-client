#!/usr/bin/env python3
"""Mock Monero (CryptoNote JSON-RPC) pool for end-to-end testing of ARM-xmr-miner.

The pool hands out RandomX jobs like a real pool, then rebuilds every submitted
share on its own (blob + nonce) and checks the hash with the reference RandomX
code via build/libaxm_testhash.so (cmake --build build --target axm_testhash).

    python3 tests/mock_pool.py --port 3334 --diff 2000
    ./build/arm-xmr-miner -o 127.0.0.1:3334 -u test
"""

import argparse
import ctypes
import json
import os
import socket
import struct
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
lib = ctypes.CDLL(os.environ.get("AXM_TESTHASH", os.path.join(HERE, "..", "build", "libaxm_testhash.so")))
lib.axm_randomx.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p]
hash_lock = threading.Lock()

stats = {"accepted": 0, "rejected": 0, "reasons": []}


def randomx_hash(seed, data):
    out = ctypes.create_string_buffer(32)
    with hash_lock:
        assert lib.axm_randomx(seed, data, len(data), out) == 0
    return out.raw


class Client(threading.Thread):
    def __init__(self, sock, args):
        super().__init__(daemon=True)
        self.args = args
        self.f = sock.makefile("rwb")
        self.jobs = {}
        self.job_counter = 0
        self.alive = True
        self.ready = False
        self.send_lock = threading.Lock()
        self.seed = os.urandom(32)

    def send(self, obj):
        with self.send_lock:
            self.f.write((json.dumps(obj) + "\n").encode())
            self.f.flush()

    def pusher(self):
        # Pushes a fresh job every --job-interval seconds; every --seed-every jobs the seed changes.
        while self.alive:
            time.sleep(self.args.job_interval)
            if not self.alive or not self.ready:
                continue
            if self.args.seed_every and self.job_counter % self.args.seed_every == 0:
                self.seed = os.urandom(32)
                print("[pool] new seed_hash", flush=True)
            try:
                self.send({"jsonrpc": "2.0", "method": "job", "params": self.job()})
            except OSError:
                break

    def judge(self, msg_id, ok, reason):
        if ok:
            stats["accepted"] += 1
            print(f"[pool] ACCEPT #{stats['accepted']}", flush=True)
            self.send({"id": msg_id, "jsonrpc": "2.0", "error": None, "result": {"status": "OK"}})
        else:
            stats["rejected"] += 1
            stats["reasons"].append(reason)
            print(f"[pool] REJECT: {reason}", flush=True)
            self.send({"id": msg_id, "jsonrpc": "2.0", "error": {"code": -1, "message": reason}})

    def job(self):
        self.job_counter += 1
        t64 = int((2 ** 64 - 1) / self.args.diff)
        t32 = 0xFFFFFFFF // ((2 ** 64 - 1) // t64)
        job = {
            "job_id": f"{self.job_counter:x}",
            "blob": (bytes([16, 16]) + os.urandom(37) + b"\x00\x00\x00\x00" + os.urandom(33)).hex(),
            "target": struct.pack("<I", t32).hex(),
            "seed_hash": self.seed.hex(),
            "height": 3000000 + self.job_counter,
            "algo": "rx/0",
        }
        self.jobs[job["job_id"]] = dict(job, seed=self.seed)
        return job

    def check(self, p):
        job = self.jobs.get(p["job_id"])
        if not job:
            return False, "unknown job"
        blob = bytearray(bytes.fromhex(job["blob"]))
        blob[39:43] = bytes.fromhex(p["nonce"])
        h = randomx_hash(job["seed"], bytes(blob))
        if h.hex() != p["result"]:
            return False, "hash mismatch"
        t32 = struct.unpack("<I", bytes.fromhex(job["target"]))[0]
        t64 = (2 ** 64 - 1) // (0xFFFFFFFF // t32)
        return int.from_bytes(h[24:], "little") < t64, "low difficulty share"

    def run(self):
        threading.Thread(target=self.pusher, daemon=True).start()
        while self.alive:
            try:
                line = self.f.readline()
            except OSError:
                break
            if not line:
                break
            msg = json.loads(line)
            m, mid, params = msg.get("method"), msg.get("id"), msg.get("params")
            if m == "login":
                print(f"[pool] login {params['login']} rigid={params.get('rigid')} agent={params.get('agent')}",
                      flush=True)
                self.send({"id": mid, "jsonrpc": "2.0", "error": None,
                           "result": {"id": "sess1", "job": self.job(), "extensions": ["keepalive"], "status": "OK"}})
                self.ready = True
            elif m == "submit":
                ok, why = self.check(params)
                self.judge(mid, ok, why)
            elif m == "keepalived":
                self.send({"id": mid, "jsonrpc": "2.0", "result": {"status": "KEEPALIVED"}})
        self.alive = False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=3334)
    ap.add_argument("--diff", type=float, default=2000)
    ap.add_argument("--job-interval", type=float, default=15)
    ap.add_argument("--seed-every", type=int, default=0, help="rotate seed_hash every N jobs (0 = never)")
    ap.add_argument("--tls-cert", help="serve TLS with this certificate (PEM)")
    ap.add_argument("--tls-key", help="private key for --tls-cert")
    ap.add_argument("--duration", type=float, default=0, help="exit after N seconds and print a summary")
    args = ap.parse_args()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", args.port))
    srv.listen(4)
    print(f"[pool] listening on 127.0.0.1:{args.port} diff={args.diff}", flush=True)

    ctx = None
    if args.tls_cert:
        import ssl
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(args.tls_cert, args.tls_key)

    def accept_loop():
        while True:
            conn, _ = srv.accept()
            if ctx:
                try:
                    conn = ctx.wrap_socket(conn, server_side=True)
                except OSError as e:
                    print(f"[pool] TLS handshake failed: {e}", flush=True)
                    continue
            Client(conn, args).start()

    threading.Thread(target=accept_loop, daemon=True).start()
    try:
        if args.duration:
            time.sleep(args.duration)
        else:
            while True:
                time.sleep(3600)
    except KeyboardInterrupt:
        pass
    print(f"[pool] SUMMARY accepted={stats['accepted']} rejected={stats['rejected']} "
          f"reasons={sorted(set(stats['reasons']))}", flush=True)


if __name__ == "__main__":
    main()
