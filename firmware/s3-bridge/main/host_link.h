/*
 * Host link — the bridge's connection to the grblHAL controller.
 *
 * Selected at build time (Kconfig "Link to the grblHAL controller"):
 *   UART : uart_bridge.cpp, the original full-duplex serial link
 *   I2C  : i2c_link.cpp, I2C device + KPSTR strobe (grblHAL I2C stream)
 *
 * Everything that sends to grblHAL (ESP-NOW worker, USB shell) goes through
 * host_link_send() so it does not need to know which link is built in.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "sdkconfig.h"
#include "uart_bridge.h"
#include "i2c_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/* grblHAL realtime commands: single bytes acted on immediately on receipt. */
static inline bool host_link_is_realtime(uint8_t c)
{
    return c == '?' || c == '!' || c == '~' || c == 0x18 || c >= 0x80;
}

static inline void host_link_send(const uint8_t *data, size_t len)
{
#if CONFIG_S3_BRIDGE_HOST_I2C
    i2c_link_send(data, len);
#else
    uart_bridge_send(data, len);
#endif
}

static inline const char *host_link_name(void)
{
#if CONFIG_S3_BRIDGE_HOST_I2C
    return "I2C";
#else
    return "UART";
#endif
}

/* Copy of everything grblHAL sends, for the USB shell `grbl` pass-through.
 * Implemented in main.cpp; a no-op unless pass-through is active. */
void host_link_console_tap(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif
