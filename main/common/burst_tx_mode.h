/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once

#include <stdbool.h>
#include "sdkconfig.h"

#if CONFIG_ESP_SDR_TX
bool burst_tx_rx_command(const char *line);
#endif
