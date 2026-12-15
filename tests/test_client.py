"""Unit tests for the client: settings, the miner's arguments and stats, DNS, choosing
an edge and a gateway, the battery check, the router config and the control files."""

import json
import os
import random
import socket
import sys
import tempfile
import threading
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
os.environ["XDG_CONFIG_HOME"] = tempfile.mkdtemp()

from xmrclient import bootstrap, net, power  # noqa: E402
from xmrclient.client import Control, ClientError  # noqa: E402
from xmrclient.ledger import LedgerError, choose  # noqa: E402
from xmrclient.miner import miner_args, parse_stats  # noqa: E402
from xmrclient.router import ACCEPTED_RE, REFUSED_RE, router_ini  # noqa: E402
from xmrclient.settings import Settings, SettingsError  # noqa: E402

from xmrclient.settings import DEFAULTS  # noqa: E402

DEFAULTS_MINER = DEFAULTS["miner"]
PK = {n: f"{n:02x}" * 32 for n in range(1, 5)}


def settings():
    return Settings(Path(tempfile.mkdtemp()) / "settings.json")


class SettingsTests(unittest.TestCase):
    def test_defaults_and_set(self):
        s = settings()
        self.assertFalse(s["consent"])
        self.assertEqual(s["mode"], "fast")
        s.set("cpu_percent", "75")
        s.set("pause_on_battery", "off")
        s.set("bootstrap", "a.signed,b.signed")
        s.save()
        again = Settings(s.path)
        self.assertEqual((again["cpu_percent"], again["pause_on_battery"], again["bootstrap"]), (75, False, ["a.signed", "b.signed"]))
        for key, bad in (("mode", "turbo"), ("cpu_percent", "0"), ("threads", "x"), ("edge", "abc"), ("nope", "1")):
            with self.assertRaises(SettingsError):
                s.set(key, bad)


class MinerTests(unittest.TestCase):
    def test_args(self):
        s = settings()
        a = miner_args(s, "127.0.0.1:3350")
        self.assertEqual(a[a.index("-o") + 1], "127.0.0.1:3350")
        self.assertIn("--cpu-threads-percent", a)
        self.assertNotIn("--randomx-light-mode", a)
        s.set("mode", "light")
        s.set("threads", 3)
        s.set("huge_pages", False)
        a = miner_args(s, "x:1")
        self.assertIn("--randomx-light-mode", a)
        self.assertIn("--disable-huge-pages", a)
        self.assertEqual(a[a.index("-t") + 1], "3")
        self.assertNotIn("--cpu-threads-percent", a)  # threads wins

    @unittest.skipUnless(Path(DEFAULTS_MINER).is_file(), "bin/xmr-llarp-miner isn't built")
    def test_built_miner_accepts_the_args(self):
        """The real binary takes every argument the client passes (it keeps retrying an
        unreachable pool instead of exiting on a bad option)."""
        import subprocess
        import time
        s = settings()
        for mode in ("fast", "light"):
            s.set("mode", mode)
            s.set("huge_pages", mode == "fast")
            s.set("miner_api_port", 21599)
            p = subprocess.Popen(miner_args(s, "127.0.0.1:9"), stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            time.sleep(1.5)
            alive = p.poll() is None
            p.kill()
            out = p.communicate()[0].decode(errors="replace")
            self.assertTrue(alive, out[-500:])

    def test_stats_brsminer(self):
        d = {"hashrate": {"total_10s": 1234.5, "total_60s": 1200},
             "cpu": {"thread_list": [{}, {}, {}, {}]},
             "algorithms": [{"name": "randomx", "pool": {"connected": True}, "shares": {"accepted": 18, "rejected": 1}}]}
        st = parse_stats(d)
        self.assertEqual((st["hashrate_10s"], st["accepted"], st["rejected"], st["threads"], st["connected"]), (1234.5, 18, 1, 4, True))

    def test_stats_arm(self):
        d = {"hashrate": {"total_10s": 300, "total_60s": 290}, "pool": {"connected": True, "shares": {"accepted": 5, "rejected": 0}}}
        st = parse_stats(d)
        self.assertEqual((st["hashrate_10s"], st["accepted"], st["connected"]), (300, 5, True))


class NetTests(unittest.TestCase):
    def test_snode_address(self):
        a = net.snode_address("00" * 32)
        self.assertEqual(a, "y" * 52 + ".snode")
        self.assertEqual(len(net.snode_address(PK[1])), 52 + 6)

    def test_resolve_against_a_fake_server(self):
        srv = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        srv.bind(("127.0.0.1", 0))

        def answer():
            q, addr = srv.recvfrom(512)
            qid = q[:2]
            question = q[12:]
            # header: id, flags (response, no error), 1 question, 1 answer; answer uses a pointer to the name
            resp = qid + bytes.fromhex("8180 0001 0001 0000 0000".replace(" ", "")) + question
            resp += bytes.fromhex("c00c 0001 0001 0000003c 0004") + bytes([10, 67, 0, 9])
            srv.sendto(resp, addr)

        threading.Thread(target=answer, daemon=True).start()
        ip = net.resolve_a("abc.snode", "127.0.0.1", srv.getsockname()[1])
        srv.close()
        self.assertEqual(ip, "10.67.0.9")

    def test_nxdomain_is_none(self):
        q = net.dns_query("x.snode", 7)
        resp = q[:2] + bytes.fromhex("8183") + q[4:]
        self.assertIsNone(net.parse_a(resp, 7))
        self.assertIsNone(net.parse_a(resp, 8))


class LedgerTests(unittest.TestCase):
    VIEW = {"snodes": [{"snode": PK[1], "lease_key": ""}, {"snode": PK[2], "lease_key": "ab"},
                       {"snode": PK[3], "lease_key": ""}]}

    def test_choose(self):
        for seed in range(20):
            edge, gw = choose(self.VIEW, rnd=random.Random(seed))
            self.assertEqual(gw, PK[2])
            self.assertIn(edge, (PK[1], PK[2], PK[3]))
        self.assertEqual(choose(self.VIEW, edge=PK[3]), (PK[3], PK[2]))
        with self.assertRaises(LedgerError):
            choose(self.VIEW, gateway=PK[1])  # not a gateway
        with self.assertRaises(LedgerError):
            choose(self.VIEW, edge=PK[4])  # not active
        with self.assertRaises(LedgerError):
            choose({"snodes": [{"snode": PK[1]}]})  # no gateways


class PowerTests(unittest.TestCase):
    def supply(self, root, name, **files):
        d = Path(root) / name
        d.mkdir()
        for k, v in files.items():
            (d / k).write_text(v + "\n")

    def test_battery(self):
        root = tempfile.mkdtemp()
        self.assertFalse(power.on_battery(root))  # a desktop: no battery
        self.supply(root, "BAT0", type="Battery", status="Discharging")
        self.supply(root, "AC", type="Mains", online="0")
        self.assertTrue(power.on_battery(root))
        (Path(root) / "AC" / "online").write_text("1\n")
        self.assertFalse(power.on_battery(root))
        self.assertFalse(power.on_battery("/nonexistent"))


class RouterTests(unittest.TestCase):
    def test_ini(self):
        s = settings()
        s.set("bootstrap", "/x/a.signed")
        ini = router_ini(s, "/d", PK[1], "/l/lease.json")
        self.assertIn(f"lease-edge={net.snode_address(PK[1])}", ini)
        self.assertIn("lease-file=/l/lease.json", ini)
        self.assertNotIn("lease-gateway", ini)
        self.assertIn(f"lease-gateway={net.snode_address(PK[2])}", router_ini(s, "/d", PK[1], "/l", PK[2]))
        ini = router_ini(s, "/d", PK[1], "/l", PK[2], {PK[2]: "192.168.1.88"})
        self.assertIn(f"peer-address={net.snode_address(PK[2])}=192.168.1.88", ini)
        self.assertNotIn("peer-address", router_ini(s, "/d", PK[1], "/l", PK[2]))
        self.assertIn("add-node=/x/a.signed", ini)
        self.assertNotIn("netid", ini)
        self.assertNotIn("block-bogons", ini)
        s.set("netid", "test")
        s.set("block_bogons", False)
        ini = router_ini(s, "/d", PK[1], "/l")
        self.assertIn("netid=test", ini)
        self.assertIn("block-bogons=false", ini)

    def test_log_patterns(self):
        # what the patched llarpd (G3) logs
        line = "[2026-12-05 16:40:21.639] [info] [4m3s] [lease|llarp/router/lease_gate.cpp:577] edge 6im3p1qxg9xx accepted the lease, until 1796506860"
        self.assertEqual(ACCEPTED_RE.search(line).group(1), "1796506860")
        line = "[warning] [lease|llarp/router/lease_gate.cpp:583] edge 6im3p1qxg9xx refused the lease: the lease has expired"
        self.assertEqual(REFUSED_RE.search(line).group(1), "the lease has expired")


def bencode(v):
    if isinstance(v, int):
        return b"i%de" % v
    if isinstance(v, bytes):
        return b"%d:%s" % (len(v), v)
    if isinstance(v, list):
        return b"l" + b"".join(bencode(x) for x in v) + b"e"
    return b"d" + b"".join(bencode(k) + bencode(v[k]) for k in sorted(v)) + b"e"


def rc(pubkey=bytes(range(32))):
    """A router contact shaped like llarpd's self.signed (keys as llarpd writes them)."""
    return {b"a": [], b"i": b"lokinet", b"k": pubkey, b"n": b"", b"p": bytes(32), b"t": 1797100000000,
            b"v": 0, b"z": bytes(64)}


def write_rc(path, value=None):
    Path(path).write_bytes(bencode(value or rc()))
    return path


class BootstrapTests(unittest.TestCase):
    def test_inspect(self):
        self.assertEqual(bootstrap.inspect(bencode(rc())), [net.snode_address(bytes(range(32)).hex())])
        two = bencode([rc(), rc(bytes(32))])
        self.assertEqual(len(bootstrap.inspect(two)), 2)
        for bad in (b"", b"hello", bencode({b"k": b"short", b"z": b""}), bencode(rc()) + b"junk", bencode([])):
            with self.assertRaises(bootstrap.BootstrapError):
                bootstrap.inspect(bad)

    def test_import_copies_into_the_config_folder(self):
        s = settings()
        src = write_rc(s.home / "Downloads.signed")
        copy, addresses = bootstrap.import_file(src, s.home)
        self.assertEqual(copy.parent, s.home / "bootstrap")
        self.assertEqual(copy.read_bytes(), src.read_bytes())
        src.unlink()  # the setting keeps working after the download is gone
        self.assertTrue(copy.is_file())
        self.assertEqual(bootstrap.import_file(copy, s.home)[0], copy)  # same file, same copy
        with self.assertRaisesRegex(bootstrap.BootstrapError, "can't read"):
            bootstrap.import_file(s.home / "missing.signed", s.home)

    def test_router_ini_lists_it(self):
        s = settings()
        s["bootstrap"] = ["/x/a.signed"]
        self.assertIn("add-node=/x/a.signed", router_ini(s, "/tmp/d", edge="", lease_file="", gateway=""))


class ControlTests(unittest.TestCase):
    def test_refuses_without_consent_or_ledger(self):
        s = settings()
        c = Control(s)
        with self.assertRaisesRegex(ClientError, "agreed"):
            c.check_ready()
        s["consent"] = True
        with self.assertRaisesRegex(ClientError, "ledger_rpc"):
            c.check_ready()
        s["ledger_rpc"] = "http://127.0.0.1:1"
        with self.assertRaisesRegex(ClientError, "bootstrap file first"):
            c.check_ready()
        s["bootstrap"] = [str(s.home / "gone.signed")]
        with self.assertRaisesRegex(ClientError, "is gone"):
            c.check_ready()
        copy, _ = bootstrap.import_file(write_rc(s.home / "dl.signed"), s.home)
        s["bootstrap"] = [str(copy)]
        s["miner"] = "/nonexistent/miner"
        with self.assertRaisesRegex(ClientError, "build.sh"):
            c.check_ready()

    def test_pause_and_status_when_stopped(self):
        s = settings()
        c = Control(s)
        c.set_paused(True)
        self.assertTrue(json.loads((s.home / "control.json").read_text())["paused"])
        self.assertEqual(c.status(), {"running": False})


class LanSnodeTests(unittest.TestCase):
    """The snode running a LAN ledger node is reached at the ledger's address."""

    def test_lan_snode(self):
        import base64
        from unittest import mock
        from xmrclient import ledger
        view = {"snodes": [{"snode": "66" * 32}, {"snode": "c7" * 32}]}
        status = {"validator_info": {"pub_key": {"value": base64.b64encode(bytes.fromhex("66" * 32)).decode()}}}
        with mock.patch.object(ledger.CometRpc, "call", return_value=status):
            self.assertEqual(ledger.lan_snode("192.168.1.88:26667", view), ("66" * 32, "192.168.1.88"))
            self.assertIsNone(ledger.lan_snode("http://8.8.8.8:26667", view))      # public: no
            self.assertIsNone(ledger.lan_snode("http://127.0.0.1:26667", view))    # same machine: no
            self.assertIsNone(ledger.lan_snode("10.0.0.5:26667", {"snodes": [{"snode": "c7" * 32}]}))  # not active


if __name__ == "__main__":
    unittest.main()
