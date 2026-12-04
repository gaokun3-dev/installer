# gaokun3安装器

华为MateBook E Go（Snapdragon 8cx Gen 3 / SC8280XP，代号gaokun3）的Android安装器：

- **Live安装器**：从U盘启动的Linux环境，在其中把Android安装到磁盘。
- **Windows安装器**：在已经启动的Windows中，把Android安装到系统盘的空闲空间，不需要U盘。

两者共用同一个C后端与界面代码。系统文件取自[gaokun-android](https://github.com/gaokun3-dev/gaokun-android)发布的ROM，安装说明见该仓库的[`docs/INSTALL.zh-CN.md`](https://github.com/gaokun3-dev/gaokun-android/blob/dev/docs/INSTALL.zh-CN.md)。

## 相关仓库

| 仓库 | 内容 |
| --- | --- |
| [gaokun-android](https://github.com/gaokun3-dev/gaokun-android) | ROM的Release（安装器下载的系统文件）、安装说明与文档 |
| [gk3boot](https://github.com/gaokun3-dev/gk3boot) | 统一启动入口。本仓库以submodule `installer/backend/third_party/gk3boot`引用，后端按源码编入`libgk3core` |

克隆后运行`git submodule update --init`。

## 目录结构

| 路径 | 内容 |
|---|---|
| [`installer/backend/`](installer/backend/) | C后端：Live安装器使用的`gk3l`与Windows安装器使用的`gk3w` |
| [`installer/common/`](installer/common/README.md) | 两个界面共用的Flutter代码，以及界面与后端之间的行协议 |
| [`installer/live/`](installer/live/README.md) | Live安装器的Flutter界面 |
| [`installer/windows/`](installer/windows/README.md) | Windows安装器 |
| [`installer/tools/`](installer/tools/README.md) | Live安装器镜像的构建与测试脚本 |
| [`patches/e2fsprogs/`](patches/e2fsprogs/) | Windows安装器自带的`mke2fs.exe`所用的补丁，由[`installer/backend/mke2fs/build.sh`](installer/backend/mke2fs/build.sh)应用 |
| [`scripts/extract-kconfig.py`](scripts/extract-kconfig.py) | 从内核镜像中取出编译时的`.config`，构建Live安装器时检查内核选项 |
| [`.github/workflows/`](.github/workflows/) | 两个安装器的构建与发布 |

## 测试

```sh
make -C installer/backend test
bash installer/tools/test/test-in-container.sh installer/backend/test/linux/test-{probe,apply,jobs,live}.sh
```

界面的测试在`installer/live/`与`installer/windows/`中运行`flutter test`。

## 发布

两个安装器都由GitHub Actions构建，推送标签后生成草稿Release，核对后发布。Release发布在本仓库。

- **Windows安装器**：推送`windows-installer-vX.Y.Z`标签（预发布为`windows-installer-vX.Y.Z-rc.N`），见[`installer/windows/README.md`](installer/windows/README.md)。
- **Live安装器**：每个ROM发布之后各出一版，推送`live-installer-v<安装器版本>-for-<ROM标签>`标签（如`live-installer-v0.2.0-for-v1.0.0`），内核与系统文件取自gaokun-android中该ROM的Release。
  1. 推送标签前运行`git diff --stat <上一个Live安装器标签> HEAD -- installer/live installer/common installer/backend installer/tools`：有影响Live安装器的代码改动时，先更新`installer/live/pubspec.yaml`与`installer/live/lib/version.dart`中的版本号；仅改动注释或Windows安装器时保持不变。
  2. 待[`installer-live.yml`](.github/workflows/installer-live.yml)生成草稿Release后，核对两个ISO、`SHA256SUMS`与`release.txt`（`GK3_ROM_TAG`、`GK3_BOOTIMG_SHA256`），补写说明并发布。

发布任一安装器后，更新gaokun-android的`README*.md`（“获取方式”与“最新版本”两行）与`docs/INSTALL*.md`（下载一节）中安装器的链接。

Windows安装器按标签在Release列表中查找最新的Live安装器：0.2.1及更早的版本只查找gaokun-android的Release；之后的版本先查找本仓库，本仓库的列表无法获取或其中没有可用的Live安装器时，再查找gaokun-android。因此已发布在gaokun-android的安装器Release不要删除。

## 提交改动

目前安装器的改动仍以PR提交至gaokun-android的`dev`分支（`installer/`），由维护者同步至本仓库；gaokun-android的`dev`分支改用本仓库后，改为直接向本仓库的`main`分支提交PR。

## 许可

GPL-3.0-or-later（[LICENSE](LICENSE)），与gaokun-android相同。安装器镜像中的第三方组件见gaokun-android的[NOTICE](https://github.com/gaokun3-dev/gaokun-android/blob/dev/NOTICE)。
