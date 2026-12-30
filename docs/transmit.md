# Transmit with ESP-SDR

| Chip | Transmit support |
| --- | --- |
| ESP32-S3 | Hardware-looped raw I/Q at 40 or 80 MS/s |
| ESP32-C6 | Unmodulated carrier on a 2.4 GHz Wi-Fi channel |

Install both apps in the matching target's two-slot flash layout. Switching
restarts the ESP32 so the selected app owns the radio and modem memory. A
power cycle returns to receive. USB Serial/JTAG and the configured UART are
supported. Stop any open receive streams before switching modes.

## Build and install

Use the ESP-IDF revision in [the firmware catalog](../firmware-targets.json).
Set `chip=esp32c6` to build for the C6.

```sh
chip=esp32s3
defaults="sdkconfig.defaults.$chip;sdkconfig.defaults.tx-slots"
idf.py -B build-rx -DIDF_TARGET="$chip" -DSDKCONFIG=build-rx/sdkconfig \
  -DSDKCONFIG_DEFAULTS="$defaults" build
idf.py -B build-tx -DIDF_TARGET="$chip" -DSDKCONFIG=build-tx/sdkconfig \
  -DSDKCONFIG_DEFAULTS="$defaults" -DESP_SDR_TX_IMAGE=ON build
idf.py -B build-rx -p /dev/ttyACM0 flash
esptool --chip "$chip" --port /dev/ttyACM0 write-flash 0x100000 build-tx/esp_sdr.bin
```

The last command places the transmitter in its dedicated slot. A standard
ESP-SDR build uses the receive-only layout. Use fresh build directories when
changing target or layout.

## Command-line tool

Install `pyserial` in your Python environment. S3 input files contain signed,
interleaved I and Q pairs. Use `--format cs8` for signed 8-bit input or omit it
for signed little-endian 16-bit input. Match `--rate` to the input sample rate.
The waveform must contain a multiple of 256 pairs, up to 16,128 pairs. Playback
repeats the uploaded waveform for the requested duration.

```sh
python3 tools/transmit.py --port /dev/ttyACM0 iq waveform.cs16 \
  --rate 40000000 --channel 6 --backoff-qdb 80 --duration-ms 20
python3 tools/transmit.py --port /dev/ttyACM0 tone \
  --channel 6 --backoff-qdb 80 --duration-ms 20
```

The tool returns the board to receive after playback. Ctrl+C stops playback.
Use `python3 tools/transmit.py --port /dev/ttyACM0 rx` to return to receive
manually. `--backoff-qdb` sets the PHY backoff in quarter-dB steps. Actual RF
output power is uncalibrated.

## Serial protocol

Send ASCII commands followed by a newline. The `CAPS` reply includes `TXIQ`
for the S3 and `TXCW` for the C6 when transmit is enabled.

| Command | Reply or action |
| --- | --- |
| `TXMODE?` | `TXMODE RX` or `TXMODE TX` |
| `TXMODE <channel> <backoff_qdb>` | Accepts channel 1–13 and backoff 0–120. Replies `OK REBOOT` and restarts in TX mode. |
| `TXCAPS` | In TX mode, returns `TXCAPS` followed by JSON, including waveform limits for the S3. |
| `TXRATE <samples_per_second>` | S3 only. Set 40000000 or 80000000. |
| `TXLOAD <pairs> <crc32>` | S3 only. Wait for `TXREADY`, send the binary waveform, then wait for `OK`. CRC32 is an unsigned decimal integer over the payload bytes. |
| `TXPLAY <milliseconds>` | S3 only. Loop the loaded I/Q waveform for 1–60,000 ms. |
| `TXTONE <milliseconds>` | C6 only. Enable the carrier for 1–60,000 ms. |
| `TXSTOP` | Stop playback. During playback a newline on the same port also stops it. |
| `RXMODE` | Replies `OK REBOOT` and restarts in receive mode. |

Each binary sample is a little-endian 32-bit word. Bits 0–9 hold signed
10-bit I, bits 10–19 hold signed 10-bit Q, and bits 20–31 are zero.
`TXPLAY` and `TXTONE` reply with `TXDONE` at the duration limit or `TXSTOPPED`
after interruption. The S3 backend source and upstream hardware measurements
are linked in its [attribution](../main/targets/esp32s3/iq_tx/NOTICE.md).
`ERR tx_image` means the transmitter slot is unavailable or its image failed
validation.
