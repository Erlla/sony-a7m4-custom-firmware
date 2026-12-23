"""User guidance for M4 Camera Tool 1.04 single-session workflow."""
from __future__ import annotations

PREPARE = (
    '请自行将适用的 BODYDATA.DAT 放入卡槽 1 根目录，将相机以 USB 海量存储模式（MSC）连接电脑并保持电量充足。'
    '本工具将在单次会话内自动完成：流式备份完整 p1 并检查兼容性 → 备份原版本号并将 /setting/updater/dat4 设为 6.00 '
    '→ 写入 p1 四点免签跨版本放行并做独立完整回读 → 自动尝试恢复普通 USB。'
    '本工具不安装 DAT，完成后请拔线重启相机一次并在相机菜单手动安装。是否确认开始？'
)


def remaining(bound, now=None):
    """Kept for backward compatibility; 1.04 uses persistent dat4 instead of a 600s RAM window."""
    return 0


def next_request(flow):
    """Return (kind, human instruction, allowed reply codes) for a stopped worker."""
    phase = flow.get('phase', 'REVIEW_REQUIRED')
    if phase in ('WINDOWS_RESTART_REQUIRED', 'USB_RESTORE_WINDOWS_RESTART') or flow.get('recovery') == 'WINDOWS_RESTART_REQUIRED':
        return (
            'windows-restart',
            '请保存电脑工作并真正重启 Windows，再用原工具目录查询此任务。'
            '重开软件、重启相机或插拔 USB 不能替代电脑重启。重启后回复 windows-restarted。',
            ['windows-restarted'],
        )
    if phase in (
        'PATCH_RECOVERY', 'PATCH_REJECTED_RECOVERY', 'WAITING_FOR_NORMAL', 'WAITING_FOR_RESTART',
        'POST_RESTART_NORMAL_CHECK', 'USB_RECOVERY_WAITING', 'USB_RESTORE_WAITING', 'USB_RESTORE_REPLUG',
    ):
        return (
            'replug',
            '请保持相机开机，重新插拔 USB 后回复 usb-replugged，仅恢复普通 USB 连接，不会重复写入固件。',
            ['usb-replugged'],
        )
    if phase in (
        'CONNECTION_STOPPED', 'CANCELLED_BEFORE_DEVICE', 'READ_REJECTED_COMPLETE',
        'NO_FLOW', 'USB_RESTORE_CANCELLED', 'USB_RESTORE_RETRY',
    ):
        return (
            'restore',
            '当前操作已停止。请确认相机没有正在安装固件，连接 USB，回复 restore-usb 恢复普通 USB。',
            ['restore-usb'],
        )
    return None


def request_action(request, answer, flow):
    kind = request['kind']
    if kind == 'write' and answer == 'approve-write':
        return ('start', False)
    if kind == 'restore' and answer == 'restore-usb':
        return ('recover-usb', False)
    if kind == 'windows-restart':
        return ('recover-usb', False)
    if kind == 'replug':
        return ('recover-usb', False)
    raise ValueError('回复不适用于当前步骤')
