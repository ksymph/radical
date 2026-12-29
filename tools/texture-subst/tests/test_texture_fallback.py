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
            for data in (image, image[:, ::-1]):
                def check(src, w, h, name, dst):
                    self.assertEqual((w, h, name, len(dst)), (8, 4, fmt, size))
                    self.assertEqual(src.tobytes(), data.tobytes())
                    if data.flags.c_contiguous:
                        self.assertIs(src.obj, data)
                    dst[:] = bytes(range(size))

                self.assertEqual(encode(data, 8, 4, dxt=Mock(encode=check)), bytes(range(size)))

    def test_invalid_size_never_reaches_encoder(self):
        browser = Mock()
        for encode in (codec.compress_bc1, codec.compress_bc3):
            for dxt in (browser, None):
                for size, width in ((63, 4), (96, 6)):
                    with self.assertRaises(ValueError):
                        encode(bytes(size), width, 4, dxt=dxt)
        browser.encode.assert_not_called()

    def test_invalid_crunch(self):
        for blob in (bytes(100), b"Hx" + bytes(98)):
            with self.assertRaises(codec.CrunchError):
                codec.unpack_unity_crunch(blob)
