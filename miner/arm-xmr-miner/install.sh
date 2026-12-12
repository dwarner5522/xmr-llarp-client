#!/bin/sh
# ARM-xmr-miner installer for the Orange Pi 5 (and other 64-bit ARM Linux boards).
#
# Usage (from the unpacked folder):
#   ./install.sh                                   build + install to /opt/arm-xmr-miner
#   ./install.sh --hugepages                       also reserve huge pages at every boot
#   ./install.sh --service --pool HOST:PORT --wallet XMR_ADDRESS [--worker NAME] [--tls]
#                                                  also install + start a systemd service
# Other options:
#   --prefix DIR     install directory (default /opt/arm-xmr-miner)
#   --no-deps        skip "apt-get install" of the build tools
#   --arch NAME      native (default, best on the board itself), rk3588 or default
#   --jobs N         parallel build jobs (default: number of CPUs)
set -eu

PREFIX=/opt/arm-xmr-miner
ARCH=native
DEPS=1
HUGEPAGES=0
SERVICE=0
POOL=""
WALLET=""
WORKER=""
TLS=0
JOBS=$(nproc 2>/dev/null || echo 4)

usage() { sed -n '2,16p' "$0" | sed 's/^# \{0,1\}//'; exit "${1:-0}"; }

while [ $# -gt 0 ]; do
    case "$1" in
        --prefix) PREFIX=$2; shift ;;
        --arch) ARCH=$2; shift ;;
        --jobs) JOBS=$2; shift ;;
        --no-deps) DEPS=0 ;;
        --hugepages) HUGEPAGES=1 ;;
        --service) SERVICE=1 ;;
        --pool) POOL=$2; shift ;;
        --wallet) WALLET=$2; shift ;;
        --worker) WORKER=$2; shift ;;
        --tls) TLS=1 ;;
        -h|--help) usage 0 ;;
        *) echo "Unknown option: $1" >&2; usage 1 ;;
    esac
    shift
done

SRC=$(cd "$(dirname "$0")" && pwd)
BUILD="$SRC/build"

# Run privileged steps with sudo unless we are root already.
if [ "$(id -u)" -eq 0 ]; then SUDO=""; else SUDO="sudo"; fi

say() { printf '\n==> %s\n' "$*"; }

case "$(uname -m)" in
    aarch64|arm64) ;;
    *) echo "Warning: this machine is $(uname -m), not aarch64. ARM-xmr-miner targets 64-bit ARM boards." >&2 ;;
esac

if [ "$SERVICE" -eq 1 ] && { [ -z "$POOL" ] || [ -z "$WALLET" ]; }; then
    echo "Error: --service needs --pool HOST:PORT and --wallet XMR_ADDRESS" >&2
    exit 1
fi

if [ "$DEPS" -eq 1 ]; then
    if command -v apt-get >/dev/null 2>&1; then
        say "Installing build tools (build-essential, cmake, libssl-dev)"
        $SUDO apt-get update
        $SUDO apt-get install -y build-essential cmake libssl-dev
    else
        echo "apt-get not found: install a C++17 compiler, CMake >= 3.16 and OpenSSL headers yourself," >&2
        echo "then re-run with --no-deps." >&2
        exit 1
    fi
fi

say "Building (ARCH=$ARCH, $JOBS jobs)"
cmake -S "$SRC" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release -DARCH="$ARCH"
cmake --build "$BUILD" -j "$JOBS"

say "Running the RandomX self-test"
"$BUILD/arm-xmr-miner" --self-test

say "Installing to $PREFIX"
if [ -w "$(dirname "$PREFIX")" ] || [ -w "$PREFIX" ] 2>/dev/null; then P=""; else P=$SUDO; fi
$P mkdir -p "$PREFIX"
$P install -m 0755 "$BUILD/arm-xmr-miner" "$PREFIX/arm-xmr-miner"
$P install -m 0644 "$SRC/README.md" "$PREFIX/README.md"

if [ "$HUGEPAGES" -eq 1 ] || [ "$SERVICE" -eq 1 ]; then
    say "Reserving huge pages (vm.nr_hugepages=1280, about 2.5 GB of RAM) now and at boot"
    echo "vm.nr_hugepages=1280" | $SUDO tee /etc/sysctl.d/60-arm-xmr-miner-hugepages.conf >/dev/null
    $SUDO sysctl -w vm.nr_hugepages=1280 || echo "Warning: could not reserve huge pages now; they apply after a reboot" >&2
fi

if [ "$SERVICE" -eq 1 ]; then
    say "Installing systemd service arm-xmr-miner"
    ARGS="--pool $POOL --wallet $WALLET --cpu-off-temperature 80 --api-enable"
    [ -n "$WORKER" ] && ARGS="$ARGS --worker $WORKER"
    [ "$TLS" -eq 1 ] && ARGS="$ARGS --tls true"
    $SUDO tee /etc/systemd/system/arm-xmr-miner.service >/dev/null <<EOF
[Unit]
Description=ARM-xmr-miner (RandomX / Monero)
After=network-online.target
Wants=network-online.target

[Service]
Type=simple
ExecStartPre=/bin/sh -c 'sysctl -w vm.nr_hugepages=1280 || true'
ExecStart=$PREFIX/arm-xmr-miner $ARGS
Restart=always
RestartSec=10
Nice=10

[Install]
WantedBy=multi-user.target
EOF
    $SUDO systemctl daemon-reload
    $SUDO systemctl enable --now arm-xmr-miner
    echo "Service started. Follow it with: journalctl -u arm-xmr-miner -f"
fi

say "Done"
cat <<EOF
Installed: $PREFIX/arm-xmr-miner

Next steps:
  $PREFIX/arm-xmr-miner --list-devices          # check cores, memory, huge pages, sensors
  $PREFIX/arm-xmr-miner --benchmark 60          # hashrate test (try also --cpu-cores big)
  $PREFIX/arm-xmr-miner -o POOL:PORT -u YOUR_XMR_ADDRESS --worker opi5
EOF
