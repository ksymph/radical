"""Byte parity for the portable texture encoders and the browser adapter."""

import sys
import unittest
from pathlib import Path
from unittest.mock import Mock

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import texture_fallback as codec  # noqa: E402


class PortableCodecs(unittest.TestCase):
    def test_block_layout(self):
        # Scalar etcpak reference bytes, including the solid-color special case.
        for pixels, color, alpha in (
            (bytes(range(64)), "c739200055ffaa00", "3f03c96fb7e42601"),
            (bytes((255, 0, 0, 255)) * 16, "000000f855555555", "ff00000000000000"),
        ):
            self.assertEqual(codec.compress_bc1(pixels, 4, 4).hex(), color)
            self.assertEqual(codec.compress_bc3(pixels, 4, 4).hex(), alpha + color)

    def test_strided_pixels_follow_row_order(self):
        pixels = np.random.default_rng(73).integers(0, 256, (8, 24, 4), dtype=np.uint8)
        for image in (pixels[::-1, ::2], pixels.transpose(1, 0, 2)):
            h, w = image.shape[:2]
            for encode in (codec.compress_bc1, codec.compress_bc3):
                expected = encode(image.tobytes(), w, h)
                for data in (image, memoryview(image)):
                    self.assertEqual(encode(data, w, h), expected)

    def test_browser_buffer_and_format(self):
        image = np.arange(128, dtype=np.uint8).reshape(4, 8, 4)
        for encode, fmt, size in ((codec.compress_bc1, "DXT1", 16), (codec.compress_bc3, "DXT5", 32)):
            for data in (image, image[:, ::-1], image.tobytes(), memoryview(image[:, ::-1])):
                def check(src, w, h, name, dst):
                    self.assertEqual((w, h, name, len(dst)), (8, 4, fmt, size))
                    for view in (src, dst):
                        self.assertIsInstance(view, memoryview)
                        self.assertTrue(view.c_contiguous)
                        self.assertEqual((view.format, view.ndim), ("B", 1))
                    self.assertEqual(src.tobytes(), memoryview(data).tobytes())
                    if memoryview(data).c_contiguous:
                        self.assertIs(src.obj, data)
                    dst[:] = bytes(range(size))

                self.assertEqual(encode(data, 8, 4, dxt=Mock(encode=check)), bytes(range(size)))

    def test_invalid_size_never_reaches_encoder(self):
        browser = Mock()
        for encode in (codec.compress_bc1, codec.compress_bc3):
            for dxt in (browser, None):
                for size, width, height in ((63, 4, 4), (96, 6, 4), (96, 4, 6), (64, -4, -4), (0, 4, 0)):
                    with self.assertRaises(ValueError):
                        encode(bytes(size), width, height, dxt=dxt)
        browser.encode.assert_not_called()

    def test_invalid_crunch(self):
        for blob in (bytes(100), b"Hx" + bytes(98)):
            with self.assertRaises(codec.CrunchError):
                codec.unpack_unity_crunch(blob)


def crunch_fixture(fmt, ref=0x48):
    """An 8x8 first mip with one selector and two endpoints, like tests/render/crunch_fuzz_test.cpp."""
    def model(n=2):
        order = (17, 18, 19, 20, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15, 16)
        # All symbols use the same length, itself encoded by a single zero bit.
        length = max(1, (n - 1).bit_length())
        return f"{n:014b}10101" + "".join("001" if x == length else "000" for x in order) + "0" * n

    def pack(bits):
        bits += "0" * (-len(bits) % 8)
        return int(bits, 2).to_bytes(len(bits) // 8, "big")

    blob = bytearray(78)
    blob[:4] = b"Hx\x00N"
    blob[12:19] = bytes((0, 8, 0, 8, 2, 1, fmt))
    tables = model(256)
    channels = 0
    for at, endpoints in ((33, model() * 2 + "100000000001"), (49, model() + "1001")):
        if (at == 33 and fmt == 9) or (at == 49 and fmt == 0):
            continue
        channels += 1
        tables += model() + model(1)
        for bits, count in ((endpoints, 2), (model() + "0" * 8, 1)):
            data = pack(bits)
            blob[at:at + 8] = (len(blob).to_bytes(3, "big") + len(data).to_bytes(3, "big")
                               + count.to_bytes(2, "big"))
            blob.extend(data)
            at += 8
    blob[65:70] = len(pack(tables)).to_bytes(2, "big") + len(blob).to_bytes(3, "big")
    blob.extend(pack(tables))
    blob[70:74] = len(blob).to_bytes(4, "big")
    # First row uses endpoint 0 then 1. Second row copies above, then left.
    blob.extend(pack(f"{ref:08b}" + "00" * channels + "1" * channels + "000" * channels))
    blob[74:78] = len(blob).to_bytes(4, "big")
    blob.extend(bytes(2))
    blob[6:10] = len(blob).to_bytes(4, "big")
    return blob


class CrunchTests(unittest.TestCase):
    def test_first_mip(self):
        red = bytes.fromhex("0008000000000000")
        blue = bytes.fromhex("0008010000000000")
        a = bytes.fromhex("0100000000000000")
        b = bytes.fromhex("0101000000000000")
        for fmt, first, second in ((0, red, blue), (2, a + red, b + blue), (9, a, b)):
            with self.subTest(fmt=fmt):
                self.assertEqual(codec.unpack_unity_crunch(crunch_fixture(fmt)), first + second + first * 2)

    def test_malformed_level(self):
        blob = crunch_fixture(2)
        blob[12:16] = bytes.fromhex("01000100")
        for invalid in (blob, crunch_fixture(0, ref=3), crunch_fixture(9)[:-4]):
            with self.assertRaises(codec.CrunchError):
                codec.unpack_unity_crunch(invalid)
