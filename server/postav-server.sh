#!/bin/bash
# Sestaví linuxový dedikovaný server hry ze stejného commitu jako hráčův Windows build (.github/workflows/build-windows.yml).
# Server a klienti se pustí k sobě jen se stejnou síťovou verzí: ta je z "-u" a prvních 10 znaků SHA commitu, a ty
# sem zapíše .ottdrev úplně stejně jako CI. Číslo běhu je jen jméno ve hře, síť ho neporovnává.
#
# Použití (v kopii repa forclaude, vyzvednuté na commitu buildu, který hráči mají):
#   server/postav-server.sh <číslo běhu buildu> [složka sestavení]
# Výsledek: <složka sestavení>/openttd, spouští se "openttd -D".
set -euo pipefail
RUN=${1:?"číslo běhu Windows buildu, např. 412"}
REPO=$(cd "$(dirname "$0")/.." && pwd)
BUILD=${2:-$REPO/build-server}
SHA=$(git -C "$REPO" rev-parse HEAD)
if ! git -C "$REPO" diff --quiet HEAD -- openttd; then
	echo "openttd/ má necommitnuté změny: server by nebyl stejný jako build hráčů." >&2
	exit 1
fi
printf 'Openttd Decouple by Karel Macha alpha EFFING CANARY ISLANDS version #%s\t%s\t1\t%s\t0\t0\n' \
	"$RUN" "$(date -u +%Y%m%d)" "${SHA:0:10}" > "$REPO/openttd/.ottdrev"
mkdir -p "$BUILD"
cmake -S "$REPO/openttd" -B "$BUILD" -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD" --target openttd
echo "Hotovo: $BUILD/openttd (síťová verze končí -u${SHA:0:10})"
