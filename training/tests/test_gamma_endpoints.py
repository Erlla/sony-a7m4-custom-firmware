"""Host validation follows the record-defined Gamma endpoint rule of the firmware.

Reference: native/custom-lut/gamma-endpoints/lut_gamma_endpoints.c. Synthetic records only.
"""
from pathlib import Path
import struct
import sys
import unittest

sys.path.insert(0,str(Path(__file__).resolve().parents[1]/'source'))
import look_v2
import native_codec as native

ENDPOINT_OFFSET = 0x220
DIVISIONS = bytes([3]*8 + [4]*4)
PROFILES = {p['name']: p for p in native.photo_profiles()}
PHOTO0, PHOTO6 = PROFILES['FL2_photo_ctx0'], PROFILES['FL2_photo_ctx6']
LIVE = look_v2.LIVE_PROFILE


def record(profile, endpoint, control=None, curve=None):
    y = curve or [endpoint*i//128 for i in range(129)]
    raw = bytearray(struct.pack('<129I', *y) + DIVISIONS + bytes.fromhex(profile['metadata_hex']))
    struct.pack_into('<I', raw, ENDPOINT_OFFSET, endpoint if control is None else control)
    return bytes(raw)


def look(photo_endpoint, live_endpoint):
    def branch(records):
        return dict(
            coefficients=dict(encoding=look_v2.ENCODINGS['coefficients'], values=[[0]*8]*3),
            matrices=dict(encoding=look_v2.ENCODINGS['matrices'], values=[[[0]*6]*16]*3),
            gamma=dict(encoding=look_v2.ENCODINGS['gamma'], records=[list(r) for r in records]))
    photo = [record(PHOTO0, photo_endpoint)]*6 + [record(PHOTO6, photo_endpoint)]
    value = dict(
        format=look_v2.FORMAT, version=look_v2.VERSION, model=look_v2.MODEL, engine_abi=look_v2.ABI,
        required_capabilities=sorted(look_v2.BASE_CAPS), id='00000000-0000-4000-8000-000000000001',
        revision=1, draft=False, mode='photo', name='Synthetic', author='', description='',
        defaults={name: low for name, (low, _) in zip(look_v2.ADJUSTMENTS, native.ADJUSTMENT_RANGES)},
        parameters=dict(photo=branch(photo), live=branch([record(LIVE, live_endpoint)]),
                        grid=dict(mode='disabled')))
    return {**value, 'payload_sha256': look_v2.runtime_hash({**value, 'payload_sha256': ''})}


class GammaEndpoints(unittest.TestCase):
    def test_photo_accepts_any_nonzero_18_bit_endpoint(self):
        for profile, context in ((PHOTO0, 0), (PHOTO6, 6)):
            for endpoint in (1, 115652, profile['y_last'], 131071, 0x3ffff):
                with self.subTest(context=context, endpoint=endpoint):
                    result = native.validate_gamma(record(profile, endpoint), context)
                    self.assertEqual(result['profile'], profile['name'])
                    self.assertEqual(result['y'][-1], endpoint)

    def test_live_accepts_a_photo_endpoint(self):
        result = native.validate_gamma(record(LIVE, 130944), 6, [LIVE])
        self.assertEqual(result['y'][-1], 130944)

    def test_whole_look_with_record_defined_endpoints_round_trips(self):
        value = look(photo_endpoint=131064, live_endpoint=130944)
        self.assertEqual(look_v2.parse(look_v2.encode(value)), value)

    def test_new_curve_keeps_the_template_endpoint(self):
        template = record(PHOTO0, 115652)
        encoded = native.gamma_from_curve(template, [(0, 0), (.5, .25), (1, 1)])
        self.assertEqual(native.validate_gamma(encoded, 0)['y'][-1], 115652)

    def test_endpoint_control_must_equal_the_last_curve_value(self):
        for profile, context, profiles in ((PHOTO0, 0, None), (LIVE, 6, [LIVE])):
            with self.subTest(context=context), self.assertRaises(native.CodecError):
                native.validate_gamma(record(profile, 131071, control=131070), context, profiles)

    def test_invalid_curves_stay_rejected(self):
        ramp = [1000*i for i in range(129)]
        curves = dict(zero=[0]*129, nonzero_start=[1] + ramp[1:],
                      decreasing=ramp[:64] + [0] + ramp[65:], above_18_bit=ramp[:128] + [0x40000])
        for name, curve in curves.items():
            with self.subTest(name), self.assertRaises(native.CodecError):
                native.validate_gamma(record(PHOTO0, curve[-1], curve=curve), 0)

    def test_every_other_control_byte_stays_fixed(self):
        good = record(PHOTO0, 131071)
        endpoint = range(ENDPOINT_OFFSET, ENDPOINT_OFFSET + 4)
        for offset in (i for i in range(0x210, 572) if i not in endpoint):
            changed = bytes([*good[:offset], good[offset] ^ 0x80, *good[offset+1:]])
            with self.subTest(offset=offset), self.assertRaises(native.CodecError):
                native.validate_gamma(changed, 0)

    def test_context_and_live_profiles_stay_separate(self):
        for raw, context in ((record(PHOTO0, 131071), 6), (record(PHOTO6, 131071), 0),
                             (record(LIVE, 131071), 6)):
            with self.subTest(context=context), self.assertRaises(native.CodecError):
                native.validate_gamma(raw, context)


if __name__ == '__main__':
    unittest.main()
