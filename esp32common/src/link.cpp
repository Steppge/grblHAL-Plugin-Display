// Serial link to the grblHAL controller, protocol see display_link.c

#include "link.h"
#include "pins.h"
#include "wlan.h"

#define LINK_TIMEOUT_MS     500     // no status line for this long = offline
#define CMD_RETRY_MS        100     // busy: send the command line again after this time
#define CMD_ACK_MS          400     // no answer: send again
#define CMD_TRIES            30     // then give up
#define CMD_QUEUE             8
#define HEARTBEAT_MS        500     // the controller sees the display as connected

machine_t mc = {};
file_list_t files = {};
preview_t preview = {};
settings_list_t setlist = {};

static HardwareSerial &uart = Serial1;
static Stream *port = &uart;    // the UART, or a USB channel set with link_use()

static struct {
    char line[96];
    uint16_t id;
} queue[CMD_QUEUE];
static uint8_t q_head = 0, q_count = 0, q_tries = 0;
static uint16_t next_id = 1;
static uint32_t q_sent = 0, q_wait = 0;
static bool q_await = false;
uint16_t link_stops = 0;
bool link_log = false;          // console "linklog on": every line to the controller (but HB) on the console

void link_send (const char *body)
{
    uint8_t sum = 0;
    char line[128];

    for(const char *p = body; *p; p++)
        sum ^= (uint8_t)*p;

    snprintf(line, sizeof(line), ">%s*%02X\n", body, sum);
    port->write(line);
    if(link_log && strcmp(body, "HB"))
        Serial.printf("[%lu] link> %s\n", (unsigned long)millis(), body);
}

void link_rt (uint8_t cmd)
{
    char body[8];

    // stopping: a jog step or move still waiting here must not run afterwards
    if(cmd == CMD_FEED_HOLD || cmd == CMD_RESET || cmd == CMD_JOG_CANCEL) {
        q_head = q_count = q_tries = 0;
        q_await = false;
        q_wait = millis();
        link_stops++;
    }

    snprintf(body, sizeof(body), "RT,%02X", cmd);
    link_send(body);
}

// Only while the controller is connected: a line queued without a connection would run whenever the
// connection comes back, maybe minutes later.
bool link_cmd (const char *line)
{
    if(q_count == CMD_QUEUE || !mc.online)
        return false;

    uint8_t i = (q_head + q_count) % CMD_QUEUE;
    strlcpy(queue[i].line, line, sizeof(queue[i].line));
    queue[i].id = next_id++;
    q_count++;

    return true;
}

bool link_idle (void)
{
    return q_count == 0;
}

int link_free (void)
{
    return mc.online ? CMD_QUEUE - q_count : 0;
}

static void queue_pop (void)
{
    q_head = (q_head + 1) % CMD_QUEUE;
    q_count--;
    q_tries = 0;
    q_await = false;
}

static void queue_poll (uint32_t now)
{
    if(!q_count || !mc.online)
        return;

    if(q_await && now - q_sent < CMD_ACK_MS)
        return;

    if(!q_await && (int32_t)(now - q_wait) < 0)
        return;

    if(++q_tries > CMD_TRIES) {
        Serial.printf("link: gave up on '%s'\n", queue[q_head].line);
        strlcpy(mc.refused, queue[q_head].line, sizeof(mc.refused));
        mc.refused_seq++;
        queue_pop();
        return;
    }

    char body[112];
    snprintf(body, sizeof(body), "GC,%u,%s", queue[q_head].id, queue[q_head].line);
    link_send(body);
    q_sent = now;
    q_await = true;
}

static void handle_ack (char *args)
{
    unsigned id, ok;

    if(sscanf(args, "%u,%u", &id, &ok) != 2 || !q_count || id != queue[q_head].id)
        return;

    if(ok)
        queue_pop();
    else {
        q_await = false;
        q_wait = millis() + CMD_RETRY_MS;
    }
}

static void handle_status (const char *args)
{
    unsigned seq, state, alarm, flags, ovf, ovr, ovs, mode, wcs;
    int pct;
    float w[3], m[3], feed, s;

    if(sscanf(args, "%u,%x,%u,%x,%f,%f,%f,%f,%f,%f,%f,%f,%u,%u,%u,%d,%u,%u", &seq, &state, &alarm, &flags,
               &w[0], &w[1], &w[2], &m[0], &m[1], &m[2], &feed, &s, &ovf, &ovr, &ovs, &pct, &mode, &wcs) != 18)
        return;

    mc.state = state;
    mc.alarm = alarm;
    mc.flags = flags;
    memcpy(mc.wpos, w, sizeof(w));
    memcpy(mc.mpos, m, sizeof(m));
    mc.feed = feed;
    mc.s = s;
    mc.ov_feed = ovf;
    mc.ov_rapid = ovr;
    mc.ov_spindle = ovs;
    mc.pct = pct;
    mc.mode = mode;
    mc.wcs = wcs;
    mc.updated = millis();
    mc.status_count++;
    if(!mc.online && link_log)
        Serial.printf("[%lu] link: online\n",(unsigned long)mc.updated);
    mc.online = true;
}

#define SETTINGS_RETRY_MS   2000    // list not complete and nothing more came for this long: ask again
static uint32_t set_rx = 0;         // last line of the settings list, or its request

// <id>|<group>|<editable>|<datatype>|<value>|<unit>|<min>|<max>|<name>|<format>
static void parse_setting (char *args)
{
    set_rx = millis();

    char *f[10];
    int n = 0;

    if(setlist.item == NULL)
        return;

    f[n++] = args;
    for(char *p = args; *p && n < 10; p++) {
        if(*p == '|') {
            *p = '\0';
            f[n++] = p + 1;
        }
    }
    if(n < 10)
        return;

    uint16_t id = (uint16_t)atoi(f[0]);
    int i = 0;
    while(i < setlist.count && setlist.item[i].id != id)
        i++;
    if(i == setlist.count) {
        if(setlist.count == SETTINGS_MAX)
            return;
        setlist.count++;
    }

    setting_t *s = &setlist.item[i];
    s->id = id;
    strlcpy(s->group, f[1], sizeof(s->group));
    s->editable = f[2][0] == '1';
    s->type = (uint8_t)atoi(f[3]);
    strlcpy(s->value, f[4], sizeof(s->value));
    strlcpy(s->unit, f[5], sizeof(s->unit));
    strlcpy(s->min, f[6], sizeof(s->min));
    strlcpy(s->max, f[7], sizeof(s->max));
    strlcpy(s->name, f[8], sizeof(s->name));
    strlcpy(s->format, f[9], sizeof(s->format));

    if(!setlist.loading)
        setlist.seq++;      // a single update after a change
}

void link_settings (void)
{
    setlist.count = 0;
    setlist.loading = true;
    set_rx = millis();
    link_send("SL");
}

// the end of the list was lost (connection interrupted): from the start again
static void settings_poll (uint32_t now)
{
    if(setlist.loading && mc.online && now - set_rx > SETTINGS_RETRY_MS)
        link_settings();
}

void link_setting (uint16_t id)
{
    char body[16];

    snprintf(body, sizeof(body), "SR,%u", id);
    link_send(body);
}

// The controller gives a preview up when the machine moves (PE,-1), and lines are lost with the connection:
// asked for again once the machine has been idle for a moment. preview.loading stays set meanwhile.
#define PV_IDLE_MS      1000
#define PV_SILENT_MS    3000        // no line for this long after the first one: broken off
#define PV_TRIES           3        // failures while idle (no such file, no card), then given up
static bool pv_wait = false;        // waiting for the next try
static uint8_t pv_tries = 0;
static uint32_t pv_rx = 0;          // last line of the preview, 0 = none yet (reading a large file takes long)
static uint32_t pv_idle = 0;        // idle since

static void preview_request (void)
{
    char body[80];

    pv_wait = false;
    pv_rx = 0;
    snprintf(body, sizeof(body), "PV,%s", preview.name);
    link_send(body);
}

static void preview_failed (void)
{
    pv_rx = 0;
    if(++pv_tries >= PV_TRIES) {
        pv_wait = preview.loading = preview.valid = false;
        preview.seq++;
    } else {
        pv_wait = true;
        pv_idle = millis();
    }
}

static void preview_poll (uint32_t now)
{
    if(!preview.loading)
        return;

    if(!mc.online || (pv_wait && mc.state != STATE_IDLE)) {
        pv_wait = true;
        pv_tries = 0;
        pv_rx = 0;
        pv_idle = now;
    } else if(pv_wait) {
        if(now - pv_idle >= PV_IDLE_MS)
            preview_request();
    } else if(pv_rx && (int32_t)(now - pv_rx) > PV_SILENT_MS)
        preview_failed();
}

static int cmp_file (const void *a, const void *b)
{
    return strcasecmp((const char *)a, (const char *)b);
}

static void handle_line (char *line)
{
    char *star = strrchr(line, '*');
    uint8_t sum = 0;

    if(star == NULL)
        return;

    *star = '\0';
    for(char *p = line; *p; p++)
        sum ^= (uint8_t)*p;

    if(strtoul(star + 1, NULL, 16) != sum)
        return;

    if(line[0] == 'P' && line[1] != 'E')    // PB, PR, PH, PZ
        pv_rx = millis() | 1;

    if(!strncmp(line, "DS,", 3))
        handle_status(line + 3);
    else if(!strncmp(line, "AK,", 3))
        handle_ack(line + 3);
    else if(!strncmp(line, "DI,", 3)) {
        float t[3], mn[3], mx[2], smax;
        if(sscanf(line + 3, "%f,%f,%f,%f,%f,%f,%f,%f,%f", &t[0], &t[1], &t[2], &mn[0], &mn[1], &mx[0], &mx[1], &mn[2], &smax) == 9) {
            memcpy(mc.travel, t, sizeof(t));
            mc.env_min[0] = mn[0]; mc.env_min[1] = mn[1]; mc.env_min[2] = mn[2];
            mc.env_max[0] = mx[0]; mc.env_max[1] = mx[1];
            mc.env_valid = mx[0] - mn[0] > 1.0f && mx[1] - mn[1] > 1.0f;
            mc.s_max = smax;
            mc.info = true;
        }
    } else if(!strncmp(line, "DN,", 3))
        strlcpy(mc.job, line + 3, sizeof(mc.job));
    else if(!strncmp(line, "BW,", 3)) {
        // Octopus-Bridge: name and password of its machine network, sent over the USB cable
        if(link_log)
            Serial.printf("[%lu] link: bridge pairing line (bridge (re)connected)\n", (unsigned long)millis());
        char *pass = strchr(line + 3, ',');
        if(pass) {
            *pass++ = '\0';
            wifi_set_machine(line + 3, pass);
        }
    }
    else if(!strncmp(line, "FL,", 3)) {
        if(files.done) {
            files.done = false;
            files.count = 0;
        }
        if(files.count >= 0 && files.count < LINK_FILES_MAX)
            strlcpy(files.name[files.count++], line + 3, sizeof(files.name[0]));
    } else if(!strncmp(line, "FE,", 3)) {
        if(atoi(line + 3) < 0)
            files.count = -1;
        else if(files.done)
            files.count = 0;
        if(files.count > 1)         // the card gives them in the order they were written
            qsort(files.name, files.count, sizeof(files.name[0]), cmp_file);
        files.done = true;
        files.seq++;
    } else if(!strncmp(line, "PB,", 3)) {
        unsigned w, h;
        int n = sscanf(line + 3, "%f,%f,%f,%f,%u,%u,%f,%f", &preview.x0, &preview.y0, &preview.x1, &preview.y1, &w, &h,
                       &preview.z0, &preview.z1);
        preview.has_z = n == 8;     // older plugins send no Z range
#if PREVIEW_3D
        preview.has_depth = false;
        preview.hw = preview.hh = 0;
#endif
        if(n >= 6 && w <= PREVIEW_W_MAX && h <= PREVIEW_H_MAX && w % 8 == 0) {
            preview.w = w;
            preview.h = h;
            memset(preview.bits, 0, sizeof(preview.bits));
        } else
            preview.loading = false;
    } else if(!strncmp(line, "PR,", 3)) {
        char *p;
        unsigned row = strtoul(line + 3, &p, 10);
        if(preview.loading && *p == ',' && row < preview.h) {
            uint8_t *bits = &preview.bits[row * (preview.w / 8)];
            for(unsigned k = 0; k < preview.w / 8 && p[1 + 2 * k] && p[2 + 2 * k]; k++) {
                char hex[3] = { p[1 + 2 * k], p[2 + 2 * k], 0 };
                bits[k] = (uint8_t)strtoul(hex, NULL, 16);
            }
        }
#if PREVIEW_3D
    } else if(!strncmp(line, "PH,", 3)) {
        unsigned w, h;
        preview.tool_d = 0.0f;
        if(preview.loading && sscanf(line + 3, "%f,%f,%f,%f,%u,%u,%f", &preview.hx0, &preview.hy0, &preview.hx1, &preview.hy1,
                                     &w, &h, &preview.tool_d) >= 6 && w <= PREVIEW_W_MAX && h <= PREVIEW_H_MAX && w % 2 == 0) {
            preview.hw = w;
            preview.hh = h;
            memset(preview.depth, 0, sizeof(preview.depth));
        }
    } else if(!strncmp(line, "PZ,", 3)) {
        char *p;
        unsigned row = strtoul(line + 3, &p, 10), x = *p == ',' ? strtoul(p + 1, &p, 10) : 0xFFFF;
        if(preview.loading && *p == ',' && row < preview.hh) {
            for(p++; x < preview.hw && isxdigit((unsigned char)*p); x++, p++) {
                uint8_t v = *p <= '9' ? *p - '0' : (*p & 0x07) + 9;
                uint8_t *b = &preview.depth[(row * preview.hw + x) >> 1];
                *b = x & 1 ? (*b & 0xF0) | v : (*b & 0x0F) | (v << 4);
            }
        }
#endif
    } else if(!strncmp(line, "PE,", 3)) {
        char *p;
        long result = strtol(line + 3, &p, 10);
        if(preview.loading && result < 0)
            preview_failed();
        else if(preview.loading) {
            preview.est_secs = *p == ',' ? strtoul(p + 1, NULL, 10) : 0;    // older plugins send no estimate
            preview.valid = result > 0 && preview.w;
#if PREVIEW_3D
            preview.has_depth = preview.valid && preview.has_z && preview.hw;
#endif
            preview.loading = false;
            preview.seq++;
        }
    } else if(!strncmp(line, "ER,", 3)) {
        unsigned code;
        int job;
        if(sscanf(line + 3, "%u,%d", &code, &job) == 2) {
            mc.err_code = code;
            mc.err_job = job == 1;
            mc.err_seq++;
        }
    } else if(!strncmp(line, "SV|", 3))
        parse_setting(line + 3);
    else if(!strncmp(line, "SE,", 3)) {
        setlist.loading = false;
        setlist.seq++;
    } else if(!strncmp(line, "GK,", 3)) {
        mc.gp_key = (int8_t)atoi(line + 3);
        mc.gp_key_seq++;
    } else if(!strncmp(line, "GS,", 3)) {
        unsigned flags, left, step;
        int n = sscanf(line + 3, "%x,%u,%u", &flags, &left, &step);
        if(n >= 2) {
            mc.gp_flags = (uint8_t)flags;
            mc.gp_pair = (uint8_t)left;
        }
        if(n == 3) {
            mc.jog_step = (uint8_t)step;
            mc.jog_step_seq++;
        }
    } else if(!strncmp(line, "MS,", 3)) {
        strlcpy(mc.msg, line + 3, sizeof(mc.msg));
        mc.msg_seq++;
    }
}

void link_preview (const char *name)
{
    preview.valid = false;
    preview.w = preview.h = 0;
    preview.est_secs = 0;
#if PREVIEW_3D
    preview.has_depth = false;
    preview.hw = preview.hh = 0;
    preview.tool_d = 0.0f;      // not the tool of the file before: files without Z moves send no depth map
#endif
    preview.seq++;
    strlcpy(preview.name, name, sizeof(preview.name));
    pv_wait = false;
    pv_tries = 0;
    if((preview.loading = *name))
        preview_request();
}

void link_begin (void)
{
    setlist.item = (setting_t *)ps_calloc(SETTINGS_MAX, sizeof(setting_t));
    next_id = (uint16_t)(esp_random() | 1);     // not the ids of before a restart (the controller remembers the last one)
#ifdef PIN_LINK_TX                  // the P4 display has no UART link, only USB and WiFi (link_use)
    uart.setRxBufferSize(8192);     // preview rows arrive in bursts while LVGL is drawing
    uart.begin(LINK_BAUD, SERIAL_8N1, PIN_LINK_RX, PIN_LINK_TX);
#endif
}

void link_use (Stream *s)
{
    if(link_log)
        Serial.printf("[%lu] link: transport %s\n", (unsigned long)millis(), s ? "USB/WiFi" : "UART");
    port = s ? s : &uart;
}

void link_poll (void)
{
    static char line[220];
    static uint16_t len = 0;

    while(port->available()) {
        int c = port->read();
        if(c == '$')
            len = 0;
        else if(c == '\n' || c == '\r') {
            line[len] = '\0';
            if(len > 4)
                handle_line(line);
            len = 0;
        } else if(len < sizeof(line) - 1)
            line[len++] = (char)c;
        else
            len = 0;
    }

    uint32_t now = millis();    // after reading, a status line just received is not older than now

    if(mc.online && now - mc.updated > LINK_TIMEOUT_MS) {
        if(link_log)
            Serial.printf("[%lu] link: offline\n", (unsigned long)now);
        mc.online = false;
        mc.gp_flags = mc.gp_pair = 0;
        // waiting command lines are dropped and reported, they must not run after a reconnect
        if(q_count) {
            Serial.printf("link: offline, %u command line(s) dropped\n", q_count);
            snprintf(mc.refused, sizeof(mc.refused), "connection lost (%u dropped)", q_count);
            mc.refused_seq++;
            q_head = q_count = q_tries = 0;
            q_await = false;
        }
    }

    static uint32_t last_hb = 0;
    if(now - last_hb >= HEARTBEAT_MS) {
        last_hb = now;
        link_send("HB");
    }

    queue_poll(now);
    settings_poll(now);
    preview_poll(now);
}
