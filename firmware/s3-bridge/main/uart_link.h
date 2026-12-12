/*
 * UART link to grblHAL (full-duplex serial). Only installed when the build
 * selects the UART host link; with the I2C link the saved settings are still
 * loaded so the Tab5 can read them, but no pins are touched.
 * Everything link-neutral is in host_link.h.
 */
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Load baud/pins from NVS; install the driver and RX task on the UART link. */
void     uart_link_init(void);

/* Re-install after a baud/GPIO change (shell or Tab5). false on the I2C link. */
bool     uart_link_reinit(uint32_t baud, int tx_gpio, int rx_gpio);

/* Queue bytes for UART TX -> grblHAL. Use host_link_send() instead. */
void     uart_link_send(const uint8_t *data, size_t len);

uint32_t uart_link_baud(void);
int      uart_link_tx_gpio(void);
int      uart_link_rx_gpio(void);
uint32_t uart_link_tx_fails(void);
uint32_t uart_link_rx_overruns(void);
size_t   uart_link_rx_buffered(void); /* bytes waiting in the UART RX driver */

bool     uart_link_self_check(void);
void     uart_link_reset_stats(void);
void     uart_link_apply_board(void);

#ifdef __cplusplus
}
#endif
