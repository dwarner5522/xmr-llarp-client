#!/usr/bin/env bash
# Build what the client runs:
#   bin/xmr-llarp-miner   the miner: our copy of BRSMiner (x86-64) or ARM-xmr-miner (arm64)
#   bin/llarpd            the patched llarpd (M6 + G3 lease checks), from ../xmr-llarp-snode/llarpd
#
#   ./build.sh                 # the right miner for this machine, built for this CPU
#   MINER=arm-xmr-miner ./build.sh
#   ARCH=default ./build.sh    # a miner binary for any CPU of this architecture (releases)
#   SKIP_LLARPD=1 ./build.sh   # only the miner
#   OUT_DIR=/some/dir ./build.sh   # install there instead of bin/ (make-appimage.sh)
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
case "$(uname -m)" in
  x86_64) default_miner=brsminer ;;
  aarch64|arm64) default_miner=arm-xmr-miner ;;
  *) echo "unsupported CPU architecture $(uname -m)" >&2; exit 1 ;;
esac
MINER="${MINER:-$default_miner}"
ARCH="${ARCH:-native}"
src="$here/miner/$MINER"
[ -d "$src" ] || { echo "no miner $MINER" >&2; exit 1; }

opts=(-DCMAKE_BUILD_TYPE=Release -DARCH="$ARCH")
[ "$MINER" = brsminer ] && opts+=(-DBRS_ENABLE_CUDA=OFF)   # RandomX only: CPU
out="${OUT_DIR:-$here/bin}"
build="$src/build"
[ "$ARCH" = native ] || build="$src/build-$ARCH"
cmake -S "$src" -B "$build" "${opts[@]}" >/dev/null
cmake --build "$build" -j"$(nproc)" --target "$MINER"
# the reference hash library the tests' mock pool checks shares with (tests use build/)
cmake --build "$build" -j"$(nproc)" --target "$([ "$MINER" = brsminer ] && echo brs_testhash || echo axm_testhash)" >/dev/null
mkdir -p "$out"
install -m 755 "$build/$MINER" "$out/xmr-llarp-miner"
"$out/xmr-llarp-miner" --self-test >/dev/null && echo "$out/xmr-llarp-miner ($MINER, $ARCH): self-test passed"

if [ -z "${SKIP_LLARPD:-}" ]; then
  llarpd_dir="${LLARPD_DIR:-$here/../xmr-llarp-snode/llarpd}"
  "$llarpd_dir/build.sh" >/dev/null
  install -m 755 "$llarpd_dir/bin/llarpd" "$out/llarpd"
  echo "$out/llarpd: $("$out/llarpd" --version | head -1)"
  cat <<EOF
llarpd needs to create a network interface. Once, as root:
  sudo setcap cap_net_admin,cap_net_bind_service=+ep $out/llarpd
EOF
fi
