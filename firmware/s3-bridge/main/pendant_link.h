/*
 * Pendant link — connects the two pendants to grblHAL through the MPG arbiter
 * (mpg_arbiter.h has the rules). I2C build (mini1) only.
 *
 *   Tab5  : wireless, ESP-NOW (espnow_link.cpp).
 *   Jog3K : wired, it is the USB host on the module's own USB port. The port is
 *           the shell until a Jog3K says Hello, see shell_task in main.cpp.
 *           From then on both send packets, see usb_packet.h.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PENDANT_LINK_BATCH_MAX 512

void pendant_link_init(void);

void pendant_link_from_tab5(const uint8_t *data, size_t len);
void pendant_link_jog3k_connected(void);
void pendant_link_jog3k_disconnected(void);
bool pendant_link_jog3k_active(void);

/* These two only from the task that receives from grblHAL. len is at most
 * PENDANT_LINK_BATCH_MAX. */
void pendant_link_from_host(const uint8_t *data, size_t len);
void pendant_link_poll(void);

/* "Tab5", "Jog3K", ... for the shell. */
const char *pendant_link_owner_str(void);

#ifdef __cplusplus
}

#include "usb_packet.h"

/* True if the packet starts a session with a Jog3K. */
bool pendant_link_is_hello(const UsbPacket &p);
/* A packet of the session, the first one is its Hello. */
void pendant_link_from_jog3k(const UsbPacket &p);
#endif
