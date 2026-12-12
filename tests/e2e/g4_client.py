#!/usr/bin/env python3
"""G4 end to end: the desktop client gets its access by mining with its own miner.

The private network is G3's (xmr-llarp-snode/tests/e2e/g3_network.py: 6 patched relays
with lease services inside `unshare -Urn`, a gateway with its stratum proxy, and a plain
service on relay 3). Behind the gateway's proxy, instead of a fake P2Pool, is BRSMiner's
mock pool, which checks every share with the reference RandomX code. The client is the
real thing: `xmrclient.client` run by Control, as the CLI and the window run it. It starts
llarpd, reaches the gateway, runs the lease relay and starts bin/xmr-llarp-miner.

It checks the milestone's "done when": the client connects by mining, stays connected
while mining (several lease periods), and loses access shortly after mining stops
(pause), while the gateway stays reachable.

  python3 tests/e2e/g4_client.py [--snode ../xmr-llarp-snode] [--keep] [--hold 120]
"""

import argparse
import asyncio
import json
import os
import shutil
import signal
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))


def load_g3(snode):
    sys.path.insert(0, str(snode / "tests" / "e2e"))
    import g3_network

    return g3_network


async def run(a, g3, work, procs, results):
    from xmrclient.client import Control
    from xmrclient.settings import Settings

    llarpd = str(a.snode / "llarpd" / "bin" / "llarpd")
    ledgerd = str(a.snode / "ledgerd" / "bin" / "llarp-ledgerd")
    log = g3.log

    # the mock pool (P2Pool's place) checks shares at the proxy's pseudo-share difficulty
    procs.start("pool", [sys.executable, str(ROOT / "miner" / "brsminer" / "tests" / "mock_pool.py"),
                         "--mode", "cn", "--port", "3399", "--diff", str(a.difficulty)])
    net = await g3.start_network(llarpd, ledgerd, work, procs, upstream=("127.0.0.1", 3399),
                                 difficulty=a.difficulty, min_hashrate=a.min_hashrate)
    pk, snode = net["pk"], net["snode"]
    period = g3.LEASE_SECONDS
    log("relays up; letting them mesh")
    await asyncio.sleep(25)

    # the client, configured as a user would with `xmr-llarp-client config`
    s = Settings(work / "cfg" / "settings.json")
    for k, v in {"ledger_rpc": f"http://127.0.0.1:{g3.RPC_PORT}", "netid": g3.CHAIN,
                 "bootstrap": [str(work / "r1" / "self.signed")], "edge": pk[g3.GW if a.edge_is_gateway else g3.EDGE], "gateway": "",
                 "hops": 3, "ifname": "xcl0", "ifaddr": "10.240.0.1/16", "dns": "127.0.0.1:5390",
                 "block_bogons": False, "mode": a.mode, "threads": a.threads, "pause_on_battery": False,
                 "llarpd": llarpd, "miner": str(ROOT / "bin" / "xmr-llarp-miner")}.items():
        s.set(k, v)
    s.save()
    ctl = Control(s)
    try:
        ctl.start()
        raise AssertionError("started without consent")
    except Exception as e:  # noqa: BLE001
        results["refuses_without_consent"] = "agreed" in str(e)
    s["consent"] = True
    s.save()

    t0 = time.time()
    ctl.start()
    log("client started")

    async def svc_ip():
        return await asyncio.to_thread(g3.resolve, 5390, snode[g3.SVC], 3, False)

    # 1. connects by mining
    ip_box = {}
    first_hash = None

    async def connected():
        nonlocal first_hash
        st = ctl.status()
        m = st.get("miner") or {}
        if first_hash is None and m.get("hashrate_10s"):
            first_hash = time.time()
        if not st.get("connected"):
            return False
        ip_box["svc"] = ip_box.get("svc") or await svc_ip()
        return bool(ip_box["svc"]) and await g3.svc_ok(ip_box["svc"])

    ok = await g3.until(connected, 420, every=3)
    st = ctl.status()
    results["connected"] = ok
    results["connected_after_s"] = round(time.time() - t0)
    results["first_hashrate_after_s"] = first_hash and round(first_hash - t0)
    results["gateway"] = st.get("gateway")
    log(f"1. connected by mining: {ok} after {results['connected_after_s']} s; status: {st.get('state')}, "
        f"{(st.get('miner') or {}).get('hashrate_10s', 0):.0f} H/s")
    if not ok:
        results["status"] = st
        return

    # 2. stays connected while mining
    checks = fails = 0
    disconnected_status = 0
    rates = []
    end = time.time() + a.hold
    while time.time() < end:
        checks += 1
        if not await g3.svc_ok(ip_box["svc"]):
            fails += 1
        st = ctl.status()
        disconnected_status += not st.get("connected")
        rates.append((st.get("miner") or {}).get("hashrate_10s", 0))
        await asyncio.sleep(5)
    st = ctl.status()
    results.update(hold_s=a.hold, hold_checks=checks, hold_failures=fails, hold_status_disconnected=disconnected_status,
                   leases_received=st["lease"]["received"], hashrate_avg=round(sum(rates) / max(1, len(rates))),
                   shares_accepted=st["miner"].get("accepted"), shares_rejected=st["miner"].get("rejected"),
                   seconds_left_while_mining=st["lease"]["seconds_left"])
    log(f"2. held {a.hold} s: {checks - fails}/{checks} service checks, {st['lease']['received']} leases, "
        f"~{results['hashrate_avg']} H/s, {results['shares_accepted']} pseudo-shares")

    # 3. pausing stops the miner and ends access within a lease period
    expiry = st["lease"]["expiry"]
    ctl.set_paused(True)
    t = time.time()
    log(f"3. paused; the last lease runs out in {expiry - int(t)} s")
    stopped = await g3.until(lambda: asyncio.sleep(0, result=not ctl.status()["miner"]["running"]), 30, every=1)
    results["miner_stopped_after_pause_s"] = round(time.time() - t, 1) if stopped else None
    cut = None
    while time.time() - t < period + 60:
        probe = time.time()
        if not await g3.svc_ok(ip_box["svc"]):
            cut = round(probe - t)
            break
        await asyncio.sleep(2)
    st = ctl.status()
    results["paused_cut_after_s"] = cut
    results["paused_status_connected"] = st.get("connected")
    results["paused_state"] = st.get("state")
    gw_ip = st.get("gateway_ip")
    results["paused_gateway_still_reachable"] = bool(gw_ip) and await g3.until(lambda: g3.gw_ok(gw_ip), 30)
    log(f"   access cut {cut} s after pausing; gateway still reachable: {results['paused_gateway_still_reachable']}")

    # 4. resuming brings access back; stopping cleans up
    ctl.set_paused(False)
    t = time.time()
    results["resumed"] = await g3.until(connected, 240, every=3)
    results["resumed_after_s"] = round(time.time() - t)
    log(f"4. resumed: {results['resumed']} after {results['resumed_after_s']} s")
    ctl.stop()
    results["stopped_cleanly"] = not ctl.pid() and not ctl.status()["running"]
    for s_ in net["servers"]:
        s_.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--snode", type=Path, default=ROOT.parent / "xmr-llarp-snode")
    ap.add_argument("--keep", action="store_true", help="keep the work directory")
    ap.add_argument("--hold", type=int, default=120, help="seconds to stay connected while mining")
    ap.add_argument("--mode", default="fast", choices=["fast", "light"])
    ap.add_argument("--threads", type=int, default=2)
    ap.add_argument("--difficulty", type=int, default=1000)
    ap.add_argument("--min-hashrate", type=int, default=100)
    ap.add_argument("--edge-is-gateway", action="store_true",
                    help="the client's edge is the gateway itself (a network with one gateway snode)")
    a = ap.parse_args()
    a.snode = a.snode.resolve()
    if os.environ.get("G4NET_INNER") != "1":
        os.execvpe("unshare", ["unshare", "-Urn", sys.executable, __file__, *sys.argv[1:]], {**os.environ, "G4NET_INNER": "1"})
    signal.signal(signal.SIGTERM, lambda *a: (_ for _ in ()).throw(KeyboardInterrupt()))
    g3 = load_g3(a.snode)
    work = Path(tempfile.mkdtemp(prefix="g4client-"))
    g3.log(f"work directory {work}")
    procs = g3.Procs(work)
    results = {}
    try:
        asyncio.run(run(a, g3, work, procs, results))
    finally:
        from xmrclient.client import Control
        from xmrclient.settings import Settings

        if (work / "cfg" / "settings.json").exists():
            Control(Settings(work / "cfg" / "settings.json")).stop()
        procs.stop_all()
        print(json.dumps(results, indent=1))
        if not a.keep:
            shutil.rmtree(work, ignore_errors=True)
    period = g3.LEASE_SECONDS
    ok = (results.get("refuses_without_consent") and results.get("connected")
          and results.get("hold_failures") == 0 and results.get("hold_status_disconnected") == 0
          and results.get("miner_stopped_after_pause_s") is not None
          and results.get("paused_cut_after_s") is not None and results["paused_cut_after_s"] <= period + 5
          and not results.get("paused_status_connected") and results.get("paused_gateway_still_reachable")
          and results.get("resumed") and results.get("stopped_cleanly"))
    print("PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
