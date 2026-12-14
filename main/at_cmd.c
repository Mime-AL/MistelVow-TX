#include "at_cmd.h"
#include "channel_scan.h"
#include "broadcast.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "esp_log.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static const char *TAG = "at_cmd";

/* AT 指令走外置串口 UART1：IO3 = TX，IO4 = RX，115200 8N1，无流控。
 * UART0 console 保留为调试终端（ESP_LOG 输出），UART1 的收发以字符串
 * 形式镜像到调试终端，方便对照调试。 */
#define AT_UART_NUM      UART_NUM_1
#define AT_UART_TX_GPIO  3
#define AT_UART_RX_GPIO  4
#define AT_UART_BAUD      115200
#define AT_UART_RX_BUF    1024
#define AT_UART_TX_BUF    1024

static device_cfg_t *s_cfg = NULL;
static portMUX_TYPE *s_lock = NULL;
static at_broadcast_fn s_broadcast = NULL;
static at_cfg_changed_fn s_cfg_changed = NULL;
static at_channel_update_fn s_channel_update = NULL;

void at_cmd_set_broadcast_sender(at_broadcast_fn fn)
{
    s_broadcast = fn;
}

void at_cmd_set_cfg_changed_cb(at_cfg_changed_fn fn)
{
    s_cfg_changed = fn;
}

void at_cmd_set_channel_updater(at_channel_update_fn fn)
{
    s_channel_update = fn;
}

/* Notify main to rebuild the pre-computed ISR frame cache.
 * Called OUTSIDE the critical section, in AT task context. */
static void notify_cfg_changed(void)
{
    if (s_cfg_changed) s_cfg_changed();
}

/* After a config-set command (AT+SENDPWR, AT+LAMP=, AT+PRELOAD=, AT+CHPWR=,
 * AT+CHSTAT=): transmit one non-strobe parameter broadcast (gro=1, flash=1)
 * so receivers get the new settings without triggering a flash.
 * On send success the callback already did counter++ and rebuilt the ISR
 * cache; on failure (e.g. scan running) rebuild the cache here so it still
 * matches the new cfg. Called OUTSIDE the critical section, AT task context. */
static void send_config_broadcast(void)
{
    if (s_broadcast && s_broadcast(1, 1) > 0) return;
    notify_cfg_changed();
}

/* ---------- helpers ---------- */

/* ESP32 is the slave: no AT-style text replies. Every response is an HMI
 * control command (xxx.val=.. / xxx.txt="..") sent to UART1, each terminated
 * by 0xFF 0xFF 0xFF. The command text is mirrored to the debug terminal
 * (UART0 console) so both directions of the link show up as strings. */
static void hmi_cmd(const char *fmt, ...)
{
    char buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    ESP_LOGI(TAG, "UART1 TX: %s", buf);
    uart_write_bytes(AT_UART_NUM, buf, strlen(buf));
    uart_write_bytes(AT_UART_NUM, "\xFF\xFF\xFF", 3);
}

/* Warning control: Parameter NG = bad parameter, UNK command = unsupported
 * command (incl. =? format query and bare "AT"), "" = success. */
static void warn_ng(void)           { hmi_cmd("Warning.txt=\"Parameter NG\""); }
static void warn_clear(void)        { hmi_cmd("Warning.txt=\"\""); }
static void warn_unk(void)          { hmi_cmd("Warning.txt=\"UNK command\""); }
static void warn_msg(const char *s) { hmi_cmd("Warning.txt=\"%s\"", s); }

static bool is_base62_char(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool is_valid_base62(const char *s, int len)
{
    if ((int)strlen(s) != len) return false;
    for (int i = 0; i < len; i++) {
        if (!is_base62_char(s[i])) return false;
    }
    return true;
}

static int parse_ch_letter(char c)
{
    c = toupper((unsigned char)c);
    if (c >= 'A' && c <= 'E') return c - 'A';
    return -1;
}

static int parse_int(const char *s)
{
    if (s == NULL || *s == '\0') return -1;
    for (const char *p = s; *p; p++) {
        if (!isdigit((unsigned char)*p)) return -1;
    }
    return atoi(s);
}

/* Valid non-DFS 5 GHz channels (per ATProtocol.md table) */
static const int s_ch5[] = {36, 40, 44, 48, 149, 153, 157, 161, 165};

/* Check a (freq, channel) pair is a valid locked combination.
 * freq=24 → channel 1-13 (2.4 GHz); freq=5 → non-DFS 5 GHz channels only.
 * Changing one without the other is always NG. */
static bool is_valid_freq_ch(int freq, int ch)
{
    if (freq == 24) {
        return ch >= 1 && ch <= 13;
    }
    if (freq == 5) {
        for (size_t i = 0; i < sizeof(s_ch5) / sizeof(s_ch5[0]); i++) {
            if (ch == s_ch5[i]) return true;
        }
    }
    return false;
}

/* ---------- command handlers ---------- */
/* Locking rule: cfg is only touched inside portENTER_CRITICAL/EXIT_CRITICAL.
 * UART output and frame sending happen OUTSIDE the critical section. */

/* AT+DEVID=<0-15> / AT+DEVID?
 * Query writes the 4 bits of the ID to c0..c3 (c0 = MSB bit3, c3 = LSB bit0),
 * sent in the order shown in ATProtocol.md: c3, c2, c1, c0. */
static void cmd_devid(const char *arg, char op)
{
    if (op == '=') {
        int v = parse_int(arg);
        if (v < 0 || v > 15) { warn_ng(); return; }
        portENTER_CRITICAL(s_lock);
        s_cfg->devid = (uint8_t)v;
        portEXIT_CRITICAL(s_lock);
        notify_cfg_changed();
        warn_clear();
    } else if (op == '?') {
        portENTER_CRITICAL(s_lock);
        int v = s_cfg->devid;
        portEXIT_CRITICAL(s_lock);
        hmi_cmd("c3.val=%d", v & 1);
        hmi_cmd("c2.val=%d", (v >> 1) & 1);
        hmi_cmd("c1.val=%d", (v >> 2) & 1);
        hmi_cmd("c0.val=%d", (v >> 3) & 1);
    } else {
        warn_unk();
    }
}

/* AT+RADIO=<freq>,<ch> — set takes a numeric freq: 24 (2.4 GHz) or 5 (5 GHz);
 * freq and channel are locked together: both must be given and the
 * combination must be valid, otherwise NG.
 *   AT+RADIO?  → Freq.txt="2.4G"|"5G" (string), Band.txt="<ch>" */
static void cmd_radio(const char *arg, char op)
{
    if (op == '=') {
        /* Changing the radio channel mid-scan would corrupt the scan
         * (the scan task owns the channel during a dwell window). */
        if (channel_scan_is_active()) { warn_msg("Scanning"); return; }
        char freq_s[8], ch_s[8];
        if (arg == NULL || sscanf(arg, "%7[^,],%7s", freq_s, ch_s) != 2) { warn_ng(); return; }
        int freq = parse_int(freq_s);
        int ch = parse_int(ch_s);
        if (!is_valid_freq_ch(freq, ch)) { warn_ng(); return; }
        portENTER_CRITICAL(s_lock);
        s_cfg->freq = (uint8_t)freq;
        s_cfg->wifi_ch = (uint8_t)ch;
        portEXIT_CRITICAL(s_lock);
        /* Apply the new channel immediately (WiFi primary channel + ESPNOW
         * broadcast peer), so the next broadcast goes out on it. */
        if (s_channel_update && s_channel_update((uint8_t)ch) != ESP_OK) {
            ESP_LOGE(TAG, "apply channel %d failed", ch);
        }
        notify_cfg_changed();
        warn_clear();
    } else if (op == '?') {
        portENTER_CRITICAL(s_lock);
        int f = s_cfg->freq, c = s_cfg->wifi_ch;
        portEXIT_CRITICAL(s_lock);
        hmi_cmd("Freq.txt=\"%s\"", f == 5 ? "5G" : "2.4G");
        hmi_cmd("Band.txt=\"%d\"", c);
    } else {
        warn_unk();
    }
}

/* AT+BATT? — battery percentage with '%' into BATT.txt.
 * ADC not connected yet; always 100. */
static void cmd_batt(char op)
{
    if (op == '?') {
        hmi_cmd("BATT.txt=\"100%%\"");
    } else {
        warn_unk();
    }
}

/* AT+EPOCHADD — on success also refreshes the Epc control with the new
 * epoch. Fails with "counter runout" when the epoch counter (low 12 bits,
 * as carried in the frame) is all ones. */
static void cmd_epochadd(void)
{
    portENTER_CRITICAL(s_lock);
    if ((s_cfg->epoch & 0xFFF) == 0xFFF) {
        portEXIT_CRITICAL(s_lock);
        warn_msg("counter runout");
        return;
    }
    s_cfg->epoch++;
    uint32_t v = s_cfg->epoch;
    portEXIT_CRITICAL(s_lock);
    notify_cfg_changed();
    hmi_cmd("Epc.val=%lu", (unsigned long)v);
    warn_clear();
}

static void cmd_cont(void)
{
    portENTER_CRITICAL(s_lock);
    uint32_t ep = s_cfg->epoch;
    uint8_t cnt = s_cfg->counter;
    portEXIT_CRITICAL(s_lock);
    hmi_cmd("Epc.val=%lu", (unsigned long)ep);
    hmi_cmd("cont.val=%d", cnt);
}

/* Shared send logic for AT+TEST and AT+SENDPWR.
 *   AT+TEST    -> strobe WITH parameters   (gro=1, flash=0)
 *   AT+SENDPWR -> non-strobe WITH parameters (gro=1, flash=1)
 * Failure reasons are the same for both: "counter runout", "channel off",
 * or "Scanning" while a channel scan is running. */
static void cmd_broadcast(uint8_t gro, uint8_t flash)
{
    bool runout, chan_off;

    /* Broadcasting is paused while a channel scan is running */
    if (channel_scan_is_active()) { warn_msg("Scanning"); return; }

    /* Critical section: only read state for the checks */
    portENTER_CRITICAL(s_lock);
    runout = ((s_cfg->epoch & 0xFFF) == 0xFFF && s_cfg->counter == 0xFF);
    chan_off = true;
    for (int i = 0; i < NUM_CHANNELS; i++) {
        if (s_cfg->ch[i].onoff) { chan_off = false; break; }
    }
    portEXIT_CRITICAL(s_lock);

    if (runout) {
        warn_msg("counter runout");
        return;
    }
    if (chan_off) {
        warn_msg("channel off");
        return;
    }

    /* Outside the critical section: build and send one frame of the
     * requested kind. The callback also increments counter and rebuilds
     * the ISR frame cache. */
    int sent = s_broadcast ? s_broadcast(gro, flash) : -1;
    if (sent > 0) {
        warn_clear();
    } else {
        warn_msg("send error");
    }
}

/* AT+TEST — trigger-flash broadcast WITH parameters (gro=1, flash=0) */
static void cmd_test(void)
{
    cmd_broadcast(1, 0);
}

/* AT+SENDPWR — non-flash parameter broadcast (gro=1, flash=1) */
static void cmd_sendpwr(void)
{
    cmd_broadcast(1, 1);
}

/* AT+CHSTAT=<ch>,<p> / AT+QCHSTAT=<ch>
 * The AT parameter p is the COMPLEMENT of the frame channel bit:
 *   AT+CHSTAT=A,1 → channel bit=0 → channel OFF
 *   AT+CHSTAT=A,0 → channel bit=1 → channel ON
 * The HMI control equals the channel bit (?M.val = onoff), so it is the
 * complement of the AT parameter: AM.val=0 ⇔ AT+CHSTAT=A,1 ⇔ bit=0 (off). */
static void cmd_chstat(const char *arg, bool query)
{
    if (query) {
        /* AT+QCHSTAT=<ch> → ?M.val = channel bit (0=off, 1=on) */
        if (arg == NULL || strlen(arg) != 1) { warn_ng(); return; }
        int idx = parse_ch_letter(arg[0]);
        if (idx < 0) { warn_ng(); return; }
        portENTER_CRITICAL(s_lock);
        int onoff = s_cfg->ch[idx].onoff;
        portEXIT_CRITICAL(s_lock);
        hmi_cmd("%cM.val=%d", 'A' + idx, onoff);
        return;
    }
    /* AT+CHSTAT=<ch>,<p> → store channel bit = !p */
    char ch_s[8], onoff_s[8];
    if (arg == NULL || sscanf(arg, "%7[^,],%7s", ch_s, onoff_s) != 2) { warn_ng(); return; }
    int idx = parse_ch_letter(ch_s[0]);
    if (idx < 0 || strlen(ch_s) != 1) { warn_ng(); return; }
    int p = parse_int(onoff_s);
    if (p != 0 && p != 1) { warn_ng(); return; }
    portENTER_CRITICAL(s_lock);
    s_cfg->ch[idx].onoff = (uint8_t)(p ? 0 : 1);
    portEXIT_CRITICAL(s_lock);
    send_config_broadcast();
    warn_clear();
}

/* AT+CHPWR=<ch>,<coarse>,<fine> / AT+QCHPWR=<ch>
 * Query writes ?R.val = coarse and ?F.val = fine (stored values, as-is). */
static void cmd_chpwr(const char *arg, bool query)
{
    if (query) {
        /* AT+QCHPWR=<ch> */
        if (arg == NULL || strlen(arg) != 1) { warn_ng(); return; }
        int idx = parse_ch_letter(arg[0]);
        if (idx < 0) { warn_ng(); return; }
        portENTER_CRITICAL(s_lock);
        int c = s_cfg->ch[idx].coarse, f = s_cfg->ch[idx].fine;
        portEXIT_CRITICAL(s_lock);
        hmi_cmd("%cR.val=%d", 'A' + idx, c);
        hmi_cmd("%cF.val=%d", 'A' + idx, f);
        return;
    }
    /* AT+CHPWR=<ch>,<coarse>,<fine> */
    char ch_s[8];
    int coarse, fine;
    if (arg == NULL || sscanf(arg, "%7[^,],%d,%d", ch_s, &coarse, &fine) != 3) { warn_ng(); return; }
    int idx = parse_ch_letter(ch_s[0]);
    if (idx < 0 || strlen(ch_s) != 1) { warn_ng(); return; }
    if (coarse < 0 || coarse > 9 || fine < 0 || fine > 2) { warn_ng(); return; }
    portENTER_CRITICAL(s_lock);
    s_cfg->ch[idx].coarse = (uint8_t)coarse;
    s_cfg->ch[idx].fine   = (uint8_t)fine;
    portEXIT_CRITICAL(s_lock);
    send_config_broadcast();
    warn_clear();
}

/* AT+GRO is deprecated (see docs/ATProtocol.md §10): the gro bit is no
 * longer a stored setting — it is decided by the actual transmission
 * (ISR trigger -> gro=0 short strobe; parameter broadcasts -> gro=1).
 * AT+GRO / AT+GRO? fall through to "UNK command". */

/* AT+LAMP=<ch>,<on/off> / AT+QLAMP=<ch>
 * AT parameter: 1 = lamp on, 0 = lamp off (per ATProtocol.md).
 * Internal lamp field: 1 = on, 0 = off. Lamp is RAM-only (not persisted).
 * Query writes L?.txt = "on" / "off". */
static void cmd_lamp(const char *arg, bool query)
{
    if (query) {
        /* AT+QLAMP=<ch> */
        if (arg == NULL || strlen(arg) != 1) { warn_ng(); return; }
        int idx = parse_ch_letter(arg[0]);
        if (idx < 0) { warn_ng(); return; }
        portENTER_CRITICAL(s_lock);
        int lamp = s_cfg->ch[idx].lamp;
        portEXIT_CRITICAL(s_lock);
        hmi_cmd("L%c.txt=\"%s\"", 'A' + idx, lamp ? "on" : "off");
        return;
    }
    /* AT+LAMP=<ch>,<1|0> */
    char ch_s[8], onoff_s[8];
    if (arg == NULL || sscanf(arg, "%7[^,],%7s", ch_s, onoff_s) != 2) { warn_ng(); return; }
    int idx = parse_ch_letter(ch_s[0]);
    if (idx < 0 || strlen(ch_s) != 1) { warn_ng(); return; }
    int p = parse_int(onoff_s);
    if (p != 0 && p != 1) { warn_ng(); return; }
    portENTER_CRITICAL(s_lock);
    s_cfg->ch[idx].lamp = (uint8_t)p;
    portEXIT_CRITICAL(s_lock);
    send_config_broadcast();
    warn_clear();
}

/* AT+PRELOAD=<slot> — load preset slot (1-5) from NVS into RAM.
 * The preset holds onoff/coarse/fine for CH A-E; lamp is RAM-only and
 * is NOT touched by the preset (keeps its current runtime value).
 * AT+PRESAVE=<slot> — save current RAM ch config (onoff/coarse/fine,
 * lamp cleared) into NVS preset slot (1-5).
 * Both are set-only commands (op must be '='). */
static void cmd_preload(const char *arg, char op)
{
    if (op != '=') { warn_unk(); return; }
    int slot = parse_int(arg);
    if (slot < 1 || slot > NUM_PRESETS) { warn_ng(); return; }
    ch_cfg_t pre[NUM_CHANNELS];
    if (nvs_storage_get_preset((uint8_t)slot, pre) != ESP_OK) {
        warn_msg("NVS error");
        return;
    }
    portENTER_CRITICAL(s_lock);
    for (int i = 0; i < NUM_CHANNELS; i++) {
        s_cfg->ch[i].onoff  = pre[i].onoff;
        s_cfg->ch[i].coarse = pre[i].coarse;
        s_cfg->ch[i].fine   = pre[i].fine;
        /* lamp is not part of the preset: keep current RAM value */
    }
    portEXIT_CRITICAL(s_lock);
    send_config_broadcast();
    warn_clear();
}

static void cmd_presave(const char *arg, char op)
{
    if (op != '=') { warn_unk(); return; }
    int slot = parse_int(arg);
    if (slot < 1 || slot > NUM_PRESETS) { warn_ng(); return; }
    ch_cfg_t snap[NUM_CHANNELS];
    portENTER_CRITICAL(s_lock);
    memcpy(snap, s_cfg->ch, sizeof(snap));
    portEXIT_CRITICAL(s_lock);
    /* set_preset clears lamp in the persisted copy */
    if (nvs_storage_set_preset((uint8_t)slot, snap) != ESP_OK) {
        warn_msg("NVS error");
        return;
    }
    warn_clear();
}

/* AT+PSK=<20 Base62 chars> / AT+PSK?
 * Query splits the 20 chars left-to-right into 4 groups of 5 and writes
 * PSK_1.txt .. PSK_4.txt. */
static void cmd_psk(const char *arg, char op)
{
    if (op == '=') {
        if (arg == NULL || !is_valid_base62(arg, PSK_LEN)) { warn_ng(); return; }
        portENTER_CRITICAL(s_lock);
        memcpy(s_cfg->psk, arg, PSK_LEN);
        portEXIT_CRITICAL(s_lock);
        /* Re-import the cached HMAC key BEFORE rebuilding the frame cache,
         * so the rebuilt ISR frame is signed with the new PSK. */
        if (bcast_hmac_set_key(s_cfg->psk) != ESP_OK) {
            ESP_LOGE(TAG, "HMAC key import failed");
        }
        notify_cfg_changed();
        warn_clear();
    } else if (op == '?') {
        char s[PSK_LEN + 1];
        portENTER_CRITICAL(s_lock);
        memcpy(s, s_cfg->psk, PSK_LEN);
        portEXIT_CRITICAL(s_lock);
        s[PSK_LEN] = '\0';
        hmi_cmd("PSK_1.txt=\"%.*s\"", 5, s);
        hmi_cmd("PSK_2.txt=\"%.*s\"", 5, s + 5);
        hmi_cmd("PSK_3.txt=\"%.*s\"", 5, s + 10);
        hmi_cmd("PSK_4.txt=\"%.*s\"", 5, s + 15);
    } else {
        warn_unk();
    }
}

/* AT+SCAN — async 802.11 channel scan (see docs/ATProtocol.md §14).
 * Immediately reports Warning.txt="Scanning"; when the scan finishes the
 * scan task calls scan_done_cb in its own context, which reports the three
 * most idle channels as Warning.txt="ch1,ch2,ch3". While scanning,
 * broadcasting is paused (ISR triggers dropped, AT+TEST refused) and
 * AT+RADIO writes are refused so the radio channel is not disturbed. */
static void scan_done_cb(const int best[SCAN_BEST_COUNT], void *ctx)
{
    (void)ctx;
    char msg[24];
    snprintf(msg, sizeof(msg), "%d,%d,%d", best[0], best[1], best[2]);
    /* Report the result first, then unlock: the HMI locks its own touch
     * input (tsw 255,0) when it sends AT+SCAN and expects the unlock
     * (tsw 255,1) as the last command after the scan result. */
    warn_msg(msg);
    hmi_cmd("tsw 255,1");
}

static void cmd_scan(void)
{
    if (channel_scan_is_active()) { warn_msg("Scanning"); return; }
    if (channel_scan_start(scan_done_cb, NULL) == ESP_OK) {
        warn_msg("Scanning");
    } else {
        warn_msg("scan error");
    }
}

/* ---------- parser ---------- */

static void process_at(char *line)
{
    /* Anything that is not AT+... (incl. bare "AT") is unsupported */
    if (strncmp(line, "AT+", 3) != 0) {
        warn_unk();
        return;
    }

    char *body = line + 3;
    char *eq = strchr(body, '=');
    char *qm = strchr(body, '?');

    char name[16] = {0};
    const char *arg = NULL;
    char op = 0;        /* '=' set, '?' query, 'F' format query (?=), 'N' execute */
    bool is_q = false;

    if (qm && (!eq || qm < eq)) {
        size_t nlen = qm - body;
        if (nlen >= sizeof(name)) nlen = sizeof(name) - 1;
        memcpy(name, body, nlen);
        name[nlen] = '\0';
        op = (qm[1] == '=') ? 'F' : '?';
    } else if (eq) {
        size_t nlen = eq - body;
        if (nlen >= sizeof(name)) nlen = sizeof(name) - 1;
        memcpy(name, body, nlen);
        name[nlen] = '\0';
        arg = eq + 1;
        op = '=';
    } else {
        strncpy(name, body, sizeof(name) - 1);
        op = 'N';
    }

    if (name[0] == 'Q') {
        is_q = true;
        memmove(name, name + 1, strlen(name + 1) + 1);
    }

    /* Format query (AT+XXX=?) is no longer supported */
    if (op == 'F') { warn_unk(); return; }

    if      (strcmp(name, "PSK") == 0)      cmd_psk(arg, op);
    else if (strcmp(name, "DEVID") == 0)    cmd_devid(arg, op);
    else if (strcmp(name, "RADIO") == 0)    cmd_radio(arg, op);
    else if (strcmp(name, "BATT") == 0)     cmd_batt(op);
    else if (strcmp(name, "EPOCHADD") == 0 && op == 'N') cmd_epochadd();
    else if (strcmp(name, "CONT") == 0 && (op == '?' || op == 'N')) cmd_cont();
    else if (strcmp(name, "TEST") == 0 && op == 'N') cmd_test();
    else if (strcmp(name, "SENDPWR") == 0 && op == 'N') cmd_sendpwr();
    else if (strcmp(name, "CHSTAT") == 0)   cmd_chstat(arg, is_q);
    else if (strcmp(name, "CHPWR") == 0)    cmd_chpwr(arg, is_q);
    else if (strcmp(name, "LAMP") == 0)     cmd_lamp(arg, is_q);
    else if (strcmp(name, "PRELOAD") == 0)  cmd_preload(arg, op);
    else if (strcmp(name, "PRESAVE") == 0)  cmd_presave(arg, op);
    else if (strcmp(name, "SCAN") == 0 && op == 'N') cmd_scan();
    else warn_unk();
}

/* ---------- AT task ---------- */

static void at_task(void *pvParameter)
{
    char line[128];
    int idx = 0;
    uint8_t c;

    /* Banner goes to the debug terminal only — bytes sent to the HMI must
     * be valid 0xFF-terminated control commands. */
    ESP_LOGI(TAG, "AT command interface ready on UART1 (IO3 TX / IO4 RX, 115200 8N1)");

    while (1) {
        int n = uart_read_bytes(AT_UART_NUM, &c, 1, 20 / portTICK_PERIOD_MS);
        if (n <= 0) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (idx > 0) {
                line[idx] = '\0';
                ESP_LOGI(TAG, "UART1 RX: %s", line);
                process_at(line);
                idx = 0;
            }
        } else if (c == 0x7F || c == 0x08) {
            if (idx > 0) idx--;
        } else if (c >= 0x20 && c < 0x7F && idx < (int)sizeof(line) - 1) {
            line[idx++] = (char)c;   /* no local echo: the peer is the HMI */
        }
        /* everything else (incl. 0xFF) is ignored */
    }
}

/* Initialize the external AT port: UART1, IO3=TX, IO4=RX, 115200 8N1 */
static void uart1_init(void)
{
    uart_config_t uart_config = {
        .baud_rate  = AT_UART_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(AT_UART_NUM, AT_UART_RX_BUF, AT_UART_TX_BUF, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(AT_UART_NUM, &uart_config));
    ESP_ERROR_CHECK(uart_set_pin(AT_UART_NUM, AT_UART_TX_GPIO, AT_UART_RX_GPIO,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
}

void at_cmd_start(device_cfg_t *cfg, portMUX_TYPE *lock)
{
    s_cfg = cfg;
    s_lock = lock;
    uart1_init();
    xTaskCreate(at_task, "at_task", 4096, NULL, 3, NULL);
}
