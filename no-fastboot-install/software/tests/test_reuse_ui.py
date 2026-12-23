"""Render the 1.04 4-tab desktop toolbox UI offline without camera or driver actions."""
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
        assert len(app.notebook.tabs()) == 4
        assert app.action == 'simple-start'
        assert app.primary.cget('state') == 'disabled'  # requires ready checkbox
        app.ready.set(True)
        app.refresh()
        top.update_idletasks()
        assert app.primary.cget('state') == 'normal'

        state.clear()
        state.update(
            phase='COMPLETE',
            ready_for_camera_install=True,
            dat4_before='6.02',
            dat4_version='6.00',
            p1_after_label='官方公钥 + 免签/跨版本 4 点全放行（已就绪）',
            normal_usb_restored=True,
        )
        app.refresh()
        top.update_idletasks()
        assert '6.00' in app.detail.get() and '重启相机' in app.detail.get()
        assert app.restore.cget('state') == 'normal'

        jobs.busy = True
        app.refresh()
        top.update_idletasks()
        assert app.restore.cget('state') == 'disabled' and app.primary.cget('state') == 'disabled'
        jobs.busy = False
    finally:
        app.close()
    result = dict(
        passed=True, cases=4, device_operations=0, driver_tasks_dispatched=0,
        tests=['four_tabs_present', 'checkbox_gates_oneclick', 'complete_shows_600_reboot_guidance', 'busy_disables_all_actions'],
    )
    out = root / 'state/source_tests/reuse_ui.json'
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(result) + '\n', 'utf-8')
    print(json.dumps(result))


if __name__ == '__main__':
    main()
