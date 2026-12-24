#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <gui/elements.h>
#include <notification/notification_messages.h>
#include <nfc/nfc.h>
#include <nfc/nfc_device.h>
#include <nfc/nfc_listener.h>
#include <nfc/helpers/nfc_data_generator.h>
#include <nfc/protocols/mf_ultralight/mf_ultralight.h>
#include <nfc/protocols/mf_ultralight/mf_ultralight_poller_sync.h>
#include <bt/bt_service/bt.h>
#include <extra_profiles/hid_profile.h>
#include <furi_hal_bt.h>
#include <furi_hal_usb_hid.h>
#include <storage/storage.h>
#include <stdio.h>
#include <string.h>
#include "qrcodegen.h"

/* Sprache / language: Englisch mit cdefines=["LANG_EN"] */
#ifdef LANG_EN
#define T(de, en) en
#define DEFAULT_LAYOUT LayoutUs
#else
#define T(de, en) de
#define DEFAULT_LAYOUT LayoutDeAndroid
#endif

#define LEN_MIN 8
#define LEN_MAX 32
#define QR_VERSION 3 /* 29x29 Module, bei 2 px = 58 px */
#define QR_BYTES 53 /* Kapazitaet Version 3, Fehlerkorrektur L */

typedef enum { ScreenMenu, ScreenResult, ScreenQr, ScreenNfcMenu, ScreenNfc, ScreenWriteAsk, ScreenWriting, ScreenDone, ScreenBt } Screen;

enum { ClsUpper = 1, ClsLower = 2, ClsDigit = 4, ClsSpecial = 8, ClsUmlaut = 16 };

static const struct {
    const char* name;
    uint8_t classes;
} modes[] = {
    {T("Buchstaben", "Letters"), ClsUpper | ClsLower},
    {T("Zahlen", "Numbers"), ClsDigit},
    {T("Buchst.+Zahl", "Letters+Num"), ClsUpper | ClsLower | ClsDigit},
    {T("+Sonderz.", "+Symbols"), ClsUpper | ClsLower | ClsDigit | ClsSpecial},
    {T("+Umlaute", "+Umlauts"), ClsUpper | ClsLower | ClsDigit | ClsSpecial | ClsUmlaut},
};
#define MODE_COUNT COUNT_OF(modes)

static const char special[] = "!#$%&*+-=?@_.:;()[]{}";
static const uint16_t umlauts[] = {0xC4, 0xD6, 0xDC, 0xE4, 0xF6, 0xFC};

typedef struct {
    Screen screen;
    uint8_t row, len, mode, nfc_row;
    uint16_t pw[LEN_MAX]; /* Unicode-Zeichen */
    char utf8[LEN_MAX * 2 + 1];
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_VERSION)];
    bool qr_ok;
    const char* message;
    FuriMutex* mutex;
    Nfc* nfc;
    NfcDevice* device;
    NfcListener* listener;
    Bt* bt;
    FuriHalBleProfileBase* hid;
    ViewPort* view_port;
    volatile bool bt_connected;
    uint8_t layout;
    const char* bt_info;
} App;

/* Gleichverteilte Zufallszahl 0..n-1 aus dem Hardware-Zufallsgenerator */
static uint32_t random_below(uint32_t n) {
    uint32_t value, limit = UINT32_MAX - (UINT32_MAX % n);
    do {
        furi_hal_random_fill_buf((uint8_t*)&value, sizeof(value));
    } while(value >= limit);
    return value % n;
}

static void generate(App* app) {
    uint16_t pool[128];
    uint8_t cls[128];
    size_t n = 0;
    uint8_t want = modes[app->mode].classes;
#define ADD(ch, k) (pool[n] = (ch), cls[n++] = (k))
    if(want & ClsUpper)
        for(char c = 'A'; c <= 'Z'; c++) ADD(c, ClsUpper);
    if(want & ClsLower)
        for(char c = 'a'; c <= 'z'; c++) ADD(c, ClsLower);
    if(want & ClsDigit)
        for(char c = '0'; c <= '9'; c++) ADD(c, ClsDigit);
    if(want & ClsSpecial)
        for(size_t i = 0; special[i]; i++) ADD(special[i], ClsSpecial);
    if(want & ClsUmlaut)
        for(size_t i = 0; i < COUNT_OF(umlauts); i++) ADD(umlauts[i], ClsUmlaut);
#undef ADD

    uint8_t got;
    size_t bytes;
    do { /* bis jede gewaehlte Zeichenart vorkommt */
        got = 0;
        bytes = 0;
        for(uint8_t i = 0; i < app->len; i++) {
            uint32_t r = random_below(n);
            app->pw[i] = pool[r];
            got |= cls[r];
            bytes += pool[r] < 0x80 ? 1 : 2;
        }
    } while(got != want || bytes > QR_BYTES);

    char* out = app->utf8;
    for(uint8_t i = 0; i < app->len; i++) {
        uint16_t c = app->pw[i];
        if(c < 0x80) {
            *out++ = c;
        } else {
            *out++ = 0xC0 | (c >> 6);
            *out++ = 0x80 | (c & 0x3F);
        }
    }
    *out = '\0';

    uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(QR_VERSION)];
    app->qr_ok = qrcodegen_encodeText(
        app->utf8, temp, app->qr, qrcodegen_Ecc_LOW, 1, QR_VERSION, qrcodegen_Mask_AUTO, true);
}

/* NDEF-Textdatensatz im TLV-Format; Rueckgabe: Anzahl 4-Byte-Seiten */
static size_t build_ndef(const char* text, uint8_t* buf, size_t size) {
    size_t len = strlen(text), i = 0;
    memset(buf, 0, size);
    buf[i++] = 0x03; /* NDEF TLV */
    buf[i++] = len + 7;
    buf[i++] = 0xD1; /* MB, ME, SR, Well-Known */
    buf[i++] = 0x01;
    buf[i++] = len + 3;
    buf[i++] = 'T';
    buf[i++] = 0x02; /* UTF-8, Sprachcode 2 Zeichen */
    buf[i++] = T('d', 'e');
    buf[i++] = T('e', 'n');
    memcpy(&buf[i], text, len);
    i += len;
    buf[i++] = 0xFE;
    return (i + 3) / 4;
}

static void emulate_start(App* app) {
    uint8_t ndef[80];
    size_t pages = build_ndef(app->utf8, ndef, sizeof(ndef));
    nfc_data_generator_fill_data(NfcDataGeneratorTypeNTAG215, app->device);
    MfUltralightData* data =
        (MfUltralightData*)nfc_device_get_data(app->device, NfcProtocolMfUltralight);
    for(size_t p = 0; p < pages; p++) memcpy(data->page[4 + p].data, &ndef[p * 4], 4);
    app->listener = nfc_listener_alloc(app->nfc, NfcProtocolMfUltralight, data);
    nfc_listener_start(app->listener, NULL, NULL);
}

static void emulate_stop(App* app) {
    if(!app->listener) return;
    nfc_listener_stop(app->listener);
    nfc_listener_free(app->listener);
    app->listener = NULL;
}

static bool write_tag(App* app) {
    uint8_t ndef[80];
    size_t pages = build_ndef(app->utf8, ndef, sizeof(ndef));
    MfUltralightPage page;
    for(size_t p = 0; p < pages; p++) {
        memcpy(page.data, &ndef[p * 4], 4);
        if(mf_ultralight_poller_sync_write_page(app->nfc, 4 + p, &page) != MfUltralightErrorNone)
            return false;
    }
    return true;
}

/* Tastaturlayout des Handys */
enum { LayoutDeAndroid, LayoutDeApple, LayoutUs, LayoutCount };
static const char* const layouts[] = {"DE Android", "DE iPhone", "US"};

/* Zeichen -> HID-Tastencode inkl. Modifikatoren; 0 = im Layout nicht tippbar */
static uint16_t key_for(uint16_t c, uint8_t layout) {
    const uint16_t S = KEY_MOD_LEFT_SHIFT, A = KEY_MOD_RIGHT_ALT;
    bool de = layout != LayoutUs, apple = layout == LayoutDeApple;
    if(c >= 'a' && c <= 'z') {
        if(de && c == 'y') return 0x1D;
        if(de && c == 'z') return 0x1C;
        return 0x04 + (c - 'a');
    }
    if(c >= 'A' && c <= 'Z') return key_for(c - 'A' + 'a', layout) | S;
    if(c >= '1' && c <= '9') return 0x1E + (c - '1');
    if(c == '0') return 0x27;
    if(de) {
        switch(c) {
        case '!': return 0x1E | S;
        case '#': return 0x32;
        case '$': return 0x21 | S;
        case '%': return 0x22 | S;
        case '&': return 0x23 | S;
        case '*': return 0x30 | S;
        case '+': return 0x30;
        case '-': return 0x38;
        case '_': return 0x38 | S;
        case '=': return 0x27 | S;
        case '?': return 0x2D | S;
        case '.': return 0x37;
        case ':': return 0x37 | S;
        case ';': return 0x36 | S;
        case '(': return 0x25 | S;
        case ')': return 0x26 | S;
        case '@': return (apple ? 0x0F : 0x14) | A;
        case '[': return (apple ? 0x22 : 0x25) | A;
        case ']': return (apple ? 0x23 : 0x26) | A;
        case '{': return (apple ? 0x25 : 0x24) | A;
        case '}': return (apple ? 0x26 : 0x27) | A;
        case 0xE4: return 0x34;
        case 0xC4: return 0x34 | S;
        case 0xF6: return 0x33;
        case 0xD6: return 0x33 | S;
        case 0xFC: return 0x2F;
        case 0xDC: return 0x2F | S;
        }
    } else {
        switch(c) {
        case '!': return 0x1E | S;
        case '@': return 0x1F | S;
        case '#': return 0x20 | S;
        case '$': return 0x21 | S;
        case '%': return 0x22 | S;
        case '&': return 0x24 | S;
        case '*': return 0x25 | S;
        case '(': return 0x26 | S;
        case ')': return 0x27 | S;
        case '-': return 0x2D;
        case '_': return 0x2D | S;
        case '=': return 0x2E;
        case '+': return 0x2E | S;
        case '[': return 0x2F;
        case '{': return 0x2F | S;
        case ']': return 0x30;
        case '}': return 0x30 | S;
        case ';': return 0x33;
        case ':': return 0x33 | S;
        case '.': return 0x37;
        case '?': return 0x38 | S;
        }
    }
    return 0;
}

static void bt_status(BtStatus status, void* ctx) {
    App* app = ctx;
    app->bt_connected = status == BtStatusConnected;
    view_port_update(app->view_port);
}

static bool bt_begin(App* app) {
    static BleProfileHidParams params = {.device_name_prefix = "PassGen", .mac_xor = 0x5057};
    app->bt_connected = false;
    app->bt_info = NULL;
    bt_disconnect(app->bt);
    furi_delay_ms(200);
    bt_keys_storage_set_storage_path(app->bt, APP_DATA_PATH(".bt.keys"));
    app->hid = bt_profile_start(app->bt, ble_profile_hid, &params);
    if(!app->hid) {
        bt_keys_storage_set_default_path(app->bt);
        return false;
    }
    furi_hal_bt_start_advertising();
    bt_set_status_changed_callback(app->bt, bt_status, app);
    return true;
}

static void bt_end(App* app) {
    bt_set_status_changed_callback(app->bt, NULL, NULL);
    bt_disconnect(app->bt);
    furi_delay_ms(200);
    bt_keys_storage_set_default_path(app->bt);
    furi_check(bt_profile_restore_default(app->bt));
    app->hid = NULL;
}

/* Erst alles pruefen, damit nie ein halbes Passwort getippt wird */
static const char* bt_type(App* app) {
    for(uint8_t i = 0; i < app->len; i++)
        if(!key_for(app->pw[i], app->layout)) return T("Umlaute: DE waehlen", "Umlauts: select DE");
    for(uint8_t i = 0; i < app->len; i++) {
        if(!app->bt_connected) return T("Verbindung verloren!", "Connection lost!");
        uint16_t key = key_for(app->pw[i], app->layout);
        ble_profile_hid_kb_press(app->hid, key);
        furi_delay_ms(30);
        ble_profile_hid_kb_release(app->hid, key);
        furi_delay_ms(30);
    }
    return T("Gesendet!", "Sent!");
}

static void draw_password(Canvas* canvas, const App* app) {
    canvas_set_font(canvas, FontKeyboard);
    for(uint8_t i = 0; i < app->len; i++) {
        int x = 8 + (i % 16) * 7;
        int y = 26 + (i / 16) * 16;
        uint16_t c = app->pw[i];
        bool dots = c >= 0x80;
        if(c == 0xC4) c = 'A';
        if(c == 0xD6) c = 'O';
        if(c == 0xDC) c = 'U';
        if(c == 0xE4) c = 'a';
        if(c == 0xF6) c = 'o';
        if(c == 0xFC) c = 'u';
        canvas_draw_glyph(canvas, x, y, c);
        if(dots) {
            int dy = y - (c < 'a' ? 10 : 8);
            canvas_draw_box(canvas, x + 1, dy, 1, 2);
            canvas_draw_box(canvas, x + 4, dy, 1, 2);
        }
    }
}

static void draw(Canvas* canvas, void* ctx) {
    App* app = ctx;
    furi_mutex_acquire(app->mutex, FuriWaitForever);
    canvas_clear(canvas);
    canvas_set_font(canvas, FontPrimary);
    char line[32];
    switch(app->screen) {
    case ScreenMenu:
        canvas_draw_str(canvas, 2, 10, T("PassGenWave V2", "PassGenWave V2 EN"));
        canvas_set_font(canvas, FontSecondary);
        snprintf(line, sizeof(line), T("Laenge: < %u >", "Length: < %u >"), app->len);
        canvas_draw_str(canvas, 10, 25, line);
        snprintf(line, sizeof(line), T("Art: < %s >", "Type: < %s >"), modes[app->mode].name);
        canvas_draw_str(canvas, 10, 37, line);
        canvas_draw_str(canvas, 10, 49, T("Generieren", "Generate"));
        canvas_draw_str(canvas, 2, 25 + app->row * 12, ">");
        break;
    case ScreenResult:
        canvas_draw_str(canvas, 2, 10, T("V2       oben = Neu", "V2        up = New"));
        draw_password(canvas, app);
        canvas_set_font(canvas, FontSecondary);
        elements_button_left(canvas, "QR");
        elements_button_center(canvas, "BT");
        elements_button_right(canvas, "NFC");
        break;
    case ScreenQr:
        if(app->qr_ok) {
            int size = qrcodegen_getSize(app->qr);
            int x0 = (128 - size * 2) / 2, y0 = (64 - size * 2) / 2;
            for(int y = 0; y < size; y++)
                for(int x = 0; x < size; x++)
                    if(qrcodegen_getModule(app->qr, x, y))
                        canvas_draw_box(canvas, x0 + x * 2, y0 + y * 2, 2, 2);
        } else {
            canvas_draw_str(canvas, 2, 32, T("QR-Fehler", "QR error"));
        }
        break;
    case ScreenNfcMenu:
        canvas_draw_str(canvas, 2, 12, "NFC");
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 10, 30, T("Ans Handy senden", "Send to phone"));
        canvas_draw_str(canvas, 10, 44, T("Auf NFC-Tag schreiben", "Write to NFC tag"));
        canvas_draw_str(canvas, 2, 30 + app->nfc_row * 14, ">");
        break;
    case ScreenNfc:
        canvas_draw_str(canvas, 2, 12, T("NFC aktiv", "NFC active"));
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 30, T("Handy an die Rueckseite", "Hold phone to the back"));
        canvas_draw_str(canvas, 2, 42, T("des Flippers halten.", "of the Flipper."));
        canvas_draw_str(canvas, 2, 60, T("Zurueck = Stopp", "Back = Stop"));
        break;
    case ScreenWriteAsk:
        canvas_draw_str(canvas, 2, 12, T("Tag beschreiben", "Write tag"));
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 28, T("NTAG213/215/216 anlegen.", "Place NTAG213/215/216."));
        canvas_draw_str(canvas, 2, 40, T("Inhalt wird ueberschrieben!", "Content will be erased!"));
        elements_button_center(canvas, T("Los", "Go"));
        break;
    case ScreenWriting:
        canvas_draw_str(canvas, 2, 32, T("Schreibe...", "Writing..."));
        break;
    case ScreenDone:
        canvas_draw_str(canvas, 2, 32, app->message);
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 60, T("Zurueck", "Back"));
        break;
    case ScreenBt:
        canvas_draw_str(canvas, 2, 12, app->bt_connected ? T("BT verbunden", "BT connected") : T("BT: warte...", "BT: waiting..."));
        canvas_set_font(canvas, FontSecondary);
        snprintf(line, sizeof(line), "Layout: < %s >", layouts[app->layout]);
        canvas_draw_str(canvas, 2, 26, line);
        canvas_draw_str(
            canvas,
            2,
            40,
            app->bt_info        ? app->bt_info :
            app->bt_connected ? T("Feld antippen, dann OK", "Tap field, then OK") :
                                  T("Am Handy 'PassGen...' koppeln", "Pair 'PassGen...' first"));
        canvas_draw_str(canvas, 2, 62, T("oben: entkoppeln", "up: unpair"));
        if(app->bt_connected) elements_button_right(canvas, "OK");
        break;
    }
    furi_mutex_release(app->mutex);
}

static void input(InputEvent* event, void* ctx) {
    furi_message_queue_put(ctx, event, 0);
}

int32_t passgenwave_app(void* p) {
    UNUSED(p);
    App* app = malloc(sizeof(App));
    app->len = 16;
    app->mode = 3;
    app->layout = DEFAULT_LAYOUT;
    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->nfc = nfc_alloc();
    app->device = nfc_device_alloc();
    app->bt = furi_record_open(RECORD_BT);

    FuriMessageQueue* queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    ViewPort* view_port = view_port_alloc();
    app->view_port = view_port;
    view_port_draw_callback_set(view_port, draw, app);
    view_port_input_callback_set(view_port, input, queue);
    Gui* gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(gui, view_port, GuiLayerFullscreen);
    NotificationApp* notify = furi_record_open(RECORD_NOTIFICATION);

    InputEvent event;
    bool running = true;
    while(running) {
        if(furi_message_queue_get(queue, &event, FuriWaitForever) != FuriStatusOk) continue;
        if(event.type != InputTypeShort && event.type != InputTypeRepeat) continue;
        bool do_write = false, do_type = false;
        InputKey key = event.key;

        furi_mutex_acquire(app->mutex, FuriWaitForever);
        switch(app->screen) {
        case ScreenMenu:
            if(key == InputKeyBack) running = false;
            if(key == InputKeyUp) app->row = (app->row + 2) % 3;
            if(key == InputKeyDown) app->row = (app->row + 1) % 3;
            if(key == InputKeyLeft || key == InputKeyRight) {
                int step = key == InputKeyRight ? 1 : -1;
                int count = LEN_MAX - LEN_MIN + 1;
                if(app->row == 0) app->len = LEN_MIN + (app->len - LEN_MIN + step + count) % count;
                if(app->row == 1) app->mode = (app->mode + step + MODE_COUNT) % MODE_COUNT;
            }
            if(key == InputKeyOk && event.type == InputTypeShort) {
                generate(app);
                app->screen = ScreenResult;
            }
            break;
        case ScreenResult:
            if(key == InputKeyBack) app->screen = ScreenMenu;
            if(key == InputKeyUp) generate(app);
            if(key == InputKeyLeft) app->screen = ScreenQr;
            if(key == InputKeyRight) app->screen = ScreenNfcMenu;
            if(key == InputKeyOk && event.type == InputTypeShort) {
                if(bt_begin(app)) {
                    app->screen = ScreenBt;
                } else {
                    app->message = T("Bluetooth-Fehler", "Bluetooth error");
                    app->screen = ScreenDone;
                }
            }
            break;
        case ScreenNfcMenu:
            if(key == InputKeyBack) app->screen = ScreenResult;
            if(key == InputKeyUp || key == InputKeyDown) app->nfc_row ^= 1;
            if(key == InputKeyOk && event.type == InputTypeShort) {
                if(app->nfc_row == 0) {
                    emulate_start(app);
                    notification_message(notify, &sequence_blink_start_magenta);
                    app->screen = ScreenNfc;
                } else {
                    app->screen = ScreenWriteAsk;
                }
            }
            break;
        case ScreenNfc:
            if(key == InputKeyBack) {
                emulate_stop(app);
                notification_message(notify, &sequence_blink_stop);
                app->screen = ScreenResult;
            }
            break;
        case ScreenWriteAsk:
            if(key == InputKeyBack) app->screen = ScreenResult;
            if(key == InputKeyOk) {
                app->screen = ScreenWriting;
                do_write = true;
            }
            break;
        case ScreenBt:
            if(key == InputKeyBack) {
                bt_end(app);
                app->screen = ScreenResult;
            }
            if(key == InputKeyLeft)
                app->layout = (app->layout + LayoutCount - 1) % LayoutCount;
            if(key == InputKeyRight) app->layout = (app->layout + 1) % LayoutCount;
            if(key == InputKeyLeft || key == InputKeyRight) app->bt_info = NULL;
            if(key == InputKeyUp) {
                bt_disconnect(app->bt);
                furi_delay_ms(200);
                furi_hal_bt_stop_advertising();
                bt_forget_bonded_devices(app->bt);
                furi_hal_bt_start_advertising();
                app->bt_info = T("Kopplung geloescht", "Pairing removed");
            }
            if(key == InputKeyOk && event.type == InputTypeShort && app->bt_connected)
                do_type = true;
            break;
        default:
            if(key == InputKeyBack) app->screen = ScreenResult;
            break;
        }
        furi_mutex_release(app->mutex);
        view_port_update(view_port);

        if(do_type) {
            const char* info = bt_type(app);
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            app->bt_info = info;
            furi_mutex_release(app->mutex);
            furi_message_queue_reset(queue);
            view_port_update(view_port);
        }

        if(do_write) {
            bool ok = write_tag(app);
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            app->message = ok ? T("Tag gespeichert!", "Tag saved!") : T("Fehler beim Schreiben", "Write failed");
            app->screen = ScreenDone;
            furi_mutex_release(app->mutex);
            notification_message(notify, ok ? &sequence_success : &sequence_error);
            furi_message_queue_reset(queue);
            view_port_update(view_port);
        }
    }

    gui_remove_view_port(gui, view_port);
    view_port_free(view_port);
    furi_message_queue_free(queue);
    furi_record_close(RECORD_NOTIFICATION);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_BT);
    nfc_device_free(app->device);
    nfc_free(app->nfc);
    furi_mutex_free(app->mutex);
    memset(app, 0, sizeof(App)); /* Passwort aus dem Speicher loeschen */
    free(app);
    return 0;
}
