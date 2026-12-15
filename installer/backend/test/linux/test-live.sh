#!/usr/bin/env bash
# 安装器分区（读进了内存的内置 GK3LIVE，见 src/linux/live.h）的容器测试：
#   - probe 认出它（medium=yes ram=yes）；分区表备份与任务日志只在内存（GK3_RUNDIR）里，它本身与 ESP 一个字节都不写；
#   - 双系统 + --remove-installer：装完删掉它，userdata 紧挨着它时并进去（GPT、内核、ext4 一起扩）；
#   - 整盘清空：它的表项原样留在新表里、内容不动，新 ESP 上先写 Visor 与 boot.conf；之后 remove-installer 扩到盘尾；
#   - 不相邻（GK3LIVE 在空闲区开头）：删掉但不扩；
#   - 还没装 Android（只写入过本机磁盘的安装介质）：删掉它，ESP 还原（回落路径换回 Windows 启动管理器，loader/ 等删掉；
#     新版写入的是 Visor：EFI/visor/ 删掉，装之前已有的 boot.conf 换回）；有 Android 时 ESP 不动，ESP 上有别的系统时
#     回落路径与上面的 Visor、它的资源与 boot.conf 都留着；
#   - 拒绝：没有读进内存、挂着、apply --remove-installer 而盘上没有它 —— 盘一个字节不变。
# 以及 ESP 的新布局（ESP 上只有第一级，第二级在 boot_a、boot_b 镜像的 second 段里）：
#   - ROM v1.0.0 旧布局的 ESP 上重新安装：旧条目、各个 machine-id 的直连条目与内核、救援、旧版本目录清掉（规则同 ROM 的
#     HAL 的迁移清理），loader.conf 里我们的 default 行删掉、别的字节不动，用户条目与它引用的版本目录、别的发行版的
#     <machine-id>/<内核版本>/ 与它的条目、EFI/systemd/ 原样留着；装完按第一级的规则找得到第二级；
#   - 在安装写 ESP 的每一步之后中止（GK3_TEST_ESP_STOP）：回落路径没变（写好 gk3-android.conf 之后旧外层还要能经它启动
#     Android），或回落路径上的 Visor 经 gk3-android.conf 与第一级能找到第二级、旧条目都已删掉（test/linux/s1eval.c 用
#     libgk3core 的 gk3_s1_select 与 gk3_s2img_check 对 ESP、misc 与 boot_a、boot_b 求值）；重跑能装完；
#   - 回落路径上是用户自己的 systemd-boot、ESP 上有 UKI 与别的系统的条目：照样换上 Visor，原件先留成 .before-gaokun3；
#     boot.conf 是我们没写完的（正文的前缀）时不当成用户的原件留备份，写成完整的正文。
# 以及只换启动管理器（gk3l bootmgr）：
#   - ROM v1.0.0 旧布局：结果同重新安装，分区表与 misc 一个字节不变，按第一级的规则找得到第二级；EFI 变量只删我们的；重跑不再写；
#     loader.conf 是 CRLF、另有注释掉的与用户自己的 default 行时只删我们的那一行（先改成 default gk3-android.conf，删完旧条目
#     再删掉）；ESP 上的第一级更新（以后的 ROM 写的）时不换它，拒绝 bootimg-newer-gk3boot；
#     用户自己的两个条目只差在一个汉字上、gk3l 挂上之后列成同一个 ?x.conf 时，它们各自引用的版本目录都留着；
#   - boot.conf 沿用原来的默认项：LoaderEntryDefault 或 loader.conf 的 default 换成 Visor 的 ID（Windows、用户的
#     BLS 条目、我们的 Android 条目、EFI/Linux 下的 UKI，文件名带汉字的 UKI 不换），读不了变量时只看 loader.conf；
#     回落路径被换回 Windows 启动管理器之后修复时沿用 boot.conf 的 default=，LoaderEntryDefault 不动，但我们以前写的
#     boot.conf 与旧布局的 Android 条目并存（之后用旧安装器重装过）时它已过时，不沿用；LoaderConfigTimeout 只在回落
#     路径这次换成 Visor、而原来的不是 Visor 时删；
#   - ROM v1.0.0 经 OTA 升级之后的 ESP（HAL 已删旧条目，版本目录还在，第一级是 ROM 带的另一个构建）：版本目录删掉，第一级
#     换成随带的，日志与 loader.conf 留着；
#   - boot_a 没有第二级（以前的 ROM）、boot_b 有：BCAB 里 boot_b 可启动时照换，第一级从 boot_b 启动 Android；boot_b 不可启动
#     （OTA 下载中断）时第一级只会进执行端，与两槽都没有时一样拒绝 boot-no-gk3boot，盘与 ESP 一个字节不变；boot_a 是以后的
#     ROM（第二级要更新的第一级）时，只差它能用、或换上随带的第一级会把它回退掉时拒绝 bootimg-newer-gk3boot，它在 BCAB 里
#     不可启动时照换；
#   - 在 bootmgr 写 ESP 的每一步之后中止：回落路径没变时旧外层还要能启动 Android（旧条目还在，或 gk3-android.conf 是正文、
#     第一级找得到第二级），回落路径是 Visor 时同上；旧布局上另有一份坏了的 gk3-android.conf（空文件、半截、没有 efi 行）时
#     同样，一次跑完也把它换成正文；重跑能做完；
#   - 拒绝：盘上没有 Android 的分区、ESP 挂着 —— 盘一个字节不变。
# 安装的 boot.img 里没有第二级时拒绝（bootimg-no-gk3boot）在 test-apply.sh 里测。
#
#   bash installer/tools/test/test-in-container.sh installer/backend/test/linux/test-live.sh
#
# ⚠️ 只动容器所在虚拟机里的 loop 设备（背后是 /tmp 下的稀疏文件）；/media/gk3 在容器里挂一个 tmpfs 当内存副本。
set -u
cd "$(dirname "$0")/../../../.."
[ "$(id -u)" = 0 ] || { echo "要 root（用 installer/tools/test/test-in-container.sh 跑）"; exit 2; }
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "  ✓ $*"; }
bad() { FAIL=$((FAIL+1)); echo "  ✗ $*"; }
check() { local m=$1; shift; if "$@"; then ok "$m"; else bad "$m"; fi; }
field() { printf '%s\n' "$1" | tr ' ' '\n' | sed -n "s/^$2=//p" | head -1; }

W=$(mktemp -d /tmp/gk3l-live.XXXX)
cleanup() {
    local m img l
    for m in $(findmnt -rno TARGET | grep -e "^$W" -e '^/media/gk3$' | sort -r); do umount "$m" 2>/dev/null; done
    for img in "$W"/*.img; do
        for l in $(losetup -j "$img" 2>/dev/null | cut -d: -f1); do losetup -d "$l" 2>/dev/null; done
    done
    rm -rf "$W"
}
trap cleanup EXIT

MID=0123456789abcdef0123456789abcdef
XBOOTLDR=BC13C2FF-59E6-4262-A352-B275FD6F7172
export GK3_ALLOW_LOOP=1 GK3_RUNDIR=$W/run GK3_SKIP_MODEL_CHECK=1 GK3_MEDIUM_FILE=$W/medium
export GK3_EFIVARS=$W/efivars GK3_JOB_POLL=0.05; mkdir -p "$GK3_EFIVARS"
grep -qw ntfs3 /proc/filesystems || export GK3_NTFS_MOUNT="ntfs-3g -o ro"
PSD=$W/ps; mkdir -p "$PSD/ac"; echo Mains > "$PSD/ac/type"; echo 1 > "$PSD/ac/online"
export GK3_POWER_SUPPLY_DIR=$PSD

echo "═══ 编 gk3l ═══"
GK3L_CFLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer" \
    sh installer/backend/linux/build.sh "$W/gk3l" gcc || { echo "编不过"; exit 1; }
G=$W/gk3l
ok "ASan 版编出来了"

echo "═══ 0. 发布目录 ═══"
REL=$W/rel; mkdir -p "$REL"
python3 - "$REL" "$W" <<'PYEOF'
import os, struct, sys
rel, w = sys.argv[1], sys.argv[2]
P = 4096
al = lambda x: (x + P - 1) // P * P
kern, ramd, dtb = b"MZ" + os.urandom(300000), os.urandom(123457), b"\xd0\x0d\xfe\xed" + os.urandom(20001)
c = b"androidboot.hardware=gaokun3 init=/init console=tty0"
# ROM 带的 gk3boot 第二级（boot.img 的 second 段）：ARM64 的 EFI 程序头加标记 "gk3boot-second s1abi=2 <版本>"
pe = bytearray(0x200)
pe[0:2] = b"MZ"; struct.pack_into("<I", pe, 0x3c, 0x80); pe[0x80:0x84] = b"PE\0\0"
struct.pack_into("<H", pe, 0x84, 0xAA64); struct.pack_into("<H", pe, 0x94, 240)
struct.pack_into("<H", pe, 0x98, 0x20B); struct.pack_into("<H", pe, 0x98 + 68, 10)
second = bytes(pe) + os.urandom(3000) + b"gk3boot-second s1abi=2 0.5.0-rom\0" + os.urandom(2000)
def bootimg(path, second):
    h = bytearray(P)
    h[0:8] = b"ANDROID!"
    struct.pack_into("<IIIIIIIIII", h, 8, len(kern), 0x8000, len(ramd), 0x1000000, len(second), 0, 0x100, P, 2, 0)
    h[64:64 + len(c)] = c
    struct.pack_into("<IQII", h, 1632, 0, 0, 1660, len(dtb))
    with open(path, "wb") as f:
        f.write(h); f.write(kern.ljust(al(len(kern)), b"\0")); f.write(ramd.ljust(al(len(ramd)), b"\0"))
        f.write(second.ljust(al(len(second)), b"\0")); f.write(dtb.ljust(al(len(dtb)), b"\0"))
bootimg(os.path.join(rel, "boot.img"), second)
# 以前的 ROM：second 段是空的（bootmgr 的拒绝）
bootimg(os.path.join(w, "boot-nos2.img"), b"")
# 以后的 ROM：第二级要更新的第一级（标记 s1abi=3；bootmgr 拒绝 bootimg-newer-gk3boot）
bootimg(os.path.join(w, "boot-newer.img"), bytes(pe) + os.urandom(3000) + b"gk3boot-second s1abi=3 0.6.0-rom\0" + os.urandom(2000))
raw = bytearray(64 << 20)
raw[4096:4100] = b"gDla"
raw[1 << 20:(1 << 20) + 4096] = os.urandom(4096)
open(os.path.join(w, "super.raw"), "wb").write(raw)
open(os.path.join(w, "fake-sdboot.efi"), "wb").write(b"MZ" + os.urandom(65536))
open(os.path.join(w, "win-bootmgr.efi"), "wb").write(b"MZ" + os.urandom(40000))
# 用户的发行版用 bootctl install 装在回落路径上的 systemd-boot（带版本标记，与随带的那一份不同）
open(os.path.join(w, "user-sdboot.efi"), "wb").write(b"MZ" + os.urandom(30000) + b"#### LoaderInfo: systemd-boot 258.1 ####")
# 随带的 Visor 与 gk3boot（--visor / --gk3boot 目录，布局同 installer/backend/{visor,gk3boot}/fetch.sh 的输出）
def put(rel, data):
    os.makedirs(os.path.dirname(os.path.join(w, rel)), exist_ok=True)
    open(os.path.join(w, rel), "wb").write(data)
put("visor/visor_aa64.efi", b"MZ" + os.urandom(3000) + b'VISORFT1{"v":1}' + os.urandom(60000))
for n in ("icons/linux.png", "icons/windows.png", "logo.png"):
    put("visor/" + n, b"\x89PNG" + os.urandom(5000))
V = "0.4.0-test"
put("gk3boot/version", (V + "\n").encode())
put("gk3boot/gk3boot-stage1.efi", b"MZ" + os.urandom(2000) + b"gk3boot-stage1 " + V.encode() + b" s1abi=2\0" + os.urandom(40000))
# OTA 的 postinstall 装到 ESP 上的第一级：ROM 带的那一份，与安装器随带的不是同一个构建
put("stage1-rom.efi", b"MZ" + os.urandom(2000) + b"gk3boot-stage1 0.5.0-rom s1abi=2\0" + os.urandom(40000))
# 以后的 ROM 的 postinstall 装到 ESP 上的第一级（第一级 ABI 3）：bootmgr 不换它
put("stage1-newer.efi", b"MZ" + os.urandom(2000) + b"gk3boot-stage1 0.6.0-rom s1abi=3\0" + os.urandom(40000))
# gk3-android.conf 与 boot.conf 的正文
put("entry.conf", b"title      Android\nsort-key   0gk3\nefi        /EFI/gk3boot/gk3boot.efi\n")
head = b"# gaokun3: written once by the installer; Android does not change this file.\nselfheal=0\n"
put("bootconf-others", head + b"autoboot=0\ndefault=gk3-android\n")
put("bootconf-android", head + b"autoboot=1\ndefault=gk3-android\n")
put("bootconf-windows", head + b"autoboot=0\ndefault=windows-boot-manager\n")
put("bootconf-arch", head + b"autoboot=0\ndefault=arch\n")
PYEOF
img2simg "$W/super.raw" "$W/super.img" >/dev/null
zstd -q -3 -f "$W/super.img" -o "$REL/super.img.zst"
export GK3_SDBOOT=$W/fake-sdboot.efi GK3_VISOR=$W/visor GK3_GK3BOOT=$W/gk3boot
VER=$(cat "$GK3_GK3BOOT/version")
S2V=0.5.0-rom   # 发布目录的 boot.img 里第二级的版本
gcc -std=gnu11 -O1 -w -Iinstaller/backend/third_party/gk3boot/core/include -o "$W/s1eval" installer/backend/test/linux/s1eval.c \
    installer/backend/src/s1sel.c installer/backend/third_party/gk3boot/core/src/*.c || { echo "s1eval 编不过"; exit 1; }
ok "发布目录（boot.img 带第二级 $S2V）；随带的 Visor 与 gk3boot $VER 的第一级；s1eval"

# ── 盘：ESP | MSR | C: | 空闲 | GK3LIVE（XBOOTLDR，FAT32）| WinRE
#   mkdisk <镜像> end|start   end：GK3LIVE 在空闲区末尾（Windows 安装器的做法）；start：在开头（旧脚本的做法）
mkdisk() {
    local img=$1 where=$2 l m S
    truncate -s 56G "$img"
    l=$(losetup -fP --show "$img") || return 1
    sgdisk -o -n 1:2048:+300M -t 1:EF00 -c 1:"EFI system partition" -n 2:0:+16M -t 2:0C01 -c 2:"Microsoft reserved partition" \
           -n 3:0:+20G -t 3:0700 -c 3:"Basic data partition" "$l" >/dev/null
    S=$(( $(sgdisk -i 3 "$l" | awk '/^Last sector:/{print $3}') + 1 ))
    if [ "$where" = end ]; then
        sgdisk -n 5:$((S + 30 * 2048 * 1024)):+1G -t 5:EA00 -c 5:GK3LIVE -A 5:set:63 \
               -n 4:$((S + 31 * 2048 * 1024)):+1G -t 4:2700 -c 4:"Basic data partition" "$l" >/dev/null
    else
        sgdisk -n 5:$S:+1G -t 5:EA00 -c 5:GK3LIVE -A 5:set:63 \
               -n 4:$((S + 31 * 2048 * 1024)):+1G -t 4:2700 -c 4:"Basic data partition" "$l" >/dev/null
    fi
    partprobe "$l"; udevadm settle 2>/dev/null; sleep 1
    mkfs.vfat -F 32 -n SYSTEM "${l}p1" >/dev/null 2>&1 || return 1
    mkntfs -Q -F -L Windows "${l}p3" >/dev/null 2>&1
    mkntfs -Q -F -L "Windows RE tools" "${l}p4" >/dev/null 2>&1
    mkfs.vfat -F 32 -n GK3LIVE "${l}p5" >/dev/null 2>&1 || return 1
    m=$W/seed; mkdir -p "$m"
    mount -t vfat "${l}p1" "$m" || return 1
    mkdir -p "$m/EFI/Microsoft/Boot" "$m/EFI/BOOT" "$m/EFI/gaokun3" "$m/loader/entries"
    cp "$W/win-bootmgr.efi" "$m/EFI/Microsoft/Boot/bootmgfw.efi"
    cp "$W/win-bootmgr.efi" "$m/EFI/BOOT/BOOTAA64.EFI"
    # 旧 Windows 脚本放在 ESP 上的 LiveCD 内核与启动项（删安装器分区时一起删）；别人的启动项不动
    head -c 4096 /dev/urandom > "$m/EFI/gaokun3/Image"
    printf 'title LiveCD\nlinux /EFI/gaokun3/Image\n' > "$m/loader/entries/gaokun3-live.conf"
    printf 'title other\n' > "$m/loader/entries/other.conf"
    umount "$m"
    mount -t vfat "${l}p5" "$m" || return 1
    mkdir -p "$m/gaokun3/diag" "$m/loader/entries" "$m/gaokun3-live"
    head -c 1048576 /dev/urandom > "$m/gaokun3/live.squashfs"
    echo "boot report from an earlier session" > "$m/gaokun3/diag/boot-20261101-000000.log"
    printf 'title LiveCD\nlinux /gaokun3-live/Image\n' > "$m/loader/entries/gaokun3-live.conf"
    head -c 4096 /dev/urandom > "$m/gaokun3-live/Image"
    umount "$m"
    echo "$l"
}
# 模拟 initramfs 的 toram：gaokun3/ 抄进 /media/gk3（tmpfs，抄完改成只读），介质分区卸下，记录写进 GK3_MEDIUM_FILE
toram() {
    local l=$1 p=$1p5 n m=$W/seed
    n=$(basename "$p")
    findmnt -rno TARGET /media/gk3 >/dev/null 2>&1 && umount /media/gk3
    mkdir -p /media/gk3 && mount -t tmpfs -o size=64m tmpfs /media/gk3
    mount -o ro -t vfat "$p" "$m" && cp -a "$m/gaokun3" /media/gk3/ && umount "$m" && mount -o remount,ro /media/gk3
    printf 'part=%s\ndisk=%s\nstart=%s\nsize=%s\nram=yes\n' "$n" "$(basename "$l")" \
        "$(cat /sys/class/block/$n/start)" "$(cat /sys/class/block/$n/size)" > "$GK3_MEDIUM_FILE"
}
gpt_sum() { dd if="$1" bs=512 count=34 2>/dev/null | sha256sum | cut -d' ' -f1; }
on_part() {   # on_part <分区> <命令…>：只读挂上，在挂载点里跑命令
    local p=$1 m=$W/look r; shift
    mkdir -p "$m"; mount -o ro "$p" "$m" || return 1
    ( cd "$m" && "$@" ); r=$?
    umount "$m"; return $r
}
files_sum() { on_part "$1" sh -c 'find . -type d | LC_ALL=C sort; find . -type f | LC_ALL=C sort | xargs sha256sum'; }
part_line() { sgdisk -i "$2" "$1" | grep -E "^(Partition GUID code|Partition unique GUID|First sector|Last sector|Attribute flags|Partition name)"; }
ext4_bytes() { dumpe2fs -h "$1" 2>/dev/null | awk -F: '/^Block count/{c=$2} /^Block size/{s=$2} END{print c*s}'; }
part_bytes() { echo $(( $(cat /sys/class/block/$(basename "$1")/size) * 512 )); }
first_of() { sgdisk -i "$2" "$1" | awk '/^First sector:/{print $3}'; }
last_of() { sgdisk -i "$2" "$1" | awk '/^Last sector:/{print $3}'; }
num_of() { sgdisk -p "$1" | awk -v n="$2" '$NF == n {print $1}' | head -1; }
esp_of() { echo "${1}p$(sgdisk -p "$1" | awk '$6 == "EF00" {print $1; exit}')"; }
# 按第一级的规则（test/linux/s1eval.c）：这块盘开机时第一级从哪一槽加载第二级
s1_of() {
    on_part "$(esp_of "$1")" "$W/s1eval" --esp . --misc "${1}p$(num_of "$1" misc)" --boot-a "${1}p$(num_of "$1" boot_a)" \
        --boot-b "${1}p$(num_of "$1" boot_b)"
}

echo "═══ 1. 认出安装器分区；分区表备份与任务日志只在内存里 ═══"
L=$(mkdisk "$W/a.img" start) || { bad "造盘"; exit 1; }
toram "$L"
out=$("$G" probe 2>/dev/null)
pl=$(printf '%s\n' "$out" | grep "^PART path=${L}p5 ")
check "probe：GK3LIVE medium=yes ram=yes" test "$(field "$pl" medium)/$(field "$pl" ram)" = yes/yes
check "probe：别的分区没有 ram=" test "$(printf '%s\n' "$out" | grep -c ' ram=')" = 1
check "probe：盘 medium=yes" test "$(field "$(printf '%s\n' "$out" | grep "^DISK path=$L ")" medium)" = yes
LS=$(( $(last_of "$L" 5) + 1 ))
RE=$(( $(first_of "$L" 4) - 1 ))
out=$("$G" plan --sector 512 --region-start $LS --region-end $RE --disk "$L" --remove-installer 2>/dev/null)
rm_line=$(printf '%s\n' "$out" | grep '^PLAN op=rmlive')
check "plan --remove-installer：不相邻 → merge=no" test "$(field "$rm_line" merge)/$(field "$rm_line" part)" = "no/${L}p5"
lsum=$(files_sum "${L}p5")
out=$("$G" apply --disk "$L" --release "$REL" --region-start $LS --region-end $RE 2>"$W/err1"); rc=$?
check "双系统（不删安装器分区）成功" test $rc = 0
bk=$(printf '%s\n' "$out" | grep '^BACKUP')
bp=$(field "$bk" path); bn=$(basename "$bp")
check "BACKUP：在内存里（GK3_RUNDIR）、ram=yes" test "${bp%/*}/$(field "$bk" ram)" = "$GK3_RUNDIR/yes"
check "这份备份在" test -s "$bp"
check "介质分区一个字节都没写" test "$(files_sum "${L}p5")" = "$lsum"
check "ESP 上没有日志与备份（gaokun3/ 不存在）" on_part "${L}p1" test ! -e gaokun3
check "介质分区没有被挂上" test -z "$(findmnt -rno TARGET -S "${L}p5")"
"$G" job run plan --sector 512 --region-start 2048 --region-end 1000000 >/dev/null 2>"$W/errj"
jid=$(sed -n 's/^JOB .*id=\([^ ]*\).*/\1/p' "$W/errj" | head -1)
check "任务的输出在内存里" test -s "$GK3_RUNDIR/jobs/$jid/out"
check "任务结束后介质分区仍然没写" test "$(files_sum "${L}p5")" = "$lsum"

echo "═══ 2. remove-installer：不相邻 → 删掉、不扩 ═══"
G1=$(gpt_sum "$L")
out=$(GK3_MEDIUM_FILE=$W/none "$G" remove-installer --disk "$L" 2>"$W/err2"); rc=$?
check "没有读进内存（没有记录）：拒绝 live-missing、盘没动" test "$rc/$(grep -o 'code=[a-z-]*' "$W/err2" | head -1)/$(gpt_sum "$L")" = "1/code=live-missing/$G1"
mount -o ro "${L}p5" "$W/seed"
out=$("$G" remove-installer --disk "$L" 2>"$W/err3"); rc=$?
umount "$W/seed"
check "挂着：拒绝 live-busy、盘没动" test "$rc/$(grep -o 'code=[a-z-]*' "$W/err3" | head -1)/$(gpt_sum "$L")" = "1/code=live-busy/$G1"
UD=$(num_of "$L" userdata); UDL=$(last_of "$L" "$UD")
out=$("$G" remove-installer --disk "$L" 2>"$W/err4"); rc=$?
rmv=$(printf '%s\n' "$out" | grep '^REMOVED')
check "删掉了：REMOVED grow=no" test "$rc/$(field "$rmv" grow)" = 0/no
check "GPT 里没有 GK3LIVE 了" test -z "$(num_of "$L" GK3LIVE)"
check "内核里也没有了" test ! -e "/sys/class/block/$(basename "$L")p5"
check "userdata 没动" test "$(last_of "$L" "$UD")" = "$UDL"
ESP=${L}p1
bk=$(printf '%s\n' "$out" | grep '^BACKUP')
check "这一步的备份在内存里（ram=yes）" test "$(dirname "$(field "$bk" path)")/$(field "$bk" ram)" = "$GK3_RUNDIR/yes"
check "ESP 上没有日志与备份（gaokun3/ 不存在）" on_part "$ESP" test ! -e gaokun3
check "ESP：旧脚本的 LiveCD 启动项与内核删掉了，别的启动项还在" on_part "$ESP" sh -c 'test ! -e loader/entries/gaokun3-live.conf && test ! -e EFI/gaokun3 && test -s loader/entries/other.conf'
check "ESP 上本来就没有我们的 systemd-boot：不报 esp-kept" sh -c "! printf '%s\n' \"\$1\" | grep -q 'code=esp-kept'" _ "$out"
check "probe：介质分区没有了 → 盘不再标 medium" test "$(field "$("$G" probe 2>/dev/null | grep "^DISK path=$L ")" medium)" = no

echo "═══ 2b. 还没装 Android（Windows 安装器只写入过本机磁盘的安装介质）：删掉安装器分区，ESP 还原 ═══"
# 写入本机磁盘之后的 ESP：回落路径是 systemd-boot（带版本标记）、原件留成 .before-gaokun3、默认进 Windows 的 loader.conf、
# EFI/systemd 里一份 systemd-boot；没有别的系统的启动项
L2=$(mkdisk "$W/b2.img" end) || { bad "造盘"; exit 1; }
{ cat "$GK3_SDBOOT"; printf '#### LoaderInfo: systemd-boot 257.13 ####'; } > "$W/sd-tagged.efi"
m=$W/seed; mount -t vfat "${L2}p1" "$m"
rm -rf "$m/loader" "$m/EFI/gaokun3"; mkdir -p "$m/loader" "$m/EFI/systemd"
cp "$W/win-bootmgr.efi" "$m/EFI/BOOT/BOOTAA64.EFI.before-gaokun3"
cp "$W/sd-tagged.efi" "$m/EFI/BOOT/BOOTAA64.EFI"; cp "$W/sd-tagged.efi" "$m/EFI/systemd/systemd-bootaa64.efi"
printf 'timeout 5\nconsole-mode keep\neditor no\ndefault auto-windows\n' > "$m/loader/loader.conf"
umount "$m"
toram "$L2"
out=$("$G" remove-installer --disk "$L2" 2>"$W/err2b"); rc=$?
check "删掉了：REMOVED grow=no" test "$rc/$(field "$(printf '%s\n' "$out" | grep '^REMOVED')" grow)" = 0/no
check "ESP：回落路径换回 Windows 启动管理器" on_part "${L2}p1" cmp -s EFI/BOOT/BOOTAA64.EFI "$W/win-bootmgr.efi"
check "ESP：loader/、EFI/systemd、.before-gaokun3 都删了" on_part "${L2}p1" sh -c 'test ! -e loader && test ! -e EFI/systemd && test ! -e EFI/BOOT/BOOTAA64.EFI.before-gaokun3'
check "ESP：Windows 启动管理器本身没动" on_part "${L2}p1" cmp -s EFI/Microsoft/Boot/bootmgfw.efi "$W/win-bootmgr.efi"
check "日志写明 ESP 还原了" grep -q 'ESP: restored' "$W/err2b"
check "还原成功：没有 NOTE esp-kept" sh -c "! printf '%s\n' \"\$1\" | grep -q 'code=esp-kept'" _ "$out"
losetup -d "$L2"; rm -f "$W/b2.img"

echo "═══ 2c. 同上，新版写入的安装介质（回落路径是 Visor、EFI/visor/ 下是资源与 boot.conf） ═══"
# visor_media <ESP> plain|foreign|userconf：写入本机磁盘之后的 ESP（另有用户用 Visor 自带的 install.sh 装的壁纸）。foreign：留着别的系统的
# 启动项 other.conf；userconf：装之前已有用户自己的 boot.conf（留成了 .before-gaokun3）
visor_media() {
    local m=$W/seed
    mount -t vfat "$1" "$m" || return 1
    rm -rf "$m/EFI/gaokun3" "$m/loader/entries/gaokun3-live.conf"
    [ "$2" = foreign ] || rm -rf "$m/loader"
    cp "$W/win-bootmgr.efi" "$m/EFI/BOOT/BOOTAA64.EFI.before-gaokun3"
    cp "$GK3_VISOR/visor_aa64.efi" "$m/EFI/BOOT/BOOTAA64.EFI"
    mkdir -p "$m/EFI/visor/icons" "$m/EFI/visor/backgrounds"
    cp "$GK3_VISOR"/icons/*.png "$m/EFI/visor/icons/"; cp "$GK3_VISOR/logo.png" "$m/EFI/visor/"
    head -c 5000 /dev/urandom > "$m/EFI/visor/backgrounds/default.png"   # 不是安装器写的：只删资源时留着
    cp "$m/EFI/visor/backgrounds/default.png" "$W/wallpaper.png"
    cp "$W/bootconf-windows" "$m/EFI/visor/boot.conf"; echo log > "$m/EFI/visor/boot.log"
    [ "$2" = userconf ] && printf 'timeout=3\n' > "$m/EFI/visor/boot.conf.before-gaokun3"
    umount "$m"
}
for kind in plain userconf foreign; do
    L2=$(mkdisk "$W/b3.img" end) || { bad "造盘"; exit 1; }
    visor_media "${L2}p1" $kind || bad "摆 ESP"
    toram "$L2"
    out=$("$G" remove-installer --disk "$L2" 2>"$W/err2c"); rc=$?
    check "$kind：删掉了（REMOVED）" test "$rc/$(field "$(printf '%s\n' "$out" | grep '^REMOVED')" grow)" = 0/no
    check "$kind：Windows 启动管理器本身没动" on_part "${L2}p1" cmp -s EFI/Microsoft/Boot/bootmgfw.efi "$W/win-bootmgr.efi"
    case $kind in
    plain)
        check "plain：回落路径换回 Windows 启动管理器，EFI/visor/ 与 .before-gaokun3 都删了" on_part "${L2}p1" sh -c \
            'cmp -s EFI/BOOT/BOOTAA64.EFI "$1" && test ! -e EFI/visor && test ! -e EFI/BOOT/BOOTAA64.EFI.before-gaokun3' _ "$W/win-bootmgr.efi"
        check "plain：还原成功，没有 NOTE esp-kept" sh -c "! printf '%s\n' \"\$1\" | grep -q 'code=esp-kept'" _ "$out" ;;
    userconf)
        check "userconf：回落路径换回，资源删了，装之前的 boot.conf 换回、日志与用户的壁纸留着" on_part "${L2}p1" sh -c \
            'cmp -s EFI/BOOT/BOOTAA64.EFI "$1" && [ "$(cat EFI/visor/boot.conf)" = timeout=3 ] && test ! -e EFI/visor/boot.conf.before-gaokun3 &&
             test ! -e EFI/visor/icons && test ! -e EFI/visor/logo.png && cmp -s EFI/visor/backgrounds/default.png "$2" && test -s EFI/visor/boot.log' \
            _ "$W/win-bootmgr.efi" "$W/wallpaper.png" ;;
    foreign)
        check "foreign：回落路径上的 Visor、资源与我们写的 boot.conf 都留着" on_part "${L2}p1" sh -c \
            'cmp -s EFI/BOOT/BOOTAA64.EFI "$1/visor_aa64.efi" && cmp -s EFI/visor/boot.conf "$2" && cmp -s EFI/visor/logo.png "$1/logo.png" &&
             cmp -s EFI/visor/icons/windows.png "$1/icons/windows.png" && test -s loader/entries/other.conf' _ "$GK3_VISOR" "$W/bootconf-windows"
        check "foreign：NOTE esp-kept why=foreign" sh -c "printf '%s\n' \"\$1\" | grep -q 'code=esp-kept why=foreign'" _ "$out" ;;
    esac
    losetup -d "$L2"; rm -f "$W/b3.img"
done

echo "═══ 3. 双系统 + --remove-installer：相邻 → 并进 userdata ═══"
losetup -d "$L"
L=$(mkdisk "$W/b.img" end) || { bad "造盘"; exit 1; }
toram "$L"
CE=$(( $(last_of "$L" 3) + 1 )); LF=$(first_of "$L" 5); LL=$(last_of "$L" 5); WR=$(first_of "$L" 4)
out=$("$G" plan --sector 512 --region-start $CE --region-end $((LF - 1)) --disk "$L" --remove-installer 2>/dev/null)
rm_line=$(printf '%s\n' "$out" | grep '^PLAN op=rmlive')
pud=$(printf '%s\n' "$out" | grep '^PLANSUM'); pud=$(field "$pud" userdata_mib)
check "plan：merge=yes，并进去之后多 1 GiB" test "$(field "$rm_line" merge)/$(field "$rm_line" userdata_mib)" = "yes/$((pud + 1024))"
out=$("$G" apply --disk "$L" --release "$REL" --region-start $CE --region-end $((LF - 1)) --remove-installer 2>"$W/err5"); rc=$?
check "安装 + 删安装器分区成功" test $rc = 0 || tail -20 "$W/err5"
rmv=$(printf '%s\n' "$out" | grep '^REMOVED')
check "REMOVED grow=yes、userdata_mib 对" test "$(field "$rmv" grow)/$(field "$rmv" userdata_mib)" = "yes/$((pud + 1024))"
check "进度里有 remove-installer" grep -q '^PROGRESS 92 remove-installer' "$W/err5"
check "没有 NOTE installer-kept" test -z "$(printf '%s\n' "$out" | grep 'installer-kept')"
UD=$(num_of "$L" userdata)
want=$(( $(first_of "$L" "$UD") + ($WR - $(first_of "$L" "$UD")) / 2048 * 2048 - 1 ))
check "userdata 扩到 WinRE 之前（按 MiB 取整）" test "$(last_of "$L" "$UD")" = "$want"
check "GK3LIVE 没有了，WinRE 还在原处" test "$(num_of "$L" GK3LIVE)/$(first_of "$L" 4)" = "/$WR"
check "内核里的 userdata 是新的大小" test "$(part_bytes "${L}p$UD")" = "$(( (want - $(first_of "$L" "$UD") + 1) * 512 ))"
check "ext4 扩满了分区" test "$(ext4_bytes "${L}p$UD")" = "$(part_bytes "${L}p$UD")"
check "e2fsck 之后文件系统干净" e2fsck -f -n "${L}p$UD" >/dev/null 2>&1
check "ESP 上有 Android 的条目（gk3-android.conf）、没有日志与备份" on_part "${L}p1" sh -c "cmp -s loader/entries/gk3-android.conf '$W/entry.conf' && test ! -e gaokun3"

echo "═══ 4. 整盘清空：保留安装器分区 ═══"
losetup -d "$L"
L=$(mkdisk "$W/c.img" end) || { bad "造盘"; exit 1; }
toram "$L"
before=$(part_line "$L" 5); LF=$(first_of "$L" 5); LL=$(last_of "$L" 5)
lsum=$(files_sum "${L}p5")
out=$("$G" plan --mode wipe --disk "$L" 2>/dev/null)
kp=$(printf '%s\n' "$out" | grep '^PLAN op=keep')
check "plan --mode wipe：PLAN op=keep name=GK3LIVE 原位置" test "$(field "$kp" name)/$(field "$kp" start)/$(field "$kp" end)" = "GK3LIVE/$LF/$LL"
ud_end=$(field "$(printf '%s\n' "$out" | grep 'name=userdata')" end)
check "Android 排在它前面、userdata 紧挨着它" test "$ud_end" -lt "$LF" -a $((LF - ud_end)) -le 2048
out=$("$G" apply --disk "$L" --release "$REL" --mode wipe 2>"$W/err6"); rc=$?
check "整盘清空成功" test $rc = 0 || tail -20 "$W/err6"
n=$(num_of "$L" GK3LIVE)
check "新表里 GK3LIVE 的类型、GUID、起止、属性、名字原样" test "$(part_line "$L" "$n")" = "$before"
check "GK3LIVE 上的文件一个字节都没变" test "$(files_sum "${L}p$n")" = "$lsum"
bk=$(printf '%s\n' "$out" | grep '^BACKUP')
check "这次的分区表备份在内存里（ram=yes）" test "$(dirname "$(field "$bk" path)")/$(field "$bk" ram)" = "$GK3_RUNDIR/yes"
check "WinRE、C: 都没了（8 个分区：ESP + 6 个 Android + GK3LIVE）" test "$(sgdisk -p "$L" | grep -cE '^ +[0-9]+ ')" = 8
check "日志写明先写了 Visor 与 boot.conf" grep -q 'Visor and boot.conf written first' "$W/err6"
check "ESP：回落路径是 Visor，boot.conf 不显示菜单（新 ESP 上只有 Android；安装器分区不算其他系统）" \
    on_part "${L}p1" sh -c "cmp -s EFI/BOOT/BOOTAA64.EFI '$GK3_VISOR/visor_aa64.efi' && cmp -s EFI/visor/boot.conf '$W/bootconf-android'"
check "ESP：第一级与 Android 的条目都在，EFI/gk3boot/ 下只有第一级，没有 systemd-boot 与 loader.conf" \
    on_part "${L}p1" sh -c "cmp -s EFI/gk3boot/gk3boot.efi '$GK3_GK3BOOT/gk3boot-stage1.efi' && [ \"\$(ls -A EFI/gk3boot)\" = gk3boot.efi ] && cmp -s loader/entries/gk3-android.conf '$W/entry.conf' && test ! -e loader/loader.conf && test ! -e EFI/systemd"
s1v=$(s1_of "$L")
check "按第一级的规则：从 boot_a 加载 boot.img 里的第二级：$s1v" test "$s1v" = "S1 slot=a ver=$S2V sel=boot"
check "记录里的介质照样认得出（分区号变了也行）" test "$(field "$("$G" probe 2>/dev/null | grep "GK3LIVE")" ram)" = yes
UD=$(num_of "$L" userdata)
out=$("$G" remove-installer --disk "$L" 2>"$W/err7"); rc=$?
rmv=$(printf '%s\n' "$out" | grep '^REMOVED')
check "remove-installer：grow=yes" test "$rc/$(field "$rmv" grow)" = 0/yes
lu=$(sgdisk -p "$L" | awk '/last usable sector is/{print $NF}')
check "userdata 扩到盘尾（原 WinRE 的空间也并进来）" test $(( lu - $(last_of "$L" "$UD") )) -lt 2048
check "ext4 扩满了分区" test "$(ext4_bytes "${L}p$UD")" = "$(part_bytes "${L}p$UD")"
check "ESP 上有 Android：回落路径仍是 Visor、条目与 boot.conf 还在" on_part "${L}p1" sh -c "cmp -s EFI/BOOT/BOOTAA64.EFI '$GK3_VISOR/visor_aa64.efi' && test -s loader/entries/gk3-android.conf && test -s EFI/visor/boot.conf"

echo "═══ 5. apply --remove-installer 而盘上没有它：动盘之前拒绝 ═══"
G1=$(gpt_sum "$L")
out=$("$G" apply --disk "$L" --release "$REL" --mode reinstall --remove-installer 2>"$W/err8"); rc=$?
check "ERR live-missing touched=no、盘没动" test "$rc/$(grep -o 'code=[a-z-]*' "$W/err8" | head -1)/$(grep -o 'touched=[a-z]*' "$W/err8" | head -1)/$(gpt_sum "$L")" = "1/code=live-missing/touched=no/$G1"

echo "═══ 6. 读进内存的介质不像安装器分区（这里是 ESP）：不认、不删 ═══"
n=$(basename "${L}p1")
printf 'part=%s\ndisk=%s\nstart=%s\nsize=%s\nram=yes\n' "$n" "$(basename "$L")" "$(cat /sys/class/block/$n/start)" "$(cat /sys/class/block/$n/size)" > "$GK3_MEDIUM_FILE"
pl=$("$G" probe 2>/dev/null | grep "^PART path=${L}p1 ")
check "probe：ESP 是介质（medium=yes）但没有 ram=" test "$(field "$pl" medium)/$(field "$pl" ram)" = yes/
G1=$(gpt_sum "$L")
out=$("$G" remove-installer --disk "$L" 2>"$W/err9"); rc=$?
check "remove-installer：拒绝 live-missing、盘没动" test "$rc/$(grep -o 'code=[a-z-]*' "$W/err9" | head -1)/$(gpt_sum "$L")" = "1/code=live-missing/$G1"
out=$("$G" apply --disk "$L" --release "$REL" --mode wipe 2>"$W/err10"); rc=$?
check "整盘清空：介质在这块盘上又不是安装器分区 → 拒绝 wipe-medium、盘没动" test "$rc/$(grep -o 'code=[a-z-]*' "$W/err10" | head -1)/$(gpt_sum "$L")" = "1/code=wipe-medium/$G1"

# ── ESP 的新布局 ──
OMID=fedcba9876543210fedcba9876543210
# 别的发行版用 kernel-install 装的 <machine-id>/<内核版本>/（不是 Android 的）；本来就空着的 <machine-id>/
KMID=ffeeddccbbaa99887766554433221100; EMID=77777777777777777777777777777777
# GK3_TEST_ESP_STOP 的步骤名（src/espinst.c 的 gk3w_ei_run）加上这一步做的事，用在消息里
step_desc() {
    local d
    case $1 in
        apply-loader-conf | bootmgr-loader-conf) d='loader.conf 里我们的 default 行改成 default gk3-android.conf' ;;
        apply-loader-strip | bootmgr-loader-strip) d='删掉 loader.conf 里的这一行' ;;
        apply-cleanup | bootmgr-cleanup) d=清理旧布局 ;;
        apply-backup) d='留 .before-gaokun3 备份' ;;
        apply-stage1 | bootmgr-stage1) d=写第一级 ;;
        apply-entry | bootmgr-entry) d='写 gk3-android.conf' ;;
        apply-assets) d='写 Visor 的资源' ;;
        apply-boot-conf) d='写 boot.conf' ;;
        apply-visor | bootmgr-visor) d='换上 Visor' ;;
        bootmgr-boot-conf) d='写 Visor 的资源与 boot.conf' ;;
        *) d=? ;;
    esac
    echo "$1（$d）"
}
# 新布局装好了：回落路径是 Visor、boot.conf 是 $2（others / android / windows）、gk3boot 的第一级、Android 的条目
new_ok() {
    on_part "$1" sh -c 'cmp -s EFI/BOOT/BOOTAA64.EFI "$1/visor_aa64.efi" && cmp -s EFI/visor/logo.png "$1/logo.png" &&
        cmp -s EFI/visor/icons/windows.png "$1/icons/windows.png" && test ! -e EFI/visor/backgrounds &&
        cmp -s EFI/gk3boot/gk3boot.efi "$2/gk3boot-stage1.efi" &&
        cmp -s loader/entries/gk3-android.conf "$3" && cmp -s EFI/visor/boot.conf "$4"' \
        _ "$GK3_VISOR" "$GK3_GK3BOOT" "$W/entry.conf" "$W/bootconf-$2"
}
# ROM v1.0.0 的 HAL 部署的版本目录名（prebuilt-gk3boot 的 version）：现役的、上一版（gk3prev 用的）、用户条目引用的一个
VCUR=0.2.0-e5.g7d1c0a3; VPREV=0.1.9-e5.g52be1f0; VUSER=0.1.8-e5.g3c09f11
# 以前的安装器写的直连条目：old_direct <machine-id> <槽>
old_direct() {
    printf 'title      crDroid 16.0 (gaokun3) — slot _%s\nversion    gaokun3-slot-%s\nsort-key   zandroid%s\noptions    androidboot.hardware=gaokun3 androidboot.slot_suffix=_%s\nlinux      /%s/android/slot_%s/Image\ndevicetree /%s/android/slot_%s/gaokun3.dtb\ninitrd     /%s/android/slot_%s/ramdisk.img\n' \
        "$2" "$2" "$2" "$2" "$1" "$2" "$1" "$2" "$1" "$2"
}
# ROM v1.0.0 的 HAL 写的入口条目：old_gk3 <标题> <sort-key> <槽> <版本>
old_gk3() {
    printf 'title      %s\nversion    gk3boot-%s\nsort-key   %s\nefi        /EFI/gk3boot/%s/gk3boot.efi\noptions    gk3.observe=0 gk3.hint=%s gk3.dispatch=1\n' \
        "$1" "$4" "$2" "$4" "$3"
}
# ROM v1.0.0 的旧布局（systemd-boot 是随带的那一份；Windows 的原件已留成 .before-gaokun3）：以前的安装器写的直连条目与
# <machine-id>/android/、救援条目与 <machine-id>/rescue/，HAL 写的 gk3boot-android-*、gk3prev、gk3boot-tools.conf、版本目录与
# 日志；外加用户条目（引用一个版本目录）、另一个 machine-id 的直连条目、别的发行版的 <machine-id>/<内核版本>/ 与它的条目、
# 一个空着的 <machine-id>/
old_esp() {
    local m=$W/seed s
    mount -t vfat "$1" "$m" || return 1
    rm -rf "$m/EFI/visor" "$m/EFI/gk3boot" "$m/loader" "$m/EFI/systemd" "$m/EFI/Linux" "$m/$MID" "$m/$OMID" "$m/$KMID" "$m/$EMID"
    cp "$GK3_SDBOOT" "$m/EFI/BOOT/BOOTAA64.EFI"
    cp "$W/win-bootmgr.efi" "$m/EFI/BOOT/BOOTAA64.EFI.before-gaokun3"
    mkdir -p "$m/EFI/systemd" "$m/loader/entries" "$m/$MID/rescue" "$m/$OMID/android/slot_a" "$m/EFI/gk3boot/$VCUR" \
             "$m/EFI/gk3boot/$VPREV" "$m/EFI/gk3boot/$VUSER" "$m/EFI/gk3boot/log"
    cp "$GK3_SDBOOT" "$m/EFI/systemd/systemd-bootaa64.efi"
    printf 'timeout 5\nconsole-mode keep\neditor no\ndefault *-android-a.conf\n' > "$m/loader/loader.conf"
    for s in a b; do
        mkdir -p "$m/$MID/android/slot_$s"; head -c 70000 /dev/urandom > "$m/$MID/android/slot_$s/Image"
        old_direct "$MID" $s > "$m/loader/entries/$MID-android-$s.conf"
    done
    printf 'title      gaokun3 rescue (slot a kernel)\nlinux      /%s/android/slot_a/Image\ninitrd     /%s/rescue/initrd\noptions    loglevel=3 panic=10 gk3.squash=/gaokun3/rescue.squashfs\n' \
        "$MID" "$MID" > "$m/loader/entries/$MID-rescue.conf"
    echo r > "$m/$MID/rescue/initrd"
    old_direct "$OMID" a > "$m/loader/entries/$OMID-android-a.conf"; echo k > "$m/$OMID/android/slot_a/Image"
    mkdir -p "$m/$KMID/6.12.0-1-arm64" "$m/$EMID"; echo k > "$m/$KMID/6.12.0-1-arm64/linux"
    printf 'title Debian\nlinux /%s/6.12.0-1-arm64/linux\n' "$KMID" > "$m/loader/entries/$KMID-6.12.0-1-arm64.conf"
    old_gk3 Android 0gk3 a "$VCUR" > "$m/loader/entries/gk3boot-android-a+2.conf"
    old_gk3 Android 0gk3 b "$VCUR" > "$m/loader/entries/gk3boot-android-b.conf"
    old_gk3 'Android (previous loader)' 0gk3prev a "$VPREV" > "$m/loader/entries/gk3prev-android-a.conf"
    printf 'title      Android fastboot / boot menu\nversion    gk3boot-%s\nsort-key   0gk3tools\nefi        /EFI/gk3boot/%s/gk3boot.efi\noptions    gk3.action=fastboot\n' \
        "$VCUR" "$VCUR" > "$m/loader/entries/gk3boot-tools.conf"
    printf 'title Arch\nefi /EFI/gk3boot/%s/gk3boot.efi\n' "$VUSER" > "$m/loader/entries/arch.conf"
    echo old > "$m/EFI/gk3boot/$VCUR/gk3boot.efi"; echo old > "$m/EFI/gk3boot/$VCUR/fastboot.img"
    echo prev > "$m/EFI/gk3boot/$VPREV/gk3boot.efi"
    echo user > "$m/EFI/gk3boot/$VUSER/gk3boot.efi"; echo log > "$m/EFI/gk3boot/log/boot-1.txt"
    umount "$m"
}
# 断电的不变式（同 test/test_esp.c 的 power_cut_ok）：inv <ESP> <盘> <原来的回落路径> <strict>。loader.conf 里我们写的旧
# default 行（default *-android-<x>.conf）在删旧条目之前就已改成 default gk3-android.conf：旧条目没了时它不能还在。第一级在时
# 总能选中带第二级的槽启动 Android（s1eval 的 sel=boot）。回落路径已是 Visor：旧布局的条目（本 machine-id 的直连条目、
# gk3boot-android-*）都已删掉，gk3-android.conf 是正文、第一级找得到第二级。回落路径没变：strict 为 0 时就算成立（安装写
# gk3-android.conf 之前的几步：旧外层这时可以进不了 Android）；为 1 时（bootmgr 每一步、安装从写 gk3-android.conf 起）旧外层
# 还要能启动 Android，按 loader.conf 里的那一行：旧的还在时，旧布局的条目还在，或者 gk3-android.conf 是正文、第一级找得到
# 第二级；default gk3-android.conf 时 gk3-android.conf 是正文；都没有时 systemd-boot 取排序最前的条目（sort-key，再按 version
# 从大到小、带 version 行的在前，最后按 ID），sort-key 为 0gk3 的条目里不能有带 version 行的（旧入口条目会排在
# gk3-android.conf 之前），gk3-android.conf 是正文
inv() {
    local esp=$1 disk=$2 fb=$3 strict=$4 r s f o e d v
    r=$(on_part "$esp" sh -c 'o=noold; ls loader/entries 2>/dev/null | grep -qE "^($4-android-|gk3boot-android-).*\.conf$" && o=old
        e=noentry; cmp -s loader/entries/gk3-android.conf "$3" && e=entry
        if cmp -s EFI/BOOT/BOOTAA64.EFI "$1"; then f=same; elif cmp -s EFI/BOOT/BOOTAA64.EFI "$2"; then f=visor; else f=bad; fi
        d=none; grep -qE "^[[:space:]]*default gk3-android\.conf[[:space:]]*$" loader/loader.conf 2>/dev/null && d=g3
        grep -qE "^[[:space:]]*default \*-android-[ab]\.conf[[:space:]]*$" loader/loader.conf 2>/dev/null && d=old
        v=nover
        for c in loader/entries/*.conf; do
            [ -f "$c" ] && grep -qE "^[[:space:]]*sort-key[[:space:]]+0gk3[[:space:]]*$" "$c" && grep -qE "^[[:space:]]*version[[:space:]]" "$c" && v=ver
        done
        echo "$f/$o/$e/$d/$v"' _ "$fb" "$GK3_VISOR/visor_aa64.efi" "$W/entry.conf" "$MID")
    s=$(s1_of "$disk")
    IFS=/ read -r f o e d v <<<"$r"
    if [ "$o/$d" = noold/old ]; then
        echo "    old entries are gone while loader.conf still has our old default line: $r; $s"; return 1
    fi
    if [ "$f" = same ] && [ "$strict" = 1 ]; then
        case "$d" in
            g3) [ "$e" = entry ] || { echo "    default gk3-android.conf but gk3-android.conf is not the entry: $r; $s"; return 1; } ;;
            none) [ "$v/$e" = nover/entry ] || { echo "    no default of ours, and the first 0gk3 entry is not gk3-android.conf: $r; $s"; return 1; } ;;
        esac
    fi
    case "$f/$o/$e/$s" in
        visor/noold/entry/"S1 slot="*" sel=boot") return 0 ;;
        same/old/*/"S1 no-stage1" | same/old/*/"S1 slot="*" sel=boot" | same/*/entry/"S1 slot="*" sel=boot") return 0 ;;
        same/*/*/"S1 no-stage1" | same/*/*/"S1 slot="*" sel=boot") [ "$strict" = 0 ] && return 0 ;;
    esac
    echo "    fallback/old entries/gk3-android.conf/our default line in loader.conf/versioned 0gk3 entry: $r; $s"
    return 1
}
# 旧布局上另有一份坏了的 gk3-android.conf：empty 空文件（以前写它时断电）、part 前 30 字节、noefi 没有 efi 行（用户改过）
bad_entry() {
    case $2 in
        empty) on_rw "$1" sh -c ': > loader/entries/gk3-android.conf' ;;
        part) on_rw "$1" sh -c 'head -c 30 "$1" > loader/entries/gk3-android.conf' _ "$W/entry.conf" ;;
        noefi) on_rw "$1" sh -c 'grep -v "^efi" "$1" > loader/entries/gk3-android.conf' _ "$W/entry.conf" ;;
    esac
}

echo "═══ 7. ROM v1.0.0 旧布局的 ESP 上重新安装（清理旧布局，loader.conf 只删我们的 default 行，EFI/systemd 不动） ═══"
L=$(mkdisk "$W/d.img" end) || { bad "造盘"; exit 1; }
CE=$(( $(last_of "$L" 3) + 1 )); LF=$(first_of "$L" 5)
out=$(GK3_MEDIUM_FILE=$W/none "$G" apply --disk "$L" --release "$REL" --region-start $CE --region-end $((LF - 1)) 2>"$W/err11"); rc=$?
check "双系统装完（新布局）" test $rc = 0 || tail -20 "$W/err11"
ESP=$(esp_of "$L")
check "新布局：Visor、boot.conf（有 Windows，显示菜单）、gk3boot 的第一级、Android 的条目" new_ok "$ESP" others
old_esp "$ESP" || bad "摆旧布局"
mount -o ro -t vfat "$ESP" "$W/seed"; cp "$W/seed/loader/loader.conf" "$W/loader.conf.before"; umount "$W/seed"
grep -v '^default \*-android-a\.conf$' "$W/loader.conf.before" > "$W/loader.conf.want"
check "旧布局：第一级还没有（s1eval：no-stage1）" test "$(s1_of "$L")" = "S1 no-stage1"
out=$(GK3_MEDIUM_FILE=$W/none "$G" apply --disk "$L" --release "$REL" --mode reinstall --keep-data yes 2>"$W/err12"); rc=$?
check "重新安装成功" test $rc = 0 || tail -20 "$W/err12"
check "新布局装好" new_ok "$ESP" others
check "旧条目、本 machine-id 的直连条目与救援条目、gk3prev、gk3boot-tools 都删了" on_part "$ESP" sh -c '! ls loader/entries | grep -qE "^($1-|gk3boot-|gk3prev-)"' _ "$MID"
check "本 machine-id 的 android/ 与 rescue/、现役与上一版的版本目录都删了" on_part "$ESP" sh -c 'test ! -e "$1/android" && test ! -e "$1/rescue" && test ! -e "EFI/gk3boot/$2" && test ! -e "EFI/gk3boot/$3"' _ "$MID" "$VCUR" "$VPREV"
check "用户条目与它引用的版本目录、日志目录留着" on_part "$ESP" sh -c 'test -s loader/entries/arch.conf && test -s "EFI/gk3boot/$1/gk3boot.efi" && test -s EFI/gk3boot/log/boot-1.txt' _ "$VUSER"
check "另一个 machine-id 的直连条目（linux 行没改过）同样删了，它的目录随之删掉" on_part "$ESP" sh -c '! ls loader/entries | grep -q "^$1-" && test ! -e "$1"' _ "$OMID"
check "别的发行版的 <machine-id>/6.12.0-1-arm64/ 与它的条目、本来就空着的 <machine-id>/ 原样留着" on_part "$ESP" sh -c \
    'test -s "$1/6.12.0-1-arm64/linux" && test -s "loader/entries/$1-6.12.0-1-arm64.conf" && test -d "$2"' _ "$KMID" "$EMID"
check "loader.conf 只删了我们的 default 行，EFI/systemd/ 原样留着" on_part "$ESP" sh -c '! cmp -s "$1" "$2" && cmp -s loader/loader.conf "$2" &&
    cmp -s EFI/systemd/systemd-bootaa64.efi "$3"' _ "$W/loader.conf.before" "$W/loader.conf.want" "$GK3_SDBOOT"
check "Windows 原件的备份没被换掉（回落路径上的 systemd-boot 是我们的）" on_part "$ESP" cmp -s EFI/BOOT/BOOTAA64.EFI.before-gaokun3 "$W/win-bootmgr.efi"
check "按第一级的规则找得到第二级：$(s1_of "$L")" test "$(s1_of "$L")" = "S1 slot=a ver=$S2V sel=boot"
check "日志写明了清理与 Visor" grep -q 'EFI/BOOT/BOOTAA64.EFI is now Visor' "$W/err12"

echo "═══ 8. 重新安装在写 ESP 的每一步之后中止（断电）：外层没变，或 Visor 能启动 Android；重跑能装完 ═══"
for st in apply-loader-conf apply-cleanup apply-loader-strip apply-backup apply-stage1 apply-entry apply-assets apply-boot-conf apply-visor; do
    old_esp "$ESP" || bad "摆旧布局"
    GK3_TEST_ESP_STOP=$st GK3_MEDIUM_FILE=$W/none "$G" apply --disk "$L" --release "$REL" --mode reinstall --keep-data yes >/dev/null 2>"$W/cut.err"
    rc=$?; sd=$(step_desc $st)
    check "${sd}之后中止（ERR test-stop touched=yes）" sh -c "[ $rc != 0 ] && grep -q '^ERR code=test-stop .*touched=yes' '$W/cut.err'"
    case $st in apply-loader-conf | apply-cleanup | apply-loader-strip | apply-backup | apply-stage1) strict=0 ;; *) strict=1 ;; esac
    check "${sd}之后：回落路径没变$([ $strict = 1 ] && echo '且旧外层仍能启动 Android')，或 Visor 经条目与第一级能找到第二级" inv "$ESP" "$L" "$GK3_SDBOOT" $strict
done
out=$(GK3_MEDIUM_FILE=$W/none "$G" apply --disk "$L" --release "$REL" --mode reinstall --keep-data yes 2>"$W/err13"); rc=$?
check "中止之后重跑：装完" test $rc = 0
check "中止之后重跑：新布局都在" new_ok "$ESP" others

echo "═══ 9. 回落路径上是用户自己的 systemd-boot、ESP 上有 UKI 与别的系统的条目：换上 Visor 之前先留原件 ═══"
# 另外 boot.conf 是我们没写完的（正文的前 40 字节：以前原地截断写入时断电留下的）：不当成用户的原件留备份
mount -t vfat "$ESP" "$W/seed"
cp "$W/user-sdboot.efi" "$W/seed/EFI/BOOT/BOOTAA64.EFI"
mkdir -p "$W/seed/EFI/Linux"; head -c 5000 /dev/urandom > "$W/seed/EFI/Linux/arch-linux.efi"
head -c 40 "$W/bootconf-others" > "$W/seed/EFI/visor/boot.conf"
umount "$W/seed"
out=$(GK3_MEDIUM_FILE=$W/none "$G" apply --disk "$L" --release "$REL" --mode reinstall --keep-data yes 2>"$W/err14"); rc=$?
check "重新安装成功" test $rc = 0 || tail -20 "$W/err14"
check "用户的 systemd-boot 留成了 .before-gaokun3（Windows 那份可以丢：bootmgfw.efi 还在）" on_part "$ESP" cmp -s EFI/BOOT/BOOTAA64.EFI.before-gaokun3 "$W/user-sdboot.efi"
check "回落路径是 Visor，boot.conf 显示菜单" new_ok "$ESP" others
check "没写完的 boot.conf 换成了完整的正文，没有留成 .before-gaokun3、也没有留下 .tmp" \
    on_part "$ESP" sh -c 'test ! -e EFI/visor/boot.conf.before-gaokun3 && test ! -e EFI/visor/boot.conf.tmp && test ! -e loader/entries/gk3-android.conf.tmp'
check "用户的 UKI 与条目原样" on_part "$ESP" sh -c 'test -s EFI/Linux/arch-linux.efi && test -s loader/entries/arch.conf'
losetup -d "$L"; rm -f "$W/d.img"

# ── 只换启动管理器 ──
LOADER_GUID=4a67b082-0a4c-41cf-b6c7-440b29bb8c4f
efw() {   # efw <名字> <值>：假 efivarfs 里放一个 systemd-boot 变量
    local i v=$2
    { printf '\007\000\000\000'; for ((i = 0; i < ${#v}; i++)); do printf '%s\000' "${v:i:1}"; done; printf '\000\000'; } > "$GK3_EFIVARS/$1-$LOADER_GUID"
}
# ROM v1.0.0 写的 misc：GK3 记录里没有第二级的版本块（384 起的 144 字节为零，重算 CRC；新装的也是零，这里照样清一遍）
old_misc() {
    python3 -I - "$1" <<'PYEOF'
import struct, sys, zlib
with open(sys.argv[1], "r+b") as f:
    f.seek(8192); r = bytearray(f.read(2048))
    r[384:528] = bytes(144)
    struct.pack_into("<I", r, 2044, zlib.crc32(bytes(r[:2044])) & 0xffffffff)
    f.seek(8192); f.write(r)
PYEOF
}
# bcab <misc 分区> <a|b> <priority> <tries> <successful 0|1>：改 misc 里 BCAB（2048 起 32 字节）的一槽、重算 CRC，写到设备
bcab() {
    python3 -I - "$@" <<'PYEOF'
import os, struct, sys, zlib
dev, slot, pri, tries, ok = sys.argv[1], "ab".index(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), int(sys.argv[5])
with open(dev, "r+b") as f:
    f.seek(2048); bc = bytearray(f.read(32))
    v = struct.unpack_from("<H", bc, 12 + 2 * slot)[0] & ~0xFF
    struct.pack_into("<H", bc, 12 + 2 * slot, v | (pri & 15) | ((tries & 7) << 4) | ((ok & 1) << 7))
    struct.pack_into("<I", bc, 28, zlib.crc32(bytes(bc[:28])) & 0xffffffff)
    f.seek(2048); f.write(bc); f.flush(); os.fsync(f.fileno())
PYEOF
}
on_rw() {   # on_rw <分区> <命令…>：读写挂上，在挂载点里跑命令
    local p=$1 r; shift
    mount -t vfat "$p" "$W/seed" || return 1
    (cd "$W/seed" && "$@"); r=$?
    umount "$W/seed"
    return $r
}

echo "═══ 10. bootmgr：ROM v1.0.0 旧布局的盘只换启动管理器（不动分区与 misc） ═══"
L=$(mkdisk "$W/e.img" end) || { bad "造盘"; exit 1; }
CE=$(( $(last_of "$L" 3) + 1 )); LF=$(first_of "$L" 5)
out=$(GK3_MEDIUM_FILE=$W/none "$G" apply --disk "$L" --release "$REL" --region-start $CE --region-end $((LF - 1)) 2>"$W/err20"); rc=$?
check "双系统装完" test $rc = 0 || tail -20 "$W/err20"
ESP=$(esp_of "$L"); MISC=${L}p$(num_of "$L" misc)
old_esp "$ESP" || bad "摆旧布局"
old_misc "$MISC"
mount -o ro -t vfat "$ESP" "$W/seed"; cp "$W/seed/loader/loader.conf" "$W/loader.conf.before"; umount "$W/seed"
grep -v '^default \*-android-a\.conf$' "$W/loader.conf.before" > "$W/loader.conf.want"
G1=$(gpt_sum "$L"); MS=$(sha256sum < "$MISC")
rm -f "$GK3_EFIVARS"/*
efw LoaderEntryDefault "$MID-android-a.conf"; efw LoaderEntryOneShot arch.conf; efw LoaderConfigTimeout 5
out=$("$G" bootmgr --disk "$L" 2>"$W/err21"); rc=$?
check "bootmgr 成功" test $rc = 0 || tail -20 "$W/err21"
check "进度：1 check → 80 bootloader → 100 done" sh -c "grep '^PROGRESS' '$W/err21' | cut -d' ' -f2,3 | tr '\n' ' ' | grep -qx '1 check 80 bootloader 100 done '"
check "新布局装好（有 Windows：boot.conf 显示菜单）" new_ok "$ESP" others
check "分区表与 misc 一个字节不变" test "$(gpt_sum "$L")/$(sha256sum < "$MISC")" = "$G1/$MS"
check "旧条目、本 machine-id 的直连条目与救援条目、gk3prev、gk3boot-tools 都删了" on_part "$ESP" sh -c '! ls loader/entries | grep -qE "^($1-|gk3boot-|gk3prev-)"' _ "$MID"
check "本 machine-id 的 android/ 与 rescue/、现役与上一版的版本目录都删了" on_part "$ESP" sh -c 'test ! -e "$1/android" && test ! -e "$1/rescue" && test ! -e "EFI/gk3boot/$2" && test ! -e "EFI/gk3boot/$3"' _ "$MID" "$VCUR" "$VPREV"
check "用户条目与它引用的版本目录、日志目录留着" on_part "$ESP" sh -c 'test -s loader/entries/arch.conf && test -s "EFI/gk3boot/$1/gk3boot.efi" && test -s EFI/gk3boot/log/boot-1.txt' _ "$VUSER"
check "另一个 machine-id 的直连条目（linux 行没改过）同样删了，它的目录随之删掉" on_part "$ESP" sh -c '! ls loader/entries | grep -q "^$1-" && test ! -e "$1"' _ "$OMID"
check "别的发行版的 <machine-id>/6.12.0-1-arm64/ 与它的条目、本来就空着的 <machine-id>/ 原样留着" on_part "$ESP" sh -c \
    'test -s "$1/6.12.0-1-arm64/linux" && test -s "loader/entries/$1-6.12.0-1-arm64.conf" && test -d "$2"' _ "$KMID" "$EMID"
check "loader.conf 只删了我们的 default 行，EFI/systemd/ 原样留着" on_part "$ESP" sh -c '! cmp -s "$1" "$2" && cmp -s loader/loader.conf "$2" &&
    cmp -s EFI/systemd/systemd-bootaa64.efi "$3"' _ "$W/loader.conf.before" "$W/loader.conf.want" "$GK3_SDBOOT"
check "日志写明先把 loader.conf 里我们的 default 行改成 gk3-android.conf，删完旧条目再删掉" sh -c "grep -q 'our default line now names gk3-android.conf' '$W/err21' &&
    grep -q 'removed our default line from loader/loader.conf' '$W/err21'"
check "Windows 原件的备份没被换掉" on_part "$ESP" cmp -s EFI/BOOT/BOOTAA64.EFI.before-gaokun3 "$W/win-bootmgr.efi"
check "按第一级的规则找得到第二级：$(s1_of "$L")" test "$(s1_of "$L")" = "S1 slot=a ver=$S2V sel=boot"
check "原来的默认项（LoaderEntryDefault 是本机的直连条目）在 Visor 下是 Android" grep -q "previous default '$MID-android-a.conf' (LoaderEntryDefault) is the entry 'gk3-android'" "$W/err21"
check "EFI 变量：我们的 LoaderEntryDefault 与 LoaderConfigTimeout 删了，用户的 LoaderEntryOneShot 留着" \
    sh -c 'test ! -e "$1/LoaderEntryDefault-$2" && test ! -e "$1/LoaderConfigTimeout-$2" && test -s "$1/LoaderEntryOneShot-$2"' _ "$GK3_EFIVARS" "$LOADER_GUID"
before=$(files_sum "$ESP")
out=$("$G" bootmgr --disk "$L" 2>"$W/err22"); rc=$?
check "重跑：成功、一个文件都不写" sh -c "[ $rc = 0 ] && grep -q 'in place; 0 files written' '$W/err22'"
check "重跑：ESP 一个字节不变" test "$(files_sum "$ESP")" = "$before"
# 用户自己的两个条目只差在一个汉字上（中x.conf 用 0.2.8，文x.conf 用 0.2.7），按 utf8 挂上之后建：gk3l 挂 ESP 不带选项，
# vfat 把汉字列成 ?，两个都列成 ?x.conf，按这个名字打开的总是先建的中x.conf（fs/fat/dir.c 的 fat_search_long）。看不出
# 它们各引用哪个版本目录，版本目录都留着
old_esp "$ESP" || bad "摆旧布局"
mount -t vfat -o utf8 "$ESP" "$W/seed" && {
    mkdir -p "$W/seed/EFI/gk3boot/0.2.8" "$W/seed/EFI/gk3boot/0.2.7" && echo user > "$W/seed/EFI/gk3boot/0.2.8/gk3boot.efi" &&
        echo user > "$W/seed/EFI/gk3boot/0.2.7/gk3boot.efi" &&
        printf 'title Z\nefi /EFI/gk3boot/0.2.8/gk3boot.efi\n' > "$W/seed/loader/entries/中x.conf" &&
        printf 'title W\nefi /EFI/gk3boot/0.2.7/gk3boot.efi\n' > "$W/seed/loader/entries/文x.conf"
    r=$?; umount "$W/seed"; [ $r = 0 ]; } || bad "放两个只差一个汉字的用户条目"
check "两个用户条目都列成 ?x.conf" on_part "$ESP" sh -c '[ "$(ls loader/entries | grep -c "^?x\.conf$")" = 2 ]'
rm -f "$GK3_EFIVARS"/*
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22q"; rc=$?
check "列成同名的两个用户条目：bootmgr 成功" test $rc = 0 || tail -20 "$W/err22q"
check "  它们用的 0.2.8 与 0.2.7 都留着（arch.conf 用的版本目录也在）" on_part "$ESP" sh -c \
    'test -s EFI/gk3boot/0.2.8/gk3boot.efi && test -s EFI/gk3boot/0.2.7/gk3boot.efi && test -s "EFI/gk3boot/$1/gk3boot.efi"' _ "$VUSER"
check "  日志写明看不出是哪一个条目" grep -q "cannot tell which entry loader/entries/?x.conf is" "$W/err22q"
mount -t vfat -o utf8 "$ESP" "$W/seed" && { rm -f "$W/seed/loader/entries/中x.conf" "$W/seed/loader/entries/文x.conf"; umount "$W/seed"; } ||
    bad "删掉两个用户条目"
# loader.conf 是 CRLF、没有结尾的换行，另有注释掉的 default 行与用户自己的 default 行：只删我们的那一行（首尾带空白），别的字节
# 一个不变；重跑不再写
old_esp "$ESP" || bad "摆旧布局"
printf 'timeout 5\r\n# default *-android-a.conf\r\ndefault arch.conf\r\n  default *-android-b.conf \r\neditor no' > "$W/lc-crlf"
printf 'timeout 5\r\n# default *-android-a.conf\r\ndefault arch.conf\r\neditor no' > "$W/lc-crlf.want"
on_rw "$ESP" sh -c 'cp "$1" loader/loader.conf' _ "$W/lc-crlf" || bad "换成 CRLF 的 loader.conf"
rm -f "$GK3_EFIVARS"/*
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22r"; rc=$?
check "CRLF 的 loader.conf：bootmgr 成功" test $rc = 0 || tail -20 "$W/err22r"
check "  只删了我们的 default 行，别的字节一个不变" on_part "$ESP" cmp -s loader/loader.conf "$W/lc-crlf.want"
before=$(files_sum "$ESP")
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22s"; rc=$?
check "  重跑：成功，ESP 一个字节不变" sh -c '[ "$1" = 0 ] && [ "$2" = "$3" ]' _ "$rc" "$(files_sum "$ESP")" "$before"

echo "═══ 10c. bootmgr：boot.conf 沿用原来的默认项；LoaderEntryDefault 与 LoaderConfigTimeout 怎么删 ═══"
lde() { test -e "$GK3_EFIVARS/LoaderEntryDefault-$LOADER_GUID"; }
bootconf_is() { on_part "$ESP" cmp -s EFI/visor/boot.conf "$W/bootconf-$1"; }
okconf() { [ "$1" = 0 ] && bootconf_is "$2"; }   # okconf <退出码> <期望的 boot.conf>：成功、boot.conf 是它
# 从 systemd-boot 换过来：LoaderEntryDefault（auto-windows、用户的 arch.conf）换成 Visor 的 ID，之后删掉
for c in auto-windows:windows arch.conf:arch; do
    old_esp "$ESP" || bad "摆旧布局"
    rm -f "$GK3_EFIVARS"/*; efw LoaderEntryDefault "${c%%:*}"
    "$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22c"; rc=$?
    check "LoaderEntryDefault=${c%%:*}：bootmgr 成功，boot.conf 默认 ${c#*:}" okconf $rc "${c#*:}"
    check "LoaderEntryDefault=${c%%:*}：它的意思已写进 boot.conf，删掉" sh -c '! test -e "$1/LoaderEntryDefault-$2"' _ "$GK3_EFIVARS" "$LOADER_GUID"
done
# 没有变量：loader.conf 的 default auto-windows
old_esp "$ESP" || bad "摆旧布局"
on_rw "$ESP" sh -c 'printf "timeout 5\ndefault auto-windows\n" > loader/loader.conf' || bad "改 loader.conf"
rm -f "$GK3_EFIVARS"/*
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22d"; rc=$?
check "LoaderEntryDefault 不在、loader.conf 默认 auto-windows：boot.conf 默认 Windows" okconf $rc windows
# Windows 修复引导把回落路径换回了 Windows 启动管理器：再修复时沿用 boot.conf 的 default=，LoaderEntryDefault（Visor 的 ID）
# 不动；回落路径这次换成 Visor，LoaderConfigTimeout 删掉
on_rw "$ESP" sh -c 'cp "$1" EFI/BOOT/BOOTAA64.EFI' _ "$W/win-bootmgr.efi" || bad "换回 Windows 启动管理器"
efw LoaderEntryDefault gk3-android; efw LoaderConfigTimeout 5
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22e"; rc=$?
check "修复：成功，boot.conf 仍默认 Windows" okconf $rc windows
check "修复：回落路径又是 Visor" on_part "$ESP" cmp -s EFI/BOOT/BOOTAA64.EFI "$GK3_VISOR/visor_aa64.efi"
check "修复：日志写明沿用 boot.conf 的默认项" grep -q "default entry 'windows-boot-manager' kept from EFI/visor/boot.conf" "$W/err22e"
check "修复：LoaderEntryDefault 不动，LoaderConfigTimeout 删了" sh -c 'test -s "$1/LoaderEntryDefault-$2" && ! test -e "$1/LoaderConfigTimeout-$2"' _ "$GK3_EFIVARS" "$LOADER_GUID"
# 回落路径已是这份 Visor：LoaderConfigTimeout 不删
efw LoaderConfigTimeout 5
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22f"; rc=$?
check "回落路径本来就是 Visor：LoaderConfigTimeout 留着，什么都不写" sh -c "[ $rc = 0 ] && test -s '$GK3_EFIVARS/LoaderConfigTimeout-$LOADER_GUID' && grep -q 'in place; 0 files written' '$W/err22f'"
# 回落路径上是另一个构建的 Visor：换成随带的这一份；LoaderConfigTimeout 是在 Visor 下设的（Visor 自己从不写它），不删
on_rw "$ESP" sh -c 'printf x >> EFI/BOOT/BOOTAA64.EFI' || bad "换成另一个构建的 Visor"
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22j"; rc=$?
check "回落路径是另一个构建的 Visor：bootmgr 成功，LoaderConfigTimeout 留着" \
    sh -c "[ $rc = 0 ] && test -s '$GK3_EFIVARS/LoaderConfigTimeout-$LOADER_GUID'"
check "  回落路径换成了随带的这一份" on_part "$ESP" cmp -s EFI/BOOT/BOOTAA64.EFI "$GK3_VISOR/visor_aa64.efi"
# 回落路径不在了（被删掉）再修复：原来的回落路径不是 Visor，LoaderConfigTimeout 删掉
on_rw "$ESP" rm -f EFI/BOOT/BOOTAA64.EFI || bad "删掉回落路径"
efw LoaderConfigTimeout 5
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22o"; rc=$?
check "回落路径不在了：bootmgr 成功，LoaderConfigTimeout 删了" sh -c '[ "$1" = 0 ] && ! test -e "$2/LoaderConfigTimeout-$3"' _ "$rc" "$GK3_EFIVARS" "$LOADER_GUID"
check "  回落路径又是 Visor" on_part "$ESP" cmp -s EFI/BOOT/BOOTAA64.EFI "$GK3_VISOR/visor_aa64.efi"
check "  boot.conf 仍默认 Windows（沿用）" bootconf_is windows
# LoaderEntryDefault 所指的条目已删除：systemd-boot 匹配不到，接着用 loader.conf 的 default（auto-windows）；变量照样删掉
old_esp "$ESP" || bad "摆旧布局"
on_rw "$ESP" sh -c 'printf "timeout 5\ndefault auto-windows\n" > loader/loader.conf' || bad "改 loader.conf"
rm -f "$GK3_EFIVARS"/*; efw LoaderEntryDefault fedora.conf
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22h"; rc=$?
check "LoaderEntryDefault=fedora.conf 而条目已删除：boot.conf 按 loader.conf 默认 Windows" okconf $rc windows
check "同上：变量删了" sh -c '! test -e "$1/LoaderEntryDefault-$2"' _ "$GK3_EFIVARS" "$LOADER_GUID"
# LoaderEntryDefault 是 EFI/Linux 下的 UKI：arch-linux.efi 换成 Visor 的 ID arch-linux；文件名带汉字的
# 中arch-linux.efi 不换（vfat 按内核默认的 iocharset 把汉字列成 ?，变量读成 UTF-8；Windows 后端列出的名字是 UTF-8，两边只有
# 都不换才一致），是 Android，不改用 loader.conf 的 auto-windows。文件按 utf8 挂上之后建，盘上是真的汉字
sed 's/^default=arch$/default=arch-linux/' "$W/bootconf-arch" > "$W/bootconf-arch-linux"
for c in arch-linux.efi:arch-linux:arch-linux 中arch-linux.efi:others:Android; do
    f=${c%%:*}; conf=${c#*:}; conf=${conf%%:*}
    old_esp "$ESP" || bad "摆旧布局"
    mount -t vfat -o utf8 "$ESP" "$W/seed" && { mkdir -p "$W/seed/EFI/Linux" && echo uki > "$W/seed/EFI/Linux/$f"; umount "$W/seed"; } ||
        bad "放 EFI/Linux/$f"
    on_rw "$ESP" sh -c 'printf "timeout 5\ndefault auto-windows\n" > loader/loader.conf' || bad "改 loader.conf"
    rm -f "$GK3_EFIVARS"/*
    # LoaderEntryDefault 按 UTF-16LE 写（efw 只写得了 ASCII）
    printf '%s' "$f" | iconv -f UTF-8 -t UTF-16LE | { printf '\007\000\000\000'; cat; printf '\000\000'; } > "$GK3_EFIVARS/LoaderEntryDefault-$LOADER_GUID"
    "$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22n"; rc=$?
    check "LoaderEntryDefault=$f（UKI）：boot.conf 默认 ${c##*:}" okconf $rc "$conf"
    check "同上：变量删了" sh -c '! test -e "$1/LoaderEntryDefault-$2"' _ "$GK3_EFIVARS" "$LOADER_GUID"
done
# 回落路径上还是 systemd-boot、EFI/visor/boot.conf 是以前装新布局时留下的（之后用旧安装器重装过）：Visor 没在读它，原来的
# 默认项是 systemd-boot 下的 LoaderEntryDefault（auto-windows），不是 boot.conf 里的 gk3-android；变量删掉
old_esp "$ESP" || bad "摆旧布局"
on_rw "$ESP" sh -c 'mkdir -p EFI/visor && cp "$1" EFI/visor/boot.conf' _ "$W/bootconf-others" || bad "放一份以前的 boot.conf"
rm -f "$GK3_EFIVARS"/*; efw LoaderEntryDefault auto-windows
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22i"; rc=$?
check "systemd-boot 还在用、留着以前的 boot.conf (a)：boot.conf 按 LoaderEntryDefault 默认 Windows" okconf $rc windows
check "同上：日志写明不用那份 boot.conf 的 default=，变量删了" \
    sh -c 'grep -q "EFI/visor/boot.conf is not in use" "$1" && ! test -e "$2/LoaderEntryDefault-$3"' _ "$W/err22i" "$GK3_EFIVARS" "$LOADER_GUID"
# Windows 修复引导之后再修复，LoaderEntryDefault 是 systemd-boot 时代的 auto-windows（Visor 认不得）：boot.conf 的 default=
# 沿用，变量删掉
on_rw "$ESP" sh -c 'cp "$1" EFI/BOOT/BOOTAA64.EFI && cp "$2" EFI/visor/boot.conf' _ "$W/win-bootmgr.efi" "$W/bootconf-arch" || bad "换回 Windows 启动管理器"
efw LoaderEntryDefault auto-windows
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22j"; rc=$?
check "修复、LoaderEntryDefault=auto-windows：boot.conf 的 default=arch 沿用，变量删了" \
    sh -c '[ "$1" = 0 ] && ! test -e "$2/LoaderEntryDefault-$3"' _ "$rc" "$GK3_EFIVARS" "$LOADER_GUID"
check "同上：boot.conf 仍默认 arch" bootconf_is arch
# LoaderEntryDefault 是带汉字的 Visor ID（例如文件名带汉字的 BLS 条目）：Live 把变量读成 UTF-8（同 Windows 后端），它不是
# Visor 永远匹配不到的写法，不动（以前读成 ??，被当作通配删掉）
printf '中文' | iconv -f UTF-8 -t UTF-16LE | { printf '\007\000\000\000'; cat; printf '\000\000'; } > "$GK3_EFIVARS/LoaderEntryDefault-$LOADER_GUID"
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22p"; rc=$?
check "修复、LoaderEntryDefault 是带汉字的 Visor ID：bootmgr 成功，变量不动" \
    sh -c '[ "$1" = 0 ] && test -s "$2/LoaderEntryDefault-$3"' _ "$rc" "$GK3_EFIVARS" "$LOADER_GUID"
check "  日志按 UTF-8 记下它" grep -qF "EFI variable LoaderEntryDefault='中文'" "$W/err22p"
check "  boot.conf 仍默认 arch" bootconf_is arch
rm -f "$GK3_EFIVARS/LoaderEntryDefault-$LOADER_GUID"
# 降级、用旧安装器重装过（旧布局回来，EFI/visor/ 留着以前写的 boot.conf (a)），之后 Windows 修复引导把回落路径换回了
# Windows 启动管理器，再修复：那份 boot.conf 与旧布局的 Android 条目并存，已经过时，原来的默认项是 systemd-boot 下设的
# LoaderEntryDefault（auto-windows）；变量删掉。清理之后中止再重跑也一样：清理删旧条目之前已先写好新的 boot.conf
stale_esp() {
    old_esp "$ESP" && on_rw "$ESP" sh -c 'mkdir -p EFI/visor && cp "$1" EFI/visor/boot.conf && cp "$2" EFI/BOOT/BOOTAA64.EFI' \
        _ "$W/bootconf-others" "$W/win-bootmgr.efi"
}
stale_esp || bad "摆旧安装器重装过、又换回 Windows 启动管理器的盘"
rm -f "$GK3_EFIVARS"/*; efw LoaderEntryDefault auto-windows
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22k"; rc=$?
check "旧安装器重装过、又换回 Windows 启动管理器，留着以前的 boot.conf (a)：boot.conf 按 LoaderEntryDefault 默认 Windows" okconf $rc windows
check "同上：日志写明那份 boot.conf 已过时，变量删了" \
    sh -c 'grep -q "the old layout.s Android entries came back after it" "$1" && ! test -e "$2/LoaderEntryDefault-$3"' _ "$W/err22k" "$GK3_EFIVARS" "$LOADER_GUID"
stale_esp || bad "摆旧安装器重装过、又换回 Windows 启动管理器的盘"
rm -f "$GK3_EFIVARS"/*; efw LoaderEntryDefault auto-windows
GK3_TEST_ESP_STOP=bootmgr-cleanup "$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22l"; rc=$?
check "同上，清理旧布局之后中止：旧条目已删，boot.conf 已是默认 Windows 的新正文，回落路径没变" \
    sh -c '[ "$1" != 0 ] && grep -q "^ERR code=test-stop .*touched=yes" "$2"' _ "$rc" "$W/err22l"
check "同上（ESP 上）" on_part "$ESP" sh -c '! ls loader/entries | grep -qE "^($1-android-|gk3boot-android-)" && cmp -s EFI/visor/boot.conf "$2" && cmp -s EFI/BOOT/BOOTAA64.EFI "$3"' \
    _ "$MID" "$W/bootconf-windows" "$W/win-bootmgr.efi"
"$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22m"; rc=$?
check "同上，重跑：boot.conf 仍默认 Windows，变量删了" sh -c '[ "$1" = 0 ] && ! test -e "$2/LoaderEntryDefault-$3"' _ "$rc" "$GK3_EFIVARS" "$LOADER_GUID"
check "同上：新布局都在" new_ok "$ESP" windows
# 读不了 EFI 变量（efi=noruntime）：只看 loader.conf（旧布局的 *-android-a.conf → Android），变量都不碰
old_esp "$ESP" || bad "摆旧布局"
rm -f "$GK3_EFIVARS"/*; efw LoaderEntryDefault auto-windows
GK3_EFIVARS=$W/no-efivars "$G" bootmgr --disk "$L" >/dev/null 2>"$W/err22g"; rc=$?
check "读不了变量：成功，boot.conf 按 loader.conf 默认 Android" okconf $rc others
check "读不了变量：日志写明" grep -q 'EFI variables are not readable here' "$W/err22g"
check "读不了变量：LoaderEntryDefault 没碰" lde
rm -f "$GK3_EFIVARS"/*

echo "═══ 11. bootmgr：ROM v1.0.0 的盘经 OTA 升级之后（HAL 已删旧条目，版本目录还在，第一级是 ROM 带的另一个构建） ═══"
# postinstall 写好第一级与 gk3-android.conf，HAL 的迁移清理删掉旧条目、<machine-id>/ 与 loader.conf 里我们的 default 行，
# EFI/gk3boot/ 下不碰；回落路径仍是 systemd-boot
old_esp "$ESP" && on_rw "$ESP" sh -c 'rm -rf loader/entries/gk3boot-* loader/entries/gk3prev-* loader/entries/"$1"-* loader/entries/"$2"-* "$1" "$2" &&
    printf "timeout 5\nconsole-mode keep\neditor no\n" > loader/loader.conf && cp "$3" loader/entries/gk3-android.conf &&
    cp "$4" EFI/gk3boot/gk3boot.efi' _ "$MID" "$OMID" "$W/entry.conf" "$W/stage1-rom.efi" || bad "摆 OTA 升级之后的盘"
mount -o ro -t vfat "$ESP" "$W/seed"; cp "$W/seed/loader/loader.conf" "$W/loader.conf.before"; umount "$W/seed"
check "OTA 之后：ROM 带的第一级找得到第二级" test "$(s1_of "$L")" = "S1 slot=a ver=$S2V sel=boot"
# ESP 上的第一级是更新的（第一级 ABI 3）：bootmgr 不把它换成随带的，拒绝 bootimg-newer-gk3boot，盘一个字节不变
on_rw "$ESP" sh -c 'cp "$1" EFI/gk3boot/gk3boot.efi' _ "$W/stage1-newer.efi" || bad "换成更新的第一级"
G1=$(gpt_sum "$L"); E1=$(files_sum "$ESP"); MS=$(sha256sum < "$MISC")
out=$("$G" bootmgr --disk "$L" 2>"$W/err23n"); rc=$?
check "ESP 上的第一级更新：ERR bootimg-newer-gk3boot touched=no" \
    sh -c '[ "$1" = 1 ] && grep -q "^ERR code=bootimg-newer-gk3boot .*file=EFI/gk3boot/gk3boot.efi.* touched=no" "$2"' _ "$rc" "$W/err23n"
check "  分区表、misc 与 ESP 一个字节不变" test "$(gpt_sum "$L")/$(sha256sum < "$MISC")/$(files_sum "$ESP")" = "$G1/$MS/$E1"
on_rw "$ESP" sh -c 'cp "$1" EFI/gk3boot/gk3boot.efi' _ "$W/stage1-rom.efi" || bad "换回 ROM 带的第一级"
out=$("$G" bootmgr --disk "$L" 2>"$W/err23"); rc=$?
check "bootmgr 成功" test $rc = 0 || tail -20 "$W/err23"
check "日志：boot_a、boot_b 都带第二级 $S2V" sh -c "grep -q 'boot_a: gk3boot $S2V second stage' '$W/err23' && grep -q 'boot_b: gk3boot $S2V second stage' '$W/err23'"
check "现役与上一版的版本目录删了，日志、用户引用的版本目录与 loader.conf 留着" on_part "$ESP" sh -c \
    'test ! -e "EFI/gk3boot/$1" && test ! -e "EFI/gk3boot/$2" && test -s EFI/gk3boot/log/boot-1.txt && test -s "EFI/gk3boot/$3/gk3boot.efi" &&
     cmp -s loader/loader.conf "$4"' _ "$VCUR" "$VPREV" "$VUSER" "$W/loader.conf.before"
check "新布局装好（第一级换成了随带的）" new_ok "$ESP" others
check "按第一级的规则找得到第二级：$(s1_of "$L")" test "$(s1_of "$L")" = "S1 slot=a ver=$S2V sel=boot"

echo "═══ 12. bootmgr：boot_a 里没有第二级（以前的 ROM）—— 第一级能换到带着第二级的 boot_b 就照换；换不到（BCAB 里它不可启动）、两槽都没有就拒绝，盘一个字节不变 ═══"
BA=${L}p$(num_of "$L" boot_a); BB=${L}p$(num_of "$L" boot_b)
head -c 65536 "$MISC" > "$W/misc12"
dd if="$W/boot-nos2.img" of="$BA" bs=1M conv=fsync status=none || bad "boot_a 写成没有第二级的镜像"
# ROM v1.0.0 → 新版的 OTA 下载中断：boot_a（旧镜像）已标成功，update_engine 开始下载时把目标槽 boot_b 标为不可启动，boot_b 里
# 却已是新镜像。第一级把 boot_a 标为不可启动之后没有可启动的槽，只为执行端加载 boot_b 的第二级，Android 不启动
bcab "$MISC" a 15 1 1; bcab "$MISC" b 14 0 0
# （s1eval 要 ESP 上有第一级：摆旧布局之前，ESP 还是上一节装好的新布局）
check "OTA 中断：按第一级的规则只为执行端从 boot_b 加载第二级：$(s1_of "$L")" test "$(s1_of "$L")" = "S1 slot=b ver=$S2V sel=noslot"
old_esp "$ESP" || bad "摆旧布局"
G1=$(gpt_sum "$L"); E1=$(files_sum "$ESP"); MS=$(sha256sum < "$MISC")
out=$("$G" bootmgr --disk "$L" 2>"$W/err24o"); rc=$?
check "OTA 中断：ERR boot-no-gk3boot sel=noslot touched=no" \
    test "$rc/$(grep -o '^ERR code=boot-no-gk3boot boot_a=empty boot_b=ok sel=noslot touched=no' "$W/err24o")" = "1/ERR code=boot-no-gk3boot boot_a=empty boot_b=ok sel=noslot touched=no"
check "  日志写明第一级会怎么做" grep -q 'first stage: no slot is bootable in the BCAB after marking boot_a unbootable (no second stage): it would load the second stage of boot_b only to run the executor' "$W/err24o"
check "  分区表、misc 与 ESP 一个字节不变" test "$(gpt_sum "$L")/$(sha256sum < "$MISC")/$(files_sum "$ESP")" = "$G1/$MS/$E1"
# boot_b 在 BCAB 里可启动（以前成功启动过）：第一级把 boot_a 标为不可启动，从 boot_b 启动 Android
bcab "$MISC" b 14 1 1
out=$("$G" bootmgr --disk "$L" 2>"$W/err24"); rc=$?
check "boot_a 没有、boot_b 有且可启动：bootmgr 成功" test $rc = 0 || tail -20 "$W/err24"
check "  日志写明 boot_a 没有第二级、第一级会换到 boot_b" sh -c "grep -q 'boot_a: no gk3boot second stage for this first stage (empty)' '$W/err24' &&
    grep -q 'first stage: boots Android from boot_b after marking boot_a unbootable (no second stage)' '$W/err24'"
check "  新布局装好" new_ok "$ESP" others
check "  按第一级的规则：boot_a 不可用，从 boot_b 启动：$(s1_of "$L")" test "$(s1_of "$L")" = "S1 slot=b ver=$S2V sel=boot"
dd if="$W/boot-nos2.img" of="$BB" bs=1M conv=fsync status=none || bad "boot_b 写成没有第二级的镜像"
old_esp "$ESP" || bad "摆旧布局"
G1=$(gpt_sum "$L"); E1=$(files_sum "$ESP"); MS=$(sha256sum < "$MISC")
out=$("$G" bootmgr --disk "$L" 2>"$W/err24b"); rc=$?
check "两槽都没有：ERR boot-no-gk3boot touched=no，写明两槽的原因" \
    test "$rc/$(grep -o '^ERR code=boot-no-gk3boot boot_a=empty boot_b=empty touched=no' "$W/err24b")" = "1/ERR code=boot-no-gk3boot boot_a=empty boot_b=empty touched=no"
check "  分区表、misc 与 ESP 一个字节不变" test "$(gpt_sum "$L")/$(sha256sum < "$MISC")/$(files_sum "$ESP")" = "$G1/$MS/$E1"
# boot_a 里是以后的 ROM（第二级要更新的第一级）、boot_b 没有：换成更新的安装器就能修复，报 bootimg-newer-gk3boot
dd if="$W/boot-newer.img" of="$BA" bs=1M conv=fsync status=none || bad "boot_a 写成以后的 ROM 的镜像"
bcab "$MISC" a 15 6 0
out=$("$G" bootmgr --disk "$L" 2>"$W/err24n"); rc=$?
check "boot_a 的第二级要更新的第一级：ERR bootimg-newer-gk3boot why=newer-abi abi=3 touched=no" \
    test "$rc/$(grep -o '^ERR code=bootimg-newer-gk3boot .*' "$W/err24n")" = "1/ERR code=bootimg-newer-gk3boot why=newer-abi abi=3 boot_a=newer-abi boot_b=empty touched=no"
check "  分区表与 ESP 一个字节不变" test "$(gpt_sum "$L")/$(files_sum "$ESP")" = "$G1/$E1"
# 第一级 ABI 升级的 OTA 刚完成：boot_a（以后的 ROM）已标成功，boot_b（这一版的 ROM）仍可启动。换上随带的第一级会把 boot_a 标为
# 不可启动、退回 boot_b：拒绝 bootimg-newer-gk3boot，盘一个字节不变
dd if="$REL/boot.img" of="$BB" bs=1M conv=fsync status=none || bad "boot_b 写回这一版的镜像"
bcab "$MISC" a 15 1 1; bcab "$MISC" b 14 6 0
MS=$(sha256sum < "$MISC")
out=$("$G" bootmgr --disk "$L" 2>"$W/err24r"); rc=$?
check "ABI 升级的 OTA 之后：ERR bootimg-newer-gk3boot（不回退较新的 boot_a）" \
    test "$rc/$(grep -o '^ERR code=bootimg-newer-gk3boot .*' "$W/err24r")" = "1/ERR code=bootimg-newer-gk3boot why=newer-abi abi=3 boot_a=newer-abi boot_b=ok touched=no"
check "  分区表、misc 与 ESP 一个字节不变" test "$(gpt_sum "$L")/$(sha256sum < "$MISC")/$(files_sum "$ESP")" = "$G1/$MS/$E1"
# 下载中断：较新的 boot_a 在 BCAB 里不可启动，boot_b 已标成功：两种第一级都启动 boot_b，照常修复
bcab "$MISC" a 15 0 0; bcab "$MISC" b 14 1 1
out=$("$G" bootmgr --disk "$L" 2>"$W/err24s"); rc=$?
check "较新的 boot_a 不可启动、boot_b 已标成功：bootmgr 成功，从 boot_b 启动" \
    sh -c '[ "$1" = 0 ] && grep -q "first stage: boots Android from boot_b" "$2"' _ "$rc" "$W/err24s"
for b in "$BA" "$BB"; do dd if="$REL/boot.img" of="$b" bs=1M conv=fsync status=none || bad "写回 $b"; done
dd if="$W/misc12" of="$MISC" bs=64K conv=notrunc,fsync status=none || bad "写回 misc"

echo "═══ 13. bootmgr 在写 ESP 的每一步之后中止（断电）：旧外层仍能启动 Android，或 Visor 能启动 Android；重跑能做完 ═══"
# 另有一份坏了的 gk3-android.conf 时同样：写 gk3-android.conf 这一步要把它写成正文，清理删掉旧条目之后旧外层只能经它
# 启动 Android
for kind in none empty part noefi; do
    case $kind in
        none) steps="bootmgr-stage1 bootmgr-entry bootmgr-loader-conf bootmgr-cleanup bootmgr-loader-strip bootmgr-boot-conf bootmgr-visor" ;;
        *) steps="bootmgr-entry bootmgr-loader-conf bootmgr-cleanup bootmgr-loader-strip bootmgr-boot-conf" ;;
    esac
    for st in $steps; do
        old_esp "$ESP" || bad "摆旧布局"
        bad_entry "$ESP" $kind
        GK3_TEST_ESP_STOP=$st "$G" bootmgr --disk "$L" >/dev/null 2>"$W/cut.err"
        rc=$?; sd=$(step_desc $st)
        check "$kind ${sd}之后中止（ERR test-stop touched=yes）" sh -c "[ $rc != 0 ] && grep -q '^ERR code=test-stop .*touched=yes' '$W/cut.err'"
        check "$kind ${sd}之后：旧外层仍能启动 Android，或 Visor 经条目与第一级能找到第二级" inv "$ESP" "$L" "$GK3_SDBOOT" 1
        "$G" bootmgr --disk "$L" >/dev/null 2>"$W/err25"; rc=$?
        check "$kind ${sd}之后重跑：成功" test $rc = 0
        check "$kind ${sd}之后重跑：新布局都在" new_ok "$ESP" others
    done
done

echo "═══ 13b. bootmgr 一次跑完：旧布局上已有的 gk3-android.conf 坏了（空文件、半截、没有 efi 行）也换成正文 ═══"
for kind in empty part noefi; do
    old_esp "$ESP" || bad "摆旧布局"
    bad_entry "$ESP" $kind
    "$G" bootmgr --disk "$L" >/dev/null 2>"$W/err25b"; rc=$?
    check "$kind：bootmgr 成功" test $rc = 0 || tail -20 "$W/err25b"
    check "$kind：gk3-android.conf 换成了正文，新布局都在" new_ok "$ESP" others
    check "$kind：Visor 经条目与第一级能找到第二级，旧条目都删了" inv "$ESP" "$L" "$GK3_SDBOOT" 1
done

echo "═══ 14. bootmgr 拒绝：ESP 挂着、盘上没有 Android 的分区 —— 盘一个字节不变 ═══"
mount -o ro -t vfat "$ESP" "$W/seed"
G1=$(gpt_sum "$L")
out=$("$G" bootmgr --disk "$L" 2>"$W/err26"); rc=$?
umount "$W/seed"
check "ESP 挂着：ERR esp-busy touched=no" test "$rc/$(grep -o 'code=[a-z-]*' "$W/err26" | head -1)/$(grep -o 'touched=[a-z]*' "$W/err26" | head -1)" = "1/code=esp-busy/touched=no"
losetup -d "$L"; rm -f "$W/e.img"
L=$(mkdisk "$W/f.img" end) || { bad "造盘"; exit 1; }
G1=$(gpt_sum "$L"); E1=$(files_sum "${L}p1")
out=$("$G" bootmgr --disk "$L" 2>"$W/err27"); rc=$?
check "没有 Android：ERR no-android touched=no，列出缺的分区" test "$rc/$(grep -o 'code=[a-z-]*' "$W/err27" | head -1)/$(grep -o 'touched=[a-z]*' "$W/err27" | head -1)/$(grep -o 'names=[a-z_,]*' "$W/err27" | head -1)" = "1/code=no-android/touched=no/names=misc,boot_a,boot_b"
check "分区表与 ESP 一个字节不变" test "$(gpt_sum "$L")/$(files_sum "${L}p1")" = "$G1/$E1"
losetup -d "$L"; rm -f "$W/f.img"

echo
echo "通过 $PASS，失败 $FAIL"
[ "$FAIL" = 0 ]
