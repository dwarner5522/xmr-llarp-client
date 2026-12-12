# XMR LLARP Client (milestone G4)

An LLARP client that pays for its access by mining Monero. **You're connected while this
computer mines.** When mining stops, access ends within one lease period (two minutes on
the real network). Mining gateways stay reachable either way, so the client can always
start mining again.

## Why there's a miner in it

XMR LLARP has no accounts and no payments. Service nodes are paid by the Monero that
clients mine through a **mining gateway**, which is a service node running a stratum proxy
in front of P2Pool. While a client's miner keeps sending pseudo-shares at the minimum rate
(500 H/s by default), the gateway issues it **blind-signed access leases**. The gateway
signs each lease without seeing it, so it can't link the lease to the client later. The
client shows each lease to its **edge**, the first relay of each of its paths, and the
edge lets its paths through (G3). With no current lease, the edge only lets paths through
that end at a gateway.

So the miner isn't extra: it is how the client pays. It never starts until you agree.
`xmr-llarp-client consent` and the window's Connect button both explain this first.

## What it runs

```
xmr-llarp-client / the window
  └─ supervisor (python3 -m xmrclient.client run)
       ├─ llarpd            the patched router (M6 + G3) with a tun: lease-edge, lease-file
       ├─ lease relay       stratum relay to the gateway's .snode:3340; asks for leases
       └─ xmr-llarp-miner   BRSMiner (x86-64) or ARM-xmr-miner (arm64), mining to the relay
```

The supervisor:

- reads the ledger's `/leases` and picks an edge (any active snode) and a gateway (an
  active snode with a lease key);
- starts llarpd and resolves the gateway's `.snode` name through it;
- starts the lease relay, then the miner;
- every 2 s, stops the miner if you paused or the computer is on battery, and starts it
  again otherwise;
- writes `status.json` (hashrate, pseudo-shares, the lease and its expiry, and the edge's
  answers taken from llarpd's log) for the CLI and the window.

## Build

```
./build.sh                  # bin/xmr-llarp-miner for this CPU, and bin/llarpd
ARCH=default ./build.sh     # a miner that runs on any CPU of this architecture (releases)
sudo setcap cap_net_admin,cap_net_bind_service=+ep bin/llarpd   # once: llarpd creates a tun
```

`bin/llarpd` comes from `../xmr-llarp-snode/llarpd` (its `build.sh` patches LLARP).
`miner/README.md` lists the miner copies and the changes made to them.

## AppImage

```
APPIMAGETOOL=/path/to/appimagetool ./make-appimage.sh    # -> dist/XMR_LLARP_Client-<version>-<arch>.AppImage
```

It holds the window, the CLI, the patched llarpd and the miner. The miner is built with
`ARCH=default`, so it runs on any CPU of the architecture. Like LLARP Control's AppImage,
it uses the system's Python 3 and GTK 3 (Debian/Ubuntu: `python3-gi gir1.2-gtk-3.0`).
llarpd also uses the system's libuv, libsodium and GeoIP libraries.

- `./XMR_LLARP_Client-….AppImage` opens the window.
- `./XMR_LLARP_Client-….AppImage cli status` runs the CLI (any command).

On each start, it copies the client into `~/.local/share/xmr-llarp-client`: `app/`
when the AppImage changed, and `bin/llarpd` and `bin/xmr-llarp-miner` only when they
changed. It runs from that copy, for two reasons:

- llarpd's network capability (`setcap`) can't work inside the AppImage's mount, and
  replacing the file would drop it. The window's **Allow network access** button grants
  it once, through `pkexec`.
- The client keeps mining after the window closes and the AppImage unmounts.

## Use

```
./xmr-llarp-client consent                         # read it and agree (or withdraw)
./xmr-llarp-client config ledger_rpc http://<ledger node>:26667   # http:// may be left out
./xmr-llarp-client config bootstrap ~/Downloads/xmr-llarp-snode.signed
./xmr-llarp-client config cpu_percent 50           # see `config` for all settings
./xmr-llarp-client start                           # connect: mine for access
./xmr-llarp-client status
./xmr-llarp-client pause | resume                  # pausing ends access when the lease runs out
./xmr-llarp-client stop
./xmr_llarp_client_gui.py                          # the window (GTK 3)
```

**The bootstrap file** is how the router finds the network: a snode's signed router contact.
Get it from a snode on the ledger you use, usually your own: the XMR LLARP Snode page on
Umbrel has **Router → Download bootstrap file**. Choose it in the window under **Bootstrap
file**, or with `config bootstrap` as above (several files: comma-separated). It's checked and
copied into the client's config folder (`~/.config/xmr-llarp-client/bootstrap/`), so the
download can be deleted afterwards. Without one, `start` says so instead of starting.

`status` shows whether you're connected, the live hashrate, and **how long access lasts
if mining stops now**.

### Mining settings

| Setting | Default | |
|---|---|---|
| `mode` | `fast` | `fast` uses the 2 GB RandomX dataset. `light` uses only the 256 MB cache and is about 10× slower, so use it only where it still reaches the minimum hashrate |
| `cpu_percent` | 50 | share of the CPU's threads to mine on |
| `threads` | 0 | an exact thread count; replaces `cpu_percent` when set |
| `priority` | 1 | miner thread priority, 1 (lowest) to 5 |
| `huge_pages` | true | used when available (`sudo sysctl -w vm.nr_hugepages=1280`); falls back otherwise |
| `pause_on_battery` | true | stop mining on battery; **this ends access** |

Settings live in `~/.config/xmr-llarp-client/settings.json`. The logs (`client.log`,
`router.log`, `miner.log`), `status.json` and the current lease are kept in the same
place.

## Tests

```
python3 -m unittest discover -s tests       # unit tests
python3 tests/e2e/g4_client.py              # the whole client on G3's private network
```

The end-to-end test needs no root (it uses `unshare -Urn`), a built `bin/xmr-llarp-miner`
and `../xmr-llarp-snode` with its llarpd and ledgerd built. Behind the gateway it uses
BRSMiner's mock pool, which checks every share with the reference RandomX code. It
checks that the client:

- refuses to start without consent;
- connects by mining;
- stays connected while it mines;
- loses access within a lease period after a pause, while the gateway stays reachable;
- reconnects on resume;
- stops cleanly.

## Limits

- **Linux only** for now: llarpd with a tun, `/sys/class/power_supply` for the battery,
  and GTK 3.
- **Pausing while the computer is in use isn't done yet.** Only the battery pause and
  your own pause are.
- **No signed releases yet.** They come with the release work that M5 is waiting on.
- The edge and the gateway are picked once at start. If either leaves the ledger,
  restart the client.
- **Copied code:** `xmrclient/blindrsa.py` and `xmrclient/leaseclient.py` are copies of
  `xmr-llarp-snode`'s and must be kept in step with them.

## License

GPL-3.0-only (see [LICENSE](LICENSE)), like the LLARP code it builds on. The third-party code in `miner/*/third_party` keeps its own licenses (RandomX: BSD-3-Clause; BLAKE3: CC0 or Apache-2.0; nlohmann/json, Haraka: MIT; VerusHash/CLHash: Apache-2.0 or MIT; yespower: BSD-2-Clause), noted in its files.
