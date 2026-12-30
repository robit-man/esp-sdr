# S3 I/Q playback attribution

`iq_tx.h`, `iq_tx.c`, `backend.h`, and `backend_s3.c` come from the
[esp32-iq-tx](https://github.com/whstudio123/esp32-iq-tx/tree/cf88cb6ab367c9db44d5af81d85923cfc883751e)
firmware component, licensed GPL-3.0-or-later. `backend_s3.c` is upstream
`firmware/src/targets/esp32s3.c`. The RF SRAM reservation is in the ESP-SDR
transmit app so it covers both upload staging and playback.

See [upstream attribution](https://github.com/whstudio123/esp32-iq-tx/blob/cf88cb6ab367c9db44d5af81d85923cfc883751e/THIRD_PARTY_NOTICES.md)
and [upstream provenance](https://github.com/whstudio123/esp32-iq-tx/blob/cf88cb6ab367c9db44d5af81d85923cfc883751e/docs/PROVENANCE.md)
for the original ESP32SDR research and the playback experiments.
