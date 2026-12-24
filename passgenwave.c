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
#include <stdio.h>
#include <string.h>
#include "qrcodegen.h"

#define LEN_MIN 8
#define LEN_MAX 32
#define QR_VERSION 3 /* 29x29 Module, bei 2 px = 58 px */
#define QR_BYTES 53 /* Kapazitaet Version 3, Fehlerkorrektur L */

typedef enum { ScreenMenu, ScreenResult, ScreenQr, ScreenNfcMenu, ScreenNfc, ScreenWriteAsk, ScreenWriting, ScreenDone } Screen;

enum { ClsUpper = 1, ClsLower = 2, ClsDigit = 4, ClsSpecial = 8, ClsUmlaut = 16 };

static const struct {
    const char* name;
    uint8_t classes;
} modes[] = {
    {"Buchstaben", ClsUpper | ClsLower},
    {"Zahlen", ClsDigit},
    {"Buchst.+Zahl", ClsUpper | ClsLower | ClsDigit},
    {"+Sonderz.", ClsUpper | ClsLower | ClsDigit | ClsSpecial},
    {"+Umlaute", ClsUpper | ClsLower | ClsDigit | ClsSpecial | ClsUmlaut},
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
    buf[i++] = 'd';
    buf[i++] = 'e';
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
        canvas_draw_str(canvas, 2, 10, "PassGenWave");
        canvas_set_font(canvas, FontSecondary);
        snprintf(line, sizeof(line), "Laenge: < %u >", app->len);
        canvas_draw_str(canvas, 10, 25, line);
        snprintf(line, sizeof(line), "Art: < %s >", modes[app->mode].name);
        canvas_draw_str(canvas, 10, 37, line);
        canvas_draw_str(canvas, 10, 49, "Generieren");
        canvas_draw_str(canvas, 2, 25 + app->row * 12, ">");
        break;
    case ScreenResult:
        canvas_draw_str(canvas, 2, 10, "OK = Neu");
        draw_password(canvas, app);
        canvas_set_font(canvas, FontSecondary);
        elements_button_left(canvas, "QR");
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
            canvas_draw_str(canvas, 2, 32, "QR-Fehler");
        }
        break;
    case ScreenNfcMenu:
        canvas_draw_str(canvas, 2, 12, "NFC");
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 10, 30, "Ans Handy senden");
        canvas_draw_str(canvas, 10, 44, "Auf NFC-Tag schreiben");
        canvas_draw_str(canvas, 2, 30 + app->nfc_row * 14, ">");
        break;
    case ScreenNfc:
        canvas_draw_str(canvas, 2, 12, "NFC aktiv");
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 30, "Handy an die Rueckseite");
        canvas_draw_str(canvas, 2, 42, "des Flippers halten.");
        canvas_draw_str(canvas, 2, 60, "Zurueck = Stopp");
        break;
    case ScreenWriteAsk:
        canvas_draw_str(canvas, 2, 12, "Tag beschreiben");
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 28, "NTAG213/215/216 anlegen.");
        canvas_draw_str(canvas, 2, 40, "Inhalt wird ueberschrieben!");
        elements_button_center(canvas, "Los");
        break;
    case ScreenWriting:
        canvas_draw_str(canvas, 2, 32, "Schreibe...");
        break;
    case ScreenDone:
        canvas_draw_str(canvas, 2, 32, app->message);
        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str(canvas, 2, 60, "Zurueck");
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
    app->mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app->nfc = nfc_alloc();
    app->device = nfc_device_alloc();

    FuriMessageQueue* queue = furi_message_queue_alloc(8, sizeof(InputEvent));
    ViewPort* view_port = view_port_alloc();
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
        bool do_write = false;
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
            if(key == InputKeyOk) generate(app);
            if(key == InputKeyLeft) app->screen = ScreenQr;
            if(key == InputKeyRight) app->screen = ScreenNfcMenu;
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
        default:
            if(key == InputKeyBack) app->screen = ScreenResult;
            break;
        }
        furi_mutex_release(app->mutex);
        view_port_update(view_port);

        if(do_write) {
            bool ok = write_tag(app);
            furi_mutex_acquire(app->mutex, FuriWaitForever);
            app->message = ok ? "Tag gespeichert!" : "Fehler beim Schreiben";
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
    nfc_device_free(app->device);
    nfc_free(app->nfc);
    furi_mutex_free(app->mutex);
    memset(app, 0, sizeof(App)); /* Passwort aus dem Speicher loeschen */
    free(app);
    return 0;
}
