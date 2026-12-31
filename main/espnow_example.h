/* ESPNOW Broadcast-Only Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#ifndef ESPNOW_EXAMPLE_H
#define ESPNOW_EXAMPLE_H

#include "esp_wifi.h"

/* ESPNOW can work in both station and softap mode. It is configured in menuconfig. */
#if CONFIG_ESPNOW_WIFI_MODE_STATION
#define ESPNOW_WIFI_MODE WIFI_MODE_STA
#define ESPNOW_WIFI_IF   WIFI_IF_STA
#else
#define ESPNOW_WIFI_MODE WIFI_MODE_AP
#define ESPNOW_WIFI_IF   WIFI_IF_AP
#endif

/* Trigger one ISR-strobe broadcast frame (short, gro=0 flash=0).
 * ISR-safe: call from a GPIO interrupt handler. The frame is pre-computed
 * and cached; the ISR only sends a direct-to-task notification, and the
 * highest-priority broadcast task sends the cached frame — no HMAC and
 * no queue on the hot path. Each call sends exactly one frame. */
void espnow_trigger_broadcast(void);

#endif /* ESPNOW_EXAMPLE_H */
