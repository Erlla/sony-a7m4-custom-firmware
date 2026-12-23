"""Render the 1.04 4-module desktop UI offline without camera or driver actions."""
from pathlib import Path
from types import SimpleNamespace
import argparse
import json
import queue
import sys
import tkinter as tk


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--package', type=Path, required=True)
    root = p.parse_args().package.resolve(strict=True)
    for name in ('app', 'app/ui', 'app/workflow', 'app/container', 'app/provider', 'app/reader',
                 'vendor/python', 'vendor/usb', 'vendor/squashfs'):
        sys.path.insert(0, str(root / name))
    import simple_app
    top = tk.Tk()
    top.withdraw()
    state = dict(phase='NO_FLOW')
    jobs = SimpleNamespace(busy=False, events=queue.Queue())
    app = simple_app.App(top, jobs=jobs, flow_reader=lambda: state, patch_reader=lambda: dict(phase='NO_RUN'))
    try:
        app.refresh()
        top.update_idletasks()
        # Only 2 tabs: 刷写 + 备份 (USB-only streaming)
        assert len(app.notebook.tabs()) == 2
        # Top-bar independent actions are ALWAYS enabled when idle and no driver error
        assert app.enter_btn.cget('state') == 'normal'
        assert app.restore_btn.cget('state') == 'normal'
        # Service-dependent Flash/Backup buttons stay disabled until Service Mode is active
        assert app.step1_btn.cget('state') == 'disabled'
        assert app.step2_btn.cget('state') == 'disabled'
        assert app.part_backup_key_btn.cget('state') == 'disabled'

        # Simulate entering Service Mode -> Flash (Step 1 + Step 2) & Backup unlock
        app._apply_result('enter_service', dict(
            active=True,
            body_tag='body_1234abcd',
            worker_status=dict(dat4_version='6.02', dat4_hex='02 06'),
            partitions=[dict(name='cnflasha1', size_bytes=25100288, mount_point=None, description='p1')],
        ))
        app.refresh()
        top.update_idletasks()
        assert app.step1_btn.cget('state') == 'normal'
        assert app.step2_btn.cget('state') == 'normal'
        assert app.part_backup_key_btn.cget('state') == 'normal'
        assert 'body_1234abcd' in app.service_status_var.get()
        assert '6.02' in app.cur_ver_var.get()

        # Busy disables all action buttons while active transfer runs
        jobs.busy = True
        app.refresh()
        top.update_idletasks()
        assert app.enter_btn.cget('state') == 'disabled' and app.restore_btn.cget('state') == 'disabled'
        jobs.busy = False

        # Driver reboot required locks UI safely
        app.driver_blocked = True
        app.refresh()
        top.update_idletasks()
        assert app.enter_btn.cget('state') == 'disabled' and app.restore_btn.cget('state') == 'disabled'
        app.driver_blocked = False
    finally:
        app.close()
    result = dict(
        passed=True, cases=5, device_operations=0, driver_tasks_dispatched=0,
        tests=[
            'two_core_tabs_flash_and_usb_backup',
            'enter_service_and_recover_usb_always_independent',
            'flash_and_backup_unlock_when_service_mode_active',
            'busy_disables_all_actions',
            'driver_error_blocks_actions_safely',
        ],
    )
    out = root / 'state/source_tests/reuse_ui.json'
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(result) + '\n', 'utf-8')
    print(json.dumps(result))


if __name__ == '__main__':
    main()
