"""Kilo68k M2.3-H3 hardware stress sender (Windows, Python 3.14 + pyserial).

DEFAULT IS A HARDWARE-FREE DRY RUN. Only an explicit ``--run`` imports pyserial
and opens the port. The tool never sends Ctrl-Q, never resets the board and
never touches the SD card.

Procedure (operator):
  1. Start a FRESH KM23.BIN from the SD menu (empty document).
  2. Release COM6 in Tera Term (File > Disconnect), then run, e.g.:
       py m23_h3_sender.py --scenario H3-A --run
  3. Afterwards reconnect Tera Term; press Left/Right to force a redraw.

Methodology. Three different things are recorded and never conflated:
  * TX: bytes the host handed to the OS and that pyserial reported flushed.
    This does NOT prove the editor received them.
  * Observed: the editor's own status line (Row/Col/Used) and visible screen,
    parsed from the editor's serial output.
  * Integrity: only the visible 23x80 window can be compared with the
    expected text. Lines longer than 80 columns are only partly visible.
    The optional page walk (--walk) compares every line's first 80 columns.
    Exact whole-document integrity needs an editor-side CRC (not present).

Navigation (fix after the H3-A MISMATCH of 2026-11-23): every escape key
(arrows, Home, End, Delete) is sent alone and the sender waits for a COMPLETED
editor frame whose status equals the expected state, then for quiet output.
A key that changes nothing produces no frame; it only gets a conservative
quiet wait, recorded as unconfirmed. Missing confirmation -> ABORTED; a
completed frame with a different status -> MISMATCH (sending stops).
--nav-batched restores the old multi-key blocks for diagnostic comparison only.

Check points (H3-SYNCFIX1, 2026-11-28): after data writes or bursts a check is
confirmed only by a COMPLETED frame received after the operation started that
shows the expected status, screen and cursor, followed by quiet output. Quiet
output alone is not accepted: with RXFIX2 a far gap move keeps the editor
silent longer than the 0.3 s quiet window. No newer frame within
--check-timeout (default 15 s) -> ABORTED; newer frames but never the
expected state -> MISMATCH; either stops the run before further sends. A check
with no state change since the last confirmation is a quiet-only no-op.
The printed "expected final" includes the --walk keys (they move the cursor).

H3-SYNCFIX2 (2026-11-28): every completed frame is recorded separately
(frames.json: number, status, cursor, rx_raw.bin offsets, host read time - not
the frame's origin time). Every definitively failed check stops further sends,
also a no-op check and a walk page. A check timeout is recorded in
result.json checks and earlier partial results are kept on ABORTED. The
pending-state comparison includes the document content. The verdict is set
only after a final quiet window (1 s) and a check of the state on screen, and
re-checked before the evidence is written; a frame arriving after that window
cannot be excluded.

Input path facts (M2.3 source): CR = Enter, LF ignored, BS/DEL = Backspace,
ESC [ A/B/C/D/H/F and ESC [ 3~ are keys, Ctrl-Q quits. The editor consumes at
most 64 input bytes per batch, then redraws the whole screen (up to ~2.3 KB,
~0.3-0.6 s at 38400 baud) while queueing RX into a 512-byte FIFO. More than
~512 bytes arriving during one redraw overflows the FIFO: fatal transport
error, the editor exits with "Kilo68k: error; RAM text discarded".
"""
import argparse
import hashlib
import json
import sys
import time
import zlib
from dataclasses import dataclass, field, asdict
from pathlib import Path
import re

CAPACITY = 131072
COLS, TEXT_ROWS = 80, 23
WARNING = 'RAM ONLY - Ctrl-Q exits immediately and discards all text.'
STATUS_RE = re.compile(r'Row (\d+)/(\d+) Col (\d+)/(\d+) Used (\d+)/(\d+) \| (READY|DOCUMENT FULL)')
ERROR_MARKERS = (b'Kilo68k: error', b'Kilo68k: terminal restore FAILED', b'Kilo68k: RAM text discarded')

# Key tokens and their exact byte encodings (what a terminal sends).
ENTER, BS, DEL, UP, DOWN, LEFT, RIGHT, HOME, END = (
    'ENTER', 'BS', 'DEL', 'UP', 'DOWN', 'LEFT', 'RIGHT', 'HOME', 'END')
ENCODING = {ENTER: b'\r', BS: b'\x7f', DEL: b'\x1b[3~', UP: b'\x1b[A',
            DOWN: b'\x1b[B', RIGHT: b'\x1b[C', LEFT: b'\x1b[D', HOME: b'\x1b[H',
            END: b'\x1b[F'}
PROBE = [ENTER, BS]  # net no-op on a non-full document; forces two redraws
# Keys sent as escape sequences. By default each is sent alone and the sender
# waits for the editor's completed frame showing the expected status (H3-A
# diagnosis: multi-key navigation bursts lost bytes while the editor redrew).
NAV_KEYS = frozenset((UP, DOWN, LEFT, RIGHT, HOME, END, DEL))


class SenderError(Exception):
    """Configuration, gating or transport problem; evidence is still written."""


# --------------------------------------------------------------------------
# Token encoding / decoding (decoder mirrors terminal.c parse_byte for the
# subset this tool generates; it is used to cross-check payloads offline).

def encode(tokens):
    out = bytearray()
    for t in tokens:
        if isinstance(t, str) and len(t) == 1:
            c = ord(t)
            if not 32 <= c <= 126:
                raise ValueError('only printable ASCII text tokens')
            out.append(c)
        else:
            out += ENCODING[t]
    return bytes(out)


class Decoder:
    """Stateful byte -> token decoder with the editor's parser rules for the
    subset this tool generates (LF ignored, unknown sequences dropped)."""
    REVERSE = {v[1:]: k for k, v in ENCODING.items() if v.startswith(b'\x1b')}

    def __init__(self):
        self.state, self.seq = 'INPUT', b''

    def feed(self, data):
        tokens = []
        for c in data:
            if c == 17:
                tokens.append('QUIT')
            elif c == 27:
                self.state, self.seq = 'ESC', b''
            elif self.state == 'INPUT':
                if c == 13:
                    tokens.append(ENTER)
                elif c in (8, 127):
                    tokens.append(BS)
                elif 32 <= c <= 126:
                    tokens.append(chr(c))
            elif self.state == 'ESC':
                self.state, self.seq = ('SEQ', b'[') if c in (0x5B, 0x4F) else ('INPUT', b'')
            else:
                self.seq += bytes([c])
                if 0x40 <= c <= 0x7E:
                    key = self.REVERSE.get(self.seq)
                    if key:
                        tokens.append(key)
                    self.state, self.seq = 'INPUT', b''
        return tokens


def decode(data):
    return Decoder().feed(data)


# --------------------------------------------------------------------------
# Reference model of the M2.3 editor (same rules as editor.c).

class Model:
    def __init__(self, capacity=CAPACITY):
        self.lines = ['']
        self.cy = self.cx = self.rowoff = self.coloff = 0
        self.capacity = capacity
        self.used = 0
        self.full = False

    def apply(self, token):
        line = self.lines[self.cy]
        if token == ENTER or (isinstance(token, str) and len(token) == 1):
            if self.used == self.capacity:
                self.full = True
                return
            if token == ENTER:
                self.lines[self.cy:self.cy + 1] = [line[:self.cx], line[self.cx:]]
                self.cy, self.cx = self.cy + 1, 0
            else:
                self.lines[self.cy] = line[:self.cx] + token + line[self.cx:]
                self.cx += 1
            self.used += 1
        elif token == BS:
            if self.cx:
                self.lines[self.cy] = line[:self.cx - 1] + line[self.cx:]
                self.cx -= 1
                self.used -= 1
            elif self.cy:
                prev = self.lines[self.cy - 1]
                self.lines[self.cy - 1:self.cy + 1] = [prev + line]
                self.cy, self.cx = self.cy - 1, len(prev)
                self.used -= 1
            else:
                return
        elif token == DEL:
            if self.cx < len(line):
                self.lines[self.cy] = line[:self.cx] + line[self.cx + 1:]
                self.used -= 1
            elif self.cy + 1 < len(self.lines):
                self.lines[self.cy:self.cy + 2] = [line + self.lines[self.cy + 1]]
                self.used -= 1
            else:
                return
        elif token == UP:
            if not self.cy:
                return
            self.cy -= 1
            self.cx = min(self.cx, len(self.lines[self.cy]))
        elif token == DOWN:
            if self.cy + 1 >= len(self.lines):
                return
            self.cy += 1
            self.cx = min(self.cx, len(self.lines[self.cy]))
        elif token == LEFT:
            if not self.cx:
                return
            self.cx -= 1
        elif token == RIGHT:
            if self.cx >= len(line):
                return
            self.cx += 1
        elif token == HOME:
            if not self.cx:
                return
            self.cx = 0
        elif token == END:
            if self.cx == len(line):
                return
            self.cx = len(line)
        else:
            raise ValueError(f'unknown token {token!r}')
        self.full = False
        if self.cx < self.coloff:
            self.coloff = self.cx
        elif self.cx - self.coloff >= COLS:
            self.coloff = self.cx - COLS + 1
        if self.cy < self.rowoff:
            self.rowoff = self.cy
        elif self.cy - self.rowoff >= TEXT_ROWS:
            self.rowoff = self.cy - TEXT_ROWS + 1

    def apply_all(self, tokens):
        for t in tokens:
            self.apply(t)

    def text(self):
        return '\n'.join(self.lines)

    def status(self):
        return (f'Row {self.cy + 1}/{len(self.lines)} Col {self.cx}/{len(self.lines[self.cy])} '
                f'Used {self.used}/{self.capacity} | {"DOCUMENT FULL" if self.full else "READY"}')

    def screen_rows(self):
        rows = []
        for r in range(self.rowoff, self.rowoff + TEXT_ROWS):
            text = self.lines[r][self.coloff:self.coloff + COLS] if r < len(self.lines) else ''
            rows.append(text.ljust(COLS))
        return rows

    def summary(self):
        text = self.text().encode('ascii')
        return {'used': self.used, 'lines': len(self.lines), 'cursor': [self.cy, self.cx],
                'view': [self.rowoff, self.coloff], 'status': self.status(),
                'document_crc32': f'0x{zlib.crc32(text) & 0xffffffff:08X}',
                'document_sha256': hashlib.sha256(text).hexdigest()}


# --------------------------------------------------------------------------
# Minimal ANSI screen for the renderer's exact subset (host-side capture).

class Screen:
    def __init__(self):
        self.cells = [[' '] * COLS for _ in range(25)]
        self.row = self.col = 0
        self.esc = None
        self.frames = 0
        self.in_frame = False
        self.received = 0
        self.tail = b''
        self.error_seen = None
        self.anomalies = 0
        # H3-SYNCFIX2 (B1): one record per completed frame, also when one read
        # carries several frames. rx offsets index rx_raw.bin; 't' (host time
        # of the read that completed the frame) is filled in by the Runner.
        self.frame_log = []
        self._esc_at = 0
        self._frame_start = None

    def feed(self, data):
        base = self.received
        self.received += len(data)
        window = self.tail + data
        for marker in ERROR_MARKERS:
            if marker in window and self.error_seen is None:
                self.error_seen = marker.decode()
        self.tail = window[-64:]
        for i, c in enumerate(data):
            if self.esc is not None:
                self.esc += bytes([c])
                if len(self.esc) == 1 and c != 0x5B:
                    self.esc = None
                    self.anomalies += 1
                elif len(self.esc) > 1 and 0x40 <= c <= 0x7E:
                    self._csi(self.esc[1:-1].decode('ascii', 'replace'), chr(c), base + i + 1)
                    self.esc = None
                elif len(self.esc) > 24:
                    self.esc = None
                    self.anomalies += 1
            elif c == 27:
                self.esc = b''
                self._esc_at = base + i
            elif c == 13:
                self.col = 0
            elif c == 10:
                self.row = min(self.row + 1, 24)
            elif 32 <= c <= 126:
                if self.col < COLS:
                    self.cells[self.row][self.col] = chr(c)
                    self.col += 1
                else:
                    self.anomalies += 1

    def _csi(self, params, final, end=None):
        if final == 'H':
            parts = params.split(';') if params else ['1', '1']
            try:
                self.row = min(max(int(parts[0]) - 1, 0), 24)
                self.col = min(max(int(parts[1]) - 1, 0), COLS - 1)
            except (ValueError, IndexError):
                self.anomalies += 1
        elif final == 'K' and params == '2':
            self.cells[self.row] = [' '] * COLS
        elif final == 'J' and params == '2':
            self.cells = [[' '] * COLS for _ in range(25)]
        elif final == 'l' and params == '?25':
            self.in_frame = True
            self._frame_start = self._esc_at
        elif final == 'h' and params == '?25':
            if self.in_frame:
                self.frames += 1
                self.frame_log.append({'n': self.frames, 'status': self.status(),
                                       'cursor': [self.row, self.col],
                                       'rx_start': self._frame_start, 'rx_end': end, 't': None})
            self.in_frame = False
        elif final == 'm':
            pass
        else:
            self.anomalies += 1

    def lines(self):
        return [''.join(r) for r in self.cells]

    def status(self):
        m = STATUS_RE.search(self.lines()[23])
        return m.group(0) if m else None


# --------------------------------------------------------------------------
# Scenarios. Content is deterministic printable ASCII (letters/digits/-:).

PATTERN = 'abcdefghijklmnopqrstuvwxyz0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ'


def line_text(tag, index, length):
    head = f'{tag}{index:05d}:'
    body = head + (PATTERN * (length // len(PATTERN) + 2))[index % len(PATTERN):]
    return body[:length]


def lines_payload(tag, lengths):
    tokens = []
    for i, n in enumerate(lengths):
        tokens += list(line_text(tag, i, n)) + [ENTER]
    return tokens


def exact_lengths(total, cycle):
    """Line lengths whose (length + CR) sum is exactly total."""
    lengths, used, i = [], 0, 0
    while used < total:
        n = cycle[i % len(cycle)]
        remaining = total - used
        if n + 1 > remaining:
            n = remaining - 1
        lengths.append(n)
        used += n + 1
        i += 1
    return lengths


@dataclass
class Pacing:
    block: int = 32            # bytes per write()
    interbyte_ms: float = 0.0  # delay between bytes inside a block (0 = one write)
    block_delay_s: float = 0.05
    adaptive: bool = True      # wait for editor output to go quiet after each block
    quiet_s: float = 0.30
    max_wait_s: float = 20.0
    nav_single: bool = True    # one navigation key per write, frame-synchronised
    frame_timeout_s: float = 5.0   # max wait for the frame confirming a key
    noop_quiet_s: float = 0.5      # conservative quiet wait for keys with no redraw


@dataclass
class Step:
    kind: str                  # 'send' | 'burst' | 'check' | 'walk'
    label: str
    tokens: list = field(default_factory=list)


@dataclass
class Plan:
    scenario: str
    description: str
    fresh: bool
    pacing: Pacing
    steps: list
    notes: list = field(default_factory=list)


C_LADDER = [  # (label, block, interbyte_ms, block_delay_s, adaptive)
    ('C1 adaptive 64B', 64, 0.0, 0.05, True),
    ('C2 64B / 1.0 s', 64, 0.0, 1.0, False),
    ('C3 64B / 0.7 s', 64, 0.0, 0.7, False),
    ('C4 64B / 0.5 s', 64, 0.0, 0.5, False),
    ('C5 64B / 0.35 s', 64, 0.0, 0.35, False),
    ('C6 128B / 0.7 s', 128, 0.0, 0.7, False),
    ('C7 256B / 1.5 s', 256, 0.0, 1.5, False),
    ('C8 stream 5 ms/byte', 1024, 5.0, 0.0, False),
    ('C9 stream 2 ms/byte', 1024, 2.0, 0.0, False),
    ('C10 stream 1 ms/byte', 1024, 1.0, 0.0, False),
]


def build_plan(scenario, step=None, size=None, burst=48, walk=False):
    if scenario == 'H3-A':
        lengths = [31] * ((size or 4096) // 32)
        steps = [Step('send', 'load 4 KiB', lines_payload('A', lengths)), Step('check', 'after load')]
        if walk:
            steps.append(Step('walk', 'page walk'))
        return Plan('H3-A', f'{len(lengths)} lines of 31 chars + CR, conservative adaptive pacing',
                    True, Pacing(block=32), steps)
    if scenario == 'H3-B':
        lengths = exact_lengths(size or 16384, [12, 47, 79, 0, 133, 25, 200, 64, 5, 96])
        load = lines_payload('B', lengths)
        edits = ([UP] * 120 + [HOME] + list('<<B-EDIT-1>>') + [END] + [BS] * 5 + [DOWN] * 40 +
                 [END, ENTER] + list('B-EDIT-2') + [UP] * 3 + [DEL] * 4 + [HOME] + [RIGHT] * 10 +
                 ['#'] + [DOWN] * 2 + [BS])
        steps = [Step('send', 'load 16 KiB', load), Step('check', 'after load')]
        if walk:
            steps.append(Step('walk', 'page walk after load'))
        steps += [Step('send', 'edits', edits), Step('check', 'after edits')]
        return Plan('H3-B', f'{len(lengths)} mixed lines (0..200 chars), scroll and edits',
                    True, Pacing(block=32), steps,
                    ['Lines > 80 chars: only columns 0..79 are visible in screen checks.'])
    if scenario == 'H3-C':
        if step is None or not 1 <= step <= len(C_LADDER):
            raise SenderError(f'H3-C needs --step 1..{len(C_LADDER)}')
        label, block, ib, delay, adaptive = C_LADDER[step - 1]
        tokens = lines_payload(f'C{step:02d}', [63] * ((size or 1024) // 64))
        return Plan(f'H3-C{step}', f'RX pacing ladder step {label}', False,
                    Pacing(block=block, interbyte_ms=ib, block_delay_s=delay, adaptive=adaptive),
                    [Step('send', label, tokens), Step('check', 'after step')],
                    ['Cumulative: appends at the end of the existing document.',
                     'Run steps in order; each needs a MATCH result of the previous step.'])
    if scenario == 'H3-D':
        total = size or 32768
        lengths = [39] * (total // 40)
        n = len(lengths)
        text = [chr(ord('a') + i % 26) for i in range(burst)]
        steps = [Step('send', f'load {total} B', lines_payload('D', lengths)),
                 Step('check', 'after load'),
                 Step('send', 'navigate to line 0', [UP] * n + [HOME]),
                 Step('check', 'at line 0 (gap still at end)'),
                 Step('burst', f'insert X+{burst} at line 0 (gap move ~{total} B)', ['X'] + text),
                 Step('check', 'after far insert'),
                 Step('burst', f'control: insert Y+{burst} at same place (no gap move)', ['Y'] + text),
                 Step('check', 'after control insert'),
                 Step('send', 'navigate to middle', [DOWN] * (n // 2) + [HOME]),
                 Step('burst', f'insert M+{burst} in middle (gap move ~{total // 2} B)', ['M'] + text),
                 Step('check', 'after middle insert'),
                 Step('send', 'navigate to line 0 again', [UP] * (n // 2) + [END]),
                 Step('burst', f'Backspace x{burst} at line 0 end (gap move back)', [BS] * burst),
                 Step('check', 'after far deletes')]
        return Plan('H3-D', f'gap movement: {n} lines of 39 chars; bursts of {burst + 1} bytes '
                    'sent in ONE write right after a far cursor move', True, Pacing(block=63), steps,
                    ['Burst bytes arrive while the first key moves the gap.'])
    raise SenderError(f'unknown scenario {scenario}')


def plan_summary(plan):
    model = Model()
    out = {'scenario': plan.scenario, 'description': plan.description, 'fresh': plan.fresh,
           'pacing': asdict(plan.pacing), 'notes': plan.notes, 'steps': []}
    payload = bytearray()
    for s in plan.steps:
        if s.kind in ('send', 'burst'):
            data = encode(s.tokens)
            if decode(data) != s.tokens:
                raise SenderError(f'encoding round trip failed in {s.label}')
            model.apply_all(s.tokens)
            payload += data
            out['steps'].append({'kind': s.kind, 'label': s.label, 'bytes': len(data),
                                 'enter': s.tokens.count(ENTER), 'expected': model.summary()})
        elif s.kind == 'walk':
            # H3-SYNCFIX1: the run applies the walk keys to its model (Home,
            # then Up in pages of <= 22 until line 0); so must the plan. The
            # keys are generated at run time and are not part of payload.bin.
            model.apply(HOME)
            while model.cy:
                model.apply_all([UP] * min(22, model.cy))
            out['steps'].append({'kind': s.kind, 'label': s.label, 'expected': model.summary(),
                                 'note': 'walk keys are sent at run time, not part of payload.bin'})
        else:
            out['steps'].append({'kind': s.kind, 'label': s.label})
    out['payload_bytes'] = len(payload)
    out['payload_sha256'] = hashlib.sha256(payload).hexdigest()
    out['payload_crc32'] = f'0x{zlib.crc32(bytes(payload)) & 0xffffffff:08X}'
    out['expected_final'] = model.summary()
    out['estimate'] = estimate(plan, len(payload))
    return out, bytes(payload)


def estimate(plan, payload_bytes):
    """Rough timing estimate (assumption: ~0.45 s redraw per 64-byte batch)."""
    batches = -(-payload_bytes // 64)
    redraw = 0.45 * batches
    if plan.pacing.adaptive:
        seconds = redraw + (-(-payload_bytes // plan.pacing.block)) * (plan.pacing.block_delay_s + plan.pacing.quiet_s)
    else:
        seconds = payload_bytes / 3840 + payload_bytes * plan.pacing.interbyte_ms / 1000 + \
            (-(-payload_bytes // plan.pacing.block)) * plan.pacing.block_delay_s
    return {'assumed_redraw_s_per_batch': 0.45, 'batches': batches,
            'approx_duration_s': round(max(seconds, redraw), 1),
            'note': 'estimate only; not a hardware measurement'}


# --------------------------------------------------------------------------
# Transport

class SerialLink:
    """pyserial wrapper; pyserial is imported only here, i.e. only with --run."""
    def __init__(self, port, baud=38400):
        import serial  # noqa: deliberately lazy
        self.serial = serial.Serial(port=port, baudrate=baud, bytesize=serial.EIGHTBITS,
                                    parity=serial.PARITY_NONE, stopbits=serial.STOPBITS_ONE,
                                    timeout=0.02, write_timeout=5, xonxoff=False,
                                    rtscts=False, dsrdtr=False)

    def write(self, data):
        n = self.serial.write(data)
        self.serial.flush()  # returns when the OS reports the bytes transmitted
        return n

    def read(self):
        return self.serial.read(4096)

    def close(self):
        self.serial.close()


def precise_sleep(seconds):
    end = time.perf_counter() + seconds
    while True:
        left = end - time.perf_counter()
        if left <= 0:
            return
        time.sleep(left if left > 0.002 else 0)


class StateMismatch(SenderError):
    """A completed editor frame contradicts the expected state after a key."""


# H3-SYNCFIX1: maximum wait for the frame confirming a check point. Estimate
# (host timing, not measured on the target): the largest possible gap move
# (~128 KiB) takes ~1.65 s copying plus ~8190 RX services x ~0.36 ms ~= 2.95 s,
# then a full frame (~2.3 KB at 38400 Bd ~= 0.6 s): ~5.2 s. Full H3-D (32 KiB
# move) is estimated at ~1.2 s + frame. 15 s gives about 3x margin over the
# worst case; a real loss is still reported (after this wait) as MISMATCH.
CHECK_TIMEOUT_S = 15.0
# H3-SYNCFIX2 (B6): quiet period required after the last step before the final
# state is verified (about 3x the 0.3 s quiet window). A frame arriving later
# than this cannot be excluded; it is only caught by the re-check in main().
FINAL_WINDOW_S = 1.0


def token_groups(tokens, block, nav_single):
    """Token lists to send per write: navigation keys alone (if nav_single),
    other keys in blocks of at most `block` bytes, never splitting a key."""
    groups, current, size = [], [], 0
    for t in tokens:
        n = len(encode([t]))
        if nav_single and t in NAV_KEYS:
            if current:
                groups.append(current)
            groups.append([t])
            current, size = [], 0
            continue
        if current and size + n > block:
            groups.append(current)
            current, size = [], 0
        current.append(t)
        size += n
    if current:
        groups.append(current)
    return groups


def token_chunks(tokens, block):
    """Blocks of at most `block` bytes that never split a key's byte sequence
    (a pause inside ESC [ x would trip the editor's 0.1 s parser timeout)."""
    chunks, current = [], bytearray()
    for t in tokens:
        data = encode([t])
        if current and len(current) + len(data) > block:
            chunks.append(bytes(current))
            current = bytearray()
        current += data
    if current:
        chunks.append(bytes(current))
    return chunks


class Runner:
    def __init__(self, link, evidence, clock=time.perf_counter, sleep=precise_sleep):
        self.link, self.evidence = link, evidence
        self.clock, self.sleep = clock, sleep
        self.screen = Screen()
        self.t0 = clock()
        self.tx_log = []
        self.tx_total = 0
        self.rx_raw = bytearray()
        self.check_timeout_s = CHECK_TIMEOUT_S

    def _drain(self):
        data = self.link.read()
        if data:
            self.rx_raw += data
            self.screen.feed(data)
            t = round(self.clock() - self.t0, 4)
            for rec in reversed(self.screen.frame_log):
                if rec['t'] is not None:
                    break
                rec['t'] = t  # host time of the read, not the frame's origin time
        return data

    def content_state(self, model):
        """H3-SYNCFIX2 (B4): _state plus the document content, so an edit that
        keeps length, cursor and status is not mistaken for a no-op."""
        return self._state(model) + (tuple(model.lines),)

    def wait_quiet(self, quiet_s, max_wait_s):
        start = last = self.clock()
        while True:
            if self._drain():
                last = self.clock()
            now = self.clock()
            if now - last >= quiet_s:
                return now - start
            if now - start > max_wait_s:
                raise SenderError('editor output did not go quiet (max wait exceeded)')
            if self.screen.error_seen:
                raise SenderError(f'editor reported: {self.screen.error_seen}')

    def _state(self, model):
        return (model.cy, model.cx, model.rowoff, model.coloff, model.used,
                len(model.lines), model.full)

    def send(self, tokens, pacing, label, single_write=False, model=None):
        """Send tokens; if a model is given it is advanced exactly as sent."""
        if single_write:
            groups = [list(tokens)]
        else:
            groups = token_groups(tokens, pacing.block, pacing.nav_single and model is not None)
        for group in groups:
            if not single_write and pacing.nav_single and model is not None \
                    and len(group) == 1 and group[0] in NAV_KEYS:
                self._nav_key(group[0], pacing, label, model)
                continue
            chunk = encode(group)
            entry = {'label': label, 'kind': 'burst' if single_write else 'data',
                     'offset': self.tx_total, 'len': len(chunk),
                     'frames_before': self.screen.frames}
            entry['t_start'] = round(self.clock() - self.t0, 4)
            if pacing.interbyte_ms and not single_write:
                for b in chunk:
                    self._write(bytes([b]))
                    self._drain()
                    self.sleep(pacing.interbyte_ms / 1000)
            else:
                self._write(chunk)
            entry['t_flushed'] = round(self.clock() - self.t0, 4)
            if model is not None:
                model.apply_all(group)
            self.tx_total += len(chunk)
            self.tx_log.append(entry)
            self._drain()
            if self.screen.error_seen:
                raise SenderError(f'editor reported: {self.screen.error_seen}')
            entry['wait_start'] = round(self.clock() - self.t0, 4)
            if pacing.adaptive and not single_write:
                entry['wait_reason'] = 'quiet (no completion proof)'
                try:
                    self.wait_quiet(pacing.quiet_s, pacing.max_wait_s)
                except SenderError:
                    entry.update(timeout=True, wait_end=round(self.clock() - self.t0, 4),
                                 frames_after=self.screen.frames)
                    raise
            else:
                entry['wait_reason'] = 'none (burst)' if single_write else 'fixed delay only'
            if pacing.block_delay_s:
                self.sleep(pacing.block_delay_s)
            entry.update(timeout=False, wait_end=round(self.clock() - self.t0, 4),
                         frames_after=self.screen.frames)

    def _nav_key(self, token, pacing, label, model):
        """One escape key; wait for the completed frame with the expected status."""
        before = self._state(model)
        model.apply(token)
        expected = model.status()
        redraw = self._state(model) != before
        chunk = encode([token])
        entry = {'label': label, 'kind': 'nav', 'token': token, 'offset': self.tx_total,
                 'len': len(chunk), 'frames_before': self.screen.frames,
                 'expected_status': expected, 'redraw_expected': redraw}
        entry['t_start'] = round(self.clock() - self.t0, 4)
        self._write(chunk)
        entry['t_flushed'] = round(self.clock() - self.t0, 4)
        self.tx_total += len(chunk)
        self.tx_log.append(entry)
        start = self.clock()
        entry['wait_start'] = round(start - self.t0, 4)

        def finish(reason, timeout=False):
            entry.update(wait_reason=reason, timeout=timeout,
                         wait_end=round(self.clock() - self.t0, 4),
                         frames_after=self.screen.frames,
                         observed_status=self.screen.status())

        if not redraw:
            # The editor draws nothing for a no-op key: completion cannot be
            # confirmed, only a conservative quiet period is possible.
            try:
                self.wait_quiet(max(pacing.noop_quiet_s, pacing.quiet_s), pacing.max_wait_s)
            except SenderError:
                finish('no-op key: quiet wait failed', True)
                raise
            finish('no-op key: no redraw expected; quiet only (unconfirmed)')
            return
        while True:
            self._drain()
            if self.screen.error_seen:
                finish('editor error text', True)
                raise SenderError(f'editor reported: {self.screen.error_seen}')
            if (self.screen.frames > entry['frames_before'] and not self.screen.in_frame
                    and self.screen.status() == expected):
                break
            if self.clock() - start > pacing.frame_timeout_s:
                if self.screen.frames > entry['frames_before']:
                    finish('frame(s) completed but status differs', True)
                    raise StateMismatch(f'after {token} at TX offset {entry["offset"]}: expected '
                                        f'"{expected}", observed "{self.screen.status()}"')
                finish('no completed frame before timeout', True)
                raise SenderError(f'timeout: no completed frame {pacing.frame_timeout_s} s after '
                                  f'{token} at TX offset {entry["offset"]}')
        try:
            self.wait_quiet(pacing.quiet_s, pacing.max_wait_s)
        except SenderError:
            finish('frame confirmed; trailing quiet wait failed', True)
            raise
        finish('completed frame with expected status + quiet')

    def _write(self, data):
        try:
            n = self.link.write(data)
        except Exception as exc:  # pyserial raises SerialException/SerialTimeoutException
            raise SenderError(f'TX failure: {type(exc).__name__}: {exc}') from exc
        if n != len(data):
            raise SenderError(f'TX short write: {n} of {len(data)} bytes')

    def state_matches(self, model, check_screen):
        """Completed frame on screen equals the model: status, and with
        check_screen also the 23 text rows, the warning row and the cursor."""
        if self.screen.in_frame or self.screen.status() != model.status():
            return False
        if not check_screen:
            return True
        lines = self.screen.lines()
        return (lines[:TEXT_ROWS] == model.screen_rows() and lines[24].rstrip() == WARNING and
                (self.screen.row, self.screen.col) == (model.cy - model.rowoff, model.cx - model.coloff))

    def wait_state(self, model, frames_mark, check_screen, quiet_s, timeout_s):
        """H3-SYNCFIX1: wait for a COMPLETED frame newer than frames_mark that
        shows the expected state, followed by quiet output that leaves it
        unchanged. Quiet output alone is never accepted (long gap moves keep
        the editor silent for longer than quiet_s). A frame counted before
        frames_mark, or a newer frame with another state, never confirms.
        Returns a record of the frames seen; raises StateMismatch if newer
        frames arrived but none confirmed the state before timeout_s, or
        SenderError if no newer complete frame arrived at all."""
        start = last_rx = self.clock()
        first = len(self.screen.frame_log)
        seen = self.screen.frame_log  # records appended from index `first` on
        while True:
            if self._drain():
                last_rx = self.clock()
            if self.screen.error_seen:
                raise SenderError(f'editor reported: {self.screen.error_seen}')
            now = self.clock()
            if (self.screen.frames > frames_mark and now - last_rx >= quiet_s and
                    self.state_matches(model, check_screen)):
                return {'sync': 'completed frame with expected state + quiet',
                        'wait_s': round(now - start, 4), 'frames_during_wait': seen[first:]}
            if now - start > timeout_s:
                info = {'wait_s': round(now - start, 4), 'frames_during_wait': seen[first:]}
                if self.screen.frames > frames_mark:
                    exc = StateMismatch(f'no frame confirmed the expected state "{model.status()}" '
                                        f'within {timeout_s} s; last observed "{self.screen.status()}"')
                    exc.info = info
                    raise exc
                exc = SenderError(f'timeout: no new complete frame within {timeout_s} s '
                                  f'(expected "{model.status()}")')
                exc.info = info
                raise exc

    def final_verify(self, model, check_screen, window_s, max_wait_s):
        """H3-SYNCFIX2 (B6): after the last step, wait until the output has been
        quiet for window_s (bounded by max_wait_s), then verify the completed
        frame on screen. A frame arriving later than this window cannot be
        excluded; main() re-checks once more before writing the evidence."""
        first = len(self.screen.frame_log)
        start = last_rx = self.clock()
        while True:
            if self._drain():
                last_rx = self.clock()
            if self.screen.error_seen:
                raise SenderError(f'editor reported: {self.screen.error_seen}')
            now = self.clock()
            if now - last_rx >= window_s:
                break
            if now - start > max_wait_s:
                return {'verified': False, 'reason': 'output did not go quiet within the final window bound',
                        'frames_during_window': self.screen.frame_log[first:]}
        info = {'window_s': window_s, 'wait_s': round(self.clock() - start, 4),
                'frames_during_window': self.screen.frame_log[first:],
                'observed_status': self.screen.status()}
        if self.screen.in_frame or self.screen.status() is None:
            info.update(verified=False, reason='no complete frame on screen at the end')
        elif not self.state_matches(model, check_screen):
            info.update(verified=False, reason='state differs from the expected final state',
                        changed=True)
        else:
            info.update(verified=True)
        return info


def compare(model, screen, check_screen):
    observed = screen.status()
    result = {'expected_status': model.status(), 'observed_status': observed,
              'status_match': observed == model.status(), 'frames_seen': screen.frames}
    m = STATUS_RE.search(observed or '')
    if m:
        result['observed'] = {'row': int(m.group(1)), 'lines': int(m.group(2)),
                              'col': int(m.group(3)), 'line_len': int(m.group(4)),
                              'used': int(m.group(5))}
        result['used_delta'] = int(m.group(5)) - model.used
        result['lines_delta'] = int(m.group(2)) - len(model.lines)
    if check_screen:
        rows = screen.lines()[:TEXT_ROWS]
        mismatched = [i for i, (a, b) in enumerate(zip(rows, model.screen_rows())) if a != b]
        result['screen_rows_mismatched'] = mismatched
        result['screen_match'] = not mismatched
        result['warning_match'] = screen.lines()[24].rstrip() == WARNING
    return result


def run_plan(plan, runner):
    results = {'scenario': plan.scenario, 'checks': [], 'verdict': None}
    runner.partial_results = results  # H3-SYNCFIX2 (B3): kept by main() on ABORTED
    pacing = plan.pacing
    probe_pacing = Pacing(block=8, adaptive=True, block_delay_s=0.0,
                          quiet_s=pacing.quiet_s, max_wait_s=pacing.max_wait_s)
    runner.wait_quiet(0.5, pacing.max_wait_s)  # discard anything pending
    runner.send(PROBE, probe_pacing, 'probe')  # no model yet: start state unknown
    start = runner.screen.status()
    results['start_status'] = start
    m = STATUS_RE.search(start or '')
    if not m:
        raise SenderError('no editor status line after probe (is KM23.BIN running? COM released?)')
    row, lines, col, length, used = (int(m.group(i)) for i in range(1, 6))
    status_only = False
    if plan.fresh and (used != 0 or lines != 1):
        raise SenderError(f'{plan.scenario} needs a fresh empty document (observed {start})')
    if not plan.fresh:
        if row != lines or col != length:
            raise SenderError('cumulative step needs the cursor at the end of the document')
        status_only = True
    model = Model()
    if status_only:
        # Synthetic prefix with the observed shape; appends at the end only,
        # so only the status numbers are checked (content before is unknown).
        model.lines = [''] * (lines - 1) + ['?' * length]
        model.used = used
        model.cy, model.cx = lines - 1, length
        model.rowoff = max(0, model.cy - TEXT_ROWS + 1)
        model.coloff = max(0, model.cx - COLS + 1)
    results['mode'] = 'status-only' if status_only else 'status+screen'
    results['nav_mode'] = 'single key, frame-synchronised' if pacing.nav_single \
        else 'BATCHED navigation (diagnostic)'
    runner.final_model, runner.final_check_screen = model, not status_only
    try:
        _run_steps(plan, runner, model, status_only, results)
    except StateMismatch as exc:
        results['stopped_at'] = str(exc)
        results['verdict'] = 'MISMATCH'
        results['expected_final'] = {'status': model.status()}
        return results
    results['expected_final'] = model.summary() if not status_only else {'status': model.status()}
    # H3-SYNCFIX2 (B6): verdict only after a final bounded quiet window and a
    # check of the state actually on screen.
    final = runner.final_verify(model, not status_only, FINAL_WINDOW_S, pacing.max_wait_s)
    results['final_verification'] = final
    ok = all(c['status_match'] and c.get('screen_match', True) for c in results['checks'])
    ok = ok and not results.get('walk', {}).get('mismatched_pages')
    if not final['verified']:
        if final.get('changed'):
            results['stopped_at'] = 'state changed after the last check: ' + final['reason']
            results['verdict'] = 'MISMATCH'
        else:
            raise SenderError('final state could not be verified: ' + final['reason'])
        return results
    results['verdict'] = 'MATCH' if ok else 'MISMATCH'
    return results


def _run_steps(plan, runner, model, status_only, results):
    pacing = plan.pacing
    # H3-SYNCFIX1: frame count and model state at the first send/burst since
    # the previous check; a check must be confirmed by a newer frame.
    pending = None
    for s in plan.steps:
        if s.kind in ('send', 'burst'):
            if pending is None:
                pending = (runner.screen.frames, runner.content_state(model))
            runner.send(s.tokens, pacing if s.kind == 'send' else Pacing(adaptive=False, block_delay_s=0.0),
                        s.label, single_write=s.kind == 'burst', model=model)
        elif s.kind == 'check':
            if pending is None or pending[1] == runner.content_state(model):
                # No redraw expected since the last confirmed state: quiet, then
                # the screen must still show that state (H3-SYNCFIX2, B2).
                first = len(runner.screen.frame_log)
                runner.wait_quiet(max(pacing.noop_quiet_s, pacing.quiet_s), pacing.max_wait_s)
                sync = {'sync': 'no redraw expected; quiet only (unconfirmed)',
                        'frames_during_wait': runner.screen.frame_log[first:]}
                if not runner.state_matches(model, not status_only):
                    r = compare(model, runner.screen, not status_only)
                    r.update(label=s.label, tx_bytes_so_far=runner.tx_total, **sync)
                    r['sync'] = 'FAILED: no-op check, screen does not show the expected state'
                    results['checks'].append(r)
                    raise StateMismatch(f'{s.label}: expected unchanged state "{model.status()}", '
                                        f'observed "{runner.screen.status()}"')
            else:
                try:
                    sync = runner.wait_state(model, pending[0], not status_only, pacing.quiet_s,
                                             runner.check_timeout_s)
                except StateMismatch as exc:
                    r = compare(model, runner.screen, not status_only)
                    r.update(label=s.label, tx_bytes_so_far=runner.tx_total,
                             sync='FAILED: newer frame(s), expected state not confirmed')
                    r.update(getattr(exc, 'info', {}))
                    results['checks'].append(r)
                    raise
                except SenderError as exc:  # H3-SYNCFIX2 (B3): record the failed check
                    r = compare(model, runner.screen, not status_only)
                    r.update(label=s.label, tx_bytes_so_far=runner.tx_total,
                             sync=f'FAILED: {exc}')
                    r.update(getattr(exc, 'info', {}))
                    results['checks'].append(r)
                    raise
            pending = None
            r = compare(model, runner.screen, not status_only)
            r['label'] = s.label
            r['tx_bytes_so_far'] = runner.tx_total
            r['cursor_match'] = (runner.screen.row, runner.screen.col) == \
                (model.cy - model.rowoff, model.cx - model.coloff)
            r.update(sync)
            results['checks'].append(r)
        elif s.kind == 'walk':
            pending = None
            if status_only:
                continue
            walk = []
            runner.send([HOME], pacing, 'walk HOME', model=model)
            while True:
                runner.wait_quiet(pacing.quiet_s, pacing.max_wait_s)
                r = compare(model, runner.screen, True)
                walk.append({'cursor_row': model.cy, 'rowoff': model.rowoff,
                             'match': r['status_match'] and r['screen_match']})
                if not walk[-1]['match']:  # H3-SYNCFIX2 (B2): stop at a failed page
                    results['walk'] = {'pages': len(walk), 'mismatched_pages': [walk[-1]]}
                    raise StateMismatch(f'walk page at cursor row {model.cy}: screen differs')
                if model.cy == 0:
                    break
                up = [UP] * min(22, model.cy)
                runner.send(up, pacing, 'walk UP', model=model)
            results['walk'] = {'pages': len(walk), 'mismatched_pages': [w for w in walk if not w['match']]}


# --------------------------------------------------------------------------
# CLI

def write_json(path, data):
    path.write_text(json.dumps(data, indent=2, sort_keys=True) + '\n', encoding='ascii')


def previous_step_ok(evidence_root, step):
    for p in sorted(evidence_root.glob(f'*_H3-C{step}_run/result.json')):
        try:
            if json.loads(p.read_text()).get('verdict') == 'MATCH':
                return True
        except (OSError, ValueError):
            pass
    return False


def main(argv=None, link_factory=SerialLink):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--scenario', required=True, choices=['H3-A', 'H3-B', 'H3-C', 'H3-D'])
    ap.add_argument('--step', type=int, help='H3-C ladder step (1..%d)' % len(C_LADDER))
    ap.add_argument('--size', type=int, help='payload size in bytes (scenario default otherwise)')
    ap.add_argument('--burst', type=int, default=48, help='H3-D burst length after the first key')
    ap.add_argument('--walk', action='store_true', help='H3-A/B: page walk comparing every page')
    ap.add_argument('--block', type=int, help='override bytes per block')
    ap.add_argument('--interbyte-ms', type=float, help='override delay between bytes')
    ap.add_argument('--block-delay', type=float, help='override delay after each block (s)')
    ap.add_argument('--no-adaptive', action='store_true', help='do not wait for quiet output per block')
    ap.add_argument('--nav-batched', action='store_true',
                    help='DIAGNOSTIC ONLY: send navigation keys in data-sized blocks (pre-fix behaviour)')
    ap.add_argument('--frame-timeout', type=float, help='max seconds to wait for a confirming frame')
    ap.add_argument('--check-timeout', type=float, default=CHECK_TIMEOUT_S,
                    help='max seconds to wait for the frame confirming a check point (H3-SYNCFIX1)')
    ap.add_argument('--port', default='COM6')
    ap.add_argument('--evidence', default='m23_h3_evidence')
    ap.add_argument('--run', action='store_true', help='REALLY open the port and send')
    ap.add_argument('--force-step', action='store_true', help='skip the H3-C gating check')
    args = ap.parse_args(argv)

    plan = build_plan(args.scenario, args.step, args.size, args.burst, args.walk)
    if args.block is not None:
        plan.pacing.block = args.block
    if args.interbyte_ms is not None:
        plan.pacing.interbyte_ms = args.interbyte_ms
    if args.block_delay is not None:
        plan.pacing.block_delay_s = args.block_delay
    if args.no_adaptive:
        plan.pacing.adaptive = False
    if args.nav_batched:
        plan.pacing.nav_single = False
        plan.notes.append('DIAGNOSTIC: navigation keys batched (pre-fix behaviour).')
    if args.frame_timeout is not None:
        plan.pacing.frame_timeout_s = args.frame_timeout
    if plan.pacing.block < 1:
        raise SenderError('block must be >= 1')
    summary, payload = plan_summary(plan)
    if summary['expected_final']['used'] > CAPACITY:
        raise SenderError('plan exceeds the editor capacity')

    root = Path(args.evidence)
    if args.run and plan.scenario.startswith('H3-C') and args.step > 1 and not args.force_step \
            and not previous_step_ok(root, args.step - 1):
        # Checked before any evidence directory is created or port opened.
        raise SenderError(f'H3-C step {args.step - 1} has no MATCH result in {root}')
    stamp = time.strftime('%Y%m%dT%H%M%S')
    mode = 'run' if args.run else 'dryrun'
    out = root / f'{stamp}_{plan.scenario}_{mode}'
    out.mkdir(parents=True, exist_ok=False)
    write_json(out / 'plan.json', summary)
    (out / 'payload.bin').write_bytes(payload)
    print(json.dumps({k: summary[k] for k in ('scenario', 'payload_bytes', 'payload_sha256',
                                               'payload_crc32', 'estimate')}, indent=2))
    print('expected final' + (' (incl. --walk)' if any(st.kind == 'walk' for st in plan.steps) else '')
          + ':', summary['expected_final']['status'])
    if not args.run:
        print(f'DRY RUN: no port opened. Evidence: {out}')
        return 0

    link = link_factory(args.port)
    runner = Runner(link, out)
    runner.check_timeout_s = args.check_timeout
    result = {'verdict': 'ABORTED'}
    try:
        result = run_plan(plan, runner)
    except SenderError as exc:
        # H3-SYNCFIX2 (B3): keep every partial result gathered so far.
        result = dict(getattr(runner, 'partial_results', None) or {'scenario': plan.scenario})
        result.update(verdict='ABORTED', reason=str(exc))
    finally:
        try:
            runner.wait_quiet(0.3, 3.0)
        except SenderError:
            pass
        link.close()
        # H3-SYNCFIX2 (B6): the saved screen must still show the verified state.
        model = getattr(runner, 'final_model', None)
        if result.get('verdict') == 'MATCH' and (
                model is None or not runner.state_matches(model, runner.final_check_screen)):
            result['verdict'] = 'MISMATCH'
            result['stopped_at'] = 'state changed after the final verification (before evidence was written)'
        result['frames_total'] = runner.screen.frames
        result['last_frame'] = runner.screen.frame_log[-1] if runner.screen.frame_log else None
        result['tx_bytes'] = runner.tx_total
        result['nav_mode'] = 'single' if plan.pacing.nav_single else 'batched (diagnostic)'
        timeouts = [e for e in runner.tx_log if e.get('timeout')]
        result['wait_timeouts'] = timeouts
        result['unconfirmed_noop_keys'] = sum(1 for e in runner.tx_log
                                              if e.get('kind') == 'nav' and not e.get('redraw_expected'))
        result['last_tx'] = runner.tx_log[-1] if runner.tx_log else None
        result['rx_bytes'] = len(runner.rx_raw)
        result['editor_error_text'] = runner.screen.error_seen
        result['ansi_anomalies'] = runner.screen.anomalies
        result['final_screen'] = runner.screen.lines()
        result['tx_note'] = 'TX = bytes flushed by the host OS; not proof of editor reception'
        result['check_sync'] = {'version': 'H3-SYNCFIX2', 'check_timeout_s': runner.check_timeout_s,
                                'final_window_s': FINAL_WINDOW_S,
                                'rule': 'completed frame newer than the operation, expected state, then quiet; '
                                        'final quiet window and re-check before the verdict',
                                'limit': 'a frame arriving after the final window cannot be excluded',
                                'frame_time_note': "frames.json 't' = host read time, not origin time"}
        write_json(out / 'result.json', result)
        write_json(out / 'tx_log.json', runner.tx_log)
        (out / 'rx_raw.bin').write_bytes(bytes(runner.rx_raw))
        write_json(out / 'frames.json', runner.screen.frame_log)
        (out / 'final_screen.txt').write_text('\n'.join(runner.screen.lines()) + '\n', encoding='ascii')
    print(f"VERDICT {result['verdict']}  evidence: {out}")
    if result.get('reason'):
        print('reason:', result['reason'])
    return 0 if result['verdict'] == 'MATCH' else 2


if __name__ == '__main__':
    try:
        sys.exit(main())
    except SenderError as exc:
        print('ERROR:', exc, file=sys.stderr)
        sys.exit(1)
