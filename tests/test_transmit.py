"""Check upload framing and mode changes without a connected radio."""

from argparse import Namespace
import struct
from pathlib import Path
import tempfile
import unittest
from unittest.mock import MagicMock, patch
import zlib

from tools import transmit


class TransmitTests(unittest.TestCase):
    def test_signed_components_pack_into_ten_bits(self):
        for sample_format, source, packed in (
            ("cs8", struct.pack("bb", -128, 127), 0x7F200),
            ("cs16le", struct.pack("<hh", -32768, 32767), 0x7FE00),
        ):
            with self.subTest(sample_format=sample_format):
                count, payload = transmit.pack_iq(source * 256, sample_format, 16128, 256)
                self.assertEqual(count, 256)
                self.assertEqual(payload, struct.pack("<I", packed) * count)

    def test_rejects_incomplete_unaligned_and_oversized_input(self):
        for size in (0, 511, 513, 514, 16128 * 2 + 512):
            with self.subTest(size=size), self.assertRaises(ValueError):
                transmit.pack_iq(bytes(size), "cs8", 16128, 256)

    def test_upload_and_play_after_reboot_then_return_to_rx(self):
        rx_port = MagicMock()
        rx_port.read_until.side_effect = [b"CAPS VERSION TXIQ\n", b"OK REBOOT\n"]
        tx_port = MagicMock()
        tx_port.read_until.side_effect = [
            b'TXCAPS {"kind":"iq","rates_hz":[40000000,80000000],',
            b'"max_samples":16128,"alignment":256}\n',
            b"OK\n", b"TXREADY\n", b"OK\n", b"TXDONE\n", b"OK REBOOT\n",
        ]
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory) / "waveform.cs8"
            source.write_bytes(struct.pack("bb", -128, 127) * 256)
            args = Namespace(operation="iq", port="test", baud=2000000, rate=40000000,
                             channel=6, backoff_qdb=80, duration_ms=20, format="cs8", file=source)
            ports = [(rx_port, "TXMODE RX"), (tx_port, "TXMODE TX")]
            with patch.object(transmit, "open_device", side_effect=ports):
                self.assertEqual(transmit.run(args, None), "TXDONE")

        payload = struct.pack("<I", 0x7F200) * 256
        self.assertEqual([call.args[0] for call in rx_port.write.call_args_list],
                         [b"CAPS\n", b"TXMODE 6 80\n"])
        self.assertEqual([call.args[0] for call in tx_port.write.call_args_list], [
            b"TXCAPS\n", b"TXRATE 40000000\n", f"TXLOAD 256 {zlib.crc32(payload)}\n".encode(),
            payload, b"TXPLAY 20\n", b"RXMODE\n",
        ])
        rx_port.close.assert_called_once()
        tx_port.close.assert_called_once()
