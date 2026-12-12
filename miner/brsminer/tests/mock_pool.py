#!/usr/bin/env python3
"""Mock mining pool for end-to-end testing of BRSMiner.

The pool builds work exactly like a real pool, then rebuilds every submitted
share on its own (header assembly, merkle root, nonce placement) and checks the
hash with the reference yespower / RandomX code via build/libbrs_testhash.so.

    python3 tests/mock_pool.py --mode btc --algo yespower --port 3333 --diff 0.002
    python3 tests/mock_pool.py --mode cn --port 3334 --diff 2000
    python3 tests/mock_pool.py --mode quantus --port 3335 --diff 200000000
    BRS_PEARLCHECK=/path/to/pearlcheck python3 tests/mock_pool.py --mode pearl --port 3336 --diff 65536
    (BRS_PEARL_DUMP=/path/file.jsonl also appends every submitted Pearl share, job included)
    python3 tests/mock_pool.py --mode verus --port 3337 --diff 0.05
"""

import argparse
import ctypes
import hashlib
import json
import os
import random
import socket
import struct
import subprocess
import tempfile
import threading
import time

YESPOWER = {
    # name: (version, N, r, personalization)
    "yespower": (10, 2048, 32, None),
    "yespowerr16": (10, 4096, 16, None),
    "yespowertide": (10, 2048, 8, None),
    "yespowerurx": (10, 2048, 32, b"UraniumX"),
    "yespowersugar": (10, 2048, 32, b"Satoshi Nakamoto 31/Oct/2008 Proof-of-work is essentially one-CPU-one-vote"),
    "yespowerltncg": (10, 2048, 32, b"LTNCGYES"),
    "yespoweradvc": (10, 2048, 32, b"Let the quest begin"),
    "cpupower": (10, 2048, 32, b"CPUpower: The number of CPU working or available for proof-of-work mining"),
    "yescrypt": (5, 2048, 8, b"Client Key"),
    "yescryptr8": (5, 2048, 8, b"Client Key"),
    "yescryptr16": (5, 4096, 16, b"Client Key"),
    "yescryptr32": (5, 4096, 32, b"WaviBanana"),
}

HERE = os.path.dirname(os.path.abspath(__file__))
lib = ctypes.CDLL(os.path.join(HERE, "..", "build", "libbrs_testhash.so"))
lib.brs_yespower.argtypes = [ctypes.c_int, ctypes.c_uint, ctypes.c_uint, ctypes.c_char_p,
                             ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p]
lib.brs_randomx.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p]
# Quantus shares can be checked with any library exporting brs_qpow (e.g. one
# built from the official qp-poseidon-core crate) via BRS_QPOW_LIB.
qlib = ctypes.CDLL(os.environ["BRS_QPOW_LIB"]) if os.environ.get("BRS_QPOW_LIB") else lib
qlib.brs_qpow.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p]
lib.brs_verushash.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p]

# A real Verus mainnet solution template (version 8, three PBaaS headers).
VERUS_SOLUTION = bytes.fromhex("0800000000030400a3675e5fec30f8f359f8bb418c1df7bcc69e7afcb800a3ad90858dde7170d4cf24c16c7b0e7deec7f31f663d98c61beaf15efef17685b117beafcd8e9a40ce2a1af5b8015c64d39ab44c60ead8317f9f5a9b6c4c26c47743a386d3d68efe0ff719e0bb9aa38e9ca70591af69db64f6415db2479f7de43a8e038a909c5df5d6e33160d1b75509e1e98afbb118bb337b7170fb428438884141bc0120844e0ba6a73452ad6f64e57ebf9d30f024557eb60de2a4f132ba6bc0a8ee39fe53c317b8164b93f0bd42220448608ca075ed8cd4ad003a4aecccebc3054a141d8089b30500000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000ace8404721df1e56d4ac0e17a5569a5ac4262eb0e8392c75e5533e150de497ac")
hash_lock = threading.Lock()

stats = {"accepted": 0, "rejected": 0, "reasons": []}


def dsha(b):
    return hashlib.sha256(hashlib.sha256(b).digest()).digest()


def yespower_hash(algo, data):
    v, n, r, pers = YESPOWER[algo]
    out = ctypes.create_string_buffer(32)
    with hash_lock:
        assert lib.brs_yespower(v, n, r, pers, data, len(data), out) == 0
    return out.raw


def qpow_hash(header, nonce):
    out = ctypes.create_string_buffer(64)
    with hash_lock:
        assert qlib.brs_qpow(header, nonce, out) == 0
    return out.raw


def randomx_hash(seed, data):
    out = ctypes.create_string_buffer(32)
    with hash_lock:
        assert lib.brs_randomx(seed, data, len(data), out) == 0
    return out.raw


class Client(threading.Thread):
    def __init__(self, sock, args):
        super().__init__(daemon=True)
        self.sock = sock
        self.args = args
        self.f = sock.makefile("rwb")
        self.jobs = {}
        self.job_counter = 0
        self.alive = True
        self.ready = False
        self.send_lock = threading.Lock()

    def send(self, obj):
        with self.send_lock:
            self.f.write((json.dumps(obj) + "\n").encode())
            self.f.flush()

    def pusher(self, cn):
        # Pushes a fresh job every --job-interval seconds from its own thread.
        while self.alive:
            time.sleep(self.args.job_interval)
            if not self.alive or not self.ready:
                continue
            try:
                if self.args.mode == "verus":
                    self.v_job()
                elif self.args.mode == "pearl":
                    self.p_job()
                elif self.args.mode == "quantus":
                    self.send({"jsonrpc": "2.0", "method": "job", "params": {"clean_jobs": True, "job": self.q_job()}})
                elif cn:
                    self.send({"jsonrpc": "2.0", "method": "job", "params": self.cn_job()})
                else:
                    self.btc_job()
            except OSError:
                break

    def reply(self, msg_id, result, error=None):
        self.send({"id": msg_id, "result": result, "error": error})

    def judge(self, msg_id, ok, reason, cn):
        if ok:
            stats["accepted"] += 1
            print(f"[pool] ACCEPT #{stats['accepted']}", flush=True)
            self.reply(msg_id, {"status": "OK"} if cn else True)
        else:
            stats["rejected"] += 1
            stats["reasons"].append(reason)
            print(f"[pool] REJECT: {reason}", flush=True)
            if cn:
                self.send({"id": msg_id, "jsonrpc": "2.0", "error": {"code": -1, "message": reason}})
            else:
                self.reply(msg_id, None, [23, reason, None])

    # --- Bitcoin-style stratum ---------------------------------------------
    def btc_job(self, clean=True):
        self.job_counter += 1
        jid = f"{self.job_counter:x}"
        job = {
            "prevhash": os.urandom(32).hex(),
            "coinb1": "01000000010000000000000000000000000000000000000000000000000000000000000000ffffffff20"
                      + os.urandom(8).hex(),
            "coinb2": os.urandom(12).hex() + "ffffffff0100f2052a01000000434104" + os.urandom(16).hex() + "00000000",
            "branches": [os.urandom(32).hex() for _ in range(random.randint(0, 3))],
            "version": "20000000",
            "nbits": "1e0ffff0",
            "ntime": f"{int(time.time()):08x}",
        }
        self.jobs[jid] = job
        self.send({"id": None, "method": "mining.notify",
                   "params": [jid, job["prevhash"], job["coinb1"], job["coinb2"], job["branches"],
                              job["version"], job["nbits"], job["ntime"], clean]})

    def btc_check(self, params):
        _, jid, en2, ntime, nonce_hex = params
        job = self.jobs.get(jid)
        if not job:
            return False, "unknown job"
        coinbase = bytes.fromhex(job["coinb1"] + self.en1 + en2 + job["coinb2"])
        root = dsha(coinbase)
        for b in job["branches"]:
            root = dsha(root + bytes.fromhex(b))
        prev = bytes.fromhex(job["prevhash"])
        prev = b"".join(prev[i:i + 4][::-1] for i in range(0, 32, 4))
        header = (struct.pack("<I", int(job["version"], 16)) + prev + root +
                  struct.pack("<I", int(ntime, 16)) + struct.pack("<I", int(job["nbits"], 16)) +
                  struct.pack("<I", int(nonce_hex, 16)))
        assert len(header) == 80
        h = int.from_bytes(yespower_hash(self.args.algo, header), "little")
        target = int(0xFFFF * 2 ** 208 * 65536 / self.args.diff)
        return (h <= target), f"low difficulty share (hash {h:064x})"

    # --- CryptoNote-style --------------------------------------------------
    def cn_job(self):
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
        self.jobs[job["job_id"]] = job
        return job

    # --- Quantus (QPoW) ----------------------------------------------------
    def q_job(self):
        self.job_counter += 1
        diff = int(self.args.diff)
        job = {
            "job_id": f"{self.job_counter:08x}_{diff}",
            "mining_hash": os.urandom(32).hex(),
            "difficulty": diff,
            "extranonce": self.extranonce.hex(),
            "target": ((2 ** 512 - 1) // diff).to_bytes(64, "big")[:8].hex(),
        }
        self.jobs[job["job_id"]] = job
        return job

    def q_check(self, p):
        job = self.jobs.get(p["job_id"])
        if not job:
            return False, "unknown job"
        nonce = bytes.fromhex(p["nonce"])
        if len(nonce) != 64 or not nonce.startswith(self.extranonce):
            return False, "nonce must be 64 bytes starting with the extranonce"
        h = qpow_hash(bytes.fromhex(job["mining_hash"]), nonce)
        if h.hex() != p["result"]:
            return False, "hash mismatch"
        return int.from_bytes(h, "big") < (2 ** 512 - 1) // job["difficulty"], "low difficulty share"

    # --- Pearl (object dialect) ---------------------------------------------
    # Shares are checked with Pearl's own verifier (verify_plain_proof with the
    # share nbits as override), built from pearl-research-labs/pearl; set
    # BRS_PEARLCHECK to its path.
    def pearl_target(self):
        return (0xFFFF << 208) // int(self.args.diff)

    @staticmethod
    def compact(target):
        size = (target.bit_length() + 7) // 8
        mantissa = target >> (8 * (size - 3)) if size >= 3 else target << (8 * (3 - size))
        if mantissa & 0x800000:
            mantissa >>= 8
            size += 1
        return (size << 24) | mantissa

    def p_job(self):
        self.job_counter += 1
        header = bytearray(os.urandom(76))
        header[72:76] = struct.pack("<I", 0x1d00ffff)  # network nbits (pool share target is separate)
        job = {"job_id": f"{self.job_counter:08x}_{int(self.args.diff)}", "header": header.hex(),
               "target": self.pearl_target().to_bytes(32, "big").hex(), "height": 100000 + self.job_counter,
               "cert_version": 3}
        self.jobs[job["job_id"]] = job
        self.send({"id": None, "method": "mining.notify", "params": job})

    def p_check(self, p):
        job = self.jobs.get(p.get("job_id"))
        if not job:
            return False, "unknown job"
        nbits = self.compact(self.pearl_target())
        with tempfile.NamedTemporaryFile("w", suffix=".b64", delete=False) as f:
            f.write(p["plain_proof"])
            path = f.name
        if os.environ.get("BRS_PEARL_DUMP"):
            with open(os.environ["BRS_PEARL_DUMP"], "a") as d:
                d.write(json.dumps({"job": job, "plain_proof": p["plain_proof"]}) + "\n")
        try:
            r = subprocess.run([os.environ["BRS_PEARLCHECK"], job["header"], str(job["cert_version"]), f"{nbits:08x}", path],
                               capture_output=True, text=True, timeout=60)
        finally:
            os.unlink(path)
        out = (r.stdout + r.stderr).strip()
        print(f"[pool] verifier: {out}", flush=True)
        return r.returncode == 0, out

    # --- Verus (VerusHash 2.2, Zcash-style stratum) -------------------------
    def verus_target(self):
        return int((0x0F0F0F << 232) / self.args.diff)

    def v_job(self):
        self.job_counter += 1
        jid = f"{self.job_counter:x}"
        job = {"version": "04000100", "prev": os.urandom(32).hex(), "merkle": os.urandom(32).hex(),
               "sapling": os.urandom(32).hex(), "time": struct.pack("<I", int(time.time())).hex(),
               "bits": "fd4e0d1b", "solution": VERUS_SOLUTION}
        self.jobs[jid] = job
        self.send({"id": None, "method": "mining.set_target", "params": [f"{self.verus_target():064x}"]})
        self.send({"id": None, "method": "mining.notify",
                   "params": [jid, job["version"], job["prev"], job["merkle"], job["sapling"], job["time"],
                              job["bits"], True, job["solution"].hex()]})

    def v_check(self, params):
        _, jid, ntime, nonce2, sol_hex = params
        job = self.jobs.get(jid)
        if not job:
            return False, "unknown job"
        nonce = self.vnonce1 + bytes.fromhex(nonce2)
        sol = bytes.fromhex(sol_hex)
        if len(nonce) != 32 or ntime != job["time"] or sol[:3] != bytes([0xfd, 0x40, 0x05]) or len(sol) != 1347:
            return False, "malformed submission"
        sol = sol[3:]
        if sol[:-15] != job["solution"][:-15]:
            return False, "solution template was modified"
        header = bytes.fromhex(job["version"] + job["prev"] + job["merkle"] + job["sapling"] + job["time"] + job["bits"]) + nonce
        data = bytearray(header + bytes([0xfd, 0x40, 0x05]) + sol)
        if sol[0] >= 7 and sol[5] > 0:  # canonical hashing (ClearNonCanonicalData)
            if sol[-15:-8] != nonce[:7] or sol[-8:-4] != nonce[20:24]:
                return False, "nonce space does not match the header nonce"
            data[4:100] = bytes(96)
            data[104:140] = bytes(36)
            data[151:215] = bytes(64)
        out = ctypes.create_string_buffer(32)
        with hash_lock:
            lib.brs_verushash(bytes(data), len(data), out)
        h = int.from_bytes(out.raw, "little")
        return h <= self.verus_target(), f"low difficulty share (hash {h:064x})"

    def cn_check(self, p):
        job = self.jobs.get(p["job_id"])
        if not job:
            return False, "unknown job"
        blob = bytearray(bytes.fromhex(job["blob"]))
        blob[39:43] = bytes.fromhex(p["nonce"])
        h = randomx_hash(self.seed, bytes(blob))
        if h.hex() != p["result"]:
            return False, "hash mismatch"
        t32 = struct.unpack("<I", bytes.fromhex(job["target"]))[0]
        t64 = (2 ** 64 - 1) // (0xFFFFFFFF // t32)
        return int.from_bytes(h[24:], "little") < t64, "low difficulty share"

    def run(self):
        cn = self.args.mode in ("cn", "quantus")
        self.extranonce = os.urandom(4)
        self.en1 = os.urandom(4).hex()
        self.seed = os.urandom(32)
        threading.Thread(target=self.pusher, args=(cn,), daemon=True).start()
        while self.alive:
            try:
                line = self.f.readline()
            except OSError:
                break
            if not line:
                break
            msg = json.loads(line)
            m, mid, params = msg.get("method"), msg.get("id"), msg.get("params")
            if m == "mining.authorize" and isinstance(params, dict):  # Pearl object dialect
                print(f"[pool] authorize wallet={params.get('wallet')} worker={params.get('worker')} agent={params.get('agent')}", flush=True)
                self.reply(mid, True)
                self.p_job()
                self.ready = True
            elif m == "mining.submit" and isinstance(params, dict):
                ok, why = self.p_check(params)
                self.judge(mid, ok, why, False)
            elif m == "mining.subscribe" and self.args.mode == "verus":
                self.vnonce1 = os.urandom(4)
                self.reply(mid, ["session1", self.vnonce1.hex()])
            elif m == "mining.authorize" and self.args.mode == "verus":
                print(f"[pool] authorize {params[0]}", flush=True)
                self.reply(mid, True)
                self.v_job()
                self.ready = True
            elif m == "mining.submit" and self.args.mode == "verus":
                ok, why = self.v_check(params)
                self.judge(mid, ok, why, False)
            elif m == "mining.subscribe":
                self.reply(mid, [[["mining.notify", "1"]], self.en1, 4])
            elif m == "mining.extranonce.subscribe":
                self.reply(mid, True)
            elif m == "mining.authorize":
                print(f"[pool] authorize {params[0]}", flush=True)
                self.reply(mid, True)
                self.send({"id": None, "method": "mining.set_difficulty", "params": [self.args.diff]})
                self.btc_job()
                self.ready = True
            elif m == "mining.submit":
                ok, why = self.btc_check(params)
                self.judge(mid, ok, why, False)
            elif m == "login":
                print(f"[pool] login {params['login']} agent={params.get('agent')}", flush=True)
                job = self.q_job() if self.args.mode == "quantus" else self.cn_job()
                self.send({"id": mid, "jsonrpc": "2.0", "error": None,
                           "result": {"id": "sess1", "job": job, "extensions": ["keepalive"], "status": "OK"}})
                self.ready = True
            elif m == "submit":
                ok, why = self.q_check(params) if self.args.mode == "quantus" else self.cn_check(params)
                self.judge(mid, ok, why, True)
            elif m == "keepalived":
                self.send({"id": mid, "jsonrpc": "2.0", "result": {"status": "KEEPALIVED"}})
        self.alive = False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mode", choices=["btc", "cn", "quantus", "pearl", "verus"], default="btc")
    ap.add_argument("--algo", default="yespower")
    ap.add_argument("--port", type=int, default=3333)
    ap.add_argument("--diff", type=float, default=0.002)
    ap.add_argument("--job-interval", type=float, default=15)
    ap.add_argument("--tls-cert", help="serve TLS with this certificate (PEM)")
    ap.add_argument("--tls-key", help="private key for --tls-cert")
    ap.add_argument("--duration", type=float, default=0, help="exit after N seconds and print a summary")
    args = ap.parse_args()

    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", args.port))
    srv.listen(4)
    print(f"[pool] listening on 127.0.0.1:{args.port} mode={args.mode} algo={args.algo} diff={args.diff}",
          flush=True)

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
