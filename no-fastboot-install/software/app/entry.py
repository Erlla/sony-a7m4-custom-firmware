from pathlib import Path
import os
import runpy
import sys

ROOT = Path(__file__).resolve().parents[1]
os.environ.pop('ZIG_LIB_DIR', None)
for relative in ('app', 'vendor/python', 'vendor/squashfs', 'vendor/usb', 'app/container', 'app/provider', 'app/reader', 'app/workflow', 'app/ui'):
    sys.path.insert(0, str(ROOT / relative))
from product_version import VERSION
from product_integrity import verify_release
verify_release()
from operation_session import new_session, ensure_session
if len(sys.argv) > 1:
    action, *arguments = sys.argv[1:]
    if action == 'agent':
        import agent_api
        raise SystemExit(agent_api.main(arguments))
    elif action == 'agent-worker':
        import agent_api
        source = Path(os.environ['M4_TOOL_SOURCE_ROOT'])
        agent_api.run_worker(agent_api.Store(source), *arguments)
    elif action == 'service-host':
        ensure_session()
        import service_session
        raise SystemExit(service_session.run_service_host())
    elif action in ('driver-bind', 'driver-restore'):
        import argparse
        import win_usb_driver
        p = argparse.ArgumentParser()
        p.add_argument('--result', type=Path, required=True)
        p.add_argument('--log', type=Path, required=True)
        parsed = p.parse_args(arguments)
        fn = win_usb_driver.run_driver_bind_elevated if action == 'driver-bind' else win_usb_driver.run_driver_restore_elevated
        raise SystemExit(fn(parsed.result, parsed.log))
    elif action.startswith('simple-') or action.startswith('toolbox-'):
        ensure_session()
        cli_action = action[7:] if action.startswith('simple-') else action
        sys.argv = [str(ROOT / 'app/workflow/simple_workflow.py'), cli_action, *arguments]
        runpy.run_path(sys.argv[0], run_name='__main__')
    elif action == 'flow-setup':
        ensure_session()
        import wizard
        import json
        print(json.dumps(wizard.act('setup'), ensure_ascii=False))
    elif action == '--check':
        import json
        print(json.dumps(dict(version=VERSION, integrity=True, device_operations=0)))
    else:
        raise SystemExit('Unsupported operation')
else:
    new_session()
    import simple_app
    simple_app.main()
