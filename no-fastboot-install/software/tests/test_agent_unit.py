"""Agent control plane tests for M4 Camera Tool 1.04 (single-session RPC flow)."""
from contextlib import ExitStack
from pathlib import Path
from unittest.mock import patch
import io
import os
import sys
import tempfile
import threading
import unittest

APP = Path(__file__).resolve().parents[1] / 'app'
sys.path.insert(0, str(APP))
import agent_api as api
import agent_coordination as coord
import agent_guidance as guide
import agent_platform as platform


class Host:
    def __init__(self):
        self.launches = []
        self.connection = dict(normal_count=1, service_count=0)

    def probe(self):
        return self.connection

    def launch(self, exe, job, dispatch):
        self.launches.append((exe, job, dispatch))


class AgentTests(unittest.TestCase):
    def setUp(self):
        self.stack = ExitStack()
        self.addCleanup(self.stack.close)
        self.root = Path(self.stack.enter_context(tempfile.TemporaryDirectory()))
        self.stack.enter_context(
            patch.dict(os.environ, {'ProgramData': str(self.root / 'programdata'), 'M4_TOOL_DATA_ROOT': str(self.root / 'state')})
        )
        self.stack.enter_context(patch('recovery_registry.user_sid', return_value='TEST-USER'))
        self.store = api.Store(self.root)
        self.host = Host()

    def prepared(self):
        return api.doctor(self.store, self.host)

    def submit(self, value):
        return api.submit(self.store, self.host, 'start', value['job'], value['pending']['id'], 'approve-write')

    def dispatch(self, value, execute):
        saved = self.store.load(value['job'])
        return api.worker(self.store, value['job'], saved['dispatch'], execute=execute)

    def test_new_machine_does_not_need_runtime_installed(self):
        value = self.prepared()
        self.assertEqual(value['pending']['kind'], 'write')
        self.assertEqual(self.host.launches, [])
        self.assertFalse((self.root / 'programdata').exists())

    def test_version_and_build_separation(self):
        value = self.prepared()
        self.assertEqual(value['version'], '1.04')
        self.assertEqual(value['build_id'], api.BUILD_ID)
        saved = self.store.load(value['job'])
        saved['build_id'] = '1.02-agent-20261110-r6'
        self.store.save(saved)
        with self.assertRaisesRegex(ValueError, '构建标识不匹配'):
            self.store.load(value['job'])

    def test_missing_or_multiple_cameras(self):
        for normal, service in ((0, 0), (2, 0), (1, 1)):
            self.host.connection = dict(normal_count=normal, service_count=service)
            self.assertEqual(api.doctor(self.store, self.host)['status'], 'CONNECTION_REQUIRED')
        self.assertIsNone(self.store.current())

    def test_unconfirmed_wrong_or_old_reply_is_rejected(self):
        value = self.prepared()
        for request, answer in (('0' * 32, 'approve-write'), (value['pending']['id'], 'usb-replugged')):
            with self.assertRaises(ValueError):
                api.submit(self.store, self.host, 'start', value['job'], request, answer)
        self.assertEqual(self.host.launches, [])

    def test_duplicate_start_does_not_dispatch_twice(self):
        value = self.prepared()
        self.submit(value)
        with self.assertRaises(ValueError):
            self.submit(value)
        self.assertEqual(len(self.host.launches), 1)

    def test_doctor_after_client_restart_returns_same_job(self):
        value = self.prepared()
        self.submit(value)
        again = api.doctor(api.Store(self.root), self.host)
        self.assertEqual(again['job'], value['job'])
        self.assertEqual(len(self.host.launches), 1)

    def test_uac_cancel_creates_new_confirmation(self):
        value = self.prepared()
        error = OSError('cancel')
        error.winerror = 1223
        with patch.object(self.host, 'launch', side_effect=error), self.assertRaises(OSError):
            self.submit(value)
        saved = self.store.load(value['job'])
        self.assertEqual(saved['phase'], 'ADMIN_CANCELLED')
        self.assertNotEqual(saved['pending']['id'], value['pending']['id'])

    def test_unknown_launch_failure_cannot_be_retried(self):
        value = self.prepared()
        with patch.object(self.host, 'launch', side_effect=OSError('lost reply')), self.assertRaises(OSError):
            self.submit(value)
        self.assertIsNone(self.store.load(value['job'])['pending'])
        with self.assertRaises(ValueError):
            self.submit(value)

    def test_single_session_oneclick_finishes_ready_for_camera_install(self):
        value = self.prepared()
        self.submit(value)
        calls = []

        def execute(action, **kwargs):
            calls.append(action)
            return dict(
                phase='COMPLETE',
                p1_operation_complete=True,
                ready_for_camera_install=True,
                dat4_version='6.00',
                firmware_written=True,
                normal_usb_restored=True,
            )

        done = self.dispatch(value, execute)
        self.assertEqual(calls, ['start'])
        self.assertEqual(done['status'], 'FINISHED')
        self.assertTrue(done['ready_for_camera_install'])
        self.assertEqual(done['dat4_version'], '6.00')
        self.assertTrue(done['normal_usb_restored'])
        self.assertIn('重启相机一次', done['message'])
        self.assertTrue(coord.current()['closed'])
        with self.assertRaises(ValueError):
            self.dispatch(value, execute)

    def test_background_progress_and_cause(self):
        value = self.prepared()
        self.submit(value)

        def execute(*args, **kwargs):
            print('{"progress_chunks":48,"total_chunks":96,"progress_label":"备份 p1"}')
            raise OSError('original read error')

        result = self.dispatch(value, execute)
        self.assertEqual(result['progress']['completed'], 48)
        self.assertEqual(result['diagnostic']['original_error'], 'original read error')
        self.assertNotIn('traceback', result['diagnostic'])

    def test_failed_read_offers_usb_restore_and_then_ends_the_task(self):
        value = self.prepared()
        self.submit(value)
        folder = Path(os.environ['M4_TOOL_DATA_ROOT']) / 'sessions' / value['job'] / 'workflow'

        def fail_reading(*args, **kwargs):
            api.atomic_json(folder / 'flows' / ('f' * 32) / 'flow.json', dict(phase='READ_REJECTED_COMPLETE', firmware_written=False))
            api.atomic_json(folder / 'flow.json', dict(flow='f' * 32))
            raise OSError('USB timeout')

        stopped = self.dispatch(value, fail_reading)
        self.assertEqual(stopped['pending']['answers'], ['restore-usb'])
        self.assertEqual(stopped['diagnostic']['original_error'], 'USB timeout')
        self.assertFalse(coord.current()['closed'])
        api.submit(self.store, self.host, 'recover-usb', value['job'], stopped['pending']['id'], 'restore-usb')
        done = self.dispatch(value, lambda action, **k: dict(phase='USB_RESTORE_COMPLETE' if action == 'recover-usb' else 'X'))
        self.assertEqual(done['status'], 'FINISHED')
        self.assertTrue(coord.current()['closed'])

    def test_windows_restart_requires_restart_answer(self):
        value = self.prepared()
        self.submit(value)
        result = self.dispatch(value, lambda *a, **k: dict(phase='WINDOWS_RESTART_REQUIRED', prewrite_stop=True))
        self.assertEqual(result['pending']['answers'], ['windows-restarted'])
        with self.assertRaises(ValueError):
            api.submit(self.store, self.host, 'resume', value['job'], result['pending']['id'], 'usb-replugged')

    def test_foreign_active_task_blocks_new_submission(self):
        coord.registry().parent.mkdir(parents=True)
        api.atomic_json(coord.registry(), dict(job='a' * 32, source=str(self.root / 'other'), closed=False))
        result = api.doctor(self.store, self.host)
        self.assertEqual(result['status'], 'OTHER_INSTALLATION_PENDING')
        self.assertEqual(self.host.launches, [])

    def test_gui_cannot_take_over_agent_task(self):
        coord.registry().parent.mkdir(parents=True)
        api.atomic_json(coord.registry(), dict(job='a' * 32, source=str(self.root), closed=False))
        with patch.dict(os.environ, {'M4_TOOL_SESSION': 'b' * 32}), self.assertRaises(RuntimeError):
            with coord.desktop_guard():
                pass

    def test_unsupported_platform_never_constructs_host(self):
        for system, arch in (('Darwin', 'arm64'), ('Darwin', 'x86_64'), ('Linux', 'x86_64'), ('Windows', 'ARM64')):
            self.assertFalse(platform.capability(system, arch)['supported'])

    def test_driver_wait_variants_have_actionable_prompts(self):
        expected = {
            'USB_RESTORE_REPLUG': 'replug',
            'USB_RESTORE_WINDOWS_RESTART': 'windows-restart',
            'USB_RESTORE_WAITING': 'replug',
            'USB_RESTORE_CANCELLED': 'restore',
            'USB_RESTORE_RETRY': 'restore',
        }
        for phase, kind in expected.items():
            self.assertEqual(guide.next_request(dict(phase=phase))[0], kind)

    def test_unknown_write_result_does_not_offer_recovery(self):
        self.assertIsNone(guide.next_request(dict(phase='REVIEW_REQUIRED', firmware_written=None)))

    def test_concurrent_clients_only_dispatch_once(self):
        value = self.prepared()
        entered = threading.Event()
        release = threading.Event()
        calls = []

        def launch(*args):
            calls.append(args)
            entered.set()
            release.wait(5)

        errors = []

        def submit():
            try:
                self.submit(value)
            except Exception as error:
                errors.append(error)

        with patch.object(self.host, 'launch', side_effect=launch):
            first = threading.Thread(target=submit)
            first.start()
            self.assertTrue(entered.wait(5))
            second = threading.Thread(target=submit)
            second.start()
            second.join(5)
            release.set()
            first.join(5)
        self.assertEqual(len(calls), 1)
        self.assertEqual(len(errors), 1)

    def test_worker_entry_failure_keeps_real_cause(self):
        value = self.prepared()
        self.submit(value)
        saved = self.store.load(value['job'])
        with patch.object(api, 'worker', side_effect=RuntimeError('another operation owns USB')), self.assertRaises(RuntimeError):
            api.run_worker(self.store, value['job'], saved['dispatch'])
        saved = self.store.load(value['job'])
        self.assertEqual(saved['phase'], 'WORKER_ENTRY_FAILED')
        self.assertEqual(saved['diagnostic']['original_error'], 'another operation owns USB')
        self.assertIsNone(saved['pending'])

    def test_watch_reads_same_task_and_stops_at_finished(self):
        value = self.prepared()
        self.submit(value)
        rows = []
        clock = [0]

        def pause(seconds):
            clock[0] += seconds
            saved = self.store.load(value['job'])
            saved.update(status='FINISHED', phase='COMPLETE', ready_for_camera_install=True, dat4_version='6.00')
            self.store.save(saved)

        api.watch_status(self.store, value['job'], emit=rows.append, clock=lambda: clock[0], sleep=pause)
        self.assertEqual([r['status'] for r in rows], ['DISPATCHING', 'FINISHED'])
        self.assertEqual(len(self.host.launches), 1)

    def test_public_descriptor_diagnostics_keep_cause_without_private_trace(self):
        result = api.diagnostic_summary(
            dict(
                code='USB_IDENTITY_UNAVAILABLE', stage='BOUND',
                backend_error_code=-7, failure_kind='descriptor_transfer_failed', attempts=4,
                elapsed_seconds=1.2, traceback='private', identity='private',
            )
        )
        self.assertEqual(result['backend_error_code'], -7)
        self.assertEqual(result['stage'], 'BOUND')
        self.assertNotIn('traceback', result)
        self.assertNotIn('identity', result)


if __name__ == '__main__':
    unittest.main()
