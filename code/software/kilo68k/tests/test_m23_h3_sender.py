"""Offline tests for m23_h3_sender.py. No serial port, no pyserial, no hardware.

Run (Linux or Windows):  python -I tests/test_m23_h3_sender.py
The model cross-check compiles ../editor.c natively with a stub terminal
(needs a C compiler `cc`; skipped otherwise) and compares status and screen.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import m23_h3_sender as s  # noqa: E402

HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include "editor.h"
#include "terminal.h"
static char text[EDITOR_CAPACITY];
static struct editor e;
int terminal_service_rx(void) { return 0; }
int terminal_write(const char *data, unsigned int count) {
    return fwrite(data, 1, count, stdout) == count ? 0 : -1;
}
int main(void) {
    int c;
    if (editor_init(&e, text, EDITOR_CAPACITY) < 0) return 2;
    while ((c = getchar()) != EOF) {
        int key = c;
        if (c == 1) key = KEY_ENTER; else if (c == 2) key = KEY_BACKSPACE;
        else if (c == 3) key = KEY_DELETE; else if (c == 4) key = KEY_UP;
        else if (c == 5) key = KEY_DOWN; else if (c == 6) key = KEY_LEFT;
        else if (c == 7) key = KEY_RIGHT; else if (c == 11) key = KEY_HOME;
        else if (c == 12) key = KEY_END;
        if (editor_key(&e, key) < 0) return 3;
    }
    if (editor_check(&e) != 0) return 4;
    return editor_render(&e) == 0 ? 0 : 5;
}
'''
CODES = {s.ENTER: 1, s.BS: 2, s.DEL: 3, s.UP: 4, s.DOWN: 5, s.LEFT: 6, s.RIGHT: 7,
         s.HOME: 11, s.END: 12}


class FakeEditor:
    """Simulated KM23 on the other end of the cable (model-driven).

    Faults: drop_every=N drops every Nth received byte; error_after=N emits
    the editor's fatal cleanup text after N bytes; write_raises; short_write;
    silent (never answers); start_tokens prefill the document.
    """
    def __init__(self, drop_every=0, error_after=0, write_raises=False,
                 short_write=False, silent=False, start_tokens=(),
                 multi_nav_loss=False, silent_after=0, incomplete_after=0, swallow_key_at=0):
        self.model = s.Model()
        self.model.apply_all(list(start_tokens))
        self.decoder = s.Decoder()
        self.out = bytearray()
        self.received = 0
        self.t = 0.0
        self.drop_every, self.error_after = drop_every, error_after
        self.write_raises, self.short_write, self.silent = write_raises, short_write, silent
        self.dead = False
        self.closed = False
        self.dirty = False
        # multi_nav_loss: H3-A hypothesis model - in a write carrying several
        # escape keys, every 3rd key after the first loses its ESC byte.
        self.multi_nav_loss, self.silent_after = multi_nav_loss, silent_after
        self.incomplete_after, self.swallow_key_at = incomplete_after, swallow_key_at
        self.escape_keys = 0

    def advance(self, seconds):
        self.t += max(seconds, 0.0)

    def frame(self):
        m = self.model
        out = bytearray(b'\x1b[0m\x1b[?25l')
        for i, row in enumerate(m.screen_rows()):
            out += f'\x1b[{i + 1};1H\x1b[2K{row.rstrip()}'.encode()
        out += f'\x1b[24;1H\x1b[2K{m.status()}'.encode()
        out += f'\x1b[25;1H\x1b[2K{s.WARNING}'.encode()
        out += f'\x1b[{m.cy - m.rowoff + 1};{m.cx - m.coloff + 1}H\x1b[?25h'.encode()
        return bytes(out)

    def write(self, data):
        if self.write_raises:
            raise OSError('simulated SerialTimeoutException')
        if self.dead:
            return len(data)
        kept = bytearray()
        escapes_in_write = data.count(27)
        for b in data:
            self.received += 1
            if self.drop_every and self.received % self.drop_every == 0:
                continue
            if b == 27:
                self.escape_keys += 1
                if self.swallow_key_at and self.escape_keys == self.swallow_key_at:
                    continue  # this key's ESC lost: "[A" becomes text (H3-A signature)
                if self.multi_nav_loss and escapes_in_write > 1 and self.escape_keys % 3 == 0:
                    continue
            kept.append(b)
        if self.error_after and self.received >= self.error_after:
            self.out += b'\x1b[0m\x1b[?25h\x1b[25;1H\x1b[2KKilo68k: error; RAM text discarded\r'
            self.dead = True
            return len(data)
        tokens = self.decoder.feed(bytes(kept))
        for t in tokens:  # like main.c: redraw only after a change
            m = self.model
            before = (list(m.lines), m.cy, m.cx, m.rowoff, m.coloff, m.full)
            m.apply(t)
            if not self.silent and before != (m.lines, m.cy, m.cx, m.rowoff, m.coloff, m.full):
                self.dirty = True
        if self.silent_after and self.received >= self.silent_after:
            self.silent = True
        if self.dirty and not self.silent:
            frame = self.frame()
            if self.incomplete_after and self.received >= self.incomplete_after:
                frame = frame[:-len(b'\x1b[?25h')]  # frame never completes
            self.out += frame
        self.dirty = False
        return len(data) - 1 if self.short_write else len(data)

    def read(self):
        self.t += 0.02
        data, self.out = bytes(self.out[:4096]), self.out[4096:]
        return data

    def close(self):
        self.closed = True


def run_fake(plan, fake):
    runner = s.Runner(fake, None, clock=lambda: fake.t, sleep=fake.advance)
    try:
        result = s.run_plan(plan, runner)
    except s.SenderError as exc:
        result = {'verdict': 'ABORTED', 'reason': str(exc)}
    return result, runner


class PayloadTests(unittest.TestCase):
    def test_h3a_exact(self):
        plan = s.build_plan('H3-A')
        summary, payload = s.plan_summary(plan)
        self.assertEqual(len(payload), 4096)
        self.assertEqual(payload.count(b'\r'), 128)
        self.assertNotIn(b'\n', payload)
        self.assertTrue(all(32 <= b <= 126 or b == 13 for b in payload))
        self.assertEqual(summary['expected_final']['status'], 'Row 129/129 Col 0/0 Used 4096/131072 | READY')
        text = '\n'.join(s.line_text('A', i, 31) for i in range(128)) + '\n'
        self.assertEqual(summary['expected_final']['document_crc32'],
                         f'0x{zlib.crc32(text.encode()) & 0xffffffff:08X}')

    def test_all_scenarios_deterministic_and_round_trip(self):
        cases = [('H3-A', None), ('H3-B', None), ('H3-D', None)] + \
                [('H3-C', i) for i in range(1, len(s.C_LADDER) + 1)]
        for name, step in cases:
            a, pa = s.plan_summary(s.build_plan(name, step))
            b, pb = s.plan_summary(s.build_plan(name, step))
            self.assertEqual(pa, pb)
            self.assertEqual(a['payload_sha256'], hashlib.sha256(pa).hexdigest())
            self.assertEqual(s.decode(pa), [t for st in s.build_plan(name, step).steps for t in st.tokens])
            self.assertLessEqual(a['expected_final']['used'], s.CAPACITY)

    def test_sizes(self):
        b, _ = s.plan_summary(s.build_plan('H3-B'))
        self.assertEqual(b['steps'][0]['bytes'], 16384)
        self.assertEqual(b['steps'][0]['expected']['used'], 16384)
        self.assertEqual(b['steps'][0]['expected']['lines'], b['steps'][0]['enter'] + 1)
        lengths = s.exact_lengths(16384, [12, 47, 79, 0, 133, 25, 200, 64, 5, 96])
        self.assertTrue(any(n > 80 for n in lengths) and 0 in lengths)
        c, _ = s.plan_summary(s.build_plan('H3-C', 1))
        self.assertEqual(c['payload_bytes'], 1024)
        d, _ = s.plan_summary(s.build_plan('H3-D'))
        self.assertEqual(d['steps'][0]['bytes'], 32760)
        self.assertEqual(d['steps'][0]['expected']['lines'], 820)
        for size in (1, 2, 64, 65, 1000, 4097):
            self.assertEqual(sum(n + 1 for n in s.exact_lengths(size, [10, 3])), size)

    def test_chunks_never_split_keys(self):
        tokens = [s.UP] * 30 + list('abc') + [s.DEL, s.ENTER, s.HOME] * 9
        for block in (1, 2, 3, 4, 5, 31, 32, 63, 64, 200):
            chunks = s.token_chunks(tokens, block)
            self.assertEqual(b''.join(chunks), s.encode(tokens))
            rebuilt = []
            for c in chunks:
                self.assertTrue(len(c) <= max(block, 4))
                rebuilt += s.decode(c)  # each chunk decodes on its own
            self.assertEqual(rebuilt, tokens)

    def test_c_gating_and_ranges(self):
        with self.assertRaises(s.SenderError):
            s.build_plan('H3-C')
        with self.assertRaises(s.SenderError):
            s.build_plan('H3-C', len(s.C_LADDER) + 1)


@unittest.skipUnless(shutil.which('cc'), 'no C compiler')
class ModelMatchesEditorC(unittest.TestCase):
    """The Python model must equal the real editor.c for every planned stream."""
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.mkdtemp(prefix='m23h3-')
        src = Path(cls.tmp) / 'harness.c'
        src.write_text(HARNESS)
        cls.exe = str(Path(cls.tmp) / 'harness')
        subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Werror', f'-I{HERE.parent}',
                        str(src), str(HERE.parent / 'editor.c'), '-o', cls.exe], check=True)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp)

    def check(self, tokens):
        stream = bytes(CODES[t] if t in CODES else ord(t) for t in tokens)
        out = subprocess.run([self.exe], input=stream, capture_output=True, check=True).stdout
        screen = s.Screen()
        screen.feed(out)
        model = s.Model()
        model.apply_all(tokens)
        self.assertEqual(screen.status(), model.status())
        self.assertEqual(screen.lines()[:23], model.screen_rows())
        self.assertEqual(screen.lines()[24].rstrip(), s.WARNING)
        self.assertEqual(screen.anomalies, 0)

    def test_planned_streams(self):
        for name, step in [('H3-A', None), ('H3-B', None), ('H3-D', None), ('H3-C', 1)]:
            plan = s.build_plan(name, step)
            tokens = []
            for st in plan.steps:
                tokens += st.tokens
                if st.kind == 'check':
                    with self.subTest(scenario=name, check=st.label):
                        self.check(list(tokens))

    def test_edge_streams(self):
        self.check([s.BS, s.DEL, s.UP, s.DOWN, s.LEFT, s.RIGHT, s.HOME, s.END])
        self.check(list('x' * 300) + [s.HOME] + [s.RIGHT] * 150 + list('MID') + [s.ENTER, s.BS])
        self.check(([s.ENTER] * 50) + [s.UP] * 30 + list('q') + [s.DEL] * 3 + [s.DOWN] * 40)


class FakeRunTests(unittest.TestCase):
    def test_h3a_match_and_walk(self):
        fake = FakeEditor()
        result, runner = run_fake(s.build_plan('H3-A', walk=True), fake)
        self.assertEqual(result['verdict'], 'MATCH', result)
        self.assertEqual(result['start_status'], 'Row 1/1 Col 0/0 Used 0/131072 | READY')
        self.assertEqual(runner.tx_total, 2 + 4096 + 3 + 128 * 3)  # probe, load, HOME, 128 x Up
        nav = [e for e in runner.tx_log if e['kind'] == 'nav']
        self.assertEqual(len(nav), 129)
        self.assertTrue(all(e['len'] == 3 for e in nav))
        ups = [e for e in nav if e['token'] == s.UP]
        self.assertEqual(len(ups), 128)
        for e in ups:
            self.assertEqual(e['frames_after'], e['frames_before'] + 1)
            self.assertEqual(e['wait_reason'], 'completed frame with expected status + quiet')
            self.assertFalse(e['timeout'])
            self.assertEqual(e['observed_status'], e['expected_status'])
            self.assertLessEqual(e['wait_start'], e['wait_end'])
        home = nav[0]
        self.assertEqual(home['token'], s.HOME)
        self.assertFalse(home['redraw_expected'])
        self.assertIn('unconfirmed', home['wait_reason'])
        data = [e for e in runner.tx_log if e['kind'] == 'data']
        self.assertTrue(all(e['len'] == 32 for e in data[1:]))  # load blocks unchanged
        self.assertGreater(result['walk']['pages'], 5)
        self.assertFalse(result['walk']['mismatched_pages'])

    def test_h3b_and_h3d_match(self):
        for name in ('H3-B', 'H3-D'):
            result, _ = run_fake(s.build_plan(name, walk=True), FakeEditor())
            self.assertEqual(result['verdict'], 'MATCH', (name, result.get('reason')))

    def test_loss_detected(self):
        result, _ = run_fake(s.build_plan('H3-A'), FakeEditor(drop_every=997))
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertLess(result['checks'][-1]['used_delta'], 0)

    def test_editor_error_text_aborts(self):
        result, runner = run_fake(s.build_plan('H3-A'), FakeEditor(error_after=600))
        self.assertEqual(result['verdict'], 'ABORTED')
        self.assertIn('Kilo68k: error', result['reason'])
        self.assertLess(runner.tx_total, 4096)  # stops sending after the error

    def test_transport_failures(self):
        for fake, text in ((FakeEditor(write_raises=True), 'TX failure'),
                           (FakeEditor(short_write=True), 'short write'),
                           (FakeEditor(silent=True), 'no editor status line')):
            result, _ = run_fake(s.build_plan('H3-A'), fake)
            self.assertEqual(result['verdict'], 'ABORTED')
            self.assertIn(text, result['reason'])

    def test_fresh_required_and_cumulative_c(self):
        result, _ = run_fake(s.build_plan('H3-A'), FakeEditor(start_tokens=list('abc')))
        self.assertIn('fresh empty document', result['reason'])
        fake = FakeEditor(start_tokens=list('abc') + [s.ENTER] + list('de'))
        result, _ = run_fake(s.build_plan('H3-C', 1), fake)
        self.assertEqual(result['verdict'], 'MATCH', result)
        self.assertEqual(result['mode'], 'status-only')
        self.assertEqual(result['checks'][-1]['observed']['used'], 6 + 1024)
        fake = FakeEditor(start_tokens=list('abc') + [s.LEFT])
        result, _ = run_fake(s.build_plan('H3-C', 1), fake)
        self.assertIn('cursor at the end', result['reason'])


class NavigationSyncTests(unittest.TestCase):
    def test_screen_counts_only_completed_frames(self):
        sc = s.Screen()
        frame = FakeEditor().frame()
        sc.feed(frame[:-3])
        self.assertEqual(sc.frames, 0)
        self.assertTrue(sc.in_frame)
        sc.feed(frame[-3:])
        self.assertEqual(sc.frames, 1)
        self.assertFalse(sc.in_frame)
        self.assertEqual(sc.status(), 'Row 1/1 Col 0/0 Used 0/131072 | READY')
        sc.feed(b'\x1b[?25h')  # show without hide is not a frame
        self.assertEqual(sc.frames, 1)

    def test_groups(self):
        tokens = list('ab') + [s.UP, s.UP] + list('cd') + [s.ENTER, s.DEL, s.BS]
        self.assertEqual(s.token_groups(tokens, 32, True),
                         [['a', 'b'], [s.UP], [s.UP], ['c', 'd', s.ENTER], [s.DEL], [s.BS]])
        self.assertEqual(s.token_groups(tokens, 32, False), [tokens])
        self.assertEqual(s.token_groups([s.UP] * 30, 32, False)[0], [s.UP] * 10)

    def test_h3b_h3d_single_nav(self):
        for name in ('H3-B', 'H3-D'):
            fake = FakeEditor(multi_nav_loss=True)  # harmless when keys are single
            result, runner = run_fake(s.build_plan(name, walk=name == 'H3-B'), fake)
            self.assertEqual(result['verdict'], 'MATCH', (name, result.get('reason'), result.get('stopped_at')))
            nav = [e for e in runner.tx_log if e['kind'] == 'nav']
            self.assertTrue(nav and all(e['len'] in (3, 4) for e in nav))
            self.assertFalse([e for e in runner.tx_log if e.get('timeout')])

    def test_batched_only_on_request_and_reproduces_loss(self):
        plan = s.build_plan('H3-A', walk=True)
        result, _ = run_fake(plan, FakeEditor(multi_nav_loss=True))
        self.assertEqual(result['verdict'], 'MATCH')
        self.assertEqual(result['nav_mode'], 'single key, frame-synchronised')
        plan = s.build_plan('H3-A', walk=True)
        plan.pacing.nav_single = False
        result, runner = run_fake(plan, FakeEditor(multi_nav_loss=True))
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertEqual(result['nav_mode'], 'BATCHED navigation (diagnostic)')
        self.assertTrue(any(e['len'] == 30 for e in runner.tx_log))

    def test_state_mismatch_stops_early(self):
        result, runner = run_fake(s.build_plan('H3-A', walk=True), FakeEditor(swallow_key_at=10))
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertIn('expected', result['stopped_at'])
        last = runner.tx_log[-1]
        self.assertTrue(last['timeout'])
        self.assertEqual(last['wait_reason'], 'frame(s) completed but status differs')
        self.assertLess(runner.tx_total, 2 + 4096 + 3 + 128 * 3)

    def test_timeouts_abort(self):
        for fake, reason in ((FakeEditor(silent_after=4098 + 3 + 6), 'no completed frame before timeout'),
                             (FakeEditor(incomplete_after=4098 + 3 + 6), 'no completed frame before timeout')):
            result, runner = run_fake(s.build_plan('H3-A', walk=True), fake)
            self.assertEqual(result['verdict'], 'ABORTED')
            self.assertIn('timeout', result['reason'])
            self.assertEqual(runner.tx_log[-1]['wait_reason'], reason)
            self.assertTrue(runner.tx_log[-1]['timeout'])


class CliTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix='m23h3-cli-')

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def test_nav_batched_flag_and_abort_evidence(self):
        def factory(port):
            return FakeEditor(silent_after=2 + 128 + 3 + 3)  # silent after the first Up
        rc = s.main(['--scenario', 'H3-A', '--size', '128', '--walk', '--run', '--evidence', self.tmp,
                     '--frame-timeout', '0.5'], link_factory=factory)
        self.assertEqual(rc, 2)
        run_dir = next(Path(self.tmp).glob('*_H3-A_run'))
        result = json.loads((run_dir / 'result.json').read_text())
        self.assertEqual(result['verdict'], 'ABORTED')
        self.assertTrue(result['wait_timeouts'])
        for name in ('plan.json', 'payload.bin', 'tx_log.json', 'rx_raw.bin', 'final_screen.txt'):
            self.assertTrue((run_dir / name).is_file(), name)
        plan = json.loads((run_dir / 'plan.json').read_text())
        self.assertTrue(plan['pacing']['nav_single'])
        rc = s.main(['--scenario', 'H3-A', '--nav-batched', '--evidence', self.tmp])
        plan = json.loads(next(Path(self.tmp).glob('*_H3-A_dryrun/plan.json')).read_text())
        self.assertFalse(plan['pacing']['nav_single'])

    def test_dry_run_never_opens_port(self):
        def forbidden(port):
            raise AssertionError('dry run opened a port')
        sys.modules.pop('serial', None)
        for argv in (['--scenario', 'H3-A'], ['--scenario', 'H3-C', '--step', '3'],
                     ['--scenario', 'H3-D', '--burst', '10', '--port', 'COM99']):
            rc = s.main(argv + ['--evidence', self.tmp], link_factory=forbidden)
            self.assertEqual(rc, 0)
        self.assertNotIn('serial', sys.modules)
        plans = list(Path(self.tmp).glob('*_dryrun/plan.json'))
        self.assertEqual(len(plans), 3)
        for p in plans:
            data = json.loads(p.read_text())
            payload = (p.parent / 'payload.bin').read_bytes()
            self.assertEqual(hashlib.sha256(payload).hexdigest(), data['payload_sha256'])

    def test_run_with_fake_and_gating(self):
        fakes = []

        def factory(port):
            self.assertEqual(port, 'COM6')
            fakes.append(FakeEditor(start_tokens=list('z')))
            return fakes[-1]
        small = ['--size', '128']
        with self.assertRaises(s.SenderError):
            s.main(['--scenario', 'H3-C', '--step', '2', '--run', '--evidence', self.tmp] + small,
                   link_factory=factory)
        self.assertFalse(fakes)  # gating refused before opening anything
        import time as _t
        rc = s.main(['--scenario', 'H3-C', '--step', '1', '--run', '--evidence', self.tmp] + small,
                    link_factory=factory)
        self.assertEqual(rc, 0)
        self.assertTrue(fakes[-1].closed)
        _t.sleep(1.1)  # distinct timestamped evidence directory
        rc = s.main(['--scenario', 'H3-C', '--step', '2', '--run', '--evidence', self.tmp] + small,
                    link_factory=factory)
        self.assertEqual(rc, 0)
        result = json.loads(next(Path(self.tmp).glob('*_H3-C2_run/result.json')).read_text())
        self.assertEqual(result['verdict'], 'MATCH')
        self.assertEqual(result['nav_mode'], 'single')
        run_dir = next(Path(self.tmp).glob('*_H3-C2_run'))
        for name in ('plan.json', 'payload.bin', 'result.json', 'tx_log.json', 'rx_raw.bin', 'final_screen.txt'):
            self.assertTrue((run_dir / name).is_file(), name)
        log = json.loads((run_dir / 'tx_log.json').read_text())
        self.assertTrue(all({'frames_before', 'frames_after', 'wait_start', 'wait_end',
                             'wait_reason', 'timeout'} <= set(e) for e in log))
        self.assertIn('not proof', result['tx_note'])
        self.assertTrue((Path(self.tmp).glob('*_H3-C2_run/rx_raw.bin')))


class DelayedFake(FakeEditor):
    """H3-SYNCFIX1 fake: frames are released on the fake clock, optionally
    late, split, preceded by a stale frame or an intermediate frame, corrupted,
    followed by an unexpected extra frame, or missing. Writes are classified
    by their first byte: X/Y/M bursts and the Backspace burst ('BS')."""
    def __init__(self, delays=None, stale_on=None, split_on=None, corrupt_on=None,
                 partial_on=None, drop_on=None, extra_after=None, silent_on=None,
                 never_complete_on=None, extra_delay=0.5, extra_same=False, extra_split=False,
                 inject=None, **kw):
        super().__init__(**kw)
        self.delays = delays or {}
        self.stale_on, self.split_on, self.corrupt_on = stale_on, split_on, corrupt_on
        self.partial_on, self.drop_on, self.extra_after = partial_on, drop_on, extra_after
        self.silent_on, self.never_complete_on = silent_on, never_complete_on
        self.extra_delay = extra_delay
        self.extra_same, self.extra_split, self.inject = extra_same, extra_split, inject
        self.never_complete_tail = False
        self.pending = []
        self.last_frame = b''
        self.writes = []

    @staticmethod
    def key_of(data):
        if data[:1] in (b'X', b'Y', b'M'):
            return data[:1].decode()
        if data[:1] == b'\x7f' and len(data) > 1:
            return 'BS'
        return None

    def frame_of(self, model):
        saved, self.model = self.model, model
        try:
            return self.frame()
        finally:
            self.model = saved

    def write(self, data):
        import copy
        key = self.key_of(data)
        self.writes.append(bytes(data))
        sent = data
        if key and key == self.drop_on:
            sent = data[:2] + data[3:]
        if self.inject and data == self.inject[0]:
            sent = data + self.inject[1]  # the editor 'receives' an extra byte
        partial = None
        if key and key == self.partial_on:
            m = copy.deepcopy(self.model)
            m.apply(chr(data[0]))
            partial = self.frame_of(m)
        if key and key == self.silent_on:
            self.silent = True
        start = len(self.out)
        super().write(sent)
        new = bytes(self.out[start:])
        del self.out[start:]
        delay = self.delays.get(key, 0.0)
        t = self.t
        if key and key == self.corrupt_on and new:
            row1 = new.find(b'\x1b[1;1H\x1b[2K') + len(b'\x1b[1;1H\x1b[2K')
            new = new[:row1] + b'#' + new[row1 + 1:]  # same length, row 0 differs
        if key and key == self.never_complete_on and new:
            new = new[:-len(b'\x1b[?25h')]
        if key and key == self.stale_on and self.last_frame:
            self.pending.append((t + 0.1, self.last_frame))  # after send()'s own drain
        if partial is not None:
            new = partial + new  # two frames in one RX window
        if key and key == self.split_on and new:
            half = len(new) // 2
            self.pending += [(t + delay, new[:half]), (t + delay + 0.8, new[half:])]
        elif new:
            self.pending.append((t + delay, new))
        if key and key == self.extra_after and new:
            m = copy.deepcopy(self.model)
            if not self.extra_same:
                m.apply('Z')
            extra = self.frame_of(m)
            at = t + delay + self.extra_delay
            if self.extra_split:
                half = len(extra) // 2
                self.pending += [(at, extra[:half]), (at + 0.8, extra[half:])]
            else:
                self.pending.append((at, extra))
        if self.never_complete_tail and key == 'X':
            self.pending.append((t + delay + self.extra_delay, b'\x1b[0m\x1b[?25l\x1b[1;1H'))
            self.never_complete_tail = False
        if new and new.endswith(b'\x1b[?25h'):
            self.last_frame = new
        return len(data)

    def read(self):
        self.t += 0.02
        ready = [p for p in self.pending if p[0] <= self.t]
        self.pending = [p for p in self.pending if p[0] > self.t]
        for _, chunk in ready:
            self.out += chunk
        data, self.out = bytes(self.out[:4096]), self.out[4096:]
        return data


def small_d():
    return s.build_plan('H3-D', size=512, burst=5)


class SyncFix1Tests(unittest.TestCase):
    """H3-SYNCFIX1: check points are confirmed only by a newer completed frame
    with the expected state (status, screen, cursor) followed by quiet."""

    def burst_checks(self, result):
        return [c for c in result['checks'] if c['label'].startswith('after') and
                c['label'] not in ('after load',)]

    def test_01_immediate_frame(self):
        result, runner = run_fake(small_d(), DelayedFake())
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        for c in result['checks']:
            self.assertTrue(c['status_match'] and c['screen_match'] and c['cursor_match'], c)
        far = next(c for c in result['checks'] if c['label'] == 'after far insert')
        self.assertEqual(far['sync'], 'completed frame with expected state + quiet')
        self.assertLess(far['wait_s'], 1.0)

    def test_02_frame_after_quiet_window(self):
        result, _ = run_fake(small_d(), DelayedFake(delays={'X': 1.0}))
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        far = next(c for c in result['checks'] if c['label'] == 'after far insert')
        self.assertGreaterEqual(far['wait_s'], 1.0)  # quiet (0.3 s) alone was not accepted

    def test_03_full_h3d_like_delays(self):
        result, _ = run_fake(small_d(), DelayedFake(delays={'X': 2.5, 'M': 1.2, 'BS': 1.3}))
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        self.assertTrue(all(c['status_match'] and c['screen_match'] for c in result['checks']))

    def test_04_stale_frame_before_new(self):
        result, _ = run_fake(small_d(), DelayedFake(delays={'X': 1.0}, stale_on='X'))
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        far = next(c for c in result['checks'] if c['label'] == 'after far insert')
        statuses = [f['status'] for f in far['frames_during_wait']]
        self.assertGreaterEqual(len(statuses), 2)
        self.assertNotEqual(statuses[0], far['expected_status'])  # stale frame seen, not accepted
        self.assertEqual(statuses[-1], far['expected_status'])

    def test_05_fragmented_and_never_completed_frame(self):
        result, _ = run_fake(small_d(), DelayedFake(delays={'X': 0.5}, split_on='X'))
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        fake = DelayedFake(never_complete_on='X')
        result, runner = run_fake(small_d(), fake)
        self.assertEqual(result['verdict'], 'ABORTED')
        self.assertIn('no new complete frame', result['reason'])
        self.assertEqual(fake.writes[-1][:1], b'X')  # nothing sent after the failed check

    def test_06_multiple_frames_in_one_window(self):
        result, _ = run_fake(small_d(), DelayedFake(delays={'X': 0.7}, partial_on='X'))
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        far = next(c for c in result['checks'] if c['label'] == 'after far insert')
        self.assertEqual(far['observed_status'], far['expected_status'])

    def test_07_wrong_final_state_stops(self):
        fake = DelayedFake(delays={'X': 0.6}, drop_on='X')
        result, runner = run_fake(small_d(), fake)
        self.assertEqual(result['verdict'], 'MISMATCH')
        last = result['checks'][-1]
        self.assertEqual(last['label'], 'after far insert')
        self.assertIn('FAILED', last['sync'])
        self.assertEqual(last['used_delta'], -1)
        self.assertEqual(fake.writes[-1][:1], b'X')  # no Y burst, no navigation afterwards
        self.assertEqual(runner.tx_log[-1]['label'], 'insert X+5 at line 0 (gap move ~512 B)')

    def test_08_right_status_wrong_screen(self):
        fake = DelayedFake(delays={'X': 0.4}, corrupt_on='X')
        result, _ = run_fake(small_d(), fake)
        self.assertEqual(result['verdict'], 'MISMATCH')
        last = result['checks'][-1]
        self.assertTrue(last['status_match'])
        self.assertFalse(last['screen_match'])
        self.assertEqual(fake.writes[-1][:1], b'X')

    def test_09_no_frame_timeout(self):
        fake = DelayedFake(silent_on='X')
        result, runner = run_fake(small_d(), fake)
        self.assertEqual(result['verdict'], 'ABORTED')
        self.assertIn('timeout: no new complete frame', result['reason'])
        self.assertEqual(fake.writes[-1][:1], b'X')

    def test_10_expected_noop_check(self):
        plan = s.Plan('NOOP', 'no-op check', True, s.Pacing(),
                      [s.Step('send', 'home on empty', [s.HOME]), s.Step('check', 'after no-op')])
        result, _ = run_fake(plan, DelayedFake())
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        self.assertEqual(result['checks'][0]['sync'], 'no redraw expected; quiet only (unconfirmed)')

    def test_11_later_unexpected_state_is_not_masked(self):
        # An unexpected state inside the quiet window fails this check point.
        fake = DelayedFake(delays={'X': 0.4}, extra_after='X', extra_delay=0.15)
        result, _ = run_fake(small_d(), fake)
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertEqual(result['checks'][-1]['label'], 'after far insert')
        self.assertEqual(fake.writes[-1][:1], b'X')
        # One arriving after the quiet window cannot be attributed in time; it
        # is caught by the next check point and nothing is sent after that.
        fake = DelayedFake(delays={'X': 0.4}, extra_after='X', extra_delay=0.6)
        result, _ = run_fake(small_d(), fake)
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertEqual(result['checks'][-1]['label'], 'after control insert')
        self.assertEqual(fake.writes[-1][:1], b'Y')

    def test_12_evidence_on_failure(self):
        tmp = tempfile.mkdtemp(prefix='m23h3-sync-')
        try:
            def factory(port):
                return DelayedFake(delays={'X': 0.6}, drop_on='X')
            rc = s.main(['--scenario', 'H3-D', '--size', '512', '--burst', '5', '--run',
                         '--evidence', tmp, '--check-timeout', '4'], link_factory=factory)
            self.assertEqual(rc, 2)
            run_dir = next(Path(tmp).glob('*_H3-D_run'))
            for name in ('plan.json', 'payload.bin', 'result.json', 'tx_log.json', 'rx_raw.bin',
                         'final_screen.txt'):
                self.assertTrue((run_dir / name).is_file(), name)
            result = json.loads((run_dir / 'result.json').read_text())
            self.assertEqual(result['verdict'], 'MISMATCH')
            self.assertEqual(result['check_sync']['check_timeout_s'], 4.0)
            self.assertIn('FAILED', result['checks'][-1]['sync'])
            self.assertTrue(result['checks'][-1]['frames_during_wait'])
        finally:
            shutil.rmtree(tmp)

    def test_13_expected_final_with_and_without_walk(self):
        cases = {('H3-B', False): 'Row 167/248 Col 10/199 Used 16396/131072 | READY',
                 ('H3-B', True): 'Row 41/247 Col 7/7 Used 16396/131072 | READY',
                 ('H3-A', False): 'Row 129/129 Col 0/0 Used 4096/131072 | READY',
                 ('H3-A', True): 'Row 1/129 Col 0/31 Used 4096/131072 | READY'}
        for (name, walk), status in cases.items():
            summary, payload = s.plan_summary(s.build_plan(name, walk=walk))
            self.assertEqual(summary['expected_final']['status'], status, (name, walk))
            fake = FakeEditor()
            result, _ = run_fake(s.build_plan(name, walk=walk), fake)
            self.assertEqual(result['verdict'], 'MATCH', (name, walk, result.get('stopped_at')))
            self.assertEqual(result['expected_final']['status'], status)
        self.assertEqual(s.plan_summary(s.build_plan('H3-B', walk=True))[1],
                         s.plan_summary(s.build_plan('H3-B'))[1])  # walk keys not in payload

    def test_14_payload_identity_unchanged(self):
        expected = {('H3-B', None, None): (16965, '895c46e810d3abe29a791cebf56f0c916cafde87a512d6849c0c8bdfb86d8b9d', 0xDE1532E5),
                    ('H3-D', 4096, 11): (4748, 'aa3e50152d8395a1ceeb03080d11e50859f5f02c06a517bd9916f464697bf4aa', 0x646AD5AA),
                    ('H3-D', None, None): (37875, '77d93b73fafea0ed3650965ac97cea541eb6df98c41e886e4540e2edf4a8ddb1', 0x04F0F6DD)}
        for (name, size, burst), (n, sha, crc) in expected.items():
            kw = {'size': size} if size else {}
            if burst:
                kw['burst'] = burst
            _, payload = s.plan_summary(s.build_plan(name, **kw))
            self.assertEqual((len(payload), hashlib.sha256(payload).hexdigest(), zlib.crc32(payload)),
                             (n, sha, crc), name)


def last_plan(tokens=tuple('Xabc')):
    return s.Plan('LAST', 'single burst, final check', True, s.Pacing(),
                  [s.Step('burst', 'X burst', list(tokens)), s.Step('check', 'final')])


def samelen_plan():
    return s.Plan('SAMELEN', 'a -> BS b -> c', True, s.Pacing(),
                  [s.Step('send', 'type a', ['a']), s.Step('check', 'after a'),
                   s.Step('send', 'replace by b', [s.BS, 'b']), s.Step('check', 'after replace'),
                   s.Step('send', 'type c', ['c']), s.Step('check', 'after c')])


class FakeClockMain:
    """Run s.main() with the Runner on the fake editor's clock (deterministic)."""
    def __enter__(self):
        self.orig = s.Runner
        orig = self.orig
        s.Runner = lambda link, out: orig(link, out, clock=lambda: link.t, sleep=link.advance)
        return self

    def __exit__(self, *exc):
        s.Runner = self.orig


class SyncFix2Tests(unittest.TestCase):
    """H3-SYNCFIX2: permanent regressions for review findings B1-B6."""

    def test_b1_every_frame_recorded_with_offsets(self):
        fake = DelayedFake(delays={'X': 0.7}, partial_on='X')
        result, runner = run_fake(small_d(), fake)
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        far = next(c for c in result['checks'] if c['label'] == 'after far insert')
        recs = far['frames_during_wait']
        self.assertEqual(len(recs), 2)                 # two frames arrived in one read
        self.assertEqual(recs[0]['t'], recs[1]['t'])   # same host read time
        self.assertNotEqual(recs[0]['status'], recs[1]['status'])
        self.assertEqual(recs[1]['status'], far['expected_status'])
        log = runner.screen.frame_log
        raw = bytes(runner.rx_raw)
        self.assertEqual(len(log), runner.screen.frames)
        self.assertEqual(len(log), raw.count(b'\x1b[?25h'))
        self.assertEqual([r['n'] for r in log], list(range(1, len(log) + 1)))
        for r in log:
            self.assertTrue(raw[r['rx_start']:r['rx_end']].startswith(b'\x1b[?25l'))
            self.assertTrue(raw[r['rx_start']:r['rx_end']].endswith(b'\x1b[?25h'))
            self.assertIsNotNone(r['t'])
            self.assertEqual(len(r['cursor']), 2)

    def test_b2_failed_noop_check_stops(self):
        plan = s.Plan('NOOPFAIL', 'a+BS no-op with an injected byte', True, s.Pacing(),
                      [s.Step('send', 'type x', ['x']), s.Step('check', 'after x'),
                       s.Step('send', 'a then BS', ['a', s.BS]), s.Step('check', 'after no-op'),
                       s.Step('send', 'type c', ['c']), s.Step('check', 'after c')])
        fake = DelayedFake(inject=(b'a\x7f', b'Z'))
        result, runner = run_fake(plan, fake)
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertIn('no-op check', result['checks'][-1]['sync'])
        self.assertEqual(fake.writes[-1], b'a\x7f')   # 'type c' never sent

    def test_b2_failed_walk_page_stops(self):
        fake = FakeEditor()
        plan = s.build_plan('H3-A', size=1024, walk=True)
        runner = s.Runner(fake, None, clock=lambda: fake.t, sleep=fake.advance)
        orig = runner.screen.lines
        state = {'n': 0}
        def corrupt():
            rows = orig()
            if runner.tx_log and runner.tx_log[-1]['label'] == 'walk HOME':
                rows[0] = '#' + rows[0][1:]
            return rows
        runner.screen.lines = corrupt
        result = s.run_plan(plan, runner)
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertIn('walk page', result['stopped_at'])
        self.assertEqual(runner.tx_log[-1]['label'], 'walk HOME')  # no Up keys afterwards

    def test_b3_timeout_recorded_and_partial_results_kept(self):
        tmp = tempfile.mkdtemp(prefix='m23h3-sync2-')
        try:
            with FakeClockMain():
                rc = s.main(['--scenario', 'H3-D', '--size', '512', '--burst', '5', '--run', '--evidence', tmp,
                             '--check-timeout', '3'], link_factory=lambda port: DelayedFake(silent_on='X'))
            self.assertEqual(rc, 2)
            run_dir = next(Path(tmp).glob('*_H3-D_run'))
            result = json.loads((run_dir / 'result.json').read_text())
            self.assertEqual(result['verdict'], 'ABORTED')
            labels = [c['label'] for c in result['checks']]
            self.assertEqual(labels, ['after load', 'at line 0 (gap still at end)', 'after far insert'])
            self.assertIn('FAILED: timeout', result['checks'][-1]['sync'])
            self.assertEqual(result['start_status'], 'Row 1/1 Col 0/0 Used 0/131072 | READY')
            for name in ('plan.json', 'payload.bin', 'tx_log.json', 'rx_raw.bin', 'frames.json',
                         'final_screen.txt'):
                self.assertTrue((run_dir / name).is_file(), name)
        finally:
            shutil.rmtree(tmp)

    def test_b4_same_length_content_change_is_not_noop(self):
        result, _ = run_fake(samelen_plan(), DelayedFake(delays={'BS': 1.0}))
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        rep = next(c for c in result['checks'] if c['label'] == 'after replace')
        self.assertEqual(rep['sync'], 'completed frame with expected state + quiet')
        self.assertGreater(rep['wait_s'], 0.5)          # quiet (0.3 s) alone was not accepted
        self.assertTrue(rep['frames_during_wait'])
        self.assertTrue(rep['screen_match'])

    def test_b5_failed_load_check_sends_no_edit(self):
        result, runner = run_fake(s.build_plan('H3-B'), FakeEditor(drop_every=4001))
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertEqual(result['checks'][-1]['label'], 'after load')
        self.assertFalse([e for e in runner.tx_log if e['label'] == 'edits'])

    def test_b6_change_after_last_check_is_mismatch(self):
        result, _ = run_fake(last_plan(), DelayedFake(delays={'X': 0.4}, extra_after='X', extra_delay=0.6))
        self.assertEqual(result['verdict'], 'MISMATCH')
        self.assertIn('state changed after the last check', result['stopped_at'])
        self.assertFalse(result['final_verification']['verified'])

    def test_b6_fragmented_frame_in_final_window(self):
        fake = DelayedFake(delays={'X': 0.4}, extra_after='X', extra_delay=0.6, extra_same=True, extra_split=True)
        result, _ = run_fake(last_plan(), fake)
        self.assertEqual(result['verdict'], 'MATCH', result.get('stopped_at'))
        fv = result['final_verification']
        self.assertTrue(fv['verified'])
        self.assertEqual(len(fv['frames_during_window']), 1)  # completed only after both halves

    def test_b6_incomplete_frame_at_end_not_match(self):
        fake = DelayedFake(delays={'X': 0.4}, extra_delay=0.6)
        fake.never_complete_tail = True
        result, _ = run_fake(last_plan(), fake)
        self.assertEqual(result['verdict'], 'ABORTED')
        self.assertIn('final state could not be verified', result['reason'])

    def test_b6_late_frame_before_evidence_and_consistency(self):
        tmp = tempfile.mkdtemp(prefix='m23h3-sync2-')
        try:
            # Late frame after the final window: main() re-checks before writing.
            fake_holder = []
            def factory(port):
                # check confirms ~0.72 s, final window ends ~1.72 s, main()'s
                # quiet wait ends ~2.04 s: the late frame lands at ~1.85 s.
                f = DelayedFake(delays={'X': 0.4}, extra_after='X', extra_delay=1.45)
                fake_holder.append(f)
                return f
            plan_args = ['--scenario', 'H3-D', '--size', '512', '--burst', '5', '--run', '--evidence', tmp]
            orig = s.build_plan
            s.build_plan = lambda *a, **k: last_plan()
            try:
                with FakeClockMain():
                    rc = s.main(plan_args, link_factory=factory)
            finally:
                s.build_plan = orig
            run_dir = next(Path(tmp).glob('*_run'))
            result = json.loads((run_dir / 'result.json').read_text())
            self.assertEqual(result['verdict'], 'MISMATCH', result.get('stopped_at'))
            self.assertIn('after the final verification', result['stopped_at'])
            # Consistency: result, last frame, frames.json, rx_raw.bin and final_screen.txt.
            frames = json.loads((run_dir / 'frames.json').read_text())
            raw = (run_dir / 'rx_raw.bin').read_bytes()
            screen = (run_dir / 'final_screen.txt').read_text().splitlines()
            self.assertEqual(len(frames), result['frames_total'])
            self.assertEqual(len(frames), raw.count(b'\x1b[?25h'))
            self.assertEqual(result['last_frame'], frames[-1])
            self.assertEqual(screen[23].rstrip(), frames[-1]['status'])
            self.assertEqual(result['final_screen'][23].rstrip(), frames[-1]['status'])
        finally:
            shutil.rmtree(tmp)

    def test_match_evidence_consistent_and_no_extra_waiting(self):
        tmp = tempfile.mkdtemp(prefix='m23h3-sync2-')
        try:
            with FakeClockMain():
                rc = s.main(['--scenario', 'H3-D', '--size', '512', '--burst', '5', '--run', '--evidence', tmp],
                            link_factory=lambda port: DelayedFake())
            self.assertEqual(rc, 0)
            run_dir = next(Path(tmp).glob('*_H3-D_run'))
            result = json.loads((run_dir / 'result.json').read_text())
            frames = json.loads((run_dir / 'frames.json').read_text())
            screen = (run_dir / 'final_screen.txt').read_text().splitlines()
            self.assertEqual(result['verdict'], 'MATCH')
            self.assertEqual(screen[23].rstrip(), result['expected_final']['status'])
            self.assertEqual(frames[-1]['status'], result['expected_final']['status'])
            self.assertEqual(result['check_sync']['version'], 'H3-SYNCFIX2')
            for c in result['checks']:
                if c['sync'].startswith('completed frame'):
                    self.assertLess(c['wait_s'], 0.5)   # immediate frames: ~quiet window only
            fv = result['final_verification']
            self.assertTrue(fv['verified'])
            self.assertLess(fv['wait_s'], 1.2)          # one final window per run
        finally:
            shutil.rmtree(tmp)


if __name__ == '__main__':
    unittest.main(verbosity=2)
