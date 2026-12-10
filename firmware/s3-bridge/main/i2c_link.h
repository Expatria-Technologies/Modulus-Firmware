/*
 * I2C link to grblHAL — the bridge is an I2C device, grblHAL is the host.
 *
 * Module -> grblHAL: bytes are queued here and KPSTR is pulled low. grblHAL
 *   reads 128-byte frames: [hdr][127 data], hdr bits 0-6 = COUNT, bit 7 =
 *   MORE data waiting. Realtime bytes go ahead of line data. 128 bytes is
 *   the grbl line limit, so a whole line fits in one frame.
 * grblHAL -> module: grblHAL writes [COUNT][data...], COUNT 1-127.
 *
 * Must match the grblHAL I2C stream plugin; see the wire-protocol spec.
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define I2C_LINK_FRAME_SIZE   128
#define I2C_LINK_MAX_DATA     127
#define I2C_LINK_HDR_COUNT    0x7F
#define I2C_LINK_HDR_MORE     0x80

/* Install the I2C slave on the board's SDA/SCL, configure KPSTR, start tasks. */
void     i2c_link_init(void);

/* Queue bytes for grblHAL to read. Realtime bytes jump the queue. */
void     i2c_link_send(const uint8_t *data, size_t len);

bool     i2c_link_self_check(void);
void     i2c_link_reset_stats(void);

uint8_t  i2c_link_addr(void);
int      i2c_link_sda_gpio(void);
int      i2c_link_scl_gpio(void);
int      i2c_link_kpstr_gpio(void);
bool     i2c_link_kpstr_asserted(void);
size_t   i2c_link_pending(void);        /* bytes waiting for grblHAL to read */
uint32_t i2c_link_frames_read(void);    /* frames grblHAL has read */
uint32_t i2c_link_frames_written(void); /* frames grblHAL has written */
uint32_t i2c_link_bytes_to_host(void);
uint32_t i2c_link_bytes_from_host(void);
uint32_t i2c_link_drops(void);          /* bytes dropped: queue full */
uint32_t i2c_link_bad_frames(void);     /* malformed writes from grblHAL */

#ifdef __cplusplus
}
#endif
