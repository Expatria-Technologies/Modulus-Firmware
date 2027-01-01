/* Pendant link — see pendant_link.h. */
#include "pendant_link.h"
#include "mpg_arbiter.h"
#include "i2c_link.h"
#include "espnow_link.h"

#include <atomic>

#include <driver/usb_serial_jtag.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>

static const char *TAG = "pendant";

static constexpr size_t   kUsbBufSize     = 4096;
static constexpr uint32_t kUsbWriteMs     = 100;
/* The bridge sends the Tab5 a heartbeat every 2 s, which its radio acknowledges. */
static constexpr uint32_t kTab5FreshMs    = 2500;
static constexpr uint32_t kTab5TimeoutMs  = 10000;

static const uint8_t kDenied[] = "error:78\r\n";    /* Status_AccessDenied */
static constexpr size_t kDeniedLen = sizeof(kDenied) - 1;

namespace {

class I2cHost final : public MpgHost {
public:
    void realtime(uint8_t c) override                       { i2c_link_send(&c, 1); }
    bool line(const uint8_t *data, size_t len) override     { return i2c_link_send_line(data, len); }
    void mpgToggle() override                               { i2c_link_send_mpg_toggle(); }
    void discardLines(bool keep_started) override           { i2c_link_discard_lines(keep_started); }
    void spoilLines() override                              { i2c_link_spoil_lines(); }
};

}

static I2cHost              s_host;
static MpgArbiter           s_arbiter(s_host);
static SemaphoreHandle_t    s_mu = nullptr;             /* guards s_arbiter */
static StreamBufferHandle_t s_usb = nullptr;            /* grblHAL -> Jog3K */
static std::atomic<bool>    s_jog3k{false};
static std::atomic<uint32_t> s_usb_drops{0};
static TaskHandle_t         s_usb_task = nullptr;
static UsbPacketNumbers     s_numbers;                  /* only used by the shell task */
static std::atomic<uint8_t> s_last_realtime{0}, s_last_line{0};
static std::atomic<bool>    s_welcome_due{false}, s_confirm_due{false};

static uint32_t now_ms(void)
{
    return xTaskGetTickCount() * portTICK_PERIOD_MS;
}

static void usb_write(const uint8_t *data, size_t len)
{
    size_t sent = 0;
    while (sent < len && s_jog3k.load(std::memory_order_acquire)) {
        const int w = usb_serial_jtag_write_bytes(data + sent, len - sent, pdMS_TO_TICKS(kUsbWriteMs));
        if (w > 0) sent += static_cast<size_t>(w);
    }
}

/* Writing to USB can wait for the Jog3K, so it has its own task: that must not
 * hold up the radio or the I2C link. */
static void usb_tx_task(void *)
{
    uint8_t out[USB_PACKET_MAX_SIZE];
    uint8_t data[USB_PACKET_MAX_DATA];
    uint8_t number = 0;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        for (;;) {
            if (s_welcome_due.exchange(false)) {
                number = 0;
                usb_write(out, usbPacketBuild(out, USB_PACKET_WELCOME, 0, &USB_PACKET_VERSION, 1));
            }
            const bool confirm = s_confirm_due.exchange(false);
            data[0] = s_last_realtime.load();
            data[1] = s_last_line.load();
            const size_t n = xStreamBufferReceive(s_usb, data + 2, sizeof(data) - 2, 0);
            if (!n && !confirm) break;
            number = usbPacketNext(number);
            usb_write(out, usbPacketBuild(out, USB_PACKET_TEXT, number, data, n + 2));
        }
    }
}

static void to_jog3k(const uint8_t *data, size_t len)
{
    if (!s_jog3k.load(std::memory_order_acquire)) return;
    if (xStreamBufferSpacesAvailable(s_usb) < len) {
        s_usb_drops.fetch_add(static_cast<uint32_t>(len), std::memory_order_relaxed);
        return;
    }
    (void)xStreamBufferSend(s_usb, data, len, 0);
    xTaskNotifyGive(s_usb_task);
}

void pendant_link_init(void)
{
    s_mu = xSemaphoreCreateMutex();
    s_usb = xStreamBufferCreate(kUsbBufSize, 1);
    ESP_ERROR_CHECK((s_mu && s_usb) ? ESP_OK : ESP_ERR_NO_MEM);
    xTaskCreatePinnedToCore(usb_tx_task, "jog3k_tx", 3072, nullptr, 6, &s_usb_task, 1);
}

static void from_pendant(Pendant p, const uint8_t *data, size_t len)
{
    if (!s_mu) return;
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_arbiter.fromPendant(p, data, len, now_ms());
    xSemaphoreGive(s_mu);
}

static void disconnected(Pendant p)
{
    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_arbiter.disconnected(p, now_ms());
    xSemaphoreGive(s_mu);
}

void pendant_link_from_tab5(const uint8_t *data, size_t len)  { from_pendant(Pendant::Tab5, data, len); }

bool pendant_link_is_hello(const UsbPacket &p)
{
    return p.type == USB_PACKET_HELLO && p.len == 1 && p.data[0] == USB_PACKET_VERSION;
}

void pendant_link_from_jog3k(const UsbPacket &p)
{
    if (pendant_link_is_hello(p)) {
        /* The Jog3K has restarted or lost the connection, so it starts again without control. */
        disconnected(Pendant::Jog3k);
        s_numbers = {};
        s_last_realtime.store(0);
        s_last_line.store(0);
        s_welcome_due.store(true);
    } else if (p.type == USB_PACKET_REALTIME || p.type == USB_PACKET_LINE) {
        if (s_numbers.accept(p)) from_pendant(Pendant::Jog3k, p.data, p.len);
        s_last_realtime.store(s_numbers.realtime);
        s_last_line.store(s_numbers.line);
        s_confirm_due.store(true);
    } else {
        return;
    }
    xTaskNotifyGive(s_usb_task);
}

void pendant_link_jog3k_connected(void)
{
    ESP_LOGI(TAG, "Jog3K connected, USB shell off");
    s_jog3k.store(true, std::memory_order_release);
}

void pendant_link_jog3k_disconnected(void)
{
    s_jog3k.store(false, std::memory_order_release);
    disconnected(Pendant::Jog3k);
    ESP_LOGI(TAG, "Jog3K disconnected, USB shell on (%lu bytes to it dropped so far)",
             (unsigned long)s_usb_drops.load(std::memory_order_relaxed));
}

bool pendant_link_jog3k_active(void)
{
    return s_jog3k.load(std::memory_order_acquire);
}

void pendant_link_from_host(const uint8_t *data, size_t len)
{
    /* Only one task calls this. */
    static uint8_t tab5[PENDANT_LINK_BATCH_MAX], jog3k[PENDANT_LINK_BATCH_MAX];
    if (!s_mu || len == 0 || len > PENDANT_LINK_BATCH_MAX) return;

    xSemaphoreTake(s_mu, portMAX_DELAY);
    const Pendant before = s_arbiter.owner();
    s_arbiter.fromHost(data, len, tab5, jog3k, now_ms());
    const Pendant after = s_arbiter.owner();
    xSemaphoreGive(s_mu);

    (void)espnow_queue_to_tab5(tab5, len);
    to_jog3k(jog3k, len);
    if (before != after) ESP_LOGI(TAG, "MPG control: %s", pendant_link_owner_str());
}

void pendant_link_poll(void)
{
    static uint32_t last_ms = 0, tab5_seen_ms = 0;
    static bool tab5_lost = true;
    if (!s_mu) return;

    const uint32_t now = now_ms();
    if (now - last_ms < 10) return;
    last_ms = now;

    if (espnow_last_link_age_ms() <= kTab5FreshMs) {
        tab5_seen_ms = now;
        tab5_lost = false;
    } else if (!tab5_lost && now - tab5_seen_ms >= kTab5TimeoutMs) {
        tab5_lost = true;
        disconnected(Pendant::Tab5);
        ESP_LOGW(TAG, "Tab5 lost");
    }

    xSemaphoreTake(s_mu, portMAX_DELAY);
    s_arbiter.poll(now);
    const bool deny_tab5 = s_arbiter.takeDenied(Pendant::Tab5);
    const bool deny_jog3k = s_arbiter.takeDenied(Pendant::Jog3k);
    xSemaphoreGive(s_mu);

    /* From this task, so it cannot end up inside a line from grblHAL. */
    if (deny_tab5) (void)espnow_queue_to_tab5(kDenied, kDeniedLen);
    if (deny_jog3k) to_jog3k(kDenied, kDeniedLen);
}

const char *pendant_link_owner_str(void)
{
    if (!s_mu) return "none";
    xSemaphoreTake(s_mu, portMAX_DELAY);
    const Pendant p = s_arbiter.owner();
    const bool on = s_arbiter.mpgOn();
    xSemaphoreGive(s_mu);
    switch (p) {
    case Pendant::Tab5:  return "Tab5";
    case Pendant::Jog3k: return "Jog3K";
    default:             return on ? "MPG mode on, no pendant in control" : "none";
    }
}
