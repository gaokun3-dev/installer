import 'package:flutter/material.dart';
import 'package:gk3_common/ui/theme.dart';
import 'package:gk3_common/ui/widgets.dart';

import '../app.dart';
import '../model.dart';
import '../session.dart';
import 'bitlocker_box.dart';
import 'bits.dart';
import 'install_pages.dart';
import 'run_pages.dart';
import 'title_bar.dart';

/// 已经装了 Android：显示装在哪、占多大；可以修复引导、卸载（重新安装 = 先卸载再装）
class ManagePage extends StatelessWidget {
  const ManagePage({super.key});

  @override
  Widget build(BuildContext context) {
    final s = context.session, l = context.l, d = s.disk!;
    final parts = s.probe!.androidOn(d);
    final total = parts.fold<int>(0, (a, p) => a + p.sizeMib);
    // 修复引导与安装同一道闸门（gk3w bootmgr 的 GK3W_GATE_APPLY）：Secure Boot、快速启动要先关。检查页上它们在已安装时
    // 只是提醒（卸载不查），所以在这里挡住；机型、恢复密钥、电量这些检查页本来就挡。测试模式不挡，同首页检查
    final pf = s.preflight!, host = !s.testMode;
    final repairBlockers = [
      if (host && pf.secureBoot == 'on') l.chkSecureBootOn,
      if (host && pf.fastStartup == 'on') l.chkFastStartupOn,
    ];
    return WinStepPage(
      step: WinStep.check,
      title: l.manageTitle,
      subtitle: l.manageSub(fmtMib(total)),
      onBack: () => Navigator.pop(context),
      child: ListView(children: [
        systemDiskBar(context),
        const SizedBox(height: 8),
        const DiskLegend(android: true),
        const SizedBox(height: 20),
        Text(l.manageParts, style: context.tt.titleMedium),
        const SizedBox(height: 8),
        Wrap(spacing: 10, runSpacing: 10, children: [
          for (final p in parts) Chip(label: Text('${p.name}  ${fmtMib(p.sizeMib)}')),
        ]),
        const SizedBox(height: 24),
        ChoiceCard(
          icon: Icons.system_update_alt,
          title: l.manageUpdate,
          body: l.manageUpdateBody,
          reason: repairBlockers.isEmpty ? null : '${l.mediaInternalBlocked}\n${repairBlockers.join('\n')}',
          trailing: const Icon(Icons.chevron_right),
          onTap: () => go(context, const UpdateConfirmPage()),
        ),
        const SizedBox(height: 12),
        ChoiceCard(
          icon: Icons.build_outlined,
          title: l.manageRepair,
          body: l.manageRepairBody,
          reason: repairBlockers.isEmpty ? null : '${l.mediaInternalBlocked}\n${repairBlockers.join('\n')}',
          trailing: const Icon(Icons.chevron_right),
          onTap: () => go(context, const RepairConfirmPage()),
        ),
        const SizedBox(height: 12),
        ChoiceCard(
          icon: Icons.delete_outline,
          danger: true,
          title: l.manageUninstall,
          body: l.manageUninstallBody,
          trailing: const Icon(Icons.chevron_right),
          onTap: () => go(context, const UninstallConfirmPage()),
        ),
        const SizedBox(height: 12),
        NoteBox(text: l.manageReinstallNote),
      ]),
    );
  }
}

/// 卸载之前：删哪些分区、引导怎么还原、数据全丢；按住 2 秒才开始
class UninstallConfirmPage extends StatelessWidget {
  const UninstallConfirmPage({super.key});

  @override
  Widget build(BuildContext context) {
    final s = context.session, l = context.l, d = s.disk!;
    final parts = s.probe!.androidOn(d);
    final total = parts.fold<int>(0, (a, p) => a + p.sizeMib);
    final ready = s.bitlockerReady;
    return WinStepPage(
      step: WinStep.confirm,
      danger: true,
      title: l.uninstallTitle,
      subtitle: l.uninstallSub,
      bottom: Row(children: [
        Btn(l.btnBack, onPressed: () => Navigator.pop(context), kind: BtnKind.text, icon: Icons.arrow_back),
        const SizedBox(width: 24),
        Expanded(
          child: HoldToConfirm(
            idle: l.holdToUninstall,
            busy: (_) => l.holdKeep,
            enabled: ready,
            onConfirmed: () => go(context, const RunPage(task: WriteTask.uninstall), replace: true),
          ),
        ),
      ]),
      child: ListView(children: [
        Text(l.confirmWill, style: context.tt.titleMedium),
        const SizedBox(height: 4),
        Bullet(l.uninstallParts(parts.length, fmtMib(total))),
        if (s.livePart case final lp?) Bullet(l.uninstallLive(fmtMib(lp.sizeMib))),
        Bullet(l.uninstallBoot),
        Bullet(l.uninstallFree),
        const SizedBox(height: 12),
        Bullet(l.confirmWindowsSafe, icon: Icons.shield_outlined, color: context.gk.success),
        Bullet(l.confirmAntivirus, icon: Icons.gpp_maybe_outlined, color: context.gk.warning),
        if (s.needBitlockerKey) ...[const SizedBox(height: 16), BitlockerKeyBox(text: l.confirmBitlocker)],
      ]),
    );
  }
}

/// 修复引导之前：重写哪些引导文件、保留什么。只改 ESP、不清除数据，普通按钮即可（卸载才要按住 2 秒）
class RepairConfirmPage extends StatelessWidget {
  const RepairConfirmPage({super.key});

  @override
  Widget build(BuildContext context) {
    final s = context.session, l = context.l;
    final ready = s.bitlockerReady;
    return WinStepPage(
      step: WinStep.confirm,
      title: l.repairTitle,
      subtitle: l.repairSub,
      bottom: Row(children: [
        Btn(l.btnBack, onPressed: () => Navigator.pop(context), kind: BtnKind.text, icon: Icons.arrow_back),
        const Spacer(),
        Btn(l.repairStart,
            icon: Icons.build_outlined,
            onPressed: ready ? () => go(context, const RunPage(task: WriteTask.repair), replace: true) : null),
      ]),
      child: ListView(children: [
        Text(l.confirmWill, style: context.tt.titleMedium),
        const SizedBox(height: 4),
        Bullet(l.confirmBoot),
        Bullet(l.repairEntry),
        Bullet(l.repairKeep),
        if (s.needBitlockerKey) ...[const SizedBox(height: 16), BitlockerKeyBox(text: l.confirmBitlocker)],
      ]),
    );
  }
}

/// 保留数据更新之前：选择本地发布目录（含 boot.img、super.img.zst、可选 install-artifacts.sha256），确认只覆写
/// super / boot_a / boot_b，不动 userdata、ESP、分区表与 Windows；按住 2 秒开始
class UpdateConfirmPage extends StatefulWidget {
  const UpdateConfirmPage({super.key});

  @override
  State<UpdateConfirmPage> createState() => _UpdateConfirmPageState();
}

class _UpdateConfirmPageState extends State<UpdateConfirmPage> {
  final _dir = TextEditingController();

  @override
  void initState() {
    super.initState();
    _dir.text = SessionScope.read(context).localDir;
  }

  @override
  void dispose() {
    _dir.dispose();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) {
    final s = context.session, l = context.l;
    final dirReady = s.localDir.isNotEmpty && s.localMissing.isEmpty;
    final ready = dirReady && s.bitlockerReady;
    return WinStepPage(
      step: WinStep.confirm,
      title: l.updateTitle,
      subtitle: l.updateSub,
      bottom: Row(children: [
        Btn(l.btnBack, onPressed: () => Navigator.pop(context), kind: BtnKind.text, icon: Icons.arrow_back),
        const SizedBox(width: 24),
        Expanded(
          child: HoldToConfirm(
            idle: l.holdToUpdate,
            busy: (_) => l.holdKeep,
            enabled: ready,
            onConfirmed: () => go(context, RunPage(task: WriteTask.update, releaseDir: s.localDir), replace: true),
          ),
        ),
      ]),
      child: ListView(children: [
        Row(children: [
          Expanded(
            child: TextField(
              controller: _dir,
              onChanged: s.setLocalDir,
              decoration: InputDecoration(
                labelText: l.localDirLabel,
                hintText: r'D:\Downloads\gaokun3-v1.1.0',
                border: const OutlineInputBorder(),
                prefixIcon: const Icon(Icons.folder_outlined),
              ),
            ),
          ),
          const SizedBox(width: 12),
          Btn(l.btnBrowse, kind: BtnKind.secondary, onPressed: () async {
            final d = await WindowControl.pickFolder(title: l.localDirLabel);
            if (d == null || !context.mounted) return;
            _dir.text = d;
            s.setLocalDir(d);
          }),
        ]),
        if (s.localDir.isNotEmpty && s.localMissing.isNotEmpty) ...[
          const SizedBox(height: 12),
          NoteBox(warn: true, text: l.localMissing(s.localMissing.join(s.language == 'zh' ? '、' : ', '))),
        ],
        const SizedBox(height: 20),
        Text(l.confirmWill, style: context.tt.titleMedium),
        const SizedBox(height: 4),
        Bullet(l.updateWriteParts),
        Bullet(l.updateKeepData, icon: Icons.shield_outlined, color: context.gk.success),
        Bullet(l.updateKeepBoot, icon: Icons.shield_outlined, color: context.gk.success),
        const SizedBox(height: 12),
        Bullet(l.confirmAntivirus, icon: Icons.gpp_maybe_outlined, color: context.gk.warning),
        if (s.needBitlockerKey) ...[const SizedBox(height: 16), BitlockerKeyBox(text: l.confirmBitlocker)],
      ]),
    );
  }
}
