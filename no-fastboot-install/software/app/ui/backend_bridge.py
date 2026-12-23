from data_paths import data_root
from operation_session import operation_path
from state_io import read_json as read, atomic_json as atomic
from product_integrity import pinned, state_path
from collections import deque
from datetime import datetime, timezone
from pathlib import Path
import hashlib
import json
import os
import queue
import subprocess
import sys
import threading
import uuid
import gui_model as model
CASE = Path(__file__).resolve().parent
ROOT = Path(__file__).resolve().parents[2]
DELIVERY = ROOT / 'app/ui'
CORE = ROOT / 'app/maintenance'
FAST_CORE = ROOT / 'app/maintenance_custom'
FAST_CASE = ROOT / 'app/receiver_custom'
INSTALL_CASE = ROOT / 'app/workflow'
LEGACY_RUNNER_SHA = '9164db8aaf334c91d935fee333c2be7ed5d8a2e7edac5b654ef25326769b3831'
PRIVATE = data_root(ROOT) / 'ui'
CORE_SHA = 'a1dd5358d89fe321671d9fb76507cbfde590dfb89120d16ce2b888096cd7fe1d'
PYTHON = Path(sys.executable).with_name('python.exe')
ALLOWED = {
    'simple-start', 'simple-continue', 'simple-installed', 'simple-failure', 'simple-recover-usb', 'flow-setup',
    'toolbox-inspect', 'toolbox-set-version', 'toolbox-patch-p1', 'toolbox-restore-p1',
    'toolbox-backup-sd', 'toolbox-backup-pc', 'toolbox-backups',
    'enter_service', 'recover_usb', 'backup_pc', 'set_version', 'patch_p1', 'restore_p1', 'refresh_info',
}
SERVICE_COMMANDS = {
    'enter_service', 'recover_usb', 'backup_pc', 'set_version', 'patch_p1', 'restore_p1', 'refresh_info',
}

def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()



def verify_release():
    from product_integrity import verify_release as verify
    return verify()

def state_snapshot():
    """Display-only snapshot. All operation authorization remains in the CLI."""
    patch = operation_path('workflow/patch')
    base = patch if (patch / 'current.json').exists() else operation_path('maintenance')
    if not (base / 'current.json').exists():
        return dict(phase='NO_RUN')
    try:
        run = read(base / 'current.json')['run']
        import re
        if not re.fullmatch('[0-9]{8}T[0-9]{6}_[0-9a-f]{32}', run):
            raise ValueError('任务编号无效')
        return read(base / 'control' / (run + '.json'))
    except (OSError, ValueError, KeyError, TypeError) as error:
        return dict(phase='REVIEW_REQUIRED', error=str(error))

class Jobs:

    def __init__(self, events=None, private=None, executor=None, validate=True):
        self.events = events or queue.Queue()
        self.private = operation_path('ui') if private is None else Path(private)
        self.executor = executor or self._execute
        self.validate = validate
        self.busy = False
        self.thread = None
        self._guard = threading.Lock()
        self.process = None
        self.cancel_pending = False

    def start(self, action, arguments=None, source=None, output=False):
        if action not in ALLOWED:
            raise ValueError('未支持的操作')
        with self._guard:
            if self.busy:
                raise RuntimeError('已有任务正在运行')
            self.busy = True
        try:
            self.thread = threading.Thread(target=self._work, args=(action, list(arguments or []), source, output), daemon=True)
            self.thread.start()
        except BaseException:
            with self._guard:
                self.busy = False
            raise

    def _work(self, action, arguments, source, output):
        receipt, folder = (None, None)
        try:
            if self.validate:
                verify_release()
            name = datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S_') + uuid.uuid4().hex[:12]
            folder = self.private / 'tasks' / name
            folder.mkdir(parents=True, exist_ok=False)
            receipt = dict(schema='m4-desktop-task/1', action=action, phase='RUNNING', created_utc=datetime.now(timezone.utc).isoformat(), pid=os.getpid())
            atomic(folder / 'receipt.json', receipt)
            self.events.put(('started', dict(action=action, folder=str(folder))))
            if source is not None:
                self.events.put(('line', '正在计算所选文件的完整 SHA-256…'))
                fingerprint = model.fingerprint(source)
                receipt['source'] = fingerprint['path']
                receipt['fingerprint'] = fingerprint
                self.events.put(('fingerprint', fingerprint))
                arguments += ['--source', fingerprint['path'], '--sha256', fingerprint['sha256']]
            if output:
                destination = self.private / 'outputs' / (name + '_' + action)
                destination.parent.mkdir(parents=True, exist_ok=True)
                arguments += ['--output', str(destination)]
                receipt['output'] = str(destination)
            receipt['arguments'] = arguments
            atomic(folder / 'receipt.json', receipt)
            code, text = self.executor(action, arguments, folder)
            payload = model.final_payload(text)
            state, summary = model.classify(action, code, payload)
            receipt.update(phase=state.upper(), summary=summary, returncode=code, result=payload, finished_utc=datetime.now(timezone.utc).isoformat())
            if action in model.DEVICE_ACTIONS and isinstance(payload.get('source'), str):
                receipt['source'] = payload['source']
            if isinstance(payload.get('preparation'), dict):
                receipt['preparation'] = payload['preparation']
            atomic(folder / 'receipt.json', receipt)
            if code != 0 and not payload:
                lines = [line.strip() for line in text.splitlines() if line.strip()]
                receipt['summary'] = next((line for line in reversed(lines) if line.startswith('操作已停止：')),
                    '后台进程异常退出（代码 %s）。%s' % (code, lines[-1] if lines else '没有返回错误信息，请保留本轮日志。'))
                atomic(folder / 'receipt.json', receipt)
            self.events.put(('finished', receipt))
        except BaseException as error:
            if receipt is not None:
                receipt.update(phase='REVIEW_REQUIRED', summary=str(error), finished_utc=datetime.now(timezone.utc).isoformat())
                try:
                    atomic(folder / 'receipt.json', receipt)
                except OSError:
                    pass
            self.events.put(('error', str(error)))
        finally:
            with self._guard:
                self.busy = False
            self.events.put(('idle', None))

    def _execute(self, action, arguments, folder):
        if action.startswith(('simple-', 'toolbox-')) or action == 'flow-setup':
            command = [str(PYTHON), '-I', '-B', '-u', '-X', 'utf8', str(ROOT / 'app/entry.py'), action, *arguments]
        else:
            raise ValueError('不支持的操作')
        flags = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0
        environment = dict(os.environ, PYTHONUTF8='1', PYTHONUNBUFFERED='1')
        tail = deque(maxlen=12000)
        with (folder / 'stdout.log').open('w', encoding='utf-8', newline='\n') as log:
            child = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace', bufsize=1, creationflags=flags, env=environment, shell=False)
            with self._guard:
                self.process = child
            log_error = None
            try:
                for line in child.stdout:
                    if log_error is None:
                        try:
                            log.write(line)
                            log.flush()
                        except OSError as error:
                            log_error = error
                    tail.append(line)
                    self.events.put(('line', line.rstrip()))
                    stage = model.offline_stage(line)
                    if stage:
                        self.events.put(('offline_stage', stage))
                    value = model.progress(line)
                    if value:
                        self.events.put(('progress', value))
            finally:
                code = child.wait()
                child.stdout.close()
                with self._guard:
                    self.process = None
            if log_error is not None:
                raise OSError('日志保存失败，子任务已结束，请核对任务记录：' + str(log_error))
        return (code, ''.join(tail))


class ServiceBridge:
    """Manages one persistent `entry.py service-host` subprocess for instant multi-step USB ops."""

    def __init__(self, events=None, private=None, validate=True):
        self.events = events or queue.Queue()
        self.private = operation_path('ui') if private is None else Path(private)
        self.validate = validate
        self.busy = False
        self.service_active = False
        self._guard = threading.Lock()
        self._proc = None
        self._reader = None
        self._req_counter = 0
        self._pending_cmd = None
        self._log_file = None
        self._log_folder = None

    def _ensure_host(self):
        if self._proc is not None and self._proc.poll() is None:
            return
        if self.validate:
            verify_release()
        folder = self.private / 'service_host' / (datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%S_') + uuid.uuid4().hex[:8])
        folder.mkdir(parents=True, exist_ok=True)
        self._log_folder = folder
        self._log_file = (folder / 'service_host.log').open('a', encoding='utf-8', newline='\n')
        command = [str(PYTHON), '-I', '-B', '-u', '-X', 'utf8', str(ROOT / 'app/entry.py'), 'service-host']
        flags = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0
        environment = dict(os.environ, PYTHONUTF8='1', PYTHONUNBUFFERED='1')
        proc = subprocess.Popen(
            command,
            cwd=ROOT,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding='utf-8',
            errors='replace',
            bufsize=1,
            creationflags=flags,
            env=environment,
            shell=False,
        )
        self._proc = proc
        self._reader = threading.Thread(target=self._read_loop, args=(proc,), daemon=True)
        self._reader.start()

    def _read_loop(self, proc):
        try:
            for raw in proc.stdout:
                line = raw.rstrip('\r\n')
                if self._log_file is not None:
                    try:
                        self._log_file.write(line + '\n')
                        self._log_file.flush()
                    except OSError:
                        pass
                try:
                    msg = json.loads(line)
                except ValueError:
                    if line:
                        self.events.put(('line', line))
                    continue
                if not isinstance(msg, dict):
                    continue
                ev = msg.get('event')
                if ev == 'ready':
                    continue
                if ev == 'line':
                    self.events.put(('line', str(msg.get('text') or '')))
                elif ev == 'progress':
                    done = int(msg.get('done', 0))
                    total = max(1, int(msg.get('total', 1)))
                    self.events.put(('progress', (min(1.0, max(0.0, done / total)), str(msg.get('label') or ''))))
                elif ev == 'done':
                    ok = bool(msg.get('ok'))
                    cmd = str(msg.get('cmd') or self._pending_cmd or '')
                    result = msg.get('result') or {}
                    if ok:
                        self.service_active = bool(result.get('active', self.service_active))
                        summary = (
                            result.get('message')
                            or ('已进入服务模式，可直接备份或刷写。' if cmd == 'enter_service' else
                                '普通 USB 连接已恢复。' if cmd == 'recover_usb' else '操作已完成。')
                        )
                        phase = 'SUCCESS'
                        if cmd == 'recover_usb' and result.get('phase') in (
                            'USB_RESTORE_WINDOWS_RESTART', 'WINDOWS_RESTART_REQUIRED',
                            'USB_RESTORE_REPLUG', 'USB_RESTORE_WAITING', 'USB_RESTORE_RETRY', 'USB_RESTORE_CANCELLED',
                        ):
                            phase = 'WAITING'
                        receipt = dict(
                            action=cmd,
                            phase=phase,
                            summary=summary,
                            result=result,
                            folder=result.get('folder') or (str(self._log_folder) if self._log_folder else ''),
                        )
                    else:
                        self.service_active = bool(msg.get('active', False))
                        err_text = str(msg.get('error') or '操作失败，请查看日志。')
                        receipt = dict(
                            action=cmd,
                            phase='FAILED',
                            summary=err_text,
                            error=err_text,
                            diagnostic=msg.get('diagnostic'),
                            result=dict(active=self.service_active, error=err_text, diagnostic=msg.get('diagnostic')),
                            folder=str(self._log_folder) if self._log_folder else '',
                        )
                    with self._guard:
                        self.busy = False
                        self._pending_cmd = None
                    self.events.put(('finished', receipt))
                    self.events.put(('idle', None))
        finally:
            code = proc.wait()
            try:
                proc.stdout.close()
            except Exception:
                pass
            was_busy = False
            pending = None
            with self._guard:
                if self._proc is proc:
                    self._proc = None
                self.service_active = False
                if self.busy:
                    was_busy = True
                    pending = self._pending_cmd
                    self.busy = False
                    self._pending_cmd = None
            if self._log_file is not None:
                try:
                    self._log_file.close()
                except Exception:
                    pass
                self._log_file = None
            if was_busy:
                self.events.put(('finished', dict(
                    action=pending or 'service-host',
                    phase='FAILED',
                    summary=f'服务后台进程意外退出（代码 {code}），请重新点击「进入服务模式」或「恢复 USB」。',
                    result=dict(active=False),
                )))
                self.events.put(('idle', None))

    def start(self, cmd, args=None):
        if cmd not in SERVICE_COMMANDS:
            raise ValueError('不支持的服务命令: ' + str(cmd))
        with self._guard:
            if self.busy:
                raise RuntimeError('已有任务正在执行，请稍候。')
            self.busy = True
            self._pending_cmd = cmd
            self._req_counter += 1
            req_id = self._req_counter
        try:
            self._ensure_host()
            self.events.put(('started', dict(action=cmd, folder=str(self._log_folder or ''))))
            payload = json.dumps({'id': req_id, 'cmd': cmd, 'args': dict(args or {})}, ensure_ascii=False)
            self._proc.stdin.write(payload + '\n')
            self._proc.stdin.flush()
        except BaseException as err:
            with self._guard:
                self.busy = False
                self._pending_cmd = None
            self.events.put(('error', str(err)))
            self.events.put(('idle', None))

    def shutdown(self):
        proc = self._proc
        if proc is None or proc.poll() is not None:
            return
        try:
            proc.stdin.write(json.dumps({'id': 0, 'cmd': 'shutdown', 'args': {}}) + '\n')
            proc.stdin.flush()
            proc.stdin.close()
            proc.wait(timeout=5)
        except Exception:
            try:
                proc.terminate()
            except Exception:
                pass
