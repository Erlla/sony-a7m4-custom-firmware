#!/usr/bin/env python3
"""
pc_ltc_generator.py — Zero-External-Dependency Windows SMPTE 12M LTC Timecode
Sound-Card Generator & WAV Exporter for Sony ILCE-7M4 3.5mm Mic-In Jam-Sync.

Features:
  - Pure Python 3 standard library only (zero pip installs required!).
  - Direct Windows Audio playback via ctypes + winmm.dll waveOut 4-buffer streaming ring.
  - Offline 48 kHz 16-bit stereo WAV export (--wav <out.wav>).
  - Exact SMPTE 12M bi-phase mark encoding with polarity correction bit (bit 27 / bit 59),
    continuous fractional phase accumulator (zero long-term drift at 23.976 / 29.97 fps),
    and SMPTE 12M rise-time slew shaping (--slew-us 30, default safe for A7M4 Mic-In).
  - Safe default Mic-In output level: -24 dBFS (configurable -48..0 dBFS).
  - Exposes pure importable functions `encode_ltc_frame_bits()` & `render_ltc_pcm_i16()`
    for direct use by offline C/Unicorn verification suites.

Usage examples (Windows):
  python pc_ltc_generator.py --list-devices
  python pc_ltc_generator.py --fps 29.97df --wallclock --dbfs -24
  python pc_ltc_generator.py --fps 25 --start 01:23:45:00 --channels left --device 0
  python pc_ltc_generator.py --fps 23.976 --start 10:00:00:00 --duration 10 --wav ltc_23976.wav
"""
from __future__ import annotations

import argparse
import ctypes
import datetime
import math
import struct
import sys
import time
import wave
from dataclasses import dataclass
from typing import Iterable, List, Optional, Sequence, Tuple

# ============================================================================
# 1. Pure SMPTE 12M Timecode & Waveform Engine (Importable by Test Suites)
# ============================================================================

@dataclass(frozen=True)
class FpsConfig:
    name: str
    fps_base: int      # 24, 25, or 30
    rate_num: int      # exact rational numerator (e.g. 30000)
    rate_den: int      # exact rational denominator (e.g. 1001)
    df: bool           # True for 29.97 Drop-Frame
    label: str         # HUD label

    @property
    def exact_fps(self) -> float:
        return self.rate_num / self.rate_den


FPS_CONFIGS: dict[str, FpsConfig] = {
    '23.976': FpsConfig('23.976', 24, 24000, 1001, False, '23.976 NDF'),
    '24':     FpsConfig('24',     24, 24,    1,    False, '24.000 NDF'),
    '25':     FpsConfig('25',     25, 25,    1,    False, '25.000 NDF'),
    '29.97':  FpsConfig('29.97',  30, 30000, 1001, False, '29.97 NDF'),
    '29.97df':FpsConfig('29.97df',30, 30000, 1001, True,  '29.97 DF'),
    '30':     FpsConfig('30',     30, 30,    1,    False, '30.000 NDF'),
}

LTC_SYNC_WORD_16 = 0xBFFC  # LSB-first bits 64..79: 0,0,1*12,0,1


def parse_tc_str(tc_str: str, cfg: FpsConfig) -> Tuple[int, int, int, int]:
    """Parse HH:MM:SS:FF or HH:MM:SS;FF into validated (hh, mm, ss, ff)."""
    norm = tc_str.strip().replace(';', ':')
    parts = norm.split(':')
    if len(parts) != 4:
        raise ValueError(f'Invalid timecode "{tc_str}" (expected HH:MM:SS:FF)')
    hh, mm, ss, ff = (int(p, 10) for p in parts)
    if not (0 <= hh < 24 and 0 <= mm < 60 and 0 <= ss < 60 and 0 <= ff < cfg.fps_base):
        raise ValueError(f'Timecode out of range for {cfg.label}: {tc_str}')
    if cfg.df and ss == 0 and ff < 2 and (mm % 10) != 0:
        ff = 2  # Snap dropped frame 00/01 to valid 02
    return hh, mm, ss, ff


def format_tc(hh: int, mm: int, ss: int, ff: int, df: bool) -> str:
    sep = ';' if df else ':'
    return f'{hh:02d}:{mm:02d}:{ss:02d}{sep}{ff:02d}'


def step_tc(hh: int, mm: int, ss: int, ff: int, fps_base: int, df: bool) -> Tuple[int, int, int, int]:
    """Advance (hh, mm, ss, ff) by 1 SMPTE 12M frame (exact 29.97 DF minute skip)."""
    ff += 1
    if ff >= fps_base:
        ff = 0
        ss += 1
        if ss >= 60:
            ss = 0
            mm += 1
            if mm >= 60:
                mm = 0
                hh = (hh + 1) % 24
            if df and fps_base == 30 and (mm % 10) != 0:
                ff = 2
    return hh, mm, ss, ff


def encode_ltc_frame_bits(
    hh: int,
    mm: int,
    ss: int,
    ff: int,
    df: bool = False,
    fps_base: int = 30,
    user_bits: Sequence[int] = (0, 0, 0, 0, 0, 0, 0, 0),
    color_frame: bool = False,
    bgf0: bool = False,
    bgf1: bool = False,
    bgf2: bool = False,
) -> List[int]:
    """Encode a single SMPTE 12M LTC frame into 80 LSB-first bits (0 or 1).

    Bit layout (SMPTE 12M-1):
      0..3:   Frame units (BCD 0..9)
      4..7:   User bits group 1
      8..9:   Frame tens (BCD 0..2)
      10:     Drop-Frame flag
      11:     Color-Frame flag
      12..15: User bits group 2
      16..19: Seconds units (BCD 0..9)
      20..23: User bits group 3
      24..26: Seconds tens (BCD 0..5)
      27:     Polarity correction bit (24/30 fps) / BGF0 (25 fps)
      28..31: User bits group 4
      32..35: Minutes units (BCD 0..9)
      36..39: User bits group 5
      40..42: Minutes tens (BCD 0..5)
      43:     BGF0 (24/30 fps) / BGF2 (25 fps)
      44..47: User bits group 6
      48..51: Hours units (BCD 0..9)
      52..55: User bits group 7
      56..57: Hours tens (BCD 0..2)
      58:     BGF1
      59:     BGF2 (24/30 fps) / Polarity correction bit (25 fps)
      60..63: User bits group 8
      64..79: Sync word 0xBFFC LSB-first (0,0,1*12,0,1)
    """
    if not (0 <= hh < 24 and 0 <= mm < 60 and 0 <= ss < 60 and 0 <= ff < 30):
        raise ValueError(f'Invalid TC fields: {hh:02d}:{mm:02d}:{ss:02d}:{ff:02d}')
    if len(user_bits) != 8:
        raise ValueError('user_bits must contain 8 4-bit nibbles')

    bits = [0] * 80

    def put_nibble(offset: int, val: int, width: int = 4) -> None:
        for i in range(width):
            bits[offset + i] = (val >> i) & 1

    put_nibble(0,  ff % 10, 4)
    put_nibble(4,  user_bits[0] & 0xF, 4)
    put_nibble(8,  ff // 10, 2)
    bits[10] = 1 if df else 0
    bits[11] = 1 if color_frame else 0
    put_nibble(12, user_bits[1] & 0xF, 4)

    put_nibble(16, ss % 10, 4)
    put_nibble(20, user_bits[2] & 0xF, 4)
    put_nibble(24, ss // 10, 3)
    put_nibble(28, user_bits[3] & 0xF, 4)

    put_nibble(32, mm % 10, 4)
    put_nibble(36, user_bits[4] & 0xF, 4)
    put_nibble(40, mm // 10, 3)
    put_nibble(44, user_bits[5] & 0xF, 4)

    put_nibble(48, hh % 10, 4)
    put_nibble(52, user_bits[6] & 0xF, 4)
    put_nibble(56, hh // 10, 2)
    bits[58] = 1 if bgf1 else 0
    put_nibble(60, user_bits[7] & 0xF, 4)

    if fps_base == 25:
        bits[27] = 1 if bgf0 else 0
        bits[43] = 1 if bgf2 else 0
        pol_idx = 59
    else:
        bits[43] = 1 if bgf0 else 0
        bits[59] = 1 if bgf2 else 0
        pol_idx = 27

    for i in range(16):
        bits[64 + i] = (LTC_SYNC_WORD_16 >> i) & 1

    # Bi-phase mark polarity correction: total count of 1-bits (equivalently 0-bits)
    # in an 80-bit frame must be EVEN so total transitions in the frame are EVEN.
    bits[pol_idx] = 0
    if (sum(bits) & 1) != 0:
        bits[pol_idx] = 1

    return bits


@dataclass
class LtcSynthState:
    """Continuous phase/polarity state across streaming render calls (zero drift)."""
    polarity: int = 1             # +1 or -1 current BMC output level
    cur_level: float = 1.0        # Slew-limited analog level in [-1.0, +1.0]
    frac_samples: float = 0.0     # Sub-sample fractional remainder for exact 1001/1000 rate


def render_ltc_pcm_i16(
    frames_tc: Iterable[Tuple[int, int, int, int]],
    fps: str = '29.97df',
    sample_rate: int = 48000,
    dbfs: float = -24.0,
    channels: str = 'lr',
    slew_us: float = 30.0,
    invert: bool = False,
    state: Optional[LtcSynthState] = None,
) -> bytes:
    """Render a sequence of (hh, mm, ss, ff) tuples to 16-bit LE stereo PCM bytes.

    Args:
        frames_tc:   Iterable of (hh, mm, ss, ff) tuples to encode sequentially.
        fps:         One of '23.976', '24', '25', '29.97', '29.97df', '30'.
        sample_rate: Output sample rate in Hz (default 48000).
        dbfs:        Peak amplitude in dBFS (0.0 -> +/-32767, -24.0 -> +/-2067).
        channels:    'lr' (both), 'left' (L only, R silent), or 'right' (R only, L silent).
        slew_us:     10-90% rise/fall slew time in microseconds (0 = ideal square wave).
        invert:      If True, invert output waveform polarity (BMC is polarity-invariant).
        state:       Optional LtcSynthState persisted across consecutive streaming buffers.

    Returns:
        Interleaved 16-bit signed little-endian stereo PCM bytes (4 bytes / stereo frame).
    """
    if fps not in FPS_CONFIGS:
        raise ValueError(f'Unsupported fps "{fps}". Choose from: {", ".join(FPS_CONFIGS)}')
    if channels not in ('lr', 'left', 'right'):
        raise ValueError(f'Unsupported channels "{channels}". Choose lr|left|right')
    cfg = FPS_CONFIGS[fps]

    st = state if state is not None else LtcSynthState()

    amp = min(32767.0, 32767.0 * (10.0 ** (dbfs / 20.0)))
    # Exact samples per half-bit cell: sample_rate / (exact_fps * 160)
    half_bit_exact = (sample_rate * cfg.rate_den) / (cfg.rate_num * 160.0)

    # Slew step per sample for smooth SMPTE 12M transition (-1.0 <-> +1.0 = span 2.0)
    if slew_us > 0.0:
        slew_samples = max(1.0, (slew_us * 1e-6) * sample_rate)
        max_step = 2.0 / slew_samples
    else:
        max_step = 4.0  # Instantaneous step

    pol_sign = -1.0 if invert else 1.0
    out_l = channels in ('lr', 'left')
    out_r = channels in ('lr', 'right')

    pcm_samples: List[int] = []
    append = pcm_samples.append

    for (hh, mm, ss, ff) in frames_tc:
        bits = encode_ltc_frame_bits(hh, mm, ss, ff, df=cfg.df, fps_base=cfg.fps_base)
        for bit in bits:
            # First half-cell ALWAYS begins with a clock transition
            st.polarity = -st.polarity
            for half_idx in (0, 1):
                if half_idx == 1 and bit == 1:
                    # '1' bit has a mid-cell transition
                    st.polarity = -st.polarity

                target = float(st.polarity)
                st.frac_samples += half_bit_exact
                n_samp = int(st.frac_samples)
                st.frac_samples -= n_samp

                for _ in range(n_samp):
                    diff = target - st.cur_level
                    if diff > max_step:
                        st.cur_level += max_step
                    elif diff < -max_step:
                        st.cur_level -= max_step
                    else:
                        st.cur_level = target

                    val = int(round(st.cur_level * pol_sign * amp))
                    if val > 32767:
                        val = 32767
                    elif val < -32768:
                        val = -32768
                    append(val if out_l else 0)
                    append(val if out_r else 0)

    return struct.pack(f'<{len(pcm_samples)}h', *pcm_samples)


# ============================================================================
# 2. Windows winmm.dll waveOut 4-Buffer Streaming Engine (ctypes, 0 deps)
# ============================================================================

WAVE_MAPPER = 0xFFFFFFFF
WAVE_FORMAT_PCM = 1
CALLBACK_NULL = 0x00000000
WHDR_DONE = 0x00000001
MMSYSERR_NOERROR = 0


class WAVEFORMATEX(ctypes.Structure):
    _fields_ = [
        ('wFormatTag', ctypes.c_uint16),
        ('nChannels', ctypes.c_uint16),
        ('nSamplesPerSec', ctypes.c_uint32),
        ('nAvgBytesPerSec', ctypes.c_uint32),
        ('nBlockAlign', ctypes.c_uint16),
        ('wBitsPerSample', ctypes.c_uint16),
        ('cbSize', ctypes.c_uint16),
    ]


class WAVEHDR(ctypes.Structure):
    _fields_ = [
        ('lpData', ctypes.c_char_p),
        ('dwBufferLength', ctypes.c_uint32),
        ('dwBytesRecorded', ctypes.c_uint32),
        ('dwUser', ctypes.c_size_t),
        ('dwFlags', ctypes.c_uint32),
        ('dwLoops', ctypes.c_uint32),
        ('lpNext', ctypes.c_void_p),
        ('reserved', ctypes.c_size_t),
    ]


class WAVEOUTCAPSW(ctypes.Structure):
    _fields_ = [
        ('wMid', ctypes.c_uint16),
        ('wPid', ctypes.c_uint16),
        ('vDriverVersion', ctypes.c_uint32),
        ('szPname', ctypes.c_wchar * 32),
        ('dwFormats', ctypes.c_uint32),
        ('wChannels', ctypes.c_uint16),
        ('wReserved1', ctypes.c_uint16),
        ('dwSupport', ctypes.c_uint32),
    ]


def _load_winmm():
    if sys.platform != 'win32':
        raise RuntimeError('Live waveOut sound-card playback requires Windows (use --wav on non-Windows).')
    winmm = ctypes.WinDLL('winmm')
    winmm.waveOutGetNumDevs.argtypes = []
    winmm.waveOutGetNumDevs.restype = ctypes.c_uint32

    winmm.waveOutGetDevCapsW.argtypes = [ctypes.c_size_t, ctypes.POINTER(WAVEOUTCAPSW), ctypes.c_uint32]
    winmm.waveOutGetDevCapsW.restype = ctypes.c_uint32

    winmm.waveOutOpen.argtypes = [
        ctypes.POINTER(ctypes.c_void_p), ctypes.c_uint32, ctypes.POINTER(WAVEFORMATEX),
        ctypes.c_size_t, ctypes.c_size_t, ctypes.c_uint32,
    ]
    winmm.waveOutOpen.restype = ctypes.c_uint32

    winmm.waveOutPrepareHeader.argtypes = [ctypes.c_void_p, ctypes.POINTER(WAVEHDR), ctypes.c_uint32]
    winmm.waveOutPrepareHeader.restype = ctypes.c_uint32

    winmm.waveOutWrite.argtypes = [ctypes.c_void_p, ctypes.POINTER(WAVEHDR), ctypes.c_uint32]
    winmm.waveOutWrite.restype = ctypes.c_uint32

    winmm.waveOutUnprepareHeader.argtypes = [ctypes.c_void_p, ctypes.POINTER(WAVEHDR), ctypes.c_uint32]
    winmm.waveOutUnprepareHeader.restype = ctypes.c_uint32

    winmm.waveOutReset.argtypes = [ctypes.c_void_p]
    winmm.waveOutReset.restype = ctypes.c_uint32

    winmm.waveOutClose.argtypes = [ctypes.c_void_p]
    winmm.waveOutClose.restype = ctypes.c_uint32
    return winmm


def list_waveout_devices() -> List[Tuple[int, str, int]]:
    winmm = _load_winmm()
    count = int(winmm.waveOutGetNumDevs())
    out: List[Tuple[int, str, int]] = []
    caps = WAVEOUTCAPSW()
    for dev_id in range(count):
        rc = winmm.waveOutGetDevCapsW(dev_id, ctypes.byref(caps), ctypes.sizeof(caps))
        if rc == MMSYSERR_NOERROR:
            out.append((dev_id, caps.szPname, int(caps.wChannels)))
    return out


def _align_to_wallclock_second(cfg: FpsConfig) -> Tuple[int, int, int, int]:
    """Wait until the next integer PC wall-clock second boundary and return its TC."""
    now = time.time()
    next_sec = math.floor(now) + 1.0
    wait_s = next_sec - now
    if 0.0 < wait_s < 1.05:
        time.sleep(wait_s)
    dt = datetime.datetime.fromtimestamp(round(time.time()))
    ff = 2 if (cfg.df and dt.second == 0 and (dt.minute % 10) != 0) else 0
    return dt.hour, dt.minute, dt.second, ff


def run_wav_export(
    out_path: str,
    cfg: FpsConfig,
    start_tc: Tuple[int, int, int, int],
    duration_sec: float,
    sample_rate: int,
    dbfs: float,
    channels: str,
    slew_us: float,
) -> None:
    n_frames = max(1, int(round(duration_sec * cfg.exact_fps)))
    tcs: List[Tuple[int, int, int, int]] = []
    cur = start_tc
    for _ in range(n_frames):
        tcs.append(cur)
        cur = step_tc(*cur, cfg.fps_base, cfg.df)
    pcm = render_ltc_pcm_i16(
        tcs, fps=cfg.name, sample_rate=sample_rate, dbfs=dbfs,
        channels=channels, slew_us=slew_us,
    )
    with wave.open(out_path, 'wb') as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    print(
        f'Wrote {out_path}: {n_frames} frames ({len(pcm) / (sample_rate * 4):.3f} s), '
        f'{cfg.label}, start={format_tc(*start_tc, cfg.df)}, {dbfs:.1f} dBFS, ch={channels.upper()}'
    )


def format_sample_rate_khz(sample_rate: int) -> str:
    """Format sample rate for HUD display (e.g. 48000 -> '48 kHz', 44100 -> '44.1 kHz')."""
    if sample_rate % 1000 == 0:
        return f'{sample_rate // 1000} kHz'
    return f'{sample_rate / 1000.0:.1f} kHz'


def format_hud_line(
    cfg: FpsConfig,
    tc: Tuple[int, int, int, int],
    dbfs: float,
    channels: str,
    sample_rate: int,
) -> str:
    tc_str = format_tc(*tc, cfg.df)
    sr_str = format_sample_rate_khz(sample_rate)
    return f'LTC TX [{cfg.label}] {tc_str} | {dbfs:+.1f} dBFS | {channels.upper():5s} | {sr_str}   '


def resolve_start_tc_and_mode(
    start_arg: Optional[str],
    wallclock_arg: bool,
    cfg: FpsConfig,
) -> Tuple[Tuple[int, int, int, int], bool]:
    """Consistent --start vs --wallclock precedence across BOTH --wav and live modes.

    Explicit --start ALWAYS takes precedence over --wallclock.
    Returns (start_tc, use_live_wallclock_align).
    """
    if start_arg is not None:
        return parse_tc_str(start_arg, cfg), False
    if wallclock_arg:
        now = datetime.datetime.now()
        ff = 2 if (cfg.df and now.second == 0 and (now.minute % 10) != 0) else 0
        return (now.hour, now.minute, now.second, ff), True
    return (1, 0, 0, 0), False


def run_live_waveout(
    device_id: int,
    cfg: FpsConfig,
    start_tc: Optional[Tuple[int, int, int, int]],
    wallclock: bool,
    duration_sec: float,
    sample_rate: int,
    dbfs: float,
    channels: str,
    slew_us: float,
) -> None:
    winmm = _load_winmm()
    wfx = WAVEFORMATEX(
        wFormatTag=WAVE_FORMAT_PCM,
        nChannels=2,
        nSamplesPerSec=sample_rate,
        nAvgBytesPerSec=sample_rate * 4,
        nBlockAlign=4,
        wBitsPerSample=16,
        cbSize=0,
    )
    hwo = ctypes.c_void_p()
    rc = winmm.waveOutOpen(ctypes.byref(hwo), device_id, ctypes.byref(wfx), 0, 0, CALLBACK_NULL)
    if rc != MMSYSERR_NOERROR:
        raise RuntimeError(f'waveOutOpen(device={device_id}) failed with MMRESULT={rc}')

    num_bufs = 4
    frames_per_buf = 2  # ~66-83 ms per buffer -> low-latency 4-buffer ring (~260-330 ms total)
    hdrs: List[WAVEHDR] = [WAVEHDR() for _ in range(num_bufs)]
    raw_bufs: List[Optional[ctypes.Array]] = [None] * num_bufs
    prepared: List[bool] = [False] * num_bufs
    buf_next_tcs: List[Tuple[int, int, int, int]] = [(0, 0, 0, 0)] * num_bufs

    synth_state = LtcSynthState()
    max_frames = int(round(duration_sec * cfg.exact_fps)) if duration_sec > 0.0 else 0
    sent_frames = 0

    try:
        if start_tc is not None:
            cur_tc = start_tc
        elif wallclock:
            cur_tc = _align_to_wallclock_second(cfg)
        else:
            cur_tc = (1, 0, 0, 0)

        def submit_slot(slot: int) -> bool:
            nonlocal cur_tc, sent_frames
            if max_frames > 0 and sent_frames >= max_frames:
                return False
            batch = frames_per_buf
            if max_frames > 0:
                batch = min(batch, max_frames - sent_frames)
            tcs = []
            for _ in range(batch):
                tcs.append(cur_tc)
                cur_tc = step_tc(*cur_tc, cfg.fps_base, cfg.df)
            sent_frames += batch
            pcm = render_ltc_pcm_i16(
                tcs, fps=cfg.name, sample_rate=sample_rate, dbfs=dbfs,
                channels=channels, slew_us=slew_us, state=synth_state,
            )
            if prepared[slot]:
                winmm.waveOutUnprepareHeader(hwo, ctypes.byref(hdrs[slot]), ctypes.sizeof(WAVEHDR))
                prepared[slot] = False
            cbuf = ctypes.create_string_buffer(pcm, len(pcm))
            raw_bufs[slot] = cbuf
            hdrs[slot] = WAVEHDR(
                lpData=ctypes.cast(cbuf, ctypes.c_char_p),
                dwBufferLength=len(pcm),
                dwFlags=0,
            )
            # Store the TC immediately following this slot (= the frame starting playback
            # right when this slot signals WHDR_DONE, instead of 2-frame-stale first_tc!).
            buf_next_tcs[slot] = cur_tc
            if winmm.waveOutPrepareHeader(hwo, ctypes.byref(hdrs[slot]), ctypes.sizeof(WAVEHDR)) != MMSYSERR_NOERROR:
                raise RuntimeError('waveOutPrepareHeader failed')
            prepared[slot] = True
            if winmm.waveOutWrite(hwo, ctypes.byref(hdrs[slot]), ctypes.sizeof(WAVEHDR)) != MMSYSERR_NOERROR:
                raise RuntimeError('waveOutWrite failed')
            return True

        print(f'Starting LTC TX [{cfg.label}] @ {dbfs:.1f} dBFS ({channels.upper()}, {format_sample_rate_khz(sample_rate)}). Press Ctrl+C to stop.')
        active_slots = 0
        for s in range(num_bufs):
            if submit_slot(s):
                active_slots += 1

        while active_slots > 0:
            progressed = False
            for s in range(num_bufs):
                if prepared[s] and (hdrs[s].dwFlags & WHDR_DONE):
                    progressed = True
                    sys.stdout.write('\r' + format_hud_line(cfg, buf_next_tcs[s], dbfs, channels, sample_rate))
                    sys.stdout.flush()
                    if not submit_slot(s):
                        winmm.waveOutUnprepareHeader(hwo, ctypes.byref(hdrs[s]), ctypes.sizeof(WAVEHDR))
                        prepared[s] = False
                        active_slots -= 1
            if not progressed:
                time.sleep(0.005)
        sys.stdout.write('\nDone.\n')
        sys.stdout.flush()
    except KeyboardInterrupt:
        sys.stdout.write('\nStopped by user.\n')
        sys.stdout.flush()
    finally:
        winmm.waveOutReset(hwo)
        for s in range(num_bufs):
            if prepared[s]:
                winmm.waveOutUnprepareHeader(hwo, ctypes.byref(hdrs[s]), ctypes.sizeof(WAVEHDR))
        winmm.waveOutClose(hwo)


# ============================================================================
# 3. CLI Entrypoint
# ============================================================================

def main(argv: Optional[Sequence[str]] = None) -> int:
    ap = argparse.ArgumentParser(
        description='Zero-dependency Windows SMPTE 12M LTC Timecode Sound-Card Generator (for A7M4 3.5mm Mic-In).'
    )
    ap.add_argument('--list-devices', action='store_true', help='List Windows waveOut audio output devices and exit.')
    ap.add_argument('--device', type=int, default=-1, help='Windows waveOut device index (-1 = default mapper).')
    ap.add_argument('--fps', choices=list(FPS_CONFIGS.keys()), default='29.97df',
                    help='LTC frame rate (default: 29.97df).')
    ap.add_argument('--wallclock', action='store_true',
                    help='Align start timecode to local PC wall-clock second.')
    ap.add_argument('--start', type=str, default=None,
                    help='Start timecode HH:MM:SS:FF or HH:MM:SS;FF (default: 01:00:00:00).')
    ap.add_argument('--dbfs', type=float, default=-24.0,
                    help='Output level in dBFS (-48..0, default: -24.0 safe for A7M4 3.5mm Mic-In).')
    ap.add_argument('--channels', choices=['lr', 'left', 'right'], default='lr',
                    help='Output channel routing (default: lr).')
    ap.add_argument('--duration', type=float, default=0.0,
                    help='Duration in seconds (0 = continuous live TX; default 5.0 for --wav).')
    ap.add_argument('--slew-us', type=float, default=30.0,
                    help='SMPTE 12M rise/fall slew time in microseconds (default: 30.0).')
    ap.add_argument('--sample-rate', type=int, default=48000,
                    help='Audio sample rate in Hz (default: 48000).')
    ap.add_argument('--wav', type=str, default=None,
                    help='Export offline stereo 16-bit WAV file instead of live sound-card output.')
    args = ap.parse_args(argv)

    if args.list_devices:
        devs = list_waveout_devices()
        print(f'Windows waveOut devices ({len(devs)} found):')
        for dev_id, name, ch in devs:
            print(f'  [{dev_id}] {name} ({ch} ch)')
        return 0

    if not (-48.0 <= args.dbfs <= 0.0):
        ap.error('--dbfs must be within [-48.0, 0.0]')
    if args.slew_us < 0.0 or args.slew_us > 150.0:
        ap.error('--slew-us must be within [0.0, 150.0]')

    cfg = FPS_CONFIGS[args.fps]
    start_tc, use_wallclock = resolve_start_tc_and_mode(args.start, args.wallclock, cfg)

    if args.wav:
        dur = args.duration if args.duration > 0.0 else 5.0
        run_wav_export(args.wav, cfg, start_tc, dur, args.sample_rate, args.dbfs, args.channels, args.slew_us)
        return 0

    dev_id = WAVE_MAPPER if args.device < 0 else args.device
    run_live_waveout(
        dev_id, cfg, None if use_wallclock else start_tc, use_wallclock,
        args.duration, args.sample_rate, args.dbfs, args.channels, args.slew_us,
    )
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
