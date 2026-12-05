#include "at_cmd.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static device_cfg_t *s_cfg = NULL;
static portMUX_TYPE *s_lock = NULL;
static at_test_send_fn s_test_send = NULL;
static at_cfg_changed_fn s_cfg_changed = NULL;

void at_cmd_set_test_sender(at_test_send_fn fn)
{
    s_test_send = fn;
}

void at_cmd_set_cfg_changed_cb(at_cfg_changed_fn fn)
{
    s_cfg_changed = fn;
}

/* Notify main to rebuild the pre-computed frame cache.
 * Called OUTSIDE the critical section, in AT task context. */
static void notify_cfg_changed(void)
{
    if (s_cfg_changed) s_cfg_changed();
}

/* ---------- helpers ---------- */

static void resp(const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
    fputs("\r\n", stdout);
    fflush(stdout);
}

static void resp_ok(void)      { resp("OK"); }
static void resp_err(void)     { resp("+CME ERROR: Parameter NG"); resp("ERROR"); }
static void resp_unknown(void) { resp("ERROR"); }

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

static void cmd_devid(const char *arg, char op, bool fmt)
{
    if (op == '=' && !fmt) {
        int v = parse_int(arg);
        if (v < 0 || v > 15) { resp_err(); return; }
        portENTER_CRITICAL(s_lock);
        s_cfg->devid = (uint8_t)v;
        portEXIT_CRITICAL(s_lock);
        notify_cfg_changed();
        resp_ok();
    } else if (op == '?' && !fmt) {
        portENTER_CRITICAL(s_lock);
        int v = s_cfg->devid;
        portEXIT_CRITICAL(s_lock);
        resp("+DEVID: %d", v);
        resp_ok();
    } else if (fmt) {
        resp("+DEVID: FORMAT=uint, RANGE=0-15");
        resp_ok();
    } else {
        resp_unknown();
    }
}

/* AT+RADIO=<freq>,<ch> — freq and channel are locked together:
 * both must be given and the combination must be valid, otherwise NG.
 *   AT+RADIO?  → +RADIO: <freq>,<ch>
 *   AT+RADIO=? → format description */
static void cmd_radio(const char *arg, char op, bool fmt)
{
    if (op == '=' && !fmt) {
        char freq_s[8], ch_s[8];
        if (arg == NULL || sscanf(arg, "%7[^,],%7s", freq_s, ch_s) != 2) { resp_err(); return; }
        int freq = parse_int(freq_s);
        int ch = parse_int(ch_s);
        if (!is_valid_freq_ch(freq, ch)) { resp_err(); return; }
        portENTER_CRITICAL(s_lock);
        s_cfg->freq = (uint8_t)freq;
        s_cfg->wifi_ch = (uint8_t)ch;
        portEXIT_CRITICAL(s_lock);
        notify_cfg_changed();
        resp_ok();
    } else if (op == '?' && !fmt) {
        portENTER_CRITICAL(s_lock);
        int f = s_cfg->freq, c = s_cfg->wifi_ch;
        portEXIT_CRITICAL(s_lock);
        resp("+RADIO: %d,%d", f, c);
        resp_ok();
    } else if (fmt) {
        resp("+RADIO: FREQ=24|5, CH=24GHz:1-13, 5GHz:36,40,44,48,149,153,157,161,165");
        resp_ok();
    } else {
        resp_unknown();
    }
}

/* AT+BATT? — query battery level as percentage 1-100.
 * ADC reading not implemented yet; always returns 100.
 * AT+BATT=? — format query. */
static void cmd_batt(char op, bool fmt)
{
    if (op == '?' && !fmt) {
        resp("+BATT: 100");
        resp_ok();
    } else if (fmt) {
        resp("+BATT: FORMAT=uint, RANGE=1-100");
        resp_ok();
    } else {
        resp_unknown();
    }
}

static void cmd_epochadd(void)
{
    portENTER_CRITICAL(s_lock);
    s_cfg->epoch++;
    uint32_t v = s_cfg->epoch;
    portEXIT_CRITICAL(s_lock);
    notify_cfg_changed();
    resp("+EPOCH: %lu", (unsigned long)v);
    resp_ok();
}

static void cmd_cont(void)
{
    portENTER_CRITICAL(s_lock);
    uint32_t ep = s_cfg->epoch;
    uint8_t cnt = s_cfg->counter;
    portEXIT_CRITICAL(s_lock);
    resp("+CONT: %lu, %d", (unsigned long)ep, cnt);
    resp_ok();
}

static void cmd_test(void)
{
    bool runout, chan_off;

    /* Critical section: only read state for the checks */
    portENTER_CRITICAL(s_lock);
    runout = ((s_cfg->epoch & 0xFFF) == 0xFFF && s_cfg->counter == 0xFF);
    chan_off = true;
    for (int i = 0; i < NUM_CHANNELS; i++) {
        if (s_cfg->ch[i].onoff) { chan_off = false; break; }
    }
    portEXIT_CRITICAL(s_lock);

    if (runout) {
        resp("+TEST: FAIL, counter runout");
        resp_ok();
        return;
    }
    if (chan_off) {
        resp("+TEST: FAIL, channel off");
        resp_ok();
        return;
    }

    /* Outside the critical section: send the pre-built cached frame.
     * The callback also increments counter and rebuilds the cache. */
    int sent = s_test_send ? s_test_send() : -1;
    if (sent > 0) {
        resp("+TEST: PASS");
    } else {
        resp("+TEST: FAIL, send error");
    }
    resp_ok();
}

static void cmd_chstat(const char *arg, bool fmt, bool query)
{
    if (fmt) {
        resp("+CHSTAT: CH=A-E, ON/OFF=0/1");
        resp_ok();
        return;
    }
    if (query) {
        /* AT+QCHSTAT=<ch> */
        if (arg == NULL || strlen(arg) != 1) { resp_err(); return; }
        int idx = parse_ch_letter(arg[0]);
        if (idx < 0) { resp_err(); return; }
        portENTER_CRITICAL(s_lock);
        int onoff = s_cfg->ch[idx].onoff;
        portEXIT_CRITICAL(s_lock);
        resp("+QCHSTAT: %c,%d", 'A' + idx, onoff);
        resp_ok();
        return;
    }
    /* AT+CHSTAT=<ch>,<onoff> */
    char ch_s[8], onoff_s[8];
    if (arg == NULL || sscanf(arg, "%7[^,],%7s", ch_s, onoff_s) != 2) { resp_err(); return; }
    int idx = parse_ch_letter(ch_s[0]);
    if (idx < 0 || strlen(ch_s) != 1) { resp_err(); return; }
    int onoff = parse_int(onoff_s);
    if (onoff != 0 && onoff != 1) { resp_err(); return; }
    portENTER_CRITICAL(s_lock);
    s_cfg->ch[idx].onoff = (uint8_t)onoff;
    portEXIT_CRITICAL(s_lock);
    notify_cfg_changed();
    resp_ok();
}

static void cmd_chpwr(const char *arg, bool fmt, bool query)
{
    if (fmt) {
        resp("+CHPWR: CH=A-E, COARSE=0-15, FINE=0-2");
        resp_ok();
        return;
    }
    if (query) {
        /* AT+QCHPWR=<ch> */
        if (arg == NULL || strlen(arg) != 1) { resp_err(); return; }
        int idx = parse_ch_letter(arg[0]);
        if (idx < 0) { resp_err(); return; }
        portENTER_CRITICAL(s_lock);
        int c = s_cfg->ch[idx].coarse, f = s_cfg->ch[idx].fine;
        portEXIT_CRITICAL(s_lock);
        resp("+QCHPWR: %c,%d,%d", 'A' + idx, c, f);
        resp_ok();
        return;
    }
    /* AT+CHPWR=<ch>,<coarse>,<fine> */
    char ch_s[8];
    int coarse, fine;
    if (arg == NULL || sscanf(arg, "%7[^,],%d,%d", ch_s, &coarse, &fine) != 3) { resp_err(); return; }
    int idx = parse_ch_letter(ch_s[0]);
    if (idx < 0 || strlen(ch_s) != 1) { resp_err(); return; }
    if (coarse < 0 || coarse > 15 || fine < 0 || fine > 2) { resp_err(); return; }
    portENTER_CRITICAL(s_lock);
    s_cfg->ch[idx].coarse = (uint8_t)coarse;
    s_cfg->ch[idx].fine   = (uint8_t)fine;
    portEXIT_CRITICAL(s_lock);
    notify_cfg_changed();
    resp_ok();
}

static void cmd_gro(const char *arg, char op, bool fmt)
{
    if (op == '=' && !fmt) {
        int v = parse_int(arg);
        if (v != 0 && v != 1) { resp_err(); return; }
        portENTER_CRITICAL(s_lock);
        s_cfg->gro = (uint8_t)v;
        portEXIT_CRITICAL(s_lock);
        notify_cfg_changed();
        resp_ok();
    } else if (op == '?' && !fmt) {
        portENTER_CRITICAL(s_lock);
        int v = s_cfg->gro;
        portEXIT_CRITICAL(s_lock);
        resp("+GRO: %d", v);
        resp_ok();
    } else if (fmt) {
        resp("+GRO: bool");
        resp_ok();
    } else {
        resp_unknown();
    }
}

static void cmd_psk(const char *arg, char op)
{
    if (op == '=') {
        if (arg == NULL || !is_valid_base62(arg, PSK_LEN)) { resp_err(); return; }
        portENTER_CRITICAL(s_lock);
        memcpy(s_cfg->psk, arg, PSK_LEN);
        portEXIT_CRITICAL(s_lock);
        notify_cfg_changed();
        resp_ok();
    } else if (op == '?') {
        char s[PSK_LEN + 1];
        portENTER_CRITICAL(s_lock);
        memcpy(s, s_cfg->psk, PSK_LEN);
        portEXIT_CRITICAL(s_lock);
        s[PSK_LEN] = '\0';
        resp("+PSK: %s", s);
        resp_ok();
    } else if (op == 'F') {
        resp("+PSK: FORMAT=Base62, LEN=20, CHARSET=0-9A-Za-z");
        resp_ok();
    } else {
        resp_unknown();
    }
}

/* ---------- parser ---------- */

static void process_at(char *line)
{
    fputs("\r\n", stdout);

    if (strncmp(line, "AT+", 3) != 0) {
        if (strcmp(line, "AT") == 0) { resp_ok(); return; }
        resp_unknown();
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

    if      (strcmp(name, "PSK") == 0)      cmd_psk(arg, op);
    else if (strcmp(name, "DEVID") == 0)    cmd_devid(arg, op, op == 'F');
    else if (strcmp(name, "RADIO") == 0)    cmd_radio(arg, op, op == 'F');
    else if (strcmp(name, "BATT") == 0)     cmd_batt(op, op == 'F');
    else if (strcmp(name, "EPOCHADD") == 0 && op == 'N') cmd_epochadd();
    else if (strcmp(name, "CONT") == 0 && (op == '?' || op == 'N')) cmd_cont();
    else if (strcmp(name, "TEST") == 0 && op == 'N') cmd_test();
    else if (strcmp(name, "CHSTAT") == 0)   cmd_chstat(arg, op == 'F', is_q);
    else if (strcmp(name, "CHPWR") == 0)    cmd_chpwr(arg, op == 'F', is_q);
    else if (strcmp(name, "GRO") == 0)      cmd_gro(arg, op, op == 'F');
    else resp_unknown();

    fflush(stdout);
}

/* ---------- AT task ---------- */

static void at_task(void *pvParameter)
{
    char line[128];
    int idx = 0;

    resp("AT command interface ready");

    while (1) {
        int c = getchar();
        if (c == EOF) {
            vTaskDelay(10 / portTICK_PERIOD_MS);
            continue;
        }
        if (c == '\r' || c == '\n') {
            if (idx > 0) {
                line[idx] = '\0';
                process_at(line);
                idx = 0;
            }
        } else if (c == 0x7F || c == 0x08) {
            if (idx > 0) idx--;
        } else if (c >= 0x20 && c < 0x7F && idx < (int)sizeof(line) - 1) {
            line[idx++] = (char)c;
            putchar(c);
            fflush(stdout);
        }
    }
}

void at_cmd_start(device_cfg_t *cfg, portMUX_TYPE *lock)
{
    s_cfg = cfg;
    s_lock = lock;
    xTaskCreate(at_task, "at_task", 4096, NULL, 3, NULL);
}
