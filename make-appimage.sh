#!/usr/bin/env bash
# Build XMR_LLARP_Client-<version>-<arch>.AppImage: the window, the CLI, the patched
# llarpd and the miner (built for any CPU of this architecture). Uses the system's
# python3 + GTK 3, as LLARP Control's AppImage does.
#
#   ./make-appimage.sh [output-dir]          # default: dist/
# Needs appimagetool in PATH (or APPIMAGETOOL=/path/to/appimagetool), and llarpd built in
# ../xmr-llarp-snode/llarpd (or LLARPD=/path/to/llarpd).
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
OUTDIR=$(realpath -m "${1:-$HERE/dist}")
TOOL=${APPIMAGETOOL:-$(command -v appimagetool || true)}
[ -x "$TOOL" ] || { echo "appimagetool not found; get it from https://github.com/AppImage/appimagetool/releases" >&2; exit 1; }
LLARPD=${LLARPD:-$HERE/../xmr-llarp-snode/llarpd/bin/llarpd}
[ -x "$LLARPD" ] || { echo "no llarpd at $LLARPD: run ../xmr-llarp-snode/llarpd/build.sh" >&2; exit 1; }
VERSION=$(cd "$HERE" && python3 -c 'import xmrclient; print(xmrclient.__version__)')
case "$(uname -m)" in
  x86_64) ARCH=x86_64 ;;
  aarch64|arm64) ARCH=aarch64 ;;
  *) echo "unsupported architecture $(uname -m)" >&2; exit 1 ;;
esac

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
APPDIR=$WORK/XMR_LLARP_Client.AppDir
PAYLOAD=$APPDIR/usr/share/xmr-llarp-client
mkdir -p "$PAYLOAD/app/xmrclient" "$PAYLOAD/bin"

# the miner, portable (ARCH=default), and llarpd
ARCH=default OUT_DIR="$PAYLOAD/bin" SKIP_LLARPD=1 "$HERE/build.sh" >"$WORK/miner-build.log" 2>&1 \
    || { tail -30 "$WORK/miner-build.log" >&2; exit 1; }
install -m 755 "$LLARPD" "$PAYLOAD/bin/llarpd"
strip "$PAYLOAD/bin/llarpd" "$PAYLOAD/bin/xmr-llarp-miner" 2>/dev/null || true

# the client
install -m 644 "$HERE"/xmrclient/*.py "$PAYLOAD/app/xmrclient/"
install -m 755 "$HERE/xmr-llarp-client" "$HERE/xmr_llarp_client_gui.py" "$PAYLOAD/app/"
install -m 644 "$HERE/README.md" "$HERE/LICENSE" "$PAYLOAD/app/"
# AppRun reinstalls the code when this changes: the version plus a hash of what's in it
( cd "$PAYLOAD" && echo "$VERSION-$(find app bin -type f | sort | xargs sha256sum | sha256sum | cut -c1-12)" ) > "$PAYLOAD/STAMP"

install -m 755 "$HERE/appimage/AppRun" "$APPDIR/AppRun"
install -m 644 "$HERE/appimage/xmr-llarp-client.desktop" "$APPDIR/"

# icon: LLARP green diamond in a Monero orange ring, on the app's dark background
python3 - "$APPDIR/xmr-llarp-client.png" <<'PY'
import math
import sys
import cairo
s = 256
surf = cairo.ImageSurface(cairo.FORMAT_ARGB32, s, s)
cr = cairo.Context(surf)
r = s * 0.18
cr.new_sub_path()
for x, y, a in ((s - r, r, -90), (s - r, s - r, 0), (r, s - r, 90), (r, r, 180)):
    cr.arc(x, y, r, math.radians(a), math.radians(a + 90))
cr.close_path()
cr.set_source_rgb(0x19 / 255, 0x19 / 255, 0x19 / 255)
cr.fill()
cr.set_line_width(s * 0.07)
cr.set_source_rgb(0xff / 255, 0x8a / 255, 0x3d / 255)
cr.arc(s / 2, s / 2, s * 0.36, 0, 2 * math.pi)
cr.stroke()
d = s * 0.22
cr.move_to(s / 2, s / 2 - d)
cr.line_to(s / 2 + d, s / 2)
cr.line_to(s / 2, s / 2 + d)
cr.line_to(s / 2 - d, s / 2)
cr.close_path()
cr.set_source_rgb(0x6f / 255, 0xb3 / 255, 0x4c / 255)
cr.fill()
surf.write_to_png(sys.argv[1])
PY
mkdir -p "$APPDIR/usr/share/icons/hicolor/256x256/apps"
cp "$APPDIR/xmr-llarp-client.png" "$APPDIR/usr/share/icons/hicolor/256x256/apps/"
ln -s xmr-llarp-client.png "$APPDIR/.DirIcon"

mkdir -p "$OUTDIR"
OUT=$OUTDIR/XMR_LLARP_Client-$VERSION-$ARCH.AppImage
ARCH=$ARCH "$TOOL" --no-appstream "$APPDIR" "$OUT" >"$WORK/appimagetool.log" 2>&1 \
    || { cat "$WORK/appimagetool.log" >&2; exit 1; }
echo "==> wrote $OUT ($(du -h "$OUT" | cut -f1))"
