/*
 * I2C link to grblHAL — implementation. See i2c_link.h for the frame format.
 *
 * Module -> grblHAL (host reads):
 *   i2c_link_send() -> realtime / line stream buffers -> KPSTR low
 *   grblHAL addresses us for a read -> driver stretches SCL and calls
 *   on_request (ISR) -> tx task builds one 128-byte frame -> i2c_slave_write()
 *   releases the stretch -> KPSTR released once both buffers are empty.
 *
 * grblHAL -> module (host writes):
 *   on_receive (ISR, one call per write transaction) -> frame queue ->
 *   rx task strips COUNT, coalesces, -> ESP-NOW to Tab5 + USB console tap.
 */
#include "i2c_link.h"
#include "host_link.h"
#include "espnow_link.h"
#include "bridge_board.h"
#include "bridge_config.h"
#include "sdkconfig.h"

#include <atomic>
#include <cstring>

#include <driver/gpio.h>
#include <driver/i2c_slave.h>
#include <esp_attr.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>

#ifndef CONFIG_S3_BRIDGE_I2C_ADDR
#define CONFIG_S3_BRIDGE_I2C_ADDR 0x4A
#endif

static const char *TAG = "i2c_link";

static constexpr size_t   kLineBufSize   = 2048;  /* line data waiting for grblHAL */
static constexpr size_t   kRtBufSize     = 64;    /* realtime bytes waiting */
static constexpr size_t   kRxQueueDepth  = 16;    /* write frames from grblHAL */
static constexpr size_t   kCoalesceMax   = 512;   /* grblHAL -> Tab5 batch size */
static constexpr uint32_t kSlaveWriteMs  = 10;
/* The S3 FIFO holds 32 bytes; the driver feeds the rest of a 128-byte frame
 * from its ring buffer while stretching SCL, so it must hold a whole frame. */
static constexpr uint32_t kSlaveBufDepth = 2 * I2C_LINK_FRAME_SIZE;

typedef struct {
    uint8_t len;
    uint8_t data[I2C_LINK_FRAME_SIZE];
} rx_frame_t;

static i2c_slave_dev_handle_t s_dev = nullptr;
static StreamBufferHandle_t   s_line = nullptr;
static StreamBufferHandle_t   s_rt = nullptr;
static SemaphoreHandle_t      s_lock = nullptr;   /* guards both buffers + KPSTR */
static QueueHandle_t          s_rx_q = nullptr;
static TaskHandle_t           s_tx_task = nullptr;

static int s_sda = -1;
static int s_scl = -1;
static int s_kpstr = -1;
static std::atomic<bool> s_kpstr_low{false};

static std::atomic<uint32_t> s_frames_read{0};
static std::atomic<uint32_t> s_frames_written{0};
static std::atomic<uint32_t> s_bytes_to_host{0};
static std::atomic<uint32_t> s_bytes_from_host{0};
static std::atomic<uint32_t> s_drops{0};
static std::atomic<uint32_t> s_bad_frames{0};
static std::atomic<uint32_t> s_rx_q_drops{0};

/* ── Activity LEDs (TX = to grblHAL, RX = from grblHAL) ─────────────────── */

static esp_timer_handle_t s_led_tx_timer = nullptr;
static esp_timer_handle_t s_led_rx_timer = nullptr;
static int s_led_tx = -1;
static int s_led_rx = -1;
static int s_led_on = 1;

static void led_off_cb(void *arg)
{
    gpio_set_level(static_cast<gpio_num_t>(reinterpret_cast<intptr_t>(arg)), s_led_on ? 0 : 1);
}

static void led_init(void)
{
    const bridge_board_t *b = bridge_board_get();
    s_led_tx = b->led_tx >= 0 ? b->led_tx : b->led_rx;
    s_led_rx = b->led_rx >= 0 ? b->led_rx : b->led_tx;
    s_led_on = b->led_on;
    if (s_led_tx < 0) return;

    gpio_config_t io = {};
    io.mode = GPIO_MODE_OUTPUT;
    io.pin_bit_mask = (1ULL << s_led_tx) | (1ULL << s_led_rx);
    gpio_config(&io);
    gpio_set_level(static_cast<gpio_num_t>(s_led_tx), s_led_on ? 0 : 1);
    gpio_set_level(static_cast<gpio_num_t>(s_led_rx), s_led_on ? 0 : 1);

    esp_timer_create_args_t args = {};
    args.callback = led_off_cb;
    args.arg = reinterpret_cast<void *>(static_cast<intptr_t>(s_led_tx));
    args.name = "i2c_led_tx";
    esp_timer_create(&args, &s_led_tx_timer);
    args.arg = reinterpret_cast<void *>(static_cast<intptr_t>(s_led_rx));
    args.name = "i2c_led_rx";
    esp_timer_create(&args, &s_led_rx_timer);
}

static void led_pulse(int pin, esp_timer_handle_t timer)
{
    if (pin < 0 || !timer || !uart_bridge_led_enabled()) return;
    gpio_set_level(static_cast<gpio_num_t>(pin), s_led_on);
    esp_timer_stop(timer);
    esp_timer_start_once(timer, LED_PULSE_US);
}

/* ── KPSTR ───────────────────────────────────────────────────────────────── */

/* Caller holds s_lock. */
static void kpstr_set_locked(bool assert)
{
    s_kpstr_low.store(assert, std::memory_order_relaxed);
    if (s_kpstr >= 0) gpio_set_level(static_cast<gpio_num_t>(s_kpstr), assert ? 0 : 1);
}

/* Caller holds s_lock. */
static size_t pending_locked(void)
{
    return xStreamBufferBytesAvailable(s_rt) + xStreamBufferBytesAvailable(s_line);
}

/* ── Module -> grblHAL ──────────────────────────────────────────────────── */

void i2c_link_send(const uint8_t *data, size_t len)
{
    if (!data || len == 0 || !s_lock) return;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    size_t i = 0;
    while (i < len) {
        if (host_link_is_realtime(data[i])) {
            if (xStreamBufferSend(s_rt, &data[i], 1, 0) != 1) {
                s_drops.fetch_add(1, std::memory_order_relaxed);
            }
            i++;
            continue;
        }
        size_t run = 1;
        while (i + run < len && !host_link_is_realtime(data[i + run])) run++;
        const size_t sent = xStreamBufferSend(s_line, &data[i], run, 0);
        if (sent < run) s_drops.fetch_add(static_cast<uint32_t>(run - sent), std::memory_order_relaxed);
        i += run;
    }
    if (pending_locked() > 0) kpstr_set_locked(true);
    xSemaphoreGive(s_lock);
}

static IRAM_ATTR bool on_request(i2c_slave_dev_handle_t, const i2c_slave_request_event_data_t *, void *)
{
    BaseType_t woken = pdFALSE;
    if (s_tx_task) vTaskNotifyGiveFromISR(s_tx_task, &woken);
    return woken == pdTRUE;
}

static void tx_task(void *)
{
    uint8_t frame[I2C_LINK_FRAME_SIZE];

    for (;;) {
        /* grblHAL is stretched while we are here, so keep this path short. */
        if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == 0) continue;

        memset(frame, 0, sizeof(frame));
        size_t n = 0;
        bool more = false;

        xSemaphoreTake(s_lock, portMAX_DELAY);
        n = xStreamBufferReceive(s_rt, frame + 1, I2C_LINK_MAX_DATA, 0);
        if (n < I2C_LINK_MAX_DATA) {
            n += xStreamBufferReceive(s_line, frame + 1 + n, I2C_LINK_MAX_DATA - n, 0);
        }
        more = pending_locked() > 0;
        if (!more) kpstr_set_locked(false);
        xSemaphoreGive(s_lock);

        frame[0] = static_cast<uint8_t>(n & I2C_LINK_HDR_COUNT);
        if (more) frame[0] |= I2C_LINK_HDR_MORE;

        /* Drop anything a short read left behind so frames stay aligned. */
        (void)i2c_slave_reset_tx_fifo(s_dev);
        uint32_t written = 0;
        if (i2c_slave_write(s_dev, frame, sizeof(frame), &written, kSlaveWriteMs) != ESP_OK ||
            written != sizeof(frame)) {
            ESP_LOGW(TAG, "slave write %u/%u", (unsigned)written, (unsigned)sizeof(frame));
        }

        s_frames_read.fetch_add(1, std::memory_order_relaxed);
        if (n > 0) {
            s_bytes_to_host.fetch_add(static_cast<uint32_t>(n), std::memory_order_relaxed);
            led_pulse(s_led_tx, s_led_tx_timer);
        }
    }
}

/* ── grblHAL -> module ──────────────────────────────────────────────────── */

static IRAM_ATTR bool on_receive(i2c_slave_dev_handle_t, const i2c_slave_rx_done_event_data_t *evt, void *)
{
    static rx_frame_t f;   /* ISR-only scratch; too big for the ISR stack */
    const uint32_t len = evt->length > I2C_LINK_FRAME_SIZE ? I2C_LINK_FRAME_SIZE : evt->length;
    f.len = static_cast<uint8_t>(len);
    for (uint32_t i = 0; i < len; i++) f.data[i] = evt->buffer[i];

    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(s_rx_q, &f, &woken) != pdTRUE) {
        s_rx_q_drops.fetch_add(1, std::memory_order_relaxed);
    }
    return woken == pdTRUE;
}

static void rx_task(void *)
{
    rx_frame_t f;
    uint8_t batch[kCoalesceMax];
    size_t have = 0;

    for (;;) {
        espnow_flush_pending_ack();
        const TickType_t wait = have ? pdMS_TO_TICKS(uart_bridge_batch_ms()) : pdMS_TO_TICKS(20);
        if (xQueueReceive(s_rx_q, &f, wait ? wait : 1) == pdTRUE) {
            const uint8_t count = f.len ? f.data[0] : 0;
            if (f.len < 2 || count == 0 || count > I2C_LINK_MAX_DATA || count + 1u > f.len) {
                s_bad_frames.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            s_frames_written.fetch_add(1, std::memory_order_relaxed);
            s_bytes_from_host.fetch_add(count, std::memory_order_relaxed);
            led_pulse(s_led_rx, s_led_rx_timer);
            host_link_console_tap(f.data + 1, count);

            if (have + count > sizeof(batch)) {
                (void)espnow_queue_to_tab5(batch, have);
                have = 0;
            }
            memcpy(batch + have, f.data + 1, count);
            have += count;
            continue;
        }
        /* Idle for batch_ms: hand what we have to ESP-NOW. */
        if (have) {
            (void)espnow_queue_to_tab5(batch, have);
            have = 0;
        }
    }
}

/* ── Init / accessors ───────────────────────────────────────────────────── */

void i2c_link_init(void)
{
    const bridge_board_t *b = bridge_board_get();
    s_sda = b->i2c_sda;
    s_scl = b->i2c_scl;
    s_kpstr = b->kpstr;

    s_lock = xSemaphoreCreateMutex();
    s_line = xStreamBufferCreate(kLineBufSize, 1);
    s_rt = xStreamBufferCreate(kRtBufSize, 1);
    s_rx_q = xQueueCreate(kRxQueueDepth, sizeof(rx_frame_t));
    if (!s_lock || !s_line || !s_rt || !s_rx_q) {
        ESP_LOGE(TAG, "out of memory");
        return;
    }

    led_init();
    espnow_start_inbound_worker();

    if (s_sda < 0 || s_scl < 0 || s_kpstr < 0) {
        ESP_LOGE(TAG, "board %s has no I2C/KPSTR pins; I2C link disabled", b->id);
        return;
    }

    /* KPSTR: open-drain, released (high via host pull-up) until data waits. */
    gpio_config_t io = {};
    io.mode = GPIO_MODE_OUTPUT_OD;
    io.pin_bit_mask = 1ULL << s_kpstr;
    gpio_config(&io);
    gpio_set_level(static_cast<gpio_num_t>(s_kpstr), 1);

    xTaskCreatePinnedToCore(tx_task, "i2c_tx", 3584, nullptr, 9, &s_tx_task, 1);
    xTaskCreatePinnedToCore(rx_task, "i2c_rx", 4096, nullptr, 8, nullptr, 1);

    i2c_slave_config_t cfg = {};
    cfg.i2c_port = -1;
    cfg.sda_io_num = static_cast<gpio_num_t>(s_sda);
    cfg.scl_io_num = static_cast<gpio_num_t>(s_scl);
    cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    cfg.send_buf_depth = kSlaveBufDepth;
    cfg.receive_buf_depth = kSlaveBufDepth;
    cfg.slave_addr = CONFIG_S3_BRIDGE_I2C_ADDR;
    cfg.addr_bit_len = I2C_ADDR_BIT_LEN_7;
    cfg.flags.enable_internal_pullup = 1; /* weak; host board provides the real pull-ups */

    esp_err_t err = i2c_new_slave_device(&cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_slave_device: %s", esp_err_to_name(err));
        s_dev = nullptr;
        return;
    }
    i2c_slave_event_callbacks_t cbs = {};
    cbs.on_request = on_request;
    cbs.on_receive = on_receive;
    err = i2c_slave_register_event_callbacks(s_dev, &cbs, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register callbacks: %s", esp_err_to_name(err));
    }

    ESP_LOGI(TAG, "I2C device 0x%02X SDA=GPIO%d SCL=GPIO%d KPSTR=GPIO%d",
             CONFIG_S3_BRIDGE_I2C_ADDR, s_sda, s_scl, s_kpstr);
}

bool i2c_link_self_check(void)
{
    return s_dev != nullptr && s_tx_task != nullptr;
}

void i2c_link_reset_stats(void)
{
    s_frames_read.store(0, std::memory_order_relaxed);
    s_frames_written.store(0, std::memory_order_relaxed);
    s_bytes_to_host.store(0, std::memory_order_relaxed);
    s_bytes_from_host.store(0, std::memory_order_relaxed);
    s_drops.store(0, std::memory_order_relaxed);
    s_bad_frames.store(0, std::memory_order_relaxed);
    s_rx_q_drops.store(0, std::memory_order_relaxed);
}

uint8_t  i2c_link_addr(void)           { return CONFIG_S3_BRIDGE_I2C_ADDR; }
int      i2c_link_sda_gpio(void)       { return s_sda; }
int      i2c_link_scl_gpio(void)       { return s_scl; }
int      i2c_link_kpstr_gpio(void)     { return s_kpstr; }
bool     i2c_link_kpstr_asserted(void) { return s_kpstr_low.load(std::memory_order_relaxed); }
uint32_t i2c_link_frames_read(void)    { return s_frames_read.load(std::memory_order_relaxed); }
uint32_t i2c_link_frames_written(void) { return s_frames_written.load(std::memory_order_relaxed); }
uint32_t i2c_link_bytes_to_host(void)  { return s_bytes_to_host.load(std::memory_order_relaxed); }
uint32_t i2c_link_bytes_from_host(void){ return s_bytes_from_host.load(std::memory_order_relaxed); }
uint32_t i2c_link_drops(void)          { return s_drops.load(std::memory_order_relaxed); }
uint32_t i2c_link_bad_frames(void)
{
    return s_bad_frames.load(std::memory_order_relaxed) + s_rx_q_drops.load(std::memory_order_relaxed);
}

size_t i2c_link_pending(void)
{
    if (!s_lock) return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    const size_t n = pending_locked();
    xSemaphoreGive(s_lock);
    return n;
}
