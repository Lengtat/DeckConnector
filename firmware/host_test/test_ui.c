#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unity.h>

#include "db_driver.h"
#include "icons.h"
#include "ui.h"

/* Every page in every state on every deck: nothing may be cut, and the pictures land in build/ui for review.
 */

static db_err_t no_write(const db_hid_io_t *io, const uint8_t *r, size_t len)
{
    (void)io;
    (void)r;
    (void)len;
    return DB_OK;
}

static db_err_t no_flush(const db_hid_io_t *io)
{
    (void)io;
    return DB_OK;
}

static db_err_t feature(const db_hid_io_t *io, uint8_t *buf, size_t len, size_t *out_len)
{
    (void)io;
    memset(buf + 1, 0, len - 1);
    *out_len = len;
    return DB_OK;
}

static db_err_t set_feature(const db_hid_io_t *io, const uint8_t *buf, size_t len)
{
    (void)io;
    (void)buf;
    (void)len;
    return DB_OK;
}

static const db_hid_io_t io = {no_write, no_flush, feature, set_feature, 1024};

static const struct {
    uint16_t pid;
    const char *name;
} decks[] = {{0x0084, "plus"}, {0x0080, "mk2"}, {0x008f, "xl"}, {0x009a, "neo"}, {0x0063, "mini"}};

#define N4 0x6602, 0x1001

static db_device_info_t open_vid(uint16_t vid, uint16_t pid)
{
    db_dev_t dev = {.io = &io, .driver = db_driver_find(vid, pid)};
    TEST_ASSERT_NOT_NULL(dev.driver);
    TEST_ASSERT_EQUAL_INT(DB_OK, dev.driver->open(&dev, vid, pid));
    return dev.info;
}

static db_device_info_t open_deck(uint16_t pid)
{
    return open_vid(0x0fd9, pid);
}

static ui_model_t base_model(void)
{
    ui_model_t md = {
        .now_us = 100000000,
        .controller = 1,
        .hosts = {2, 2, 1},
        .sources =
            {{.kind = 1, .via = UI_VIA_SATELLITE, .chosen = true, .label = "studio", .id = "satellite"},
             {.kind = 1, .via = UI_VIA_DOCK, .label = "192.168.1.16", .id = "192.168.1.16"},
             {.kind = 2, .via = UI_VIA_DOCK, .label = "DESKTOP-EXAMPLE", .id = "192.168.1.180"},
             {.kind = 0,
              .via = UI_VIA_SERVER,
              .label = "192.168.1.128:8765",
              .id = "ws://192.168.1.128:8765/x"},
             {.kind = 0,
              .via = UI_VIA_SERVER,
              .label = "192.168.1.128:8766",
              .id = "ws://192.168.1.128:8766/x"}},
        .source_count = 5,
        .lan_link = true,
        .lan_up = true,
        .lan_dhcp = true,
        .lan_cfg = {{192, 168, 1, 214}, {255, 255, 255, 0}, {192, 168, 1, 1}, {192, 168, 1, 1}},
        .wlan_chip = true,
        .wlan_up = true,
        .wlan_rssi = -67,
        .brightness = 100,
        .update_pct = -1,
        .menu_hold_ms = 2000,
        .setup_done = true,
        .from_deck = true};
    strcpy(md.menu_chord, "auto");
    strcpy(md.lan_ip, "192.168.1.214");
    strcpy(md.wlan_ip, "192.168.1.237");
    strcpy(md.wifi_ssid, "deckbridge");
    strcpy(md.ap_ssid, "deckbridge-a1b2c3");
    strcpy(md.ap_pass, "k3t9m2xq");
    strcpy(md.ap_ip, "192.168.4.1");
    strcpy(md.server_url, "ws://192.168.1.128:8765/deckbridge");
    strcpy(md.web_pass, "bench-pass-12");
    strcpy(md.fw, "v0.1.0-20-ge4fdacd-dirty");
    strcpy(md.wlan_fw, "3.0.10");
    md.ap_qr.size =
        29; /* a stand-in pattern: the host build has no QR encoder, the bench reads the real one */
    for (int i = 0; i < 29 * 29; i++) {
        md.ap_qr.bits[i / 8] |= (uint8_t)(((i * 7) % 3 == 0) << (i % 8));
    }
    return md;
}

/* The longest values the bridge allows, and the states that change texts. */
static ui_model_t variant(int v)
{
    ui_model_t md = base_model();
    switch (v) {
    case 1: /* long everything */
        strcpy(md.wifi_ssid, "FRITZ!Box 7590 XY Gast");
        strcpy(md.server_url, "ws://a-very-long-server-name.lab.example.com:65535/deckbridge/path/x");
        strcpy(md.web_pass, "bench-pass-12");
        strcpy(md.lan_ip, "255.255.255.255");
        strcpy(md.wlan_ip, "255.255.255.255");
        strcpy(md.ap_ssid, "deckbridge-ffffff");
        strcpy(md.ap_pass, "k3t9m2xq");
        strcpy(md.fw, "v10.20.300-4000-gabcdef0-dirty");
        strcpy(md.wlan_fw, "10.20.300");
        md.brightness = 100;
        md.controller = 2;
        md.sources[0].chosen = false;
        md.sources[2].chosen = true;
        strcpy(md.sources[2].label, "studio-pc-regie-links-2");
        strcpy(md.sources[1].label, "255.255.255.255");
        break;
    case 2: /* no network at all */
        md.lan_link = md.lan_up = md.wlan_up = false;
        md.wifi_ssid[0] = '\0';
        md.controller = 0;
        md.hosts[1] = md.hosts[2] = 0;
        md.source_count = 0;
        break;
    case 5: /* a board without LAN, its Wi-Fi not joined */
        md.no_lan = true;
        md.lan_link = md.lan_up = md.wlan_up = false;
        break;
    case 6: /* a board without a WLAN chip, no cable */
        md.no_wlan = true;
        md.wlan_chip = md.lan_link = md.lan_up = md.wlan_up = false;
        md.wifi_ssid[0] = '\0';
        break;
    case 4: /* Companion over Satellite chosen and away, WLAN lost: what the owner saw */
        md.sources[0].chosen = false;
        md.hosts[1] = 0;
        md.source_count = 0;
        md.wlan_up = false;
        strcpy(md.satellite, "wss://companion.lab.example.com/satellite");
        md.sat_failed = true;
        break;
    case 3: /* server chosen and away, nothing configured, no WLAN chip */
        md.controller = 0;
        md.sources[0].chosen = false;
        md.server_url[0] = '\0';
        md.wlan_chip = false;
        md.wlan_up = false;
        md.lan_dhcp = false;
        break;
    default:
        break;
    }
    return md;
}

static void save_ppm(const ui_canvas_t *c, const char *name)
{
    mkdir(UI_OUT, 0755);
    char path[256];
    snprintf(path, sizeof(path), UI_OUT "/%s.ppm", name);
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL(f);
    fprintf(f, "P6\n%u %u\n255\n", c->w, c->h);
    for (size_t i = 0; i < (size_t)c->w * c->h; i++) {
        const uint8_t *p = c->px + i * 3; /* the canvas holds B, G, R */
        fputc(p[2], f);
        fputc(p[1], f);
        fputc(p[0], f);
    }
    fclose(f);
}

static int cut_pages;

static void print_cut(const char *text, int room)
{
    printf("  \"%s\" in %d px\n", text, room);
}

static bool english;     /* the page under test is meant to be in English */
static int german_pages; /* English pages with an umlaut or ß left in a text */

/* An umlaut or ß, or one of the deck's common German words as a whole word. */
static bool german(const char *t)
{
    static const char *const words[] = {"und",       "nicht",       "Menü",    "starten", "getrennt",
                                        "Neustart",  "drehen",      "tippen",  "wartet",  "Helligkeit",
                                        "Passwort",  "schließen",   "Adresse", "Zurück",  "Fertig",
                                        "verbunden", "Werkszustand"};
    if (strstr(t, "ä") || strstr(t, "ö") || strstr(t, "ü") || strstr(t, "ß") || strstr(t, "Ä") ||
        strstr(t, "Ö") || strstr(t, "Ü")) {
        return true;
    }
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        size_t n = strlen(words[i]);
        for (const char *at = strstr(t, words[i]); at; at = strstr(at + 1, words[i])) {
            if ((at == t || !isalpha((unsigned char)at[-1])) && !isalpha((unsigned char)at[n])) {
                return true;
            }
        }
    }
    return false;
}

static void check_page(const db_device_info_t *dev, const ui_screen_t *sc, const char *name)
{
    for (int i = 0; english && i < UI_MAX_KEYS + UI_SEGMENTS; i++) {
        const char *texts[3];
        if (i < UI_MAX_KEYS) {
            texts[0] = sc->tiles[i].label, texts[1] = sc->tiles[i].value, texts[2] = sc->tiles[i].sub;
        } else {
            const ui_segment_t *g = &sc->seg[i - UI_MAX_KEYS];
            texts[0] = g->label, texts[1] = g->value, texts[2] = g->sub;
        }
        for (int k = 0; k < 3; k++) {
            if (german(texts[k])) {
                printf("German on %s: \"%s\"\n", name, texts[k]);
                german_pages++;
            }
        }
    }
    ui_canvas_t c = {dev->displays[0].width, dev->displays[0].height, NULL};
    c.px = calloc((size_t)c.w * c.h, 3);
    db_rect_t dirty[DB_MAX_TARGETS + UI_SEGMENTS];
    int before = ui_text_cuts;
    int n = ui_render(&c, dev, sc, NULL, dirty, DB_MAX_TARGETS + UI_SEGMENTS);
    TEST_ASSERT_GREATER_THAN_INT(0, n);
    save_ppm(&c, name);
    free(c.px);
    if (ui_text_cuts != before) { /* a text did not fit: the picture is in build/ui */
        printf("cut: %s\n", name);
        cut_pages++;
    }
}

static void test_no_page_cuts_a_text(void)
{
    static const ui_page_t pages[] = {PAGE_HOME,     PAGE_MAIN,        PAGE_LAN,
                                      PAGE_SETUP_AP, PAGE_WELCOME_NET, PAGE_SOURCES};
    static const char *const page_names[] = {"home", "menu", "lan", "setup_ap", "welcome_net", "sources"};
    for (size_t d = 0; d < sizeof(decks) / sizeof(decks[0]); d++) {
        db_device_info_t dev = open_deck(decks[d].pid);
        ui_layout_t l = ui_layout_of(&dev);
        for (int v = 0; v < 14; v++) { /* 0 to 6 in German, 7 to 13 the same in English */
            int k = v % 7;
            ui_model_t md = variant(k);
            md.english = english = v >= 7;
            for (size_t p = 0; p < sizeof(pages) / sizeof(pages[0]); p++) {
                for (int fixed = 0; fixed < (pages[p] == PAGE_LAN ? 2 : 1); fixed++) {
                    ui_menu_t m = {.page = pages[p], .confirm_key = -1, .lan_dhcp = !fixed};
                    memcpy(m.octets, md.lan_cfg, sizeof(m.octets));
                    ui_screen_t sc;
                    ui_menu_screen(&m, &md, &l, &sc);
                    char name[64];
                    snprintf(name, sizeof(name), "%s_%s%s_%d", decks[d].name, page_names[p],
                             fixed ? "_fixed" : "", v);
                    check_page(&dev, &sc, name);
                }
            }
            ui_menu_t m = {.page = PAGE_HOME, .confirm_key = 1, .confirm_until = md.now_us + 1};
            ui_screen_t asking; /* the second host waits for its second tap */
            ui_menu_screen(&m, &md, &l, &asking);
            char asked[64];
            snprintf(asked, sizeof(asked), "%s_asking_%d", decks[d].name, v);
            check_page(&dev, &asking, asked);
            m.confirm_key = -1;
            md.setup_done = false;
            ui_screen_t sc;
            ui_menu_screen(&m, &md, &l, &sc);
            char name[64];
            snprintf(name, sizeof(name), "%s_welcome_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            strcpy(md.request, "192.168.1.255");
            strcpy(md.request_name, k == 1 ? "studio-pc-regie-links-2" : "DESKTOP-EXAMPLE");
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_request_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            md.request[0] = '\0';
            strcpy(md.offer_name, k == 1 ? "studio-pc-regie-links-2" : "studio");
            strcpy(md.offer_addr, k == 1 ? "255.255.255.255:65535" : "192.168.1.15:16622");
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_offer_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            md.offer_addr[0] = '\0';
            md.show_pass = true;
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_password_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            strcpy(md.ca_fp, "1A2B 3C4D 5E6F 7A8B");
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_ca_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            for (int t = 0; md.web_pass[0] && t < UI_MAX_KEYS;
                 t++) { /* a download must not show the password */
                TEST_ASSERT_NULL(strstr(sc.tiles[t].value, md.web_pass));
            }
            md.ca_fp[0] = '\0';
            md.show_pass = false;
            md.show_matter = true;
            strcpy(md.matter_code, "3497-011-2332");
            md.matter_qr.size = 25;
            memset(md.matter_qr.bits, 0xa5, sizeof(md.matter_qr.bits));
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_matter_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            md.show_matter = false;
            md.reset_ask = true;
            for (int again = 0; again < 2; again++) {
                m.confirm_key = again ? 1 : -1;
                ui_menu_screen(&m, &md, &l, &sc);
                snprintf(name, sizeof(name), "%s_reset%s_%d", decks[d].name, again ? "_again" : "", v);
                check_page(&dev, &sc, name);
            }
            m.confirm_key = -1;
            md.reset_ask = false;
            strcpy(md.login_ip,
                   k == 1 ? "255.255.255.255" : "192.168.1.42"); /* db_ui cuts the label to 20 characters */
            strcpy(md.login_who, k == 1 ? "Android · Samsung In" : "iPhone · Safari");
            strcpy(md.login_mac, k == 2 ? "" : "aa:bb:cc:dd:ee:ff");
            strcpy(md.login_name, k == 1 ? "studio-pc-regie-links-2" : (k == 3 ? "" : "iPhone-von-Anna"));
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_login_request_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            md.login_ip[0] = '\0';
            md.source_count = 0; /* a new deck: nobody connected yet */
            md.menu_hold_ms = k == 1 ? 2500 : 2000;
            strcpy(md.menu_chord, k == 2 ? "keys" : (k == 3 ? "off" : "auto"));
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_new_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            md.setup_step = 3; /* the web wizard runs and the deck offers its one-time login */
            md.login_qr = md.ap_qr;
            strcpy(md.login_token, "0123456789abcdef");
            ui_menu_screen(&m, &md, &l, &sc);
            snprintf(name, sizeof(name), "%s_wizard_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
            md.update_pct = 100;
            md.update_wlan = true;
            ui_update_screen(&md, &l, &sc);
            snprintf(name, sizeof(name), "%s_update_%d", decks[d].name, v);
            check_page(&dev, &sc, name);
        }
    }
    english = false;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, cut_pages, "pages with a cut text, see above");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, german_pages, "German left on an English deck, see above");
}

static bool press(ui_menu_t *m, const ui_model_t *md, const ui_layout_t *l, uint8_t key, ui_action_t *act)
{
    db_input_t down = {.kind = DB_INPUT_KEY_DOWN, .index = key};
    db_input_t up = {.kind = DB_INPUT_KEY_UP, .index = key};
    ui_menu_input(m, md, l, &down, act);
    return ui_menu_input(m, md, l, &up, act);
}

/* The question was drawn, and its Accept counts by now. */
static void asked(ui_menu_t *m, ui_model_t *md)
{
    ui_menu_armed(m, md);
    md->now_us += UI_ARM_US;
}

static void test_neo_keeps_brightness_and_password(void)
{
    db_device_info_t dev = open_deck(0x009a);
    ui_layout_t l = ui_layout_of(&dev);
    TEST_ASSERT_EQUAL_UINT8(2, l.rows);
    ui_model_t md = base_model();
    md.brightness = 90;
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_action_t act;
    press(&m, &md, &l, 6, &act); /* home, bottom row, third key: one step up, past 100 back to 20 */
    TEST_ASSERT_EQUAL_INT(UI_DO_BRIGHTNESS, act.what);
    TEST_ASSERT_EQUAL_INT(10, act.value);
    md.brightness = 100;
    press(&m, &md, &l, 6, &act);
    TEST_ASSERT_EQUAL_INT(-80, act.value);
    ui_screen_t sc;
    m.page = PAGE_MAIN;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING(md.web_pass, sc.tiles[6].value);
    dev = open_vid(N4); /* two rows too: its knobs have no strip to say what they do */
    l = ui_layout_of(&dev);
    m.page = PAGE_HOME;
    md.brightness = 90;
    press(&m, &md, &l, 7, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_BRIGHTNESS, act.what);
    m.page = PAGE_MAIN;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING(md.web_pass, sc.tiles[7].value);
}

static void test_flows_on_the_plus(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    TEST_ASSERT_EQUAL_UINT8(4, l.cols);
    TEST_ASSERT_EQUAL_UINT8(2, l.rows);
    TEST_ASSERT_TRUE(l.strip);
    ui_model_t md = base_model();
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_action_t act;
    ui_screen_t sc;
    ui_menu_screen(&m, &md, &l, &sc); /* the chosen host first, then the next, then "Alle" for five */
    TEST_ASSERT_EQUAL_STRING("studio", sc.tiles[0].value);
    TEST_ASSERT_EQUAL_STRING("Satellite", sc.tiles[0].sub);
    TEST_ASSERT_TRUE(sc.tiles[0].active);
    TEST_ASSERT_EQUAL_STRING("Alle", sc.tiles[2].label);

    press(&m, &md, &l, 1, &act); /* home: the first tap only asks */
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_SOURCE, act.what);
    TEST_ASSERT_EQUAL_INT(1, act.value);

    press(&m, &md, &l, 2, &act); /* "Alle": a page of its own, then one tap picks */
    TEST_ASSERT_EQUAL_INT(PAGE_SOURCES, m.page);
    press(&m, &md, &l, 4, &act); /* key 3 is "Zurück", so the fourth host sits on key 4 */
    TEST_ASSERT_EQUAL_INT(UI_DO_SOURCE, act.what);
    TEST_ASSERT_EQUAL_INT(3, act.value);
    TEST_ASSERT_EQUAL_INT(PAGE_HOME, m.page);

    md.sources[0].chosen = false; /* the chosen program is away: an amber key says so, and does nothing */
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("getrennt", sc.tiles[0].value);
    press(&m, &md, &l, 0, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    md.sources[0].chosen = true;

    press(&m, &md, &l, 3, &act); /* menu */
    TEST_ASSERT_TRUE(ui_menu_open(&m));
    db_input_t turn = {.kind = DB_INPUT_ENCODER_TURN, .index = 0, .value = -2};
    ui_menu_input(&m, &md, &l, &turn, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_BRIGHTNESS, act.what);
    TEST_ASSERT_EQUAL_INT(-10, act.value);
    ui_menu_screen(&m, &md, &l, &sc); /* no hosts in the menu: they are on the home screen */
    for (int k = 1; k < 3; k++) {
        TEST_ASSERT_EQUAL_INT(TILE_NONE, sc.tiles[k].kind);
    }
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    press(&m, &md, &l, 3, &act); /* the menu key closes it */
    TEST_ASSERT_FALSE(ui_menu_open(&m));

    ui_menu_open_main(&m, md.now_us); /* the chord's release must not close it again */
    db_input_t release = {.kind = DB_INPUT_ENCODER_UP, .index = 3};
    ui_menu_input(&m, &md, &l, &release, &act);
    TEST_ASSERT_TRUE(ui_menu_open(&m));

    press(&m, &md, &l, 7, &act); /* restart asks first */
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    press(&m, &md, &l, 7, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_RESTART, act.what);

    ui_menu_open_main(&m, md.now_us);
    press(&m, &md, &l, 4, &act); /* LAN editor: switch to fixed, change a number, save */
    TEST_ASSERT_EQUAL_INT(PAGE_LAN, m.page);
    press(&m, &md, &l, 5, &act);
    db_input_t up = {.kind = DB_INPUT_ENCODER_TURN, .index = 3, .value = 1};
    ui_menu_input(&m, &md, &l, &up, &act);
    press(&m, &md, &l, 7, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_SAVE_LAN, act.what);
    TEST_ASSERT_FALSE(act.dhcp);
    TEST_ASSERT_EQUAL_UINT8(215, act.octets[0][3]);
}

/* The language key, the keys of the waiting home screen, and the light in the menu. */
static void test_menu_language_waiting_home_and_light(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = variant(4);
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_action_t act;
    ui_screen_t sc;
    md.sat_failed = false; /* just started: still trying */
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("Warte auf Companion", sc.seg[1].value);
    md.sat_failed = true;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("Companion nicht erreichbar", sc.seg[1].value);
    TEST_ASSERT_NOT_NULL(strstr(sc.seg[1].sub, md.satellite));
    press(&m, &md, &l, 5, &act); /* WLAN lost: its key starts the setup WLAN */
    TEST_ASSERT_EQUAL_INT(UI_DO_AP_START, act.what);
    TEST_ASSERT_EQUAL_INT(PAGE_SETUP_AP, m.page);
    m.page = PAGE_HOME;
    md.from_deck = false; /* a press over the API must not put the password where a token reads the picture */
    press(&m, &md, &l, 6, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    md.from_deck = true;
    press(&m, &md, &l, 6, &act); /* Web: address and password */
    TEST_ASSERT_EQUAL_INT(UI_DO_SHOW_PASSWORD, act.what);
    press(&m, &md, &l, 4, &act); /* LAN from home goes back home */
    TEST_ASSERT_EQUAL_INT(PAGE_LAN, m.page);
    press(&m, &md, &l, 4, &act);
    TEST_ASSERT_EQUAL_INT(PAGE_HOME, m.page);

    TEST_ASSERT_EQUAL_INT(5, ui_light(false, 5)); /* home: the brightness as set */
    TEST_ASSERT_EQUAL_INT(20, ui_light(true, 0)); /* the menu: at least 20 % */
    TEST_ASSERT_EQUAL_INT(60, ui_light(true, 60));
    TEST_ASSERT_EQUAL_INT(10, ui_after_menu(20, 10, false, 80)); /* raised for the menu only: 10 back */
    TEST_ASSERT_EQUAL_INT(-1, ui_after_menu(60, 60, false, 80)); /* the menu did not change it */
    TEST_ASSERT_EQUAL_INT(-1, ui_after_menu(20, -1, false, 80)); /* nobody had set one */
    TEST_ASSERT_EQUAL_INT(5, ui_after_menu(20, 10, true, 5));    /* turned to 5 in the menu: 5 stays */
    TEST_ASSERT_EQUAL_INT(-1, ui_after_menu(40, 10, true, 40));  /* turned to 40: the deck has it already */
    ui_menu_open_main(&m, md.now_us);
    press(&m, &md, &l, 0, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_LANG, act.what);
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("English", sc.tiles[0].label); /* names the language it switches to */
    md.english = true;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("Deutsch", sc.tiles[0].label);
    TEST_ASSERT_EQUAL_STRING("Menu", sc.tiles[3].label);
}

static void test_flows_without_encoders(void)
{
    db_device_info_t dev = open_deck(0x0080);
    ui_layout_t l = ui_layout_of(&dev);
    TEST_ASSERT_EQUAL_UINT8(5, l.cols);
    TEST_ASSERT_EQUAL_UINT8(3, l.rows);
    TEST_ASSERT_FALSE(l.strip);
    ui_model_t md = base_model();
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_action_t act;
    press(&m, &md, &l, 11, &act); /* brightness keys in the bottom row */
    TEST_ASSERT_EQUAL_INT(UI_DO_BRIGHTNESS, act.what);
    TEST_ASSERT_EQUAL_INT(10, act.value);
    press(&m, &md, &l, 4, &act); /* the menu sits top right on every deck */
    TEST_ASSERT_TRUE(ui_menu_open(&m));
    press(&m, &md, &l, 4, &act);
    TEST_ASSERT_FALSE(ui_menu_open(&m));
}

static void test_menu_chord_on_every_deck(void)
{
    for (size_t i = 0; i < sizeof(decks) / sizeof(decks[0]); i++) {
        db_device_info_t dev = open_deck(decks[i].pid);
        ui_layout_t l = ui_layout_of(&dev);
        bool enc;
        int last;
        TEST_ASSERT_TRUE(ui_menu_chord("auto", &l, &enc, &last));
        TEST_ASSERT_EQUAL(dev.encoder_count >= 2, enc);
        TEST_ASSERT_EQUAL((enc ? dev.encoder_count : db_device_image_keys(&dev)) - 1, last);
        TEST_ASSERT_TRUE(ui_menu_chord("encoders", &l, &enc, &last));
        TEST_ASSERT_EQUAL(dev.encoder_count >= 2, enc);
        TEST_ASSERT_TRUE(ui_menu_chord("keys", &l, &enc, &last));
        TEST_ASSERT_FALSE(enc);
        TEST_ASSERT_EQUAL(db_device_image_keys(&dev) - 1, last);
        TEST_ASSERT_FALSE(ui_menu_chord("off", &l, &enc, &last));
    }
}

/* Knob presses of the N4, the 293S's side keys and every AKP153 key report no release: they cannot be held.
 */
static void test_menu_chord_only_on_controls_that_can_be_held(void)
{
    const struct {
        uint16_t vid, pid;
        const char *chord;
        bool any, enc;
        int last;
    } cases[] = {
        {0x6602, 0x1001, "auto", true, false, 9}, /* N4: corner keys, not the knobs */
        {0x6602, 0x1001, "encoders", true, false, 9}, {0x5548, 0x6674, "auto", false, false, 0}, /* AKP153 */
        {0x6603, 0x1014, "keys", true, false, 16}, /* HSV 293S: the right column reports only presses */
        {0x6603, 0x1003, "auto", true, true, 2},   /* N3: knob presses do report their release */
        {0x6603, 0x1005, "auto", true, false, 14}, /* 293V3 */
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        db_dev_t dev = {.io = &io, .driver = db_driver_find(cases[i].vid, cases[i].pid)};
        TEST_ASSERT_EQUAL_INT(DB_OK, dev.driver->open(&dev, cases[i].vid, cases[i].pid));
        ui_layout_t l = ui_layout_of(&dev.info);
        bool enc = false;
        int last = 0;
        TEST_ASSERT_EQUAL_MESSAGE(cases[i].any, ui_menu_chord(cases[i].chord, &l, &enc, &last),
                                  dev.info.model);
        if (cases[i].any) {
            TEST_ASSERT_EQUAL_MESSAGE(cases[i].enc, enc, dev.info.model);
            TEST_ASSERT_EQUAL_INT_MESSAGE(cases[i].last, last, dev.info.model);
        }
    }
}

static void test_welcome(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    md.setup_done = false;
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_action_t act;
    press(&m, &md, &l, 1, &act); /* first start: one tap picks, no confirm */
    TEST_ASSERT_EQUAL_INT(UI_DO_SOURCE, act.what);
    TEST_ASSERT_EQUAL_INT(PAGE_WELCOME_NET, m.page);
    press(&m, &md, &l, 3, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_SETUP_DONE, act.what);
    TEST_ASSERT_EQUAL_INT(PAGE_HOME, m.page);
}

/* The setup WLAN, also one that started by itself, shows its password instead of the home page; closing it
 * goes back there. */
static void test_a_running_setup_wlan_shows_on_the_deck(void)
{
    db_device_info_t dev = open_deck(0x0080);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    md.ap_on = true;
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_screen_t sc;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING(md.ap_pass, sc.tiles[1].value);
    ui_action_t act;
    press(&m, &md, &l, (uint8_t)(l.cols + 1), &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_AP_STOP, act.what);
    TEST_ASSERT_EQUAL_INT(PAGE_HOME, m.page);
}

static void test_the_pairing_code_is_hidden_from_api_keys(void)
{
    db_device_info_t dev = open_deck(0x0080);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_screen_t sc;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_FALSE(sc.secret);
    strcpy(md.pair[0].code, "123456");
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_TRUE(sc.secret);
}

static void test_two_waiting_hosts_show_both_codes_and_the_neo_keeps_its_brightness_key(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    strcpy(md.pair[0].code, "111111");
    strcpy(md.pair[0].host, "10.0.0.1:8765");
    strcpy(md.pair[1].code, "222222");
    strcpy(md.pair[1].host, "10.0.0.2:8765");
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_screen_t sc;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("111111", sc.tiles[0].value);
    TEST_ASSERT_EQUAL_STRING("10.0.0.1:8765", sc.tiles[0].sub);
    TEST_ASSERT_EQUAL_STRING("222222", sc.tiles[1].value);
    TEST_ASSERT_EQUAL_STRING("222222", sc.seg[2].value);
    TEST_ASSERT_EQUAL_STRING("10.0.0.2:8765", sc.seg[2].sub);

    dev = open_deck(0x009a); /* while a host draws, the code is on a free key of the menu */
    l = ui_layout_of(&dev);
    md.pair[1].code[0] = '\0';
    m.page = PAGE_MAIN;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("111111", sc.tiles[2].value);
    ui_action_t act;
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_BRIGHTNESS, act.what);
}

static void test_setup_shows_the_login_code_and_the_wizard_step(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    md.setup_done = false;
    md.login_qr = md.ap_qr;
    strcpy(md.login_token, "0123456789abcdef");
    md.setup_step = 3;
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    static ui_screen_t sc;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_INT(TILE_QR, sc.tiles[l.cols + 2].kind);
    TEST_ASSERT_EQUAL_STRING("0123456789abcdef", sc.tiles[l.cols + 2].value);
    TEST_ASSERT_EQUAL_STRING("2/5",
                             sc.tiles[2 * l.cols - 1].value); /* the page's numbers: 3 is its password step */
    md.setup_step = 6;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("5/5", sc.tiles[2 * l.cols - 1].value);
    md.login_qr.size = 0;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_NOT_EQUAL_INT(TILE_QR, sc.tiles[l.cols + 2].kind);
}

/* No web UI: a new deck shows its address and the menu chord, the first host draws by itself, and a Companion
 * found over mDNS is taken with one key. */
static void test_without_the_web_ui(void)
{
    for (size_t d = 0; d < sizeof(decks) / sizeof(decks[0]); d++) {
        db_device_info_t dev = open_deck(decks[d].pid);
        ui_layout_t l = ui_layout_of(&dev);
        ui_model_t md = base_model();
        md.setup_done = false;
        md.source_count = 0;
        ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
        ui_screen_t sc;
        ui_menu_screen(&m, &md, &l, &sc);
        bool address = false;
        bool chord = false;
        for (int i = 0; i < UI_SEGMENTS; i++) {
            address |= strcmp(sc.seg[i].value, "192.168.1.214") == 0;
            chord |= strstr(sc.seg[i].value, "1 + ") || strstr(sc.seg[i].value, "Ecken");
        }
        for (int i = 0; i < UI_MAX_KEYS; i++) {
            address |= strcmp(sc.tiles[i].value, "192.168.1.214") == 0;
            chord |= strstr(sc.tiles[i].value, "1 + ") || strstr(sc.tiles[i].value, "Ecken");
        }
        TEST_ASSERT_TRUE_MESSAGE(address, decks[d].name);
        TEST_ASSERT_TRUE_MESSAGE(chord, decks[d].name);
        ui_action_t act;
        TEST_ASSERT_FALSE(ui_first_source(&md, &act)); /* nobody there yet */
        md.source_count = 1;                           /* the Elgato App or Companion connects */
        md.picked = true;
        TEST_ASSERT_FALSE(ui_first_source(&md, &act)); /* a choice made before stays, e.g. a re-run setup */
        md.picked = false;
        TEST_ASSERT_TRUE(ui_first_source(&md, &act));
        TEST_ASSERT_EQUAL_INT(UI_DO_SOURCE, act.what);
        TEST_ASSERT_EQUAL_INT(0, act.value);
        md.setup_done = true; /* chosen once: later hosts are picked on the deck */
        TEST_ASSERT_FALSE(ui_first_source(&md, &act));

        md.setup_done = false;
        strcpy(md.offer_name, "studio");
        strcpy(md.offer_addr, "192.168.1.15:16622");
        TEST_ASSERT_FALSE(ui_first_source(&md, &act)); /* the offer comes first */
        ui_menu_screen(&m, &md, &l, &sc);
        TEST_ASSERT_EQUAL_STRING("studio", sc.tiles[0].value);
        asked(&m, &md);
        press(&m, &md, &l, 1, &act);
        TEST_ASSERT_EQUAL_INT(UI_DO_OFFER, act.what);
        TEST_ASSERT_EQUAL_INT(1, act.value);
        press(&m, &md, &l, 2, &act);
        TEST_ASSERT_EQUAL_INT(UI_DO_OFFER, act.what);
        TEST_ASSERT_EQUAL_INT(0, act.value);
        md.offer_addr[0] = '\0';
        md.request[0] = '\0';
        strcpy(md.request, "192.168.1.77"); /* a pairing request still comes before an offer */
        strcpy(md.offer_addr, "192.168.1.15:16622");
        asked(&m, &md);
        press(&m, &md, &l, 1, &act);
        TEST_ASSERT_EQUAL_INT(UI_DO_ANSWER, act.what);
        md.request[0] = '\0';
        md.offer_asked = true; /* Companion's Discover asked: it covers any page, a host's picture too */
        m.page = PAGE_MAIN;
        ui_menu_screen(&m, &md, &l, &sc);
        TEST_ASSERT_EQUAL_STRING("studio", sc.tiles[0].value);
        asked(&m, &md);
        press(&m, &md, &l, 1, &act);
        TEST_ASSERT_EQUAL_INT(UI_DO_OFFER, act.what);
        TEST_ASSERT_EQUAL_INT(1, act.value);
        md.offer_asked = false;
        md.offer_addr[0] = '\0';
        m.page = PAGE_HOME;
    }
}

static void test_password_and_reset_pages(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    ui_menu_t m = {.page = PAGE_MAIN, .confirm_key = -1};
    ui_action_t act;
    md.show_pass = true;
    press(&m, &md, &l, 5, &act); /* any key hides the password */
    TEST_ASSERT_EQUAL_INT(UI_DO_HIDE_PASSWORD, act.what);
    TEST_ASSERT_EQUAL_INT(PAGE_MAIN, m.page);
    md.show_pass = false;
    md.show_matter = true;
    press(&m, &md, &l, 5, &act); /* and the Matter code */
    TEST_ASSERT_EQUAL_INT(UI_DO_HIDE_PASSWORD, act.what);
    TEST_ASSERT_EQUAL_INT(PAGE_MAIN, m.page);
    md.show_matter = false;

    md.reset_ask = true; /* comes first */
    md.from_deck = false;
    press(&m, &md, &l, 1, &act); /* sent over the API: nothing */
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    md.from_deck = true;
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    ui_screen_t sc;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("Nochmal tippen", sc.tiles[1].label);
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_RESET, act.what);
    press(&m, &md, &l, 3, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_CANCEL_RESET, act.what);
}

static void test_login_request_page(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    ui_menu_t m = {.page = PAGE_MAIN, .confirm_key = -1};
    ui_action_t act;
    strcpy(md.login_ip, "192.168.1.42");
    md.login_seq = 7;
    md.from_deck = false;
    press(&m, &md, &l, 1, &act); /* sent over the API: a control token must not let its own browser in */
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    md.show_pass = true; /* the login request comes first */
    md.from_deck = true;
    /* it came up over a host's keys this moment: a press on its way to the key below lets nobody in */
    db_input_t down = {.kind = DB_INPUT_KEY_DOWN, .index = 1};
    db_input_t up = {.kind = DB_INPUT_KEY_UP, .index = 1};
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    md.now_us += UI_ARM_US - 1;
    ui_menu_input(&m, &md, &l, &down, &act);
    md.now_us += 1; /* nor does a key that went down too early and comes up late */
    ui_menu_input(&m, &md, &l, &up, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_LOGIN, act.what);
    TEST_ASSERT_EQUAL_INT(1, act.value);
    md.login_seq = 8; /* the next request starts its own wait */
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    md.login_ip[0] = '\0'; /* and so does a host that takes the place of another under the finger */
    strcpy(md.request, "192.168.1.77");
    asked(&m, &md);
    strcpy(md.request, "192.168.1.78");
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    md.request[0] = '\0'; /* a key held on the menu below is no press on the question that came up */
    ui_menu_input(&m, &md, &l, &down, &act);
    strcpy(md.login_ip, "192.168.1.42");
    asked(&m, &md);
    ui_menu_input(&m, &md, &l, &up, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
    press(&m, &md, &l, 2, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_LOGIN, act.what);
    TEST_ASSERT_EQUAL_INT(0, act.value);
    TEST_ASSERT_EQUAL_INT(PAGE_MAIN, m.page);
    md.reset_ask = true; /* the reset question comes before it */
    press(&m, &md, &l, 1, &act);
    TEST_ASSERT_NOT_EQUAL(UI_DO_LOGIN, act.what);
}

/* A control token presses keys over the API: on the deck menu it may navigate, but not restart, reset, change
 * the network, open the setup WLAN or let a host in. */
static void test_simulated_presses_cannot_act_on_the_bridge(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    for (int deck = 0; deck < 2; deck++) {
        ui_model_t md = base_model();
        md.from_deck = deck;
        ui_menu_t m = {.page = PAGE_MAIN, .confirm_key = -1};
        ui_action_t act;
        press(&m, &md, &l, 7, &act); /* restart: two taps */
        press(&m, &md, &l, 7, &act);
        TEST_ASSERT_EQUAL_INT(deck ? UI_DO_RESTART : UI_DO_NOTHING, act.what);

        ui_menu_open_main(&m, md.now_us); /* restart held 5 s: factory reset */
        db_input_t down = {.kind = DB_INPUT_KEY_DOWN, .index = 7};
        db_input_t up = {.kind = DB_INPUT_KEY_UP, .index = 7};
        ui_menu_input(&m, &md, &l, &down, &act);
        md.now_us += 6000000;
        ui_menu_input(&m, &md, &l, &up, &act);
        TEST_ASSERT_EQUAL_INT(deck ? UI_DO_RESET : UI_DO_NOTHING, act.what);

        ui_menu_open_main(&m, md.now_us);
        press(&m, &md, &l, 5, &act); /* setup WLAN */
        TEST_ASSERT_EQUAL_INT(deck ? UI_DO_AP_START : UI_DO_NOTHING, act.what);
        TEST_ASSERT_EQUAL_INT(deck ? PAGE_SETUP_AP : PAGE_MAIN, m.page);
        md.ap_on = true;
        if (deck) {
            press(&m, &md, &l, (uint8_t)(l.cols + 1), &act);
            TEST_ASSERT_EQUAL_INT(UI_DO_AP_STOP, act.what);
        }
        m.page = PAGE_SETUP_AP;
        md.from_deck = false;
        press(&m, &md, &l, (uint8_t)(l.cols + 1), &act);
        TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
        md.from_deck = deck;
        md.ap_on = false;

        ui_menu_open_main(&m, md.now_us);
        press(&m, &md, &l, 4, &act); /* LAN: navigation works over the API too */
        TEST_ASSERT_EQUAL_INT(PAGE_LAN, m.page);
        press(&m, &md, &l, 5, &act);
        db_input_t turn = {.kind = DB_INPUT_ENCODER_TURN, .index = 3, .value = 1};
        ui_menu_input(&m, &md, &l, &turn, &act);
        press(&m, &md, &l, 7, &act);
        TEST_ASSERT_EQUAL_INT(deck ? UI_DO_SAVE_LAN : UI_DO_NOTHING, act.what);

        m.page = PAGE_HOME; /* a host asks to pair, a Companion is offered */
        strcpy(md.request, "192.168.1.77");
        asked(&m, &md);
        press(&m, &md, &l, 1, &act);
        TEST_ASSERT_EQUAL_INT(deck ? UI_DO_ANSWER : UI_DO_NOTHING, act.what);
        md.request[0] = '\0';
        strcpy(md.offer_name, "studio");
        strcpy(md.offer_addr, "192.168.1.15:16622");
        asked(&m, &md);
        press(&m, &md, &l, 1, &act);
        TEST_ASSERT_EQUAL_INT(deck ? UI_DO_OFFER : UI_DO_NOTHING, act.what);
        press(&m, &md, &l, 2, &act);
        TEST_ASSERT_EQUAL_INT(deck ? UI_DO_OFFER : UI_DO_NOTHING, act.what);
    }
}

/* A release of the restart key whose press came on another page must not count the uptime as held. */
static void test_restart_release_without_its_press(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    ui_menu_t m = {.page = PAGE_MAIN, .confirm_key = -1};
    ui_action_t act;
    m.keys_down = 1u << 7;
    db_input_t up = {.kind = DB_INPUT_KEY_UP, .index = 7};
    ui_menu_input(&m, &md, &l, &up, &act);
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
}

void setUp(void)
{
    ui_on_cut = print_cut;
}

static int pin_of(ui_menu_t *m, const ui_model_t *md, const ui_layout_t *l, db_input_t ev)
{
    ui_action_t act;
    ui_menu_input(m, md, l, &ev, &act);
    return act.what == UI_DO_PIN ? act.value : -1;
}

static int pin_key(ui_menu_t *m, const ui_model_t *md, const ui_layout_t *l, uint8_t key)
{
    int digit = pin_of(m, md, l, (db_input_t){.kind = DB_INPUT_KEY_DOWN, .index = key});
    TEST_ASSERT_EQUAL_INT(-1, pin_of(m, md, l, (db_input_t){.kind = DB_INPUT_KEY_UP, .index = key}));
    return digit;
}

/* The pad in phone order on every deck with a screen, in every state, and which control types which digit. */
static void test_pin_pad_on_every_deck(void)
{
    static const struct {
        uint16_t pid;
        const char *name;
        uint8_t keys[10]; /* the key of each digit, 0 to 9; 255: not on a key */
        uint16_t vid;     /* 0: Elgato */
    } pads[] = {
        {0x0084, "plus", {255, 0, 1, 2, 3, 4, 5, 6, 7, 255}, 0},
        {0x00c6, "plusxl", {31, 3, 4, 5, 12, 13, 14, 21, 22, 23}, 0},
        {0x0080, "mk2", {9, 1, 2, 3, 6, 7, 8, 11, 12, 13}, 0},
        {0x008f, "xl", {27, 2, 3, 4, 10, 11, 12, 18, 19, 20}, 0},
        {0x009a, "neo", {9, 0, 1, 2, 3, 4, 5, 6, 7, 8}, 0},
        {0x0063, "mini", {4, 0, 1, 2, 3, 4, 0, 1, 2, 3}, 0},
        {0x1001, "n4", {9, 0, 1, 2, 3, 4, 5, 6, 7, 8}, 0x6602},
    };
    for (size_t d = 0; d < sizeof(pads) / sizeof(pads[0]); d++) {
        db_device_info_t dev = open_vid(pads[d].vid ? pads[d].vid : 0x0fd9, pads[d].pid);
        ui_layout_t l = ui_layout_of(&dev);
        for (int v = 0; v < 8; v++) {
            ui_model_t md = base_model();
            md.locked = true;
            md.english = english = v >= 4;
            md.pin.count = (uint8_t)(v % 4 == 1 ? 3 : (v % 4 == 3 ? 12 : 0));
            md.pin.wrong = v % 4 == 2;
            for (uint8_t page = 0; page < (l.cols == 3 ? 2 : 1); page++) {
                ui_menu_t m = {.page = v % 2 ? PAGE_MAIN : PAGE_HOME, .confirm_key = -1, .pin_page = page};
                ui_screen_t sc;
                ui_menu_screen(&m, &md, &l, &sc);
                char name[64];
                snprintf(name, sizeof(name), "%s_lock%s_%d", pads[d].name, page ? "_b" : "", v);
                check_page(&dev, &sc, name);
                TEST_ASSERT_EQUAL_INT(md.pin.wrong, sc.tiles[pads[d].keys[1]].active);
            }
        }
        english = false;
        ui_model_t md = base_model();
        md.locked = true;
        ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
        for (int digit = 0; digit <= 9; digit++) {
            uint8_t key = pads[d].keys[digit];
            if (l.cols == 3 && (digit >= 6 || digit == 0) != (m.pin_page == 1)) {
                TEST_ASSERT_EQUAL_INT(-1, pin_key(&m, &md, &l, 5)); /* to the other page */
            }
            if (key != 255) {
                TEST_ASSERT_EQUAL_INT_MESSAGE(digit, pin_key(&m, &md, &l, key), pads[d].name);
            }
        }
        if (!l.cols || l.rows < 3) {
            continue;
        }
        TEST_ASSERT_EQUAL_INT(-1, pin_key(&m, &md, &l, 0)); /* a key beside the pad does nothing */
        md.locked = false;
        TEST_ASSERT_EQUAL_INT(-1, pin_key(&m, &md, &l, pads[d].keys[5]));
    }
    db_device_info_t dev = open_deck(0x009a);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    md.locked = true;
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    TEST_ASSERT_EQUAL_INT(9, pin_key(&m, &md, &l, 8)); /* the left touch point */
    dev = open_deck(0x0084);
    l = ui_layout_of(&dev);
    TEST_ASSERT_EQUAL_INT(9, pin_of(&m, &md, &l, (db_input_t){.kind = DB_INPUT_ENCODER_DOWN, .index = 2}));
    TEST_ASSERT_EQUAL_INT(0, pin_of(&m, &md, &l, (db_input_t){.kind = DB_INPUT_ENCODER_DOWN, .index = 3}));
    TEST_ASSERT_EQUAL_INT(-1, pin_of(&m, &md, &l, (db_input_t){.kind = DB_INPUT_ENCODER_DOWN, .index = 0}));
    TEST_ASSERT_EQUAL_INT(
        -1, pin_of(&m, &md, &l, (db_input_t){.kind = DB_INPUT_ENCODER_TURN, .index = 3, .value = 1}));
    TEST_ASSERT_EQUAL_INT(9,
                          pin_of(&m, &md, &l, (db_input_t){.kind = DB_INPUT_TOUCH_TAP, .x = 450, .y = 400}));
    TEST_ASSERT_EQUAL_INT(0,
                          pin_of(&m, &md, &l, (db_input_t){.kind = DB_INPUT_TOUCH_TAP, .x = 790, .y = 400}));
    TEST_ASSERT_EQUAL_INT(-1,
                          pin_of(&m, &md, &l, (db_input_t){.kind = DB_INPUT_TOUCH_TAP, .x = 100, .y = 400}));
    dev = open_deck(0x0086); /* the Pedal has nothing to show the pad on */
    l = ui_layout_of(&dev);
    TEST_ASSERT_EQUAL_INT(-1, pin_key(&m, &md, &l, 1));
    TEST_ASSERT_EQUAL_INT(0, cut_pages);
    TEST_ASSERT_EQUAL_INT(0, german_pages);
}

static void test_pin_pad_turns_with_the_deck(void)
{
    static const struct {
        uint16_t pid;
        const char *name;
    } decks[] = {{0x0080, "mk2"}, {0x008f, "xl"}, {0x0063, "mini"}, {0x0084, "plus"}, {0x009a, "neo"}};
    static const int16_t turns[] = {90, -90, 180};
    for (size_t d = 0; d < sizeof(decks) / sizeof(decks[0]); d++) {
        db_device_info_t dev = open_deck(decks[d].pid);
        ui_layout_t l = ui_layout_of(&dev);
        for (size_t t = 0; t < 3; t++) {
            ui_model_t md = base_model();
            md.locked = true;
            md.pin.count = 2;
            md.pin.rotation = turns[t];
            ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
            ui_screen_t sc;
            ui_menu_screen(&m, &md, &l, &sc);
            char name[64];
            snprintf(name, sizeof(name), "%s_lock_turn%d", decks[d].name, turns[t]);
            check_page(&dev, &sc, name);
        }
    }
    /* as Companion's rotateXYForPanel: turned 90, the top left of the 3 x 5 view is the bottom left key */
    db_device_info_t dev = open_deck(0x0080);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    md.locked = true;
    md.pin.rotation = 90;
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    TEST_ASSERT_EQUAL_INT(1, pin_key(&m, &md, &l, 10));
    TEST_ASSERT_EQUAL_INT(0, pin_key(&m, &md, &l, 8));
    md.pin.rotation = 180;
    TEST_ASSERT_EQUAL_INT(1, pin_key(&m, &md, &l, 13));
    dev = open_deck(0x0084); /* the + stays upright */
    l = ui_layout_of(&dev);
    TEST_ASSERT_EQUAL_INT(1, pin_key(&m, &md, &l, 0));
    dev = open_vid(N4); /* on its side no pad fits its 5 x 2: upright; turned over it follows */
    l = ui_layout_of(&dev);
    for (size_t t = 0; t < 2; t++) {
        md.pin.rotation = turns[t];
        for (int k = 0; k < 10; k++) {
            TEST_ASSERT_EQUAL_INT((k + 1) % 10, pin_key(&m, &md, &l, (uint8_t)k));
        }
    }
    md.pin.rotation = 180;
    TEST_ASSERT_EQUAL_INT(0, pin_key(&m, &md, &l, 0));
    TEST_ASSERT_EQUAL_INT(1, pin_key(&m, &md, &l, 9));
    TEST_ASSERT_EQUAL_INT(0, cut_pages);
}

static void test_the_lock_closes_the_menu_and_its_end_the_mini_page(void)
{
    db_device_info_t dev = open_deck(0x0063);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    md.locked = true;
    ui_menu_t m = {.page = PAGE_MAIN, .confirm_key = -1};
    ui_menu_lock(&m, true, md.now_us);
    TEST_ASSERT_FALSE(ui_menu_open(&m));
    TEST_ASSERT_EQUAL_INT(-1, pin_key(&m, &md, &l, 5)); /* to 6 to 0 */
    TEST_ASSERT_EQUAL_INT(6, pin_key(&m, &md, &l, 0));
    ui_menu_lock(&m, true, md.now_us);
    TEST_ASSERT_EQUAL_INT(6, pin_key(&m, &md, &l, 0));
    ui_menu_lock(&m, false, md.now_us);
    TEST_ASSERT_EQUAL_INT(1, pin_key(&m, &md, &l, 0));
    /* unlocked, before Companion draws again: a press on the home page does nothing on its own */
    md.locked = false;
    ui_action_t act;
    db_input_t down = {.kind = DB_INPUT_KEY_DOWN, .index = 0};
    TEST_ASSERT_FALSE(ui_menu_input(&m, &md, &l, &down, &act));
    TEST_ASSERT_EQUAL_INT(UI_DO_NOTHING, act.what);
}

static void test_no_lan_hides_lan_tiles_and_hints(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = base_model();
    md.no_lan = true;
    md.lan_link = md.lan_up = md.wlan_up = false;
    md.lan_ip[0] = md.wlan_ip[0] = '\0';
    ui_menu_t m = {.page = PAGE_HOME, .confirm_key = -1};
    ui_screen_t sc;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("WLAN", sc.tiles[4].label);
    TEST_ASSERT_EQUAL_STRING("Web", sc.tiles[5].label);
    TEST_ASSERT_NULL(strstr(sc.seg[1].sub, "LAN-Kabel"));

    /* tapping the WLAN key on a Wi-Fi-only board opens Setup Wi-Fi, never PAGE_LAN */
    ui_action_t act = {0};
    TEST_ASSERT_TRUE(press(&m, &md, &l, 4, &act));
    TEST_ASSERT_EQUAL_INT(UI_DO_AP_START, act.what);

    m.page = PAGE_MAIN;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("WLAN", sc.tiles[4].label);
    TEST_ASSERT_FALSE(press(&m, &md, &l, 4, &act));
    TEST_ASSERT_EQUAL_INT(PAGE_MAIN, m.page);

    m.page = PAGE_WELCOME_NET;
    ui_menu_screen(&m, &md, &l, &sc);
    TEST_ASSERT_EQUAL_STRING("WLAN", sc.tiles[0].label);
    TEST_ASSERT_EQUAL_STRING("Setup-WLAN", sc.tiles[1].label);
    TEST_ASSERT_NULL(strstr(sc.seg[0].sub, "LAN-Kabel"));
}

static void test_no_wlan_hides_wifi_tiles_and_hints(void)
{
    db_device_info_t dev = open_deck(0x0084);
    ui_layout_t l = ui_layout_of(&dev);
    ui_model_t md = variant(6);
    ui_page_t pages[] = {PAGE_HOME, PAGE_MAIN, PAGE_WELCOME_NET};
    for (int i = 0; i < 3; i++) {
        ui_menu_t m = {.page = pages[i], .confirm_key = -1};
        ui_screen_t sc;
        ui_menu_screen(&m, &md, &l, &sc);
        for (int t = 0; t < 8; t++) {
            TEST_ASSERT_NULL(strstr(sc.tiles[t].label, "WLAN"));
            TEST_ASSERT_NULL(strstr(sc.tiles[t].value, "WLAN"));
            TEST_ASSERT_NULL(strstr(sc.tiles[t].sub, "WLAN"));
        }
        for (int g = 0; g < 4; g++) {
            TEST_ASSERT_NULL(strstr(sc.seg[g].sub, "WLAN"));
        }
    }
}

void tearDown(void)
{
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_no_page_cuts_a_text);
    RUN_TEST(test_flows_on_the_plus);
    RUN_TEST(test_menu_language_waiting_home_and_light);
    RUN_TEST(test_neo_keeps_brightness_and_password);
    RUN_TEST(test_flows_without_encoders);
    RUN_TEST(test_welcome);
    RUN_TEST(test_setup_shows_the_login_code_and_the_wizard_step);
    RUN_TEST(test_a_running_setup_wlan_shows_on_the_deck);
    RUN_TEST(test_the_pairing_code_is_hidden_from_api_keys);
    RUN_TEST(test_two_waiting_hosts_show_both_codes_and_the_neo_keeps_its_brightness_key);
    RUN_TEST(test_menu_chord_on_every_deck);
    RUN_TEST(test_menu_chord_only_on_controls_that_can_be_held);
    RUN_TEST(test_without_the_web_ui);
    RUN_TEST(test_password_and_reset_pages);
    RUN_TEST(test_login_request_page);
    RUN_TEST(test_simulated_presses_cannot_act_on_the_bridge);
    RUN_TEST(test_restart_release_without_its_press);
    RUN_TEST(test_pin_pad_on_every_deck);
    RUN_TEST(test_pin_pad_turns_with_the_deck);
    RUN_TEST(test_the_lock_closes_the_menu_and_its_end_the_mini_page);
    RUN_TEST(test_no_lan_hides_lan_tiles_and_hints);
    RUN_TEST(test_no_wlan_hides_wifi_tiles_and_hints);
    return UNITY_END();
}
