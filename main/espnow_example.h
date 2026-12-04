/* ESPNOW Broadcast-Only Example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#ifndef ESPNOW_EXAMPLE_H
#define ESPNOW_EXAMPLE_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_wifi.h"

/* ESPNOW can work in both station and softap mode. It is configured in menuconfig. */
#if CONFIG_ESPNOW_WIFI_MODE_STATION
#define ESPNOW_WIFI_MODE WIFI_MODE_STA
#define ESPNOW_WIFI_IF   WIFI_IF_STA
#else
#define ESPNOW_WIFI_MODE WIFI_MODE_AP
#define ESPNOW_WIFI_IF   WIFI_IF_AP
#endif

#define ESPNOW_QUEUE_SIZE           6

/* Broadcast data packet: 1 byte type + payload (e.g. 10-byte hash => 11 bytes total) */
typedef struct {
    uint8_t type;                           /* always EXAMPLE_ESPNOW_DATA_BROADCAST */
    uint8_t payload[0];                     /* payload (hash etc.), length = ESPNOW_SEND_LEN - 1 */
} __attribute__((packed)) example_espnow_data_t;

enum {
    EXAMPLE_ESPNOW_DATA_BROADCAST = 0,
};

/* Parameters for broadcast sending */
typedef struct {
    uint16_t count;                         /* total broadcast packets to send (0 = infinite) */
    uint16_t delay;                         /* delay between packets, ms */
    int      len;                           /* total packet length in bytes */
    uint8_t *buffer;                        /* packet buffer */
    uint8_t  dest_mac[6];                   /* broadcast MAC */
} example_espnow_send_param_t;

#endif /* ESPNOW_EXAMPLE_H */
