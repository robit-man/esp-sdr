/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "burst_tx_mode.h"
#include "burst_parse.h"
#include "burst_serial.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include <stdint.h>
#include <string.h>

/* The capture and playback engines share PHY state and modem SRAM. Give
 * them separate apps. A transmit boot also requires a one-shot request. */
#define TX_REQUEST_NAMESPACE "esp_sdr_tx"
#define TX_REQUEST_KEY "pending"

static void tx_reply(const char *text) {
    (void)burst_serial_send(text, strlen(text));
}

static void reboot(void) {
    tx_reply("OK REBOOT\n");
    vTaskDelay(pdMS_TO_TICKS(50));
    esp_restart();
}

static bool validate_config(unsigned candidate_channel, unsigned candidate_backoff) {
    return candidate_channel >= 1 && candidate_channel <= 13 && candidate_backoff <= 120;
}

bool burst_tx_rx_command(const char *line) {
    if (strcmp(line, "TXMODE?") == 0) {
#ifdef ESP_SDR_TX_IMAGE
        tx_reply("TXMODE TX\n");
#else
        tx_reply("TXMODE RX\n");
#endif
        return true;
    }
    if (strncmp(line, "TXMODE ", 7) != 0) return false;
    unsigned args[2];
    if (burst_parse_uints(line + 7, args, 2) != 2 || !validate_config(args[0], args[1])) {
        tx_reply("ERR args\n");
        return true;
    }
    nvs_handle_t request;
    esp_err_t saved = nvs_open(TX_REQUEST_NAMESPACE, NVS_READWRITE, &request);
    if (saved == ESP_OK) {
        saved = nvs_set_u16(request, TX_REQUEST_KEY, (args[1] << 8) | args[0]);
        if (saved == ESP_OK) saved = nvs_commit(request);
        nvs_close(request);
    }
    if (saved != ESP_OK) {
        tx_reply("ERR tx_config\n");
        return true;
    }
    const esp_partition_t *tx = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, "transmitter");
    if (!tx || esp_ota_set_boot_partition(tx) != ESP_OK) {
        tx_reply("ERR tx_image\n");
        return true;
    }
    reboot();
    return true;
}

#ifdef ESP_SDR_TX_IMAGE
#include "burst_version.h"
#include "esp_event.h"
#include "esp_phy_cert_test.h"
#include "esp_timer.h"
#include "nvs_flash.h"
#include <inttypes.h>
#include <stdio.h>

#if CONFIG_IDF_TARGET_ESP32S3
#include "esp_rom_crc.h"
#include "heap_memory_layout.h"
#include "iq_tx.h"
#include "ring_capture.h"
SOC_RESERVE_MEMORY_REGION(RING_BANK_BASE, RING_BANK_END, s3_tx_sram);
static bool waveform_ready;
#endif

static unsigned channel, backoff;
static bool init_attempted, initialized;

static bool init_radio(void) {
    if (init_attempted) return initialized;
    init_attempted = true;
#if CONFIG_IDF_TARGET_ESP32S3
    const iq_tx_config_t config = {.channel = channel, .rf_backoff_qdb = backoff};
    initialized = iq_tx_init(&config) == ESP_OK;
#else
    /* Same initialization sequence as the pinned ESP-IDF PHY certification
     * example. The generic certification console is not part of ESP-SDR. */
    esp_wifi_power_domain_on();
    esp_phy_rftest_config(1);
    esp_phy_rftest_init();
    esp_phy_wifi_tx_tone(0, channel, backoff);
    initialized = true;
#endif
    return initialized;
}

static void send_capabilities(void) {
    char response[220];
#if CONFIG_IDF_TARGET_ESP32S3
    const iq_tx_caps_t *caps = iq_tx_capabilities();
    snprintf(response, sizeof(response),
             "TXCAPS {\"kind\":\"iq\",\"channel\":%u,\"backoff_qdb\":%u,\"rate_hz\":%" PRIu32
             ",\"rates_hz\":[40000000,80000000],\"max_samples\":%zu,\"alignment\":%zu}\n",
             channel, backoff, caps->sample_rate_hz, caps->max_samples, caps->loop_alignment_samples);
#else
    snprintf(response, sizeof(response), "TXCAPS {\"kind\":\"cw\",\"channel\":%u,\"backoff_qdb\":%u}\n", channel, backoff);
#endif
    tx_reply(response);
}

#if CONFIG_IDF_TARGET_ESP32S3
static void load_waveform(const char *args) {
    const iq_tx_caps_t *caps = iq_tx_capabilities();
    unsigned fields[2];
    if (burst_parse_uints(args, fields, 2) != 2 || !fields[0] ||
        fields[0] > caps->max_samples || fields[0] > RING_BANK_STRIDE / sizeof(uint32_t) ||
        fields[0] % caps->loop_alignment_samples) {
        tx_reply("ERR args\n");
        return;
    }
    if (!init_radio()) {
        tx_reply("ERR tx_init\n");
        return;
    }
    waveform_ready = false;
    // In TX mode the first reserved bank is CPU-owned. The backend copies
    // validated samples to the separate playback bank at 0x3fcd0000.
    uint32_t *samples = (uint32_t *)RING_BANK_BASE;
    size_t bytes = fields[0] * sizeof(*samples);
    if (!burst_serial_send("TXREADY\n", sizeof("TXREADY\n") - 1)) return;
    if (!burst_serial_receive(samples, bytes)) {
        tx_reply("ERR upload_timeout\n");
    } else if (esp_rom_crc32_le(0, (const uint8_t *)samples, bytes) != fields[1]) {
        tx_reply("ERR crc\n");
    } else if (iq_tx_load(samples, fields[0]) != ESP_OK) {
        tx_reply("ERR samples\n");
    } else {
        waveform_ready = true;
        tx_reply("OK\n");
    }
}
#endif

static void play(const char *args) {
    unsigned milliseconds;
    if (burst_parse_uints(args, &milliseconds, 1) != 1 || !milliseconds || milliseconds > 60000) {
        tx_reply("ERR duration\n");
        return;
    }
#if CONFIG_IDF_TARGET_ESP32S3
    if (!waveform_ready) {
        tx_reply("ERR unloaded\n");
        return;
    }
    if (iq_tx_start_loop() != ESP_OK) {
        (void)iq_tx_stop();
        tx_reply("ERR tx_start\n");
        return;
    }
#else
    if (!init_radio()) {
        tx_reply("ERR tx_init\n");
        return;
    }
    esp_phy_wifi_tx_tone(1, channel, backoff);
#endif
    int64_t deadline = esp_timer_get_time() + (int64_t)milliseconds * 1000;
    bool interrupted = false;
    while (esp_timer_get_time() < deadline) {
        if (burst_serial_stop_requested()) {
            interrupted = true;
            break;
        }
        vTaskDelay(1);
    }
#if CONFIG_IDF_TARGET_ESP32S3
    esp_err_t stopped = iq_tx_stop();
    if (stopped != ESP_OK) esp_restart();
#else
    esp_phy_wifi_tx_tone(0, channel, backoff);
#endif
    tx_reply(interrupted ? "TXSTOPPED\n" : "TXDONE\n");
}

static void handle_tx(char *line) {
    if (burst_version_command(line)) return;
    if (burst_tx_rx_command(line)) return;
    if (!strcmp(line, "RXMODE")) reboot();
    else if (!strcmp(line, "TXCAPS")) send_capabilities();
    else if (!strcmp(line, "CAPS")) {
#if CONFIG_IDF_TARGET_ESP32S3
        tx_reply("CAPS VERSION SERIALLEASE UARTBAUD TXMODE TXIQ\n");
#else
        tx_reply("CAPS VERSION SERIALLEASE UARTBAUD TXMODE TXCW\n");
#endif
    }
#if CONFIG_IDF_TARGET_ESP32S3
    else if (!strncmp(line, "TXLOAD ", 7)) load_waveform(line + 7);
    else if (!strncmp(line, "TXRATE ", 7)) {
        unsigned rate;
        if (burst_parse_uints(line + 7, &rate, 1) != 1 || (rate != 40000000 && rate != 80000000)) {
            tx_reply("ERR rate\n");
        } else if (!init_radio()) {
            tx_reply("ERR tx_init\n");
        } else {
            tx_reply(iq_tx_set_sample_rate(rate) == ESP_OK ? "OK\n" : "ERR rate\n");
        }
    } else if (!strncmp(line, "TXPLAY ", 7)) play(line + 7);
#else
    else if (!strncmp(line, "TXTONE ", 7)) play(line + 7);
#endif
    else if (!strcmp(line, "TXSTOP")) tx_reply("TXSTOPPED\n");
    else tx_reply("ERR command\n");
}

void app_main(void) {
    /* Arm receive for the next reset before doing any RF initialization. */
    const esp_partition_t *rx = esp_partition_find_first(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_FACTORY, "receiver");
    ESP_ERROR_CHECK(rx ? esp_ota_set_boot_partition(rx) : ESP_ERR_NOT_FOUND);
    ESP_ERROR_CHECK(nvs_flash_init());
    nvs_handle_t request;
    uint16_t settings = 0;
    if (nvs_open(TX_REQUEST_NAMESPACE, NVS_READWRITE, &request) == ESP_OK) {
        if (nvs_get_u16(request, TX_REQUEST_KEY, &settings) == ESP_OK) {
            ESP_ERROR_CHECK(nvs_erase_key(request, TX_REQUEST_KEY));
            ESP_ERROR_CHECK(nvs_commit(request));
        }
        nvs_close(request);
    }
    channel = settings & 255u;
    backoff = settings >> 8;
    if (esp_reset_reason() != ESP_RST_SW || !validate_config(channel, backoff)) esp_restart();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    burst_serial_init();
    burst_serial_serve(handle_tx);
}
#endif
