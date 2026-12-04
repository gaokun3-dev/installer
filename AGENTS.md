# AGENTS.md

This repository holds the Android installers for the **Huawei MateBook E Go (`gaokun3`, Snapdragon 8cx Gen 3 / `SC8280XP`)**: the Live installer (a bootable Linux image) and the Windows installer, with their shared C backend and Flutter code.

## 1. Repository Scope & Boundaries

- **This repository**: [`installer/backend/`](installer/backend/) (C backend: `gk3l` for the Live installer, `gk3w` for Windows), [`installer/common/`](installer/common/README.md) (shared Flutter code and the line protocol), [`installer/live/`](installer/live/README.md), [`installer/windows/`](installer/windows/README.md), [`installer/tools/`](installer/tools/README.md) (Live image build and tests), [`patches/e2fsprogs/`](patches/e2fsprogs/) (applied by `installer/backend/mke2fs/build.sh`), `scripts/extract-kconfig.py`, and the two release workflows. Installer releases (`live-installer-v*`, `windows-installer-v*`) are published here.
- **[gaokun-android](https://github.com/gaokun3-dev/gaokun-android)**: The ROM releases the installers download, the install guide (`docs/INSTALL*`), and cross-layer docs (`docs/dev/`). Paths such as `docs/…` in comments refer to that repository.
- **[gk3boot](https://github.com/gaokun3-dev/gk3boot)**: The boot manager, used as the submodule `installer/backend/third_party/gk3boot` (run `git submodule update --init` after cloning). Changes to it go to that repository; move the submodule pin here afterwards.
- **Device tree ([android_device_huawei_gaokun3](https://github.com/gaokun3-dev/android_device_huawei_gaokun3))**: The OTA postinstall script and the boot_control HAL share the ESP layout with the backend (`installer/backend/src/esp.c`, `installer/backend/src/linux/apply.c`); keep both sides in step.
- **Release lookup is an interface**: published Windows installers find the latest Live installer by the tag and asset names in the GitHub release lists (`githubVariants()` in `installer/windows/lib/backend/net.dart`; versions up to 0.2.1 read only gaokun-android's list). Never rename the tags or assets the workflows produce, and never delete installer releases already published in gaokun-android.

## 2. Patches (`patches/e2fsprogs/`)

- Patches for the bundled `mke2fs.exe`, applied in number order by `installer/backend/mke2fs/build.sh` onto the pinned Debian e2fsprogs source. Numbering `NNNN-<topic>.patch` from `0001`; delete patches that upstream has taken.
- Generate them with `git format-patch -N` (no hand-written diffs), standard English mbox header (`From: Name <email>`, `Subject: [PATCH] <subsystem>: <summary>`), a body explaining symptom, mechanism and reason, and before `---` the trailers `Origin: local | backport, <ref> | other, <URL>` and `Upstream-Status: Pending | Backport [<ref>] | Inappropriate [<reason>]`.

## 3. Verification

- Backend: `make -C installer/backend test`; container tests: `bash installer/tools/test/test-in-container.sh installer/backend/test/linux/test-{probe,apply,jobs,live}.sh`.
- Frontends: `flutter test` inside `installer/live/` and `installer/windows/`.
- Documentation links: `scripts/check-doc-links.py` of `gaokun-android` checks the repository it is located in, so copy it into this repository's root, run `python3 -I check-doc-links.py` there and delete the copy.
- **Hardware safety**: Writing real disks, ESP boot entries or firmware variables requires explicit user confirmation; test on VHDs (`GK3_TEST_DISK`, see `installer/windows/README.md`) or in containers.

## 4. Language & Copy Conventions

- **Developer docs (`README.md`, component READMEs), code comments and commit messages**: Simplified Chinese. Commit titles: `范围：简明摘要` (for example `Windows安装器：……`, `Live安装器：……`), with a body explaining why and how it was verified. `AGENTS.md`: English.
- **UI strings (`installer/*/lib/l10n/*.arb`)**: Both English and Simplified Chinese, at the register of Windows / Android system settings for tech-literate users: standard written prose, no chatty vernacular, oversimplified phrasing, literal translations or Englishisms (write `C盘`, not `C:盘`; `中取消勾选`, not `里取消`).
- **Terminal output of the backend and scripts**: Formal and concise; no Markdown syntax, and no symbols or emoji that break on GBK/CP936 Windows consoles (prefer `错误：` / `注意：` over `✗` / `⚠️`).
- **Preferred wording (Chinese)**: `写入磁盘` / `修改磁盘` / `安装至` / `安装完成后` / `选择安装位置` / `校验` / `空间不足` (not `写盘` / `动磁盘` / `装进` / `装好后` / `装在哪里` / `核对` / `太小`); `无法连接……` / `无法读取……` / `无法打开……` / `未找到……` / `无法获取……` (not `连不上……` / `读不到……` / `打不开……` / `找不到……` / `没有拿到……`); `……已开启` / `已关闭`、`安装文件所在目录`; `导致磁盘分区处于不完整状态`、`卸载流程仅完成一部分`、`默认引导文件（BOOTAA64.EFI）`、`安装启动管理器（systemd-boot）`; unverified behaviour: `……尚未实测` / `……还未上机测试`.
- **Preferred wording (English)**: `is enabled / is disabled`, `Installation target`, `Android will be installed into…`, `Directory containing installation files`, `leave disk partitions in an incomplete state` (not `is on / is off`, `Where Android goes`, `Android goes into…`, `Folder with the installation files`, `leave a half-installed disk`).
- **Chinese formatting**: No spaces between Chinese characters and inline English words, numbers or `` `code` `` spans.
- Document current behaviour, design rationale and verification next to the code; no debugging diaries or stage plans.
