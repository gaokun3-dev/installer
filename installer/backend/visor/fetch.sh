#!/usr/bin/env bash
# 取安装器随带的Visor（gk3l / gk3w 的 --visor DIR）：
#
#   bash installer/backend/visor/fetch.sh
#     → installer/backend/build/visor/{visor_aa64.efi,icons/*.png,logo.png,backgrounds/default.png}
#       （另有.assets-sha256：展开的是哪一个资源包，下次见到相同的就不重取）
#
# 来源与校验按visor.lock：从fork的Release <tag>下载visor_aa64.efi与visor-esp-assets.tar，按sha256校验；资源包里只取
# 装到ESP上EFI/visor/的三类文件（icons/*.png、logo.png、backgrounds/default.png），其余（许可说明等）不取。
# visor_aa64.efi要带Visor的构建清单标记"VISORFT1{"：安装器与卸载程序凭它认出回落路径上的Visor（esp.c的gk3w_is_visor）。
# lock里有dev=1时是开发值（尚未发布）：不下载，改从环境变量GK3_VISOR_DEV指的目录取这两个文件，校验照做。
# 只用curl、sha256sum、tar、grep。
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
LOCK=$HERE/visor.lock
OUT=$(cd "$HERE/.." && pwd)/build/visor
FILES=(visor_aa64.efi visor-esp-assets.tar)
URL=https://github.com/gaokun3-dev/Visor-BootManager/releases/download
die() { echo "visor/fetch.sh: $*" >&2; exit 1; }
key() { sed -n "s/^$1=//p" "$LOCK" | head -n 1; }
sha() { sha256sum "$1" | cut -d' ' -f1; }

[ -f "$LOCK" ] || die "missing $LOCK"
TAG=$(key tag)
DEV=$(key dev)
[[ "$TAG" =~ ^v[0-9A-Za-z._+-]+$ ]] || die "bad tag= in the lock: '$TAG'"
for f in "${FILES[@]}"; do
    [[ "$(key "$f")" =~ ^[0-9a-f]{64}$ ]] || die "bad $f= in the lock"
done

# 上次按同一份lock取的还在：不重取（.assets-sha256记着展开的是哪一个资源包）
if [ -f "$OUT/visor_aa64.efi" ] && [ "$(sha "$OUT/visor_aa64.efi")" = "$(key visor_aa64.efi)" ] &&
    [ "$(cat "$OUT/.assets-sha256" 2>/dev/null)" = "$(key visor-esp-assets.tar)" ]; then
    echo "OK (already there): $OUT (Visor $TAG)"; exit 0
fi

TMP=$(mktemp -d); trap 'rm -rf "$TMP"' EXIT
if [ "$DEV" = 1 ]; then
    SRC=${GK3_VISOR_DEV:-}
    [ -n "$SRC" ] || die "the lock holds development values (dev=1, $TAG is not released): set GK3_VISOR_DEV to a directory with ${FILES[*]}"
    for f in "${FILES[@]}"; do
        [ -f "$SRC/$f" ] || die "missing $SRC/$f"
        cp "$SRC/$f" "$TMP/$f"
    done
    echo "visor/fetch.sh: development values: taking the files from $SRC" >&2
else
    for f in "${FILES[@]}"; do
        curl -fsSL --retry 3 --max-time 300 -o "$TMP/$f" "$URL/$TAG/$f" || die "cannot download $URL/$TAG/$f"
    done
fi
for f in "${FILES[@]}"; do
    [ "$(sha "$TMP/$f")" = "$(key "$f")" ] || die "$f has an unexpected sha256 ($(sha "$TMP/$f"))"
done
LC_ALL=C grep -qaF 'VISORFT1{' "$TMP/visor_aa64.efi" || die "visor_aa64.efi has no VISORFT1{ build manifest"

# 资源包：只按名字取这三类（成员名可以带 ./ 前缀）；不认的成员一概不展开
mapfile -t ALL < <(tar -tf "$TMP/visor-esp-assets.tar") || die "visor-esp-assets.tar is not a readable tar"
PICK=()
for m in "${ALL[@]}"; do
    n=${m#./}
    case "$n" in
        logo.png | backgrounds/default.png) PICK+=("$m") ;;
        icons/*.png) [[ "${n#icons/}" != */* ]] && PICK+=("$m") ;;
    esac
done
mkdir -p "$TMP/x"
tar -xf "$TMP/visor-esp-assets.tar" -C "$TMP/x" --no-same-owner --no-same-permissions -- "${PICK[@]}" \
    || die "cannot unpack visor-esp-assets.tar"
[ -s "$TMP/x/logo.png" ] && [ -s "$TMP/x/backgrounds/default.png" ] || die "visor-esp-assets.tar lacks logo.png or backgrounds/default.png"
ls "$TMP/x/icons/"*.png >/dev/null 2>&1 || die "visor-esp-assets.tar has no icons/*.png"

# 整个换掉：上一版多出来的图标不能留下
rm -rf "$OUT.new"
mkdir -p "$OUT.new"
cp "$TMP/visor_aa64.efi" "$OUT.new/visor_aa64.efi"
cp -R "$TMP/x/." "$OUT.new/"
key visor-esp-assets.tar > "$OUT.new/.assets-sha256"
rm -rf "$OUT"
mv "$OUT.new" "$OUT"
echo "OK: $OUT (Visor $TAG, $(ls "$OUT/icons" | wc -l) icons)"
