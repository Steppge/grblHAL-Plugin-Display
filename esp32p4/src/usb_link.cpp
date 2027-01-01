// Display link to the Octopus-Bridge (ESP32-S3 at the controller) over USB-C "USB 2.0" (J16), or over its
// machine network (TCP) when the cable is out. While the cable is in, nothing is sent over WiFi.
// The gamepad receiver is not part of the display: it sits at the controller, its state comes with the link.
//
// The CDC interface is described here instead of with the Arduino USBCDC class: that one always announces the
// high speed bulk size of 512 bytes, which the full speed host of the ESP32-S3 refuses ("EP MPS (512) exceeds
// supported limit"). 64 bytes is the full speed maximum.
//
// All TinyUSB and socket calls are made by one task, the link reaches it through two stream buffers.

#include <Arduino.h>
#include <WiFi.h>
#include "USB.h"
#include "esp32-hal-tinyusb.h"
#include "tusb.h"
#include "freertos/stream_buffer.h"
#include "link.h"
#include "wlan.h"
#include "usb_link.h"
#include "display.h"

#define BRIDGE_LINK_PORT    5000    // TCP
#define TCP_RETRY_MS        1000
#define TCP_CONNECT_MS       500
#define TCP_CHECK_MS          50
#define IDLE_MAX_MS            4    // the task waits up to this long while nothing comes or goes

#define CDC_EP_SIZE      64
#define CDC_NOTIF_SIZE    8
#define LINK_RX_BUF   16384     // preview rows arrive in bursts while LVGL is drawing
#define LINK_TX_BUF    4096
#define TX_WAIT_MS       20     // max. wait of link_send() for room

#define CH_LINK          0

static StreamBufferHandle_t rx_buf, tx_buf;
static volatile link_path_t path = Path_None;
static volatile uint32_t bytes_in, bytes_out;   // for usb_link_report()
static WiFiClient tcp;
static TaskHandle_t task_handle = NULL;

// the link channel as a Stream for link_use()
class UsbLinkStream : public Stream {
  public:
    int available (void) override { return (int)xStreamBufferBytesAvailable(rx_buf); }
    int read (void) override
    {
        uint8_t c;
        return xStreamBufferReceive(rx_buf, &c, 1, 0) ? c : -1;
    }
    int peek (void) override { return -1; }     // not used by the link
    size_t write (uint8_t c) override { return write(&c, 1); }
    size_t write (const uint8_t *buf, size_t len) override
    {
        return xStreamBufferSend(tx_buf, buf, len, pdMS_TO_TICKS(TX_WAIT_MS));
    }
};

static UsbLinkStream link_stream;

// same endpoints as the Arduino core: 0x85 notification, 0x03 out, 0x84 in (reserved for USB_INTERFACE_CDC)
static uint16_t cdc_descriptor (uint8_t *dst, uint8_t *itf)
{
    uint8_t str = tinyusb_add_string_descriptor("grblHAL link");
    uint8_t desc[TUD_CDC_DESC_LEN] = { TUD_CDC_DESCRIPTOR(*itf, str, 0x85, CDC_NOTIF_SIZE, 0x03, 0x84, CDC_EP_SIZE) };

    *itf += 2;
    memcpy(dst, desc, sizeof(desc));

    return sizeof(desc);
}

// WiFi path: connect to the bridge while it is wanted, else close it. While connected the state is asked only
// every TCP_CHECK_MS (each tcp.connected() is a socket call); a broken connection meanwhile only makes
// read/write fail.
static bool net_update (bool wanted)
{
    static uint32_t last_try = 0, last_check = 0;
    static bool conn = false;

    if(!wanted) {
        if(conn || tcp)
            tcp.stop();
        conn = false;
        return false;
    }
    if(conn && millis() - last_check < TCP_CHECK_MS)
        return true;
    last_check = millis();
    conn = tcp.connected();
    if(!conn && millis() - last_try >= TCP_RETRY_MS) {
        last_try = millis();
        tcp.stop();
        if(tcp.connect(WiFi.gatewayIP(), BRIDGE_LINK_PORT, TCP_CONNECT_MS))
            tcp.setNoDelay(true);
        conn = tcp.connected();
    }

    return conn;
}

static void link_task (void *arg)
{
    uint8_t buf[256];
    size_t n;
    uint32_t idle = 1;

    for(;;) {
        trace_beat(1);
        trace_step(1, 1);
        bool moved = false;             // any data this round: then the next round comes after 1 ms
        bool usb = tud_mounted() && tud_cdc_n_connected(CH_LINK);
        bool net = net_update(!usb && wifi_machine());
        path = usb ? Path_Usb : net ? Path_Wifi : Path_None;

        // link log: every change of the connection to the bridge (mounted = enumerated, open = DTR set)
        static int last_state = -1;
        int state = (tud_mounted() ? 1 : 0) | (tud_cdc_n_connected(CH_LINK) ? 2 : 0) | (net ? 4 : 0);
        if(link_log && state != last_state)
            Serial.printf("[%lu] usb: %s, link channel %s%s\n", (unsigned long)millis(), state & 1 ? "mounted" : "NOT mounted",
                          state & 2 ? "open" : "closed", state & 4 ? ", WiFi link" : "");
        last_state = state;

        trace_step(1, 2);
        // controller -> display, read only with room: otherwise USB or TCP holds the data back
        if(xStreamBufferSpacesAvailable(rx_buf) >= sizeof(buf)) {
            if(usb)
                n = tud_cdc_n_read(CH_LINK, buf, sizeof(buf));
            else if(net && tcp.available() > 0)
                n = tcp.read(buf, sizeof(buf));
            else
                n = 0;
            if(n > 0 && n <= sizeof(buf)) {
                xStreamBufferSend(rx_buf, buf, n, 0);
                bytes_in += n;
                moved = true;
            }
        }

        trace_step(1, 3);
        // display -> controller, dropped while there is no path
        n = usb ? min(sizeof(buf), (size_t)tud_cdc_n_write_available(CH_LINK)) : sizeof(buf);
        if(n && (n = xStreamBufferReceive(tx_buf, buf, n, 0)) > 0) {
            moved = true;
            bytes_out += n;
            if(usb) {
                tud_cdc_n_write(CH_LINK, buf, n);
                tud_cdc_n_write_flush(CH_LINK);
            } else if(net)
                tcp.write(buf, n);
        }

        // 1 ms while data flows, then 2 and up to IDLE_MAX_MS: fewer socket calls while nothing happens,
        // a new line waits at most IDLE_MAX_MS (the status comes every 100 ms)
        idle = moved ? 1 : min(idle * 2, (uint32_t)IDLE_MAX_MS);
        trace_step(1, 4);
        vTaskDelay(pdMS_TO_TICKS(idle) ? pdMS_TO_TICKS(idle) : 1);
    }
}

void usb_link_begin (void)
{
    rx_buf = xStreamBufferCreate(LINK_RX_BUF, 1);
    tx_buf = xStreamBufferCreate(LINK_TX_BUF, 1);

    tinyusb_enable_interface(USB_INTERFACE_CDC, TUD_CDC_DESC_LEN, cdc_descriptor);
    USB.productName("grblHAL display");
    USB.begin();
    xTaskCreatePinnedToCore(link_task, "usb_link", 6144, NULL, 5, &task_handle, 0);

    link_use(&link_stream);
}

bool usb_link_mounted (void)
{
    return tud_mounted() && tud_cdc_n_connected(CH_LINK);
}

link_path_t usb_link_path (void)
{
    return path;
}

uint32_t usb_link_stack_free (void)
{
    return task_handle ? uxTaskGetStackHighWaterMark(task_handle) : 0;
}

void usb_link_report (void)
{
    static const char *paths[] = { "-", "USB", "WiFi" };

    Serial.printf("link over %s, USB %s, machine network '%s' %s: %lu bytes in, %lu out\n",
                  paths[path], tud_mounted() ? "mounted" : "-", wifi_machine_ssid(), wifi_machine() ? "connected" : "-",
                  (unsigned long)bytes_in, (unsigned long)bytes_out);
}
