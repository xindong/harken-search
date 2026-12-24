/* Harken plugin interface, version 1.
 *
 * This is the only Harken file a plugin may include. It is plain C.
 *
 * How it stays compatible:
 *   - every struct starts with its size, and fields are only ever appended;
 *   - abilities are looked up by a name that carries a version, "harken.canvas/1";
 *   - a change in behaviour gets a new version, and the old one keeps working.
 *
 * Unless a comment says "any thread", call these functions only from the thread Harken
 * called you on. Text is UTF-8. Functions that return text copy it into your buffer and
 * return the full length, so a result >= cap means the text was cut off.
 */
#ifndef HARKEN_PLUGIN_H
#define HARKEN_PLUGIN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HARKEN_PLUGIN_API_MAJOR 1
#define HARKEN_PLUGIN_API_MINOR 0
#define HARKEN_PLUGIN_ENTRY_NAME "harken_plugin_entry"

#if defined(_WIN32)
#define HK_EXPORT __declspec(dllexport)
#else
#define HK_EXPORT __attribute__((visibility("default")))
#endif

typedef struct HkHost HkHost;     /* Harken's side, opaque to the plugin */
typedef struct HkPlugin HkPlugin; /* your instance, opaque to Harken */

typedef struct HkRect { float x, y, w, h; } HkRect;

/* ---- What Harken gives you ------------------------------------------------ */

typedef struct HkHostApi {
    uint32_t size;
    uint32_t api_major, api_minor;
    const HkHost *host;
    /* Returns the struct for an ability, or NULL when this Harken does not have it
     * or plugin.json does not declare it under "uses". */
    const void *(*get_capability)(const HkHost *host, const char *id);
    void (*log)(const HkHost *host, int32_t level, const char *text); /* any thread */
} HkHostApi;

enum { HK_LOG_INFO = 0, HK_LOG_WARNING = 1, HK_LOG_ERROR = 2 };

/* ---- What you give Harken ------------------------------------------------- */

typedef struct HkPanelFrame {
    uint32_t size;
    HkRect area;    /* where to draw, in screen pixels; Harken already keeps it
                       12 px off the panel's frame, so add no margin of your own */
    float scale;    /* 1.0 at 100% interface scale */
    uint64_t frame; /* grows by one per drawn frame */
} HkPanelFrame;

enum { HK_STOP_DISABLE = 0, HK_STOP_UPDATE = 1, HK_STOP_REMOVE = 2, HK_STOP_EXIT = 3 };
enum { HK_STOPPED = 0, HK_STOP_WAIT = 1, HK_STOP_CANCELLED = 2 };
enum { HK_DROP_LIBRARY = 1, HK_DROP_PLAYLIST = 2, HK_DROP_PLAYER = 4 };

typedef struct HkPluginApi {
    uint32_t size;
    HkPlugin *(*create)(const HkHostApi *host); /* NULL means "could not start" */
    void (*destroy)(HkPlugin *self);            /* every thread of yours has ended on return */
    void (*draw_panel)(HkPlugin *self, const HkPanelFrame *frame); /* only while visible */
    void (*tick)(HkPlugin *self);                                  /* once per frame, always */
    /* Asked before disabling, updating, removing or exiting. Return HK_STOP_WAIT while you
     * are asking the user or finishing; you are asked again on the next frame. */
    int32_t (*stop)(HkPlugin *self, int32_t reason);
    void (*setting_changed)(HkPlugin *self, const char *key, const char *value);
    /* Choices of a setting of type "dynamic". Return 0 when index is past the end. */
    int32_t (*setting_option)(HkPlugin *self, const char *key, uint32_t index,
                              char *value, uint32_t value_cap, char *label, uint32_t label_cap);
    /* Text of a setting of type "info". */
    int32_t (*setting_text)(HkPlugin *self, const char *key, char *out, uint32_t cap);
    /* Something you are dragging was let go over an HK_DROP_ target; target_id is the playlist. */
    void (*dropped)(HkPlugin *self, int32_t target, int64_t target_id);
    /* The user closed the panel. Being behind another tab does not count. */
    void (*panel_closed)(HkPlugin *self);
} HkPluginApi;

/* Export exactly one function with this name. Return NULL when you cannot run on this host. */
typedef const HkPluginApi *(*HkPluginEntry)(uint32_t host_major, uint32_t host_minor);
HK_EXPORT const HkPluginApi *harken_plugin_entry(uint32_t host_major, uint32_t host_minor);

/* ---- harken.look/1 : colours, language and your own translated text -------- */

enum {
    HK_COLOR_TEXT = 0, HK_COLOR_TEXT_MUTED = 1, HK_COLOR_ACCENT = 2, HK_COLOR_WAVEFORM = 3,
    HK_COLOR_SELECTION = 4, HK_COLOR_RECORD = 5, HK_COLOR_WARNING = 6, HK_COLOR_LINE = 7
};

typedef struct HkLook {
    uint32_t size;
    uint32_t (*color)(const HkHost *host, int32_t role, float opacity); /* follows the theme */
    const char *(*language)(const HkHost *host);                        /* "zh", "en" or "ja" */
    const char *(*text)(const HkHost *host, const char *key); /* from locale/, valid until the next frame */
    float (*line_height)(const HkHost *host);                 /* height of a button or text field */
} HkLook;

/* ---- harken.canvas/1 : drawing, only inside draw_panel ---------------------- */

enum { HK_BUTTON_PRIMARY = 1, HK_BUTTON_DISABLED = 2 };
enum { HK_AREA_HOVERED = 1, HK_AREA_HELD = 2, HK_AREA_CLICKED = 4 };

typedef struct HkCanvas {
    uint32_t size;
    void (*fill_rects)(const HkHost *host, const HkRect *rects, uint32_t count, uint32_t color, float rounding);
    void (*outline)(const HkHost *host, HkRect rect, uint32_t color, float thickness, float rounding);
    void (*line)(const HkHost *host, float x1, float y1, float x2, float y2, uint32_t color, float thickness);
    void (*circle)(const HkHost *host, float x, float y, float radius, uint32_t color, float thickness); /* 0 fills */
    /* wrap_width: where lines break, 0 keeps the text on one line. */
    void (*text)(const HkHost *host, float x, float y, float wrap_width, uint32_t color, const char *text);
    void (*text_size)(const HkHost *host, const char *text, float wrap_width, float *w, float *h);
    int32_t (*button)(const HkHost *host, const char *id, HkRect rect, const char *label, uint32_t flags); /* 1 when clicked */
    uint32_t (*area)(const HkHost *host, const char *id, HkRect rect); /* HK_AREA_ bits */
    void (*tooltip)(const HkHost *host, const char *text);             /* for the last button or area */
    void (*clip_push)(const HkHost *host, HkRect rect);
    void (*clip_pop)(const HkHost *host);
    uint64_t (*image_update)(const HkHost *host, uint64_t image, uint32_t w, uint32_t h, const uint8_t *rgba); /* 0 creates */
    void (*image_free)(const HkHost *host, uint64_t image);
    void (*image_draw)(const HkHost *host, uint64_t image, HkRect target, HkRect source01);
} HkCanvas;

/* ---- harken.input/1 -------------------------------------------------------- */

enum { HK_MOUSE_LEFT = 1, HK_MOUSE_RIGHT = 2 };
enum { HK_KEY_SHIFT = 1, HK_KEY_CTRL = 2, HK_KEY_ALT = 4 };

typedef struct HkPointer {
    uint32_t size;
    float x, y, wheel;
    uint32_t down, pressed, released; /* HK_MOUSE_ bits; pressed/released hold for one frame */
    uint32_t keys;                    /* HK_KEY_ bits */
} HkPointer;

typedef struct HkInput {
    uint32_t size;
    void (*pointer)(const HkHost *host, HkPointer *out); /* set out->size first */
    void (*use_wheel)(const HkHost *host);               /* keeps the wheel from scrolling Harken */
    int32_t (*escape_pressed)(const HkHost *host);
    int32_t (*is_drag)(const HkHost *host, float dx, float dy); /* same distance as Harken's own drags */
} HkInput;

/* ---- harken.menu/1 --------------------------------------------------------- */

enum { HK_ITEM_DISABLED = 1, HK_ITEM_CHECKED = 2, HK_ITEM_SEPARATOR = 4 };

typedef struct HkMenuItem {
    int32_t id;     /* what menu() returns; unique and above 0 */
    int32_t parent; /* id of the item that opens it as a submenu, or 0 */
    const char *label;
    uint32_t flags;
} HkMenuItem;

typedef struct HkMenu {
    uint32_t size;
    void (*open)(const HkHost *host, const char *id);
    /* Call every frame; returns the chosen item once, otherwise 0. */
    int32_t (*menu)(const HkHost *host, const char *id, const HkMenuItem *items, uint32_t count);
    /* Call every frame while you need an answer; returns the 1-based button once, otherwise 0.
     * The first button backs out, the last one goes ahead. Closing the question counts as the first. */
    int32_t (*confirm)(const HkHost *host, const char *id, const char *title, const char *text,
                       const char *const *buttons, uint32_t count);
} HkMenu;

/* ---- harken.drag/1 --------------------------------------------------------- */

typedef struct HkDragCard {
    uint32_t size;
    const char *title;  /* shown with the waveform on the card that follows the pointer */
    HkRect source;      /* what is picked up, in screen pixels */
    const float *peaks; /* 0 to 1, from left to right */
    uint32_t peak_count;
} HkDragCard;

typedef struct HkDrag {
    uint32_t size;
    /* With the left button: files that exist by now, to any other program and to the targets
     * within Harken (HK_DROP_ bits). Returns once the user has let go, 1 when another program
     * took them. When it was one of the targets instead, dropped() follows. */
    int32_t (*files)(const HkHost *host, const char *const *paths, uint32_t count, uint32_t targets,
                     const HkDragCard *card);
    /* With the right button: within Harken, without a file. Call it every frame while the button
     * is down; dropped() follows when it is let go over one of the targets. */
    void (*inside)(const HkHost *host, uint32_t targets, const HkDragCard *card);
} HkDrag;

/* ---- harken.spectrogram/1 : looks like the one in the main waveform ---------- */

typedef struct HkSpectrogramShape {
    uint32_t size;
    uint32_t height; /* pixels in a column, the highest frequency first */
    uint32_t window; /* samples around the center that a column looks at */
} HkSpectrogramShape;

typedef struct HkSpectrogram {
    uint32_t size;
    /* create, column and destroy: any thread, one thread at a time for each spectrogram.
     * seconds: how long all columns together are. */
    void *(*create)(uint32_t rate, float seconds, HkSpectrogramShape *shape);
    /* Writes one RGBA pixel every `stride` bytes. Samples outside of mono count as silence. */
    void (*column)(void *spectrogram, const float *mono, uint64_t count, int64_t center, uint8_t *rgba, uint32_t stride);
    void (*destroy)(void *spectrogram);
    float (*share)(const HkHost *host); /* part of the height it gets above a waveform, 0 to 1 */
} HkSpectrogram;

/* ---- harken.settings/1 ----------------------------------------------------- */

typedef struct HkSettings {
    uint32_t size;
    int32_t (*get)(const HkHost *host, const char *key, char *out, uint32_t cap); /* -1 when never set */
    void (*set)(const HkHost *host, const char *key, const char *value);
    void (*open)(const HkHost *host); /* shows them in Settings */
} HkSettings;

/* ---- harken.files/1 : declare "export" for everything but data_folder -------- */

typedef struct HkFiles {
    uint32_t size;
    int32_t (*data_folder)(const HkHost *host, char *out, uint32_t cap);   /* yours alone, exists */
    int32_t (*export_folder)(const HkHost *host, char *out, uint32_t cap); /* the user's choice in Settings */
    int32_t (*ask_save)(const HkHost *host, const char *suggested_name, char *out, uint32_t cap); /* 0 when cancelled */
    int32_t (*ask_folder)(const HkHost *host, char *out, uint32_t cap);                           /* 0 when cancelled */
} HkFiles;

/* ---- harken.library/1 : declare "library" ----------------------------------- */

typedef struct HkLibrary {
    uint32_t size;
    int32_t (*current)(const HkHost *host, char *out, uint32_t cap); /* identifies the open library; 0 when none */
    int32_t (*add_files)(const HkHost *host, const char *library, const char *const *paths, uint32_t count,
                         int64_t playlist); /* playlist 0 adds to the library only; returns how many are in */
    int32_t (*playlist_at)(const HkHost *host, uint32_t index, int64_t *id, char *name, uint32_t cap); /* 0 past the end */
} HkLibrary;

/* ---- harken.player/1 : declare "player" ------------------------------------- */

typedef struct HkPlayer {
    uint32_t size;
    void (*load)(const HkHost *host, const char *path, int32_t play); /* shows it in the main waveform */
    int32_t (*loaded)(const HkHost *host, char *out, uint32_t cap);
    int32_t (*output_name)(const HkHost *host, char *out, uint32_t cap);
    float (*waveform_scale)(const HkHost *host); /* the user's vertical zoom of the main waveform */
} HkPlayer;

#ifdef __cplusplus
}
#endif

#endif
