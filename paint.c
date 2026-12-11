#include "paint.h"
#ifndef __EMSCRIPTEN__
#include <SDL3_image/SDL_image.h>
#else
#include <emscripten.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#if defined(__unix__) || defined(__APPLE__)
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define HISTORY_MAX 40
#define DEFAULT_W 1000
#define DEFAULT_H 700
#define MAX_DIM 8192
#define TOOLS_PER_ROW 2

#ifdef __EMSCRIPTEN__
static PaintApp *g_web_app;
static bool g_web_dirty;

EM_JS(void, slopaint_web_import_fonts, (void), {
    function addFontToC(name, bytes) {
        var nameBytes = new TextEncoder().encode(name);
        var namePtr = _malloc(nameBytes.length + 1);
        HEAPU8.set(nameBytes, namePtr);
        HEAPU8[namePtr + nameBytes.length] = 0;
        var dataPtr = _malloc(bytes.length);
        HEAPU8.set(bytes, dataPtr);
        _slopaint_web_add_font(dataPtr, bytes.length, namePtr, 1);
        _free(dataPtr);
        _free(namePtr);
    }

    var input = document.createElement('input');
    input.type = 'file';
    input.accept = '.ttf,.otf,font/ttf,font/otf';
    input.multiple = true;
    input.style.display = 'none';
    document.body.appendChild(input);
    input.onchange = async function() {
        var files = Array.prototype.slice.call(input.files || []);
        input.remove();
        if (!files.length) return;

        var items = [];
        for (var i = 0; i < files.length; i++) {
            var file = files[i];
            var bytes = new Uint8Array(await file.arrayBuffer());
            var name = file.name || ('font' + i + '.ttf');
            items.push({ name: name, bytes: bytes });
            addFontToC(name, bytes);
        }

        if (typeof indexedDB === 'undefined') return;
        try {
            var db = await new Promise(function(resolve, reject) {
                var req = indexedDB.open('slopaint-fonts', 1);
                req.onupgradeneeded = function() {
                    var d = req.result;
                    if (!d.objectStoreNames.contains('fonts'))
                        d.createObjectStore('fonts', { keyPath: 'name' });
                };
                req.onsuccess = function() { resolve(req.result); };
                req.onerror = function() { reject(req.error); };
            });
            var tx = db.transaction('fonts', 'readwrite');
            var store = tx.objectStore('fonts');
            for (var k = 0; k < items.length; k++)
                store.put({ name: items[k].name, data: items[k].bytes });
            await new Promise(function(resolve) {
                tx.oncomplete = resolve;
                tx.onerror = resolve;
            });
            db.close();
        } catch (e) {
            console.error('sloPaint: could not save fonts', e);
        }
    };
    input.click();
});

EM_JS(void, slopaint_web_load_fonts, (void), {
    if (typeof indexedDB === 'undefined') return;

    function addFontToC(name, bytes) {
        var nameBytes = new TextEncoder().encode(name);
        var namePtr = _malloc(nameBytes.length + 1);
        HEAPU8.set(nameBytes, namePtr);
        HEAPU8[namePtr + nameBytes.length] = 0;
        var dataPtr = _malloc(bytes.length);
        HEAPU8.set(bytes, dataPtr);
        _slopaint_web_add_font(dataPtr, bytes.length, namePtr, 0);
        _free(dataPtr);
        _free(namePtr);
    }

    var req = indexedDB.open('slopaint-fonts', 1);
    req.onupgradeneeded = function() {
        var db = req.result;
        if (!db.objectStoreNames.contains('fonts'))
            db.createObjectStore('fonts', { keyPath: 'name' });
    };
    req.onsuccess = function() {
        var db = req.result;
        if (!db.objectStoreNames.contains('fonts')) { db.close(); return; }
        var tx = db.transaction('fonts', 'readonly');
        var all = tx.objectStore('fonts').getAll();
        all.onsuccess = function() {
            var list = all.result || [];
            for (var i = 0; i < list.length; i++) {
                var rec = list[i];
                if (!rec || !rec.name || !rec.data) continue;
                var bytes = (rec.data instanceof Uint8Array) ? rec.data : new Uint8Array(rec.data);
                addFontToC(rec.name, bytes);
            }
            db.close();
        };
        all.onerror = function() { db.close(); };
    };
});

EM_JS(void, slopaint_web_bind_zoom_keys, (void), {
    function onKey(e) {
        if (!(e.ctrlKey || e.metaKey)) return;
        var k = e.key;
        if (k === '+' || k === '=') {
            e.preventDefault();
            _slopaint_web_zoom(1);
        } else if (k === '-' || k === '_') {
            e.preventDefault();
            _slopaint_web_zoom(-1);
        }
    }
    window.addEventListener('keydown', onKey, true);
});

EM_JS(void, slopaint_web_set_dirty, (int dirty), {
    if (dirty) {
        if (!window._slopaintBeforeUnload) {
            window._slopaintBeforeUnload = function(e) {
                e.preventDefault();
                e.returnValue = 'unsaved';
                return 'unsaved';
            };
            window.addEventListener('beforeunload', window._slopaintBeforeUnload);
        }
    } else if (window._slopaintBeforeUnload) {
        window.removeEventListener('beforeunload', window._slopaintBeforeUnload);
        window._slopaintBeforeUnload = null;
    }
});
#endif

typedef enum {
    TOOL_PENCIL, TOOL_BRUSH, TOOL_ERASER, TOOL_FILL, TOOL_PICKER, TOOL_SPRAY,
    TOOL_TEXT, TOOL_MAGNIFIER,
    TOOL_LINE, TOOL_CURVE, TOOL_RECT, TOOL_ROUNDRECT, TOOL_ELLIPSE,
    TOOL_TRIANGLE, TOOL_RTRIANGLE, TOOL_DIAMOND, TOOL_PENTAGON, TOOL_HEXAGON,
    TOOL_ARROW, TOOL_STAR,
    TOOL_SELECT, TOOL_FREESELECT,
    TOOL_COUNT
} Tool;

typedef enum { FILL_OUTLINE, FILL_FILL, FILL_BOTH } FillMode;

typedef enum { SPACE_RGB, SPACE_HSV, SPACE_HSL, SPACE_CMYK, SPACE_COUNT } ColorSpace;

typedef enum {
    ACT_NEW, ACT_OPEN, ACT_SAVE, ACT_SAVEAS, ACT_EXIT,
    ACT_UNDO, ACT_REDO, ACT_CUT, ACT_COPY, ACT_PASTE, ACT_DELETE,
    ACT_SELECT_ALL, ACT_INVERT_SEL, ACT_DESELECT, ACT_CROP, ACT_CLEAR,
    ACT_RESIZE, ACT_FLIP_H, ACT_FLIP_V, ACT_ROT_CW, ACT_ROT_CCW, ACT_ROT_180, ACT_ROTATE_CUSTOM,
    ACT_INVERT_COLORS, ACT_EDIT_COLORS, ACT_SCALE_SMOOTH,
    ACT_ZOOM_IN, ACT_ZOOM_OUT, ACT_ZOOM_100, ACT_ZOOM_FIT, ACT_GRIDLINES,
    ACT_ABOUT
} Action;

typedef struct {
    SDL_Surface *canvas;
    bool sel_active, sel_floating, sel_freeform;
    SDL_Rect sel;
    SDL_Surface *float_surf;
    int float_x, float_y;
    Uint8 *mask;
    int *path_x, *path_y;
    int path_n;
} Snapshot;

struct PaintApp {
    Gui *gui;
    SDL_Window *window;
    SDL_Renderer *ren;

    SDL_Surface *canvas;
    SDL_Texture *tex;
    int tex_w, tex_h;
    int cw, ch;
    bool tex_dirty;

    Tool tool;
    FillMode fill_mode;
    int brush_size;
    SDL_Color fg, bg;
    int text_size;
    int arrow_dir;
    bool arrow_double;

    float scale;
    float view_x, view_y;
    Uint64 last_frame_ms;
    bool gridlines;

    bool drawing;
    int sx, sy, lx, ly;
    SDL_Surface *stroke_base;
    SDL_Surface *stroke_buf;
    SDL_Color stroke_fg, stroke_bg;
    bool curve_phase;
    int curve_x0, curve_y0, curve_x1, curve_y1;

    bool text_active;
    int tx, ty;
    char text_buf[4096];
    int text_len;
    int text_cursor;
    Uint64 text_blink_ms;
    char *text_undo_buf[128];
    int text_undo_len[128], text_undo_cur[128];
    int text_undo_n;
    char *text_redo_buf[128];
    int text_redo_len[128], text_redo_cur[128];
    int text_redo_n;
    TTF_Font *text_font;
    int text_font_size;
    char text_font_path[1024];
    int text_font_idx;

    bool sel_active, sel_floating;
    SDL_Rect sel;
    Uint8 *sel_mask;
    SDL_Surface *float_surf;
    SDL_Texture *float_tex;
    int float_x, float_y;
    bool sel_dragging, sel_moving;
    int sel_grab_x, sel_grab_y;
    bool sel_move_armed;
    bool sel_freeform;
    int *path_x, *path_y;
    int path_n, path_cap;
    bool recording_path;

    SDL_Surface *clipboard;

    Snapshot **undo;
    int undo_n, undo_cap;
    Snapshot **redo;
    int redo_n, redo_cap;

    char path[1024];
    bool path_set;
    char status[256];
    Uint64 status_time;
    bool dirty;
    char title[1200];

    Dialog *dlg_resize, *dlg_colors, *dlg_about, *dlg_confirm, *dlg_rotate;
    int about_w;
    TextInput *rot_angle;
    Label *rot_target;
    Label *confirm_msg;
    int pending_action;
    bool pending_after_save;
    bool request_open_dialog;
    bool request_save_dialog;
    SDL_Color dlg_color;
    Checkbox *rs_percent, *rs_aspect;
    Label *rs_target;
    TextInput *rs_w, *rs_h, *rs_skewx, *rs_skewy;
    Slider *cl_v1, *cl_v2, *cl_v3, *cl_v4, *cl_a;
    TextInput *cl_hex;
    Label *cl_target;
    Button *cl_space_btn;
    Menu *cl_space_menu;
    int color_space;
    int edit_target;

    Button *tool_btns[TOOL_COUNT];
    Button *fill_btns[3];
    Button *arrow_btns[4];
    Button *arrow_double_btn;
    Button *undo_item, *redo_item, *delete_item;
    Button *scale_item;
    bool smooth_scale;
    Button *font_btn;
    Menu *font_menu;
    Box *arrow_opts;
    Box *text_opts;
    Widget *opts_fill_label;
    Widget *opts_fill_sep;
    Slider *size_slider, *textsize_slider;
    ColorGrid *palette;
    Custom *canvas_widget;
    Label *st_tool, *st_pos, *st_size, *st_zoom, *st_sel, *st_msg;
    Widget *status_bar;

    bool hover;
    int hover_x, hover_y;
    bool did_fit;

    bool panning;
    int pan_last_x, pan_last_y;

    int sb_drag;
    int sb_grab;

    int canvas_handle;
    bool canvas_resizing;
    int cr_start_x, cr_start_y;
    SDL_Surface *cr_orig;
    int cr_cw, cr_ch;

    int sel_handle;
    bool sel_resizing;
    int sr_start_x, sr_start_y;
    SDL_Rect sr_orig;
    SDL_Surface *sr_color;
    SDL_Surface *sr_mask;
    int *sr_path_x, *sr_path_y;
    int sr_path_n;
    bool resize_prev_dirty;

    SDL_Cursor *cur_default, *cur_ew, *cur_ns, *cur_nwse, *cur_nesw, *cur_move, *cur_text;
    int cur_applied;
};

typedef struct {
    SDL_Mutex *m;
    char path[1024];
    int kind;
    bool ready;
} PendingFile;

static PendingFile g_pending;

static void selection_clear(PaintApp *a);
static void selection_commit(PaintApp *a);
static void set_tool(PaintApp *a, Tool t);
static void text_commit(PaintApp *a);
static void clamp_view(PaintApp *a);
static void history_push(PaintApp *a);
static void mark_dirty(PaintApp *a);
static void set_canvas(PaintApp *a, SDL_Surface *s);
static void open_edit_colors(PaintApp *a, int target);
static void rebuild_float_tex(PaintApp *a);
static void set_selection_from_surface(PaintApp *a, SDL_Surface *s, int x, int y);

#define SCAN_MAX 600
#define MAX_FONTS 400
typedef struct { char name[128]; char path[1024]; Uint8 *data; size_t len; } FontEntry;
static FontEntry g_fonts[SCAN_MAX];
static int g_font_count;
static const char *g_font_names[SCAN_MAX];

static void scan_fonts_dir(const char *dir)
{
#if defined(__unix__) || defined(__APPLE__)
    if (g_font_count >= SCAN_MAX) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) && g_font_count < SCAN_MAX) {
        if (ent->d_name[0] == '.') continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, ent->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) { scan_fonts_dir(path); continue; }
        const char *dot = strrchr(ent->d_name, '.');
        if (!dot) continue;
        if (SDL_strcasecmp(dot, ".ttf") != 0 && SDL_strcasecmp(dot, ".otf") != 0) continue;
        /* Prefer the font's own family name. File stems like "DejaVuSans" or
         * "NotoSansMono" run the words together, which reads as cramped text
         * in the font menu; the family name is properly spaced. */
        char fam[128];
        fam[0] = '\0';
        TTF_Font *probe = TTF_OpenFont(path, 10.0f);
        if (probe) {
            const char *family = TTF_GetFontFamilyName(probe);
            if (family && family[0]) SDL_strlcpy(fam, family, sizeof fam);
            TTF_CloseFont(probe);
        }
        if (fam[0] == '\0') {
            int nl = (int)(dot - ent->d_name);
            if (nl > 127) nl = 127;
            int fl = 0;
            for (int i = 0; i < nl && fl < 127; i++) {
                if (ent->d_name[i] == '-' || ent->d_name[i] == '_') break;
                fam[fl++] = ent->d_name[i];
            }
            fam[fl] = '\0';
        }
        if (fam[0] == '\0') continue;
        bool dup = false;
        for (int i = 0; i < g_font_count; i++)
            if (SDL_strcasecmp(g_fonts[i].name, fam) == 0) { dup = true; break; }
        if (dup) continue;
        SDL_strlcpy(g_fonts[g_font_count].name, fam, sizeof g_fonts[0].name);
        SDL_strlcpy(g_fonts[g_font_count].path, path, sizeof g_fonts[0].path);
        g_font_count++;
    }
    closedir(d);
#else
    (void)dir;
#endif
}

static int font_cmp(const void *a, const void *b)
{
    return SDL_strcasecmp(((const FontEntry *)a)->name, ((const FontEntry *)b)->name);
}

static void scan_fonts(void)
{
    g_font_count = 0;
    scan_fonts_dir("/usr/share/fonts");
    scan_fonts_dir("/usr/local/share/fonts");
#ifdef __EMSCRIPTEN__
    scan_fonts_dir("/fonts");
#endif
    const char *home = getenv("HOME");
    if (home) {
        char p[1024];
        snprintf(p, sizeof p, "%s/.fonts", home);
        scan_fonts_dir(p);
        snprintf(p, sizeof p, "%s/.local/share/fonts", home);
        scan_fonts_dir(p);
    }
    qsort(g_fonts, g_font_count, sizeof g_fonts[0], font_cmp);
    static const char *pref[] = {
        "DejaVu Sans Mono", "DejaVu Sans", "DejaVu Serif", "Liberation Sans",
        "Liberation Serif", "Liberation Mono", "Noto Sans Mono", "Noto Sans",
        "Noto Serif", "Free Sans", "Free Serif", "Free Mono", "Ubuntu",
        "Cantarell", "Roboto", "Lato", "Open Sans", "Hack", "JetBrains Mono",
        "Arimo", "Tinos", "Cousine", NULL
    };
    int total = g_font_count;
    FontEntry *final = SDL_malloc(sizeof(FontEntry) * (size_t)(total > 0 ? total : 1));
    Uint8 *used = SDL_calloc((size_t)(total > 0 ? total : 1), 1);
    int fn = 0;
    if (final && used) {
        for (int p = 0; pref[p]; p++) {
            size_t pl = SDL_strlen(pref[p]);
            for (int i = 0; i < total; i++) {
                if (used[i]) continue;
                if (SDL_strncasecmp(g_fonts[i].name, pref[p], pl) == 0) {
                    final[fn++] = g_fonts[i];
                    used[i] = 1;
                    break;
                }
            }
        }
        for (int i = 0; i < total && fn < total; i++)
            if (!used[i]) { final[fn++] = g_fonts[i]; used[i] = 1; }
        memcpy(g_fonts, final, sizeof(FontEntry) * (size_t)fn);
        g_font_count = fn;
    }
    SDL_free(final);
    SDL_free(used);
    if (g_font_count > MAX_FONTS) g_font_count = MAX_FONTS;
    for (int i = 0; i < g_font_count; i++) g_font_names[i] = g_fonts[i].name;
}

static const SDL_Color palette_colors[28] = {    {0,0,0,255},{127,127,127,255},{136,0,21,255},{237,28,36,255},
    {255,127,39,255},{255,242,0,255},{181,230,29,255},{34,177,76,255},
    {0,162,232,255},{63,72,204,255},{163,73,164,255},{255,0,255,255},
    {128,64,0,255},{255,255,255,255},
    {195,195,195,255},{64,64,64,255},{128,0,0,255},{255,174,201,255},
    {255,201,14,255},{239,228,176,255},{153,217,234,255},{0,183,0,255},
    {0,0,128,255},{102,0,204,255},{153,0,153,255},{215,175,120,255},
    {255,255,204,255},{0,0,0,0}
};

static inline Uint32 packc(SDL_Color c)
{
    return ((Uint32)c.a << 24) | ((Uint32)c.r << 16) | ((Uint32)c.g << 8) | (Uint32)c.b;
}

static inline Uint32 getpx(SDL_Surface *s, int x, int y)
{
    return ((Uint32 *)((Uint8 *)s->pixels + (size_t)y * s->pitch))[x];
}

static inline void setpx(SDL_Surface *s, int x, int y, Uint32 c)
{
    ((Uint32 *)((Uint8 *)s->pixels + (size_t)y * s->pitch))[x] = c;
}

static inline Uint32 blend_over(Uint32 dst, Uint32 src)
{
    Uint32 sa = (src >> 24) & 0xff;
    if (sa == 255) return src;
    if (sa == 0) return dst;
    Uint32 sr = (src >> 16) & 0xff, sg = (src >> 8) & 0xff, sb = src & 0xff;
    Uint32 da = (dst >> 24) & 0xff, dr = (dst >> 16) & 0xff, dg = (dst >> 8) & 0xff, db = dst & 0xff;
    Uint32 di = da * (255 - sa) / 255;
    Uint32 oa = sa + di;
    if (oa == 0) return 0;
    Uint32 orr = (sr * sa + dr * di) / oa;
    Uint32 og = (sg * sa + dg * di) / oa;
    Uint32 ob = (sb * sa + db * di) / oa;
    if (orr > 255) orr = 255;
    if (og > 255) og = 255;
    if (ob > 255) ob = 255;
    return (oa << 24) | (orr << 16) | (og << 8) | ob;
}

static bool s_no_blend = false;

static inline void paintpx(SDL_Surface *s, int x, int y, Uint32 c)
{
    if (x < 0 || y < 0 || x >= s->w || y >= s->h) return;
    Uint32 *p = (Uint32 *)((Uint8 *)s->pixels + (size_t)y * s->pitch) + x;
    if (s_no_blend) { *p = c; return; }
    *p = blend_over(*p, c);
}

static SDL_Color unpackc(Uint32 c)
{
    SDL_Color o;
    o.a = (Uint8)((c >> 24) & 0xff);
    o.r = (Uint8)((c >> 16) & 0xff);
    o.g = (Uint8)((c >> 8) & 0xff);
    o.b = (Uint8)(c & 0xff);
    return o;
}

static SDL_Surface *make_canvas(int w, int h, SDL_Color fill)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    SDL_Surface *s = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_FillSurfaceRect(s, NULL, packc(fill));
    return s;
}

static void raw_blit(SDL_Surface *src, SDL_Surface *dst, const SDL_Rect *dstrect)
{
    if (!src || !dst) return;
    SDL_BlendMode old = SDL_BLENDMODE_NONE;
    SDL_GetSurfaceBlendMode(src, &old);
    SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
    SDL_BlitSurface(src, NULL, dst, dstrect);
    SDL_SetSurfaceBlendMode(src, old);
}

static SDL_ScaleMode g_resample_mode = SDL_SCALEMODE_LINEAR;

static void raw_blit_scaled_ex(SDL_Surface *src, SDL_Surface *dst, SDL_ScaleMode mode)
{
    if (!src || !dst) return;
    SDL_BlendMode old = SDL_BLENDMODE_NONE;
    SDL_GetSurfaceBlendMode(src, &old);
    SDL_SetSurfaceBlendMode(src, SDL_BLENDMODE_NONE);
    SDL_BlitSurfaceScaled(src, NULL, dst, NULL, mode);
    SDL_SetSurfaceBlendMode(src, old);
}

static bool surface_has_transparency(SDL_Surface *s)
{
    if (!s) return false;
    if (SDL_ISPIXELFORMAT_ALPHA(s->format)) {
        for (int y = 0; y < s->h; y++)
            for (int x = 0; x < s->w; x++)
                if ((getpx(s, x, y) >> 24) != 255) return true;
    }
    return false;
}

static SDL_Surface *copy_surface(SDL_Surface *src)
{
    SDL_Surface *d = SDL_CreateSurface(src->w, src->h, src->format);
    if (!d) return NULL;
    raw_blit(src, d, NULL);
    return d;
}

/* ---------------- OS clipboard image support ---------------- */

#ifndef __EMSCRIPTEN__
typedef struct {
    void *png;
    size_t len;
} ClipImage;

static const void *clip_image_cb(void *userdata, const char *mime_type, size_t *size)
{
    ClipImage *ci = (ClipImage *)userdata;
    if (size) *size = 0;
    if (ci && ci->png && mime_type && SDL_strcmp(mime_type, "image/png") == 0) {
        if (size) *size = ci->len;
        return ci->png;
    }
    return NULL;
}

static void clip_image_cleanup(void *userdata)
{
    ClipImage *ci = (ClipImage *)userdata;
    if (!ci) return;
    SDL_free(ci->png);
    SDL_free(ci);
}
#endif

static void set_os_clipboard_png(SDL_Surface *surf)
{
#ifdef __EMSCRIPTEN__
    (void)surf;
#else
    if (!surf) return;
    SDL_IOStream *io = SDL_IOFromDynamicMem();
    if (!io) return;
    if (!IMG_SavePNG_IO(surf, io, false)) { SDL_CloseIO(io); return; }
    SDL_PropertiesID props = SDL_GetIOProperties(io);
    void *buf = SDL_GetPointerProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, NULL);
    Sint64 len = SDL_TellIO(io);
    void *copy = NULL;
    if (buf && len > 0) {
        copy = SDL_malloc((size_t)len);
        if (copy) memcpy(copy, buf, (size_t)len);
    }
    SDL_CloseIO(io);
    if (!copy) return;
    ClipImage *ci = SDL_malloc(sizeof(ClipImage));
    if (!ci) { SDL_free(copy); return; }
    ci->png = copy;
    ci->len = (size_t)len;
    const char *mimes[1] = { "image/png" };
    if (!SDL_SetClipboardData(clip_image_cb, clip_image_cleanup, ci, mimes, 1)) {
        SDL_free(ci->png);
        SDL_free(ci);
    }
#endif
}

static SDL_Surface *get_clipboard_image(void)
{
#ifdef __EMSCRIPTEN__
    return NULL;
#else
    static const char *types[] = {
        "image/png", "image/bmp", "image/jpeg", "image/webp", "image/tiff", "image/gif", NULL
    };
    for (int i = 0; types[i]; i++) {
        if (!SDL_HasClipboardData(types[i])) continue;
        size_t len = 0;
        void *data = SDL_GetClipboardData(types[i], &len);
        if (!data) continue;
        SDL_Surface *out = NULL;
        if (len > 0) {
            SDL_IOStream *io = SDL_IOFromConstMem(data, len);
            if (io) {
                SDL_Surface *s = IMG_Load_IO(io, true);
                if (s) {
                    out = SDL_ConvertSurface(s, SDL_PIXELFORMAT_ARGB8888);
                    SDL_DestroySurface(s);
                }
            }
        }
        SDL_free(data);
        if (out) return out;
    }
    return NULL;
#endif
}

static void paste_surface(PaintApp *a, SDL_Surface *src)
{
    if (!src) return;
    selection_commit(a);
    history_push(a);
    if (src->w > a->cw || src->h > a->ch) {
        int nw = a->cw > src->w ? a->cw : src->w;
        int nh = a->ch > src->h ? a->ch : src->h;
        if (nw > MAX_DIM) nw = MAX_DIM;
        if (nh > MAX_DIM) nh = MAX_DIM;
        SDL_Surface *nc = make_canvas(nw, nh, a->bg);
        if (nc) {
            SDL_Rect dst = { 0, 0, 0, 0 };
            raw_blit(a->canvas, nc, &dst);
            set_canvas(a, nc);
        }
    }
    if (a->sel_mask) { SDL_free(a->sel_mask); a->sel_mask = NULL; }
    if (a->float_surf) { SDL_DestroySurface(a->float_surf); a->float_surf = NULL; }
    if (a->float_tex) { SDL_DestroyTexture(a->float_tex); a->float_tex = NULL; }
    if (a->path_x) { SDL_free(a->path_x); a->path_x = NULL; }
    if (a->path_y) { SDL_free(a->path_y); a->path_y = NULL; }
    a->path_n = a->path_cap = 0;
    a->float_surf = src->format == SDL_PIXELFORMAT_ARGB8888
                        ? copy_surface(src)
                        : SDL_ConvertSurface(src, SDL_PIXELFORMAT_ARGB8888);
    if (!a->float_surf) return;
    a->float_x = 0;
    a->float_y = 0;
    set_selection_from_surface(a, a->float_surf, 0, 0);
    a->sel_floating = true;
    a->float_tex = SDL_CreateTexture(a->ren, SDL_PIXELFORMAT_ARGB8888,
                                     SDL_TEXTUREACCESS_STREAMING,
                                     a->float_surf->w, a->float_surf->h);
    if (a->float_tex) {
        SDL_SetTextureScaleMode(a->float_tex, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(a->float_tex, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(a->float_tex, NULL, a->float_surf->pixels, a->float_surf->pitch);
    }
    mark_dirty(a);
}

static void mark_dirty(PaintApp *a) { a->tex_dirty = true; a->dirty = true; }

static void set_canvas(PaintApp *a, SDL_Surface *s)
{
    if (!s) return;
    if (a->canvas) SDL_DestroySurface(a->canvas);
    a->canvas = s;
    a->cw = s->w;
    a->ch = s->h;
    a->tex_dirty = true;
}

static void ensure_tex(PaintApp *a)
{
    if (!a->canvas) return;
    if (!a->tex || a->tex_w != a->cw || a->tex_h != a->ch) {
        if (a->tex) SDL_DestroyTexture(a->tex);
        a->tex = SDL_CreateTexture(a->ren, SDL_PIXELFORMAT_ARGB8888,
                                   SDL_TEXTUREACCESS_STREAMING, a->cw, a->ch);
        SDL_SetTextureScaleMode(a->tex, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(a->tex, SDL_BLENDMODE_BLEND);
        a->tex_w = a->cw;
        a->tex_h = a->ch;
        a->tex_dirty = true;
    }
    if (a->tex_dirty && a->tex) {
        SDL_UpdateTexture(a->tex, NULL, a->canvas->pixels, a->canvas->pitch);
        a->tex_dirty = false;
    }
}

static void set_status(PaintApp *a, const char *msg)
{
    snprintf(a->status, sizeof a->status, "%s", msg ? msg : "");
}

/* ---------------- drawing primitives ---------------- */

static void draw_disc(SDL_Surface *s, int cx, int cy, int r, SDL_Color c)
{
    Uint32 col = packc(c);
    for (int y = -r; y <= r; y++) {
        for (int x = -r; x <= r; x++) {
            if (x * x + y * y <= r * r) {
                paintpx(s, cx + x, cy + y, col);
            }
        }
    }
}

static void draw_line_thick(SDL_Surface *s, int x0, int y0, int x1, int y1, int t, SDL_Color c)
{
    if (t < 1) t = 1;
    int r = t / 2;
    int dx = abs(x1 - x0), dy = abs(y1 - y0);
    int steps = dx > dy ? dx : dy;
    if (steps == 0) { draw_disc(s, x0, y0, r, c); return; }
    for (int i = 0; i <= steps; i++) {
        int x = x0 + (x1 - x0) * i / steps;
        int y = y0 + (y1 - y0) * i / steps;
        draw_disc(s, x, y, r, c);
    }
}

static void poly_fill(SDL_Surface *s, const float *px, const float *py, int n, SDL_Color c)
{
    if (n < 3) return;
    int w = s->w, h = s->h;
    Uint32 col = packc(c);
    float miny = py[0], maxy = py[0];
    for (int i = 1; i < n; i++) {
        if (py[i] < miny) miny = py[i];
        if (py[i] > maxy) maxy = py[i];
    }
    int y0 = (int)floorf(miny); if (y0 < 0) y0 = 0;
    int y1 = (int)ceilf(maxy); if (y1 >= h) y1 = h - 1;
    float *xs = SDL_malloc(sizeof(float) * (size_t)n);
    if (!xs) return;
    for (int y = y0; y <= y1; y++) {
        float yc = (float)y + 0.5f;
        int m = 0;
        for (int i = 0; i < n; i++) {
            int j = (i + 1) % n;
            float yi = py[i], yj = py[j];
            if ((yi <= yc && yj > yc) || (yj <= yc && yi > yc)) {
                float t = (yc - yi) / (yj - yi);
                xs[m++] = px[i] + t * (px[j] - px[i]);
            }
        }
        for (int i = 0; i < m - 1; i++)
            for (int j = i + 1; j < m; j++)
                if (xs[j] < xs[i]) { float t = xs[i]; xs[i] = xs[j]; xs[j] = t; }
        for (int k = 0; k + 1 < m; k += 2) {
            int xa = (int)ceilf(xs[k] - 0.5f);
            int xb = (int)floorf(xs[k + 1] - 0.5f);
            if (xa < 0) xa = 0;
            if (xb >= w) xb = w - 1;
            for (int x = xa; x <= xb; x++) paintpx(s, x, y, col);
        }
    }
    SDL_free(xs);
}

static void poly_outline(SDL_Surface *s, const float *px, const float *py, int n, int t, SDL_Color c)
{
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        draw_line_thick(s, (int)lroundf(px[i]), (int)lroundf(py[i]),
                        (int)lroundf(px[j]), (int)lroundf(py[j]), t, c);
    }
}

static int gen_polygon(Tool tool, int x0, int y0, int x1, int y1, int dir, float *px, float *py)
{
    if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
    float fx0 = (float)x0, fy0 = (float)y0;
    float fx1 = (float)x1, fy1 = (float)y1;
    float cx = (fx0 + fx1) * 0.5f, cy = (fy0 + fy1) * 0.5f;
    float rx = (fx1 - fx0) * 0.5f, ry = (fy1 - fy0) * 0.5f;
    int n = 0;
    switch (tool) {
        case TOOL_RECT:
            px[0]=fx0; py[0]=fy0; px[1]=fx1; py[1]=fy0;
            px[2]=fx1; py[2]=fy1; px[3]=fx0; py[3]=fy1;
            return 4;
        case TOOL_ROUNDRECT: {
            float r = (rx < ry ? rx : ry) * 0.6f;
            if (r < 1) r = 1;
            const int seg = 8;
            float corners[4][2] = {
                {fx1 - r, fy0 + r}, {fx1 - r, fy1 - r},
                {fx0 + r, fy1 - r}, {fx0 + r, fy0 + r}
            };
            float start[4] = { -90.0f, 0.0f, 90.0f, 180.0f };
            for (int c = 0; c < 4; c++) {
                for (int k = 0; k <= seg; k++) {
                    float ang = (start[c] + 90.0f * k / seg) * (float)M_PI / 180.0f;
                    px[n] = corners[c][0] + r * cosf(ang);
                    py[n] = corners[c][1] + r * sinf(ang);
                    n++;
                }
            }
            return n;
        }
        case TOOL_ELLIPSE: {
            const int seg = 72;
            for (int i = 0; i < seg; i++) {
                float ang = 2.0f * (float)M_PI * i / seg;
                px[i] = cx + rx * cosf(ang);
                py[i] = cy + ry * sinf(ang);
            }
            return seg;
        }
        case TOOL_TRIANGLE:
            if (dir == 2) { px[0]=cx; py[0]=fy0; px[1]=fx0; py[1]=fy1; px[2]=fx1; py[2]=fy1; }
            else if (dir == 3) { px[0]=cx; py[0]=fy1; px[1]=fx0; py[1]=fy0; px[2]=fx1; py[2]=fy0; }
            else if (dir == 1) { px[0]=fx0; py[0]=cy; px[1]=fx1; py[1]=fy0; px[2]=fx1; py[2]=fy1; }
            else { px[0]=fx1; py[0]=cy; px[1]=fx0; py[1]=fy0; px[2]=fx0; py[2]=fy1; }
            return 3;
        case TOOL_RTRIANGLE:
            if (dir == 1) { px[0]=fx0; py[0]=fy0; px[1]=fx1; py[1]=fy0; px[2]=fx0; py[2]=fy1; }
            else if (dir == 2) { px[0]=fx0; py[0]=fy0; px[1]=fx1; py[1]=fy0; px[2]=fx1; py[2]=fy1; }
            else if (dir == 3) { px[0]=fx0; py[0]=fy1; px[1]=fx1; py[1]=fy1; px[2]=fx1; py[2]=fy0; }
            else { px[0]=fx0; py[0]=fy0; px[1]=fx0; py[1]=fy1; px[2]=fx1; py[2]=fy1; }
            return 3;
        case TOOL_DIAMOND:
            px[0]=cx; py[0]=fy0; px[1]=fx1; py[1]=cy; px[2]=cx; py[2]=fy1; px[3]=fx0; py[3]=cy;
            return 4;
        case TOOL_PENTAGON:
            for (int i = 0; i < 5; i++) {
                float ang = (-90.0f + 72.0f * i) * (float)M_PI / 180.0f;
                px[i] = cx + rx * cosf(ang);
                py[i] = cy + ry * sinf(ang);
            }
            return 5;
        case TOOL_HEXAGON:
            for (int i = 0; i < 6; i++) {
                float ang = (-90.0f + 60.0f * i) * (float)M_PI / 180.0f;
                px[i] = cx + rx * cosf(ang);
                py[i] = cy + ry * sinf(ang);
            }
            return 6;
        case TOOL_STAR: {
            for (int i = 0; i < 10; i++) {
                float ang = (-90.0f + 36.0f * i) * (float)M_PI / 180.0f;
                float rr = (i % 2 == 0) ? 1.0f : 0.42f;
                px[i] = cx + rx * rr * cosf(ang);
                py[i] = cy + ry * rr * sinf(ang);
            }
            return 10;
        }
        case TOOL_ARROW: {
            float w = fx1 - fx0, h = fy1 - fy0;
            float ax[7] = { 0.05f, 0.55f, 0.55f, 0.95f, 0.55f, 0.55f, 0.05f };
            float ay[7] = { 0.35f, 0.35f, 0.12f, 0.50f, 0.88f, 0.65f, 0.65f };
            for (int i = 0; i < 7; i++) {
                px[i] = fx0 + ax[i] * w;
                py[i] = fy0 + ay[i] * h;
            }
            return 7;
        }
        default:
            return 0;
    }
}

static int gen_arrow(int x0, int y0, int x1, int y1, int dir, bool dbl, float *px, float *py)
{
    if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
    float fx0 = (float)x0, fy0 = (float)y0;
    float w = (float)(x1 - x0), h = (float)(y1 - y0);
    static const float sax[7] = { 0.05f, 0.55f, 0.55f, 0.95f, 0.55f, 0.55f, 0.05f };
    static const float say[7] = { 0.35f, 0.35f, 0.12f, 0.50f, 0.88f, 0.65f, 0.65f };
    static const float dax[10] = { 0.05f, 0.30f, 0.30f, 0.70f, 0.70f, 0.95f, 0.70f, 0.70f, 0.30f, 0.30f };
    static const float day[10] = { 0.50f, 0.20f, 0.38f, 0.38f, 0.12f, 0.50f, 0.88f, 0.62f, 0.62f, 0.80f };
    int n = dbl ? 10 : 7;
    const float *ax = dbl ? dax : sax;
    const float *ay = dbl ? day : say;
    for (int i = 0; i < n; i++) {
        float u = ax[i], v = ay[i], ru, rv;
        if (dir == 0) { ru = u; rv = v; }
        else if (dir == 1) { ru = 1.0f - u; rv = 1.0f - v; }
        else if (dir == 2) { ru = v; rv = 1.0f - u; }
        else { ru = 1.0f - v; rv = u; }
        px[i] = fx0 + ru * w;
        py[i] = fy0 + rv * h;
    }
    return n;
}

static void shape_composite(PaintApp *a, SDL_Surface *cov_fill, SDL_Color fill_c,
                            SDL_Surface *cov_out, SDL_Color out_c, int bx, int by)
{
    int bw = cov_out ? cov_out->w : (cov_fill ? cov_fill->w : 0);
    int bh = cov_out ? cov_out->h : (cov_fill ? cov_fill->h : 0);
    Uint32 fc = packc(fill_c), oc = packc(out_c);
    for (int y = 0; y < bh; y++) {
        for (int x = 0; x < bw; x++) {
            int cx = bx + x, cy = by + y;
            if (cx < 0 || cy < 0 || cx >= a->cw || cy >= a->ch) continue;
            if (cov_out && (getpx(cov_out, x, y) >> 24) != 0)
                paintpx(a->canvas, cx, cy, oc);
            else if (cov_fill && (getpx(cov_fill, x, y) >> 24) != 0)
                paintpx(a->canvas, cx, cy, fc);
        }
    }
}

static void draw_shape(PaintApp *a, Tool tool, int x0, int y0, int x1, int y1)
{
    SDL_Color fg = a->stroke_fg, bg = a->stroke_bg;
    int t = a->brush_size < 1 ? 1 : a->brush_size;
    float px[160], py[160];
    int n = 0;
    bool closed = true;
    bool has_fill = false, has_outline = true;
    SDL_Color fill_c = fg;

    if (tool == TOOL_LINE) {
        px[0] = (float)x0; py[0] = (float)y0;
        px[1] = (float)x1; py[1] = (float)y1;
        n = 2; closed = false;
    } else if (tool == TOOL_CURVE) {
        float bx = (float)a->curve_x0, by = (float)a->curve_y0;
        float ex = (float)a->curve_x1, ey = (float)a->curve_y1;
        float c1x = (float)x1, c1y = (float)y1, c2x = (float)x1, c2y = (float)y1;
        const int seg = 64;
        n = 0;
        for (int i = 0; i <= seg && n < 160; i++) {
            float u = (float)i / (float)seg, iu = 1.0f - u;
            px[n] = iu*iu*iu*bx + 3*iu*iu*u*c1x + 3*iu*u*u*c2x + u*u*u*ex;
            py[n] = iu*iu*iu*by + 3*iu*iu*u*c1y + 3*iu*u*u*c2y + u*u*u*ey;
            n++;
        }
        closed = false;
    } else {
        if (tool == TOOL_ARROW)
            n = gen_arrow(x0, y0, x1, y1, a->arrow_dir, a->arrow_double, px, py);
        else
            n = gen_polygon(tool, x0, y0, x1, y1, a->arrow_dir, px, py);
        if (n <= 0) return;
        closed = true;
        if (a->fill_mode == FILL_FILL) { has_fill = true; has_outline = false; fill_c = fg; }
        else if (a->fill_mode == FILL_BOTH) { has_fill = true; has_outline = true; fill_c = bg; }
        else { has_fill = false; has_outline = true; }
    }

    if (has_fill && fill_c.a == 0) has_fill = false;
    if (has_outline && fg.a == 0) has_outline = false;
    if (!has_fill && !has_outline) return;

    float minx = px[0], maxx = px[0], miny = py[0], maxy = py[0];
    for (int i = 1; i < n; i++) {
        if (px[i] < minx) minx = px[i];
        if (px[i] > maxx) maxx = px[i];
        if (py[i] < miny) miny = py[i];
        if (py[i] > maxy) maxy = py[i];
    }
    int pad = t + 2;
    int bx = (int)floorf(minx) - pad;
    int by = (int)floorf(miny) - pad;
    int bw = (int)ceilf(maxx) - bx + pad + 1;
    int bh = (int)ceilf(maxy) - by + pad + 1;
    if (bx < -pad) { bw -= (-pad - bx); bx = -pad; }
    if (by < -pad) { bh -= (-pad - by); by = -pad; }
    if (bx + bw > a->cw + pad) bw = a->cw + pad - bx;
    if (by + bh > a->ch + pad) bh = a->ch + pad - by;
    if (bw <= 0 || bh <= 0) return;

    float sx[160], sy[160];
    for (int i = 0; i < n; i++) {
        sx[i] = px[i] - (float)bx;
        sy[i] = py[i] - (float)by;
    }

    SDL_Surface *cf = NULL, *co = NULL;
    if (has_fill) {
        cf = SDL_CreateSurface(bw, bh, SDL_PIXELFORMAT_ARGB8888);
        if (cf) SDL_FillSurfaceRect(cf, NULL, 0);
    }
    if (has_outline) {
        co = SDL_CreateSurface(bw, bh, SDL_PIXELFORMAT_ARGB8888);
        if (co) SDL_FillSurfaceRect(co, NULL, 0);
    }
    s_no_blend = true;
    if (cf) {
        SDL_Color oc = { fill_c.r, fill_c.g, fill_c.b, 255 };
        poly_fill(cf, sx, sy, n, oc);
    }
    if (co) {
        SDL_Color oc = { fg.r, fg.g, fg.b, 255 };
        if (closed) {
            poly_outline(co, sx, sy, n, t, oc);
        } else {
            for (int i = 0; i + 1 < n; i++)
                draw_line_thick(co, (int)lroundf(sx[i]), (int)lroundf(sy[i]),
                                (int)lroundf(sx[i + 1]), (int)lroundf(sy[i + 1]), t, oc);
        }
    }
    s_no_blend = false;

    shape_composite(a, cf, fill_c, co, fg, bx, by);
    if (cf) SDL_DestroySurface(cf);
    if (co) SDL_DestroySurface(co);
}

static void flood_fill(PaintApp *a, int x, int y, SDL_Color color)
{
    SDL_Surface *s = a->canvas;
    int w = a->cw, h = a->ch;
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    Uint32 target = getpx(s, x, y);
    Uint32 fill = packc(color);
    if (target == fill) return;

    int cap = 256, n = 0;
    int *st = SDL_malloc(sizeof(int) * 3 * (size_t)cap);
    if (!st) return;
#define SPUSH(A,B,C) do { \
        if (n + 1 > cap) { cap *= 2; st = SDL_realloc(st, sizeof(int) * 3 * (size_t)cap); } \
        st[n*3] = (A); st[n*3+1] = (B); st[n*3+2] = (C); n++; \
    } while (0)
    SPUSH(x, x, y);
    while (n > 0) {
        n--;
        int x1 = st[n*3], x2 = st[n*3+1], yy = st[n*3+2];
        if (yy < 0 || yy >= h) continue;
        int xs = x1;
        while (xs >= 0 && getpx(s, xs, yy) == target) xs--;
        xs++;
        int xe = x2;
        while (xe < w && getpx(s, xe, yy) == target) xe++;
        xe--;
        if (xs > xe) continue;
        for (int i = xs; i <= xe; i++) setpx(s, i, yy, fill);
        for (int ny = yy - 1; ny <= yy + 1; ny += 2) {
            if (ny < 0 || ny >= h) continue;
            int i = xs;
            while (i <= xe) {
                while (i <= xe && getpx(s, i, ny) != target) i++;
                if (i > xe) break;
                int j = i;
                while (j <= xe && getpx(s, j, ny) == target) j++;
                SPUSH(i, j - 1, ny);
                i = j;
            }
        }
    }
#undef SPUSH
    SDL_free(st);
    mark_dirty(a);
}

/* ---------------- history ---------------- */

static void snapshot_free(Snapshot *s)
{
    if (!s) return;
    if (s->canvas) SDL_DestroySurface(s->canvas);
    if (s->float_surf) SDL_DestroySurface(s->float_surf);
    SDL_free(s->mask);
    SDL_free(s->path_x);
    SDL_free(s->path_y);
    SDL_free(s);
}

static Snapshot *snapshot_capture(PaintApp *a)
{
    Snapshot *s = SDL_calloc(1, sizeof(Snapshot));
    if (!s) return NULL;
    s->canvas = copy_surface(a->canvas);
    s->sel_active = a->sel_active;
    s->sel_floating = a->sel_floating;
    s->sel_freeform = a->sel_freeform;
    s->sel = a->sel;
    if (a->float_surf) s->float_surf = copy_surface(a->float_surf);
    s->float_x = a->float_x;
    s->float_y = a->float_y;
    if (a->sel_mask && a->sel.w > 0 && a->sel.h > 0) {
        size_t n = (size_t)a->sel.w * a->sel.h;
        s->mask = SDL_malloc(n);
        if (s->mask) memcpy(s->mask, a->sel_mask, n);
    }
    if (a->sel_freeform && a->path_n > 0 && a->path_x && a->path_y) {
        size_t n = (size_t)a->path_n;
        s->path_x = SDL_malloc(sizeof(int) * n);
        s->path_y = SDL_malloc(sizeof(int) * n);
        if (s->path_x && s->path_y) {
            memcpy(s->path_x, a->path_x, sizeof(int) * n);
            memcpy(s->path_y, a->path_y, sizeof(int) * n);
            s->path_n = a->path_n;
        } else {
            SDL_free(s->path_x);
            SDL_free(s->path_y);
            s->path_x = s->path_y = NULL;
        }
    }
    return s;
}

static void snapshot_apply(PaintApp *a, Snapshot *s)
{
    if (a->sel_mask) { SDL_free(a->sel_mask); a->sel_mask = NULL; }
    if (a->float_surf) { SDL_DestroySurface(a->float_surf); a->float_surf = NULL; }
    if (a->float_tex) { SDL_DestroyTexture(a->float_tex); a->float_tex = NULL; }
    if (a->path_x) { SDL_free(a->path_x); a->path_x = NULL; }
    if (a->path_y) { SDL_free(a->path_y); a->path_y = NULL; }
    set_canvas(a, s->canvas);
    s->canvas = NULL;
    a->sel_active = s->sel_active;
    a->sel_floating = s->sel_floating;
    a->sel_freeform = s->sel_freeform;
    a->sel = s->sel;
    a->sel_mask = s->mask;
    s->mask = NULL;
    a->float_surf = s->float_surf;
    s->float_surf = NULL;
    a->float_x = s->float_x;
    a->float_y = s->float_y;
    a->path_n = s->path_n;
    a->path_cap = s->path_n;
    a->path_x = s->path_x;
    a->path_y = s->path_y;
    s->path_x = s->path_y = NULL;
    s->path_n = 0;
    if (a->float_surf) {
        a->float_tex = SDL_CreateTexture(a->ren, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STREAMING,
                                         a->float_surf->w, a->float_surf->h);
        if (a->float_tex) {
            SDL_SetTextureScaleMode(a->float_tex, SDL_SCALEMODE_NEAREST);
            SDL_SetTextureBlendMode(a->float_tex, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(a->float_tex, NULL, a->float_surf->pixels, a->float_surf->pitch);
        }
    }
}

static void history_clear(PaintApp *a)
{
    for (int i = 0; i < a->undo_n; i++) snapshot_free(a->undo[i]);
    for (int i = 0; i < a->redo_n; i++) snapshot_free(a->redo[i]);
    a->undo_n = a->redo_n = 0;
}

static void stack_push(Snapshot ***arr, int *n, int *cap, Snapshot *s)
{
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 8;
        *arr = SDL_realloc(*arr, sizeof(Snapshot *) * (size_t)(*cap));
    }
    (*arr)[(*n)++] = s;
}

static void history_invalidate_redo(PaintApp *a)
{
    for (int i = 0; i < a->redo_n; i++) snapshot_free(a->redo[i]);
    a->redo_n = 0;
}

static void history_push(PaintApp *a)
{
    if (!a->canvas) return;
    Snapshot *s = snapshot_capture(a);
    if (!s || !s->canvas) { snapshot_free(s); return; }
    stack_push(&a->undo, &a->undo_n, &a->undo_cap, s);
    history_invalidate_redo(a);
    if (a->undo_n > HISTORY_MAX) {
        snapshot_free(a->undo[0]);
        memmove(a->undo, a->undo + 1, sizeof(Snapshot *) * (size_t)(a->undo_n - 1));
        a->undo_n--;
    }
}

static void do_undo(PaintApp *a)
{
    if (a->undo_n == 0) return;
    Snapshot *cur = snapshot_capture(a);
    if (cur) stack_push(&a->redo, &a->redo_n, &a->redo_cap, cur);
    Snapshot *s = a->undo[--a->undo_n];
    snapshot_apply(a, s);
    snapshot_free(s);
    a->dirty = true;
}

static void do_redo(PaintApp *a)
{
    if (a->redo_n == 0) return;
    Snapshot *cur = snapshot_capture(a);
    if (cur) stack_push(&a->undo, &a->undo_n, &a->undo_cap, cur);
    while (a->undo_n > HISTORY_MAX) {
        snapshot_free(a->undo[0]);
        memmove(a->undo, a->undo + 1, sizeof(Snapshot *) * (size_t)(a->undo_n - 1));
        a->undo_n--;
    }
    Snapshot *s = a->redo[--a->redo_n];
    snapshot_apply(a, s);
    snapshot_free(s);
    a->dirty = true;
}

/* ---------------- selection ---------------- */

static void selection_clear(PaintApp *a)
{
    if (a->sel_mask) { SDL_free(a->sel_mask); a->sel_mask = NULL; }
    if (a->float_surf) { SDL_DestroySurface(a->float_surf); a->float_surf = NULL; }
    if (a->float_tex) { SDL_DestroyTexture(a->float_tex); a->float_tex = NULL; }
    if (a->path_x) { SDL_free(a->path_x); a->path_x = NULL; }
    if (a->path_y) { SDL_free(a->path_y); a->path_y = NULL; }
    a->path_n = a->path_cap = 0;
    a->sel_active = false;
    a->sel_floating = false;
    a->sel_dragging = false;
    a->sel_moving = false;
    a->sel_move_armed = false;
}

static void sel_ensure_mask(PaintApp *a, bool all)
{
    if (!a->sel_mask) {
        int w = a->sel.w > 0 ? a->sel.w : 0;
        int h = a->sel.h > 0 ? a->sel.h : 0;
        a->sel_mask = SDL_malloc((size_t)(w * h > 0 ? w * h : 1));
        if (a->sel_mask) memset(a->sel_mask, all ? 1 : 0, (size_t)(w * h));
    }
}

static bool selection_contains(PaintApp *a, int x, int y)
{
    if (!a->sel_active) return false;
    if (x < a->sel.x || y < a->sel.y || x >= a->sel.x + a->sel.w || y >= a->sel.y + a->sel.h)
        return false;
    if (a->sel_floating) {
        if (a->sel_mask && x >= a->sel.x && y >= a->sel.y &&
            x < a->sel.x + a->sel.w && y < a->sel.y + a->sel.h)
            return a->sel_mask[(y - a->sel.y) * a->sel.w + (x - a->sel.x)] != 0;
        return true;
    }
    if (a->sel_mask) return a->sel_mask[(y - a->sel.y) * a->sel.w + (x - a->sel.x)] != 0;
    return true;
}

static void selection_set_rect(PaintApp *a, int x0, int y0, int x1, int y1)
{
    if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
    if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= a->cw) x1 = a->cw - 1;
    if (y1 >= a->ch) y1 = a->ch - 1;
    if (x1 < x0 || y1 < y0) { selection_clear(a); return; }
    if (a->sel_mask) { SDL_free(a->sel_mask); a->sel_mask = NULL; }
    if (a->path_x) { SDL_free(a->path_x); a->path_x = NULL; }
    if (a->path_y) { SDL_free(a->path_y); a->path_y = NULL; }
    a->path_n = a->path_cap = 0;
    a->sel = (SDL_Rect){ x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
    a->sel_active = true;
    a->sel_floating = false;
    a->sel_freeform = false;
}

static void selection_lift(PaintApp *a)
{
    if (!a->sel_active || a->sel_floating) return;
    sel_ensure_mask(a, true);
    int w = a->sel.w, h = a->sel.h;
    SDL_Surface *fs = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    if (!fs) return;
    SDL_FillSurfaceRect(fs, NULL, 0);
    Uint32 bgc = packc(a->bg);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int cxp = a->sel.x + x, cyp = a->sel.y + y;
            bool inb = cxp >= 0 && cyp >= 0 && cxp < a->cw && cyp < a->ch;
            if (!a->sel_mask || a->sel_mask[y * w + x]) {
                setpx(fs, x, y, inb ? getpx(a->canvas, cxp, cyp) : 0);
                if (inb) setpx(a->canvas, cxp, cyp, bgc);
            } else {
                setpx(fs, x, y, 0);
            }
        }
    }
    a->float_surf = fs;
    a->float_x = a->sel.x;
    a->float_y = a->sel.y;
    a->sel_floating = true;
    a->float_tex = SDL_CreateTexture(a->ren, SDL_PIXELFORMAT_ARGB8888,
                                     SDL_TEXTUREACCESS_STREAMING, w, h);
    if (a->float_tex) {
        SDL_SetTextureScaleMode(a->float_tex, SDL_SCALEMODE_NEAREST);
        SDL_SetTextureBlendMode(a->float_tex, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(a->float_tex, NULL, fs->pixels, fs->pitch);
    }
    mark_dirty(a);
}

static void selection_commit(PaintApp *a)
{
    if (!a->sel_floating || !a->float_surf) {
        a->sel_floating = false;
        return;
    }
    SDL_SetSurfaceBlendMode(a->float_surf, SDL_BLENDMODE_BLEND);
    SDL_Rect dst = { a->float_x, a->float_y, 0, 0 };
    SDL_BlitSurface(a->float_surf, NULL, a->canvas, &dst);
    a->sel = (SDL_Rect){ a->float_x, a->float_y, a->float_surf->w, a->float_surf->h };
    SDL_DestroySurface(a->float_surf);
    a->float_surf = NULL;
    if (a->float_tex) { SDL_DestroyTexture(a->float_tex); a->float_tex = NULL; }
    a->sel_floating = false;
    mark_dirty(a);
}

static void selection_copy(PaintApp *a, bool cut)
{
    if (!a->sel_active) return;
    if (a->clipboard) { SDL_DestroySurface(a->clipboard); a->clipboard = NULL; }
    if (a->sel_floating && a->float_surf) {
        a->clipboard = copy_surface(a->float_surf);
        if (a->clipboard) set_os_clipboard_png(a->clipboard);
        if (cut) {
            history_push(a);
            selection_clear(a);
            mark_dirty(a);
        }
        return;
    }
    sel_ensure_mask(a, true);
    int w = a->sel.w, h = a->sel.h;
    SDL_Surface *cp = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    if (!cp) return;
    SDL_FillSurfaceRect(cp, NULL, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (a->sel_mask && !a->sel_mask[y * w + x]) continue;
            int cxp = a->sel.x + x, cyp = a->sel.y + y;
            bool inb = cxp >= 0 && cyp >= 0 && cxp < a->cw && cyp < a->ch;
            setpx(cp, x, y, inb ? getpx(a->canvas, cxp, cyp) : 0);
        }
    }
    a->clipboard = cp;
    if (a->clipboard) set_os_clipboard_png(a->clipboard);
    if (cut) {
        history_push(a);
        Uint32 bgc = packc(a->bg);
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++)
                if (!a->sel_mask || a->sel_mask[y * w + x])
                    setpx(a->canvas, a->sel.x + x, a->sel.y + y, bgc);
        selection_clear(a);
        mark_dirty(a);
    }
}

static void selection_paste(PaintApp *a)
{
    set_tool(a, TOOL_SELECT);
    SDL_Surface *os = get_clipboard_image();
    if (os) {
        if (a->clipboard) SDL_DestroySurface(a->clipboard);
        a->clipboard = copy_surface(os);
        paste_surface(a, os);
        SDL_DestroySurface(os);
        return;
    }
    if (a->clipboard) paste_surface(a, a->clipboard);
}

static void selection_delete(PaintApp *a)
{
    if (!a->sel_active) return;
    if (a->sel_floating) {
        history_push(a);
        selection_clear(a);
        mark_dirty(a);
        return;
    }
    history_push(a);
    sel_ensure_mask(a, true);
    Uint32 bgc = packc(a->bg);
    for (int y = 0; y < a->sel.h; y++)
        for (int x = 0; x < a->sel.w; x++) {
            int cxp = a->sel.x + x, cyp = a->sel.y + y;
            if (cxp < 0 || cyp < 0 || cxp >= a->cw || cyp >= a->ch) continue;
            if (!a->sel_mask || a->sel_mask[y * a->sel.w + x])
                setpx(a->canvas, cxp, cyp, bgc);
        }
    selection_clear(a);
    mark_dirty(a);
}

static void selection_select_all(PaintApp *a)
{
    selection_commit(a);
    selection_set_rect(a, 0, 0, a->cw - 1, a->ch - 1);
}

static void selection_invert(PaintApp *a)
{
    selection_commit(a);
    int W = a->cw, H = a->ch;
    Uint8 *nm = SDL_malloc((size_t)(W * H));
    if (!nm) return;
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            bool old = false;
            if (a->sel_active && x >= a->sel.x && y >= a->sel.y &&
                x < a->sel.x + a->sel.w && y < a->sel.y + a->sel.h) {
                if (a->sel_mask) old = a->sel_mask[(y - a->sel.y) * a->sel.w + (x - a->sel.x)] != 0;
                else old = true;
            }
            nm[y * W + x] = old ? 0 : 1;
        }
    }
    if (a->sel_mask) SDL_free(a->sel_mask);
    a->sel_mask = nm;
    if (a->path_x) { SDL_free(a->path_x); a->path_x = NULL; }
    if (a->path_y) { SDL_free(a->path_y); a->path_y = NULL; }
    a->path_n = a->path_cap = 0;
    a->sel = (SDL_Rect){ 0, 0, W, H };
    a->sel_active = true;
    a->sel_floating = false;
    a->sel_freeform = false;
}

static void selection_crop(PaintApp *a)
{
    if (!a->sel_active) return;
    selection_commit(a);
    history_push(a);
    sel_ensure_mask(a, true);
    int w = a->sel.w, h = a->sel.h;
    SDL_Surface *nc = make_canvas(w, h, a->bg);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int cxp = a->sel.x + x, cyp = a->sel.y + y;
            if (cxp < 0 || cyp < 0 || cxp >= a->cw || cyp >= a->ch) continue;
            if (!a->sel_mask || a->sel_mask[y * w + x])
                setpx(nc, x, y, getpx(a->canvas, cxp, cyp));
        }
    set_canvas(a, nc);
    selection_clear(a);
    mark_dirty(a);
}

/* ---------------- transforms ---------------- */

static void invert_region(PaintApp *a, bool use_sel)
{
    history_push(a);
    if (a->sel_floating) selection_commit(a);
    int x0 = 0, y0 = 0, x1 = a->cw - 1, y1 = a->ch - 1;
    if (use_sel && a->sel_active && !a->sel_floating) {
        x0 = a->sel.x; y0 = a->sel.y; x1 = a->sel.x + a->sel.w - 1; y1 = a->sel.y + a->sel.h - 1;
    }
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 >= a->cw) x1 = a->cw - 1;
    if (y1 >= a->ch) y1 = a->ch - 1;
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            if (use_sel && a->sel_active && a->sel_mask &&
                !a->sel_mask[(y - a->sel.y) * a->sel.w + (x - a->sel.x)]) continue;
            Uint32 c = getpx(a->canvas, x, y);
            if ((c >> 24) == 0) continue;
            Uint32 r = 255 - ((c >> 16) & 0xff);
            Uint32 g = 255 - ((c >> 8) & 0xff);
            Uint32 b = 255 - (c & 0xff);
            setpx(a->canvas, x, y, 0xff000000u | (r << 16) | (g << 8) | b);
        }
    }
    mark_dirty(a);
}

static SDL_Surface *extract_target(PaintApp *a, int *ox, int *oy);
static void clear_selection_area(PaintApp *a);
static void set_selection_from_surface(PaintApp *a, SDL_Surface *s, int x, int y);
static void selection_adopt_surface(PaintApp *a, SDL_Surface *surf, int x, int y);
static SDL_Surface *transform_source(PaintApp *a, int *ox, int *oy, bool *was_floating);

static void flip_canvas(PaintApp *a, bool horizontal)
{
    history_push(a);
    if (!a->sel_active) {
        SDL_Surface *src = copy_surface(a->canvas);
        int W = a->cw, H = a->ch;
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                int sx = horizontal ? (W - 1 - x) : x;
                int sy = horizontal ? y : (H - 1 - y);
                setpx(a->canvas, x, y, getpx(src, sx, sy));
            }
        }
        SDL_DestroySurface(src);
        mark_dirty(a);
        return;
    }
    int ox, oy;
    bool was_floating = false;
    SDL_Surface *src = transform_source(a, &ox, &oy, &was_floating);
    if (!src) return;
    int w = src->w, h = src->h;
    SDL_Surface *dst = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    if (!dst) { SDL_DestroySurface(src); return; }
    SDL_FillSurfaceRect(dst, NULL, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int dx = horizontal ? (w - 1 - x) : x;
            int dy = horizontal ? y : (h - 1 - y);
            setpx(dst, dx, dy, getpx(src, x, y));
        }
    }
    if (!was_floating) clear_selection_area(a);
    selection_adopt_surface(a, dst, ox, oy);
    if (a->sel_freeform && a->path_n >= 2 && a->path_x && a->path_y) {
        for (int i = 0; i < a->path_n; i++) {
            int lx = a->path_x[i] - ox, ly = a->path_y[i] - oy, nx, ny;
            if (horizontal) { nx = w - 1 - lx; ny = ly; }
            else { nx = lx; ny = h - 1 - ly; }
            a->path_x[i] = ox + nx;
            a->path_y[i] = oy + ny;
        }
    }
    SDL_DestroySurface(src);
    mark_dirty(a);
}

static void commit_float(PaintApp *a)
{
    if (a->sel_floating) selection_commit(a);
}

static SDL_Surface *extract_target(PaintApp *a, int *ox, int *oy)
{
    commit_float(a);
    int x0 = 0, y0 = 0, w = a->cw, h = a->ch;
    if (a->sel_active) {
        x0 = a->sel.x;
        y0 = a->sel.y;
        w = a->sel.w;
        h = a->sel.h;
        sel_ensure_mask(a, true);
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    SDL_Surface *s = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return NULL;
    SDL_FillSurfaceRect(s, NULL, 0);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (a->sel_active && a->sel_mask && !a->sel_mask[y * w + x]) continue;
            int cx = x0 + x, cy = y0 + y;
            if (cx < 0 || cy < 0 || cx >= a->cw || cy >= a->ch) continue;
            setpx(s, x, y, getpx(a->canvas, cx, cy));
        }
    }
    *ox = x0;
    *oy = y0;
    return s;
}

static SDL_Surface *transform_source(PaintApp *a, int *ox, int *oy, bool *was_floating)
{
    if (a->sel_active && a->sel_floating && a->float_surf) {
        *was_floating = true;
        *ox = a->float_x;
        *oy = a->float_y;
        return copy_surface(a->float_surf);
    }
    *was_floating = false;
    return extract_target(a, ox, oy);
}

static void clear_selection_area(PaintApp *a)
{
    if (!a->sel_active) return;
    Uint32 bg = packc(a->bg);
    sel_ensure_mask(a, true);
    for (int y = 0; y < a->sel.h; y++)
        for (int x = 0; x < a->sel.w; x++)
            if (!a->sel_mask || a->sel_mask[y * a->sel.w + x]) {
                int cx = a->sel.x + x, cy = a->sel.y + y;
                if (cx >= 0 && cy >= 0 && cx < a->cw && cy < a->ch)
                    setpx(a->canvas, cx, cy, bg);
            }
}

static void set_selection_from_surface(PaintApp *a, SDL_Surface *s, int x, int y)
{
    if (a->sel_mask) { SDL_free(a->sel_mask); a->sel_mask = NULL; }
    bool all = true;
    for (int yy = 0; yy < s->h && all; yy++)
        for (int xx = 0; xx < s->w; xx++)
            if ((getpx(s, xx, yy) >> 24) == 0) { all = false; break; }
    a->sel = (SDL_Rect){ x, y, s->w, s->h };
    a->sel_active = true;
    a->sel_floating = false;
    a->sel_freeform = !all;
    if (!all) {
        a->sel_mask = SDL_malloc((size_t)s->w * (size_t)s->h);
        if (a->sel_mask)
            for (int yy = 0; yy < s->h; yy++)
                for (int xx = 0; xx < s->w; xx++)
                    a->sel_mask[yy * s->w + xx] = (getpx(s, xx, yy) >> 24) ? 1 : 0;
    }
}

static void selection_adopt_surface(PaintApp *a, SDL_Surface *surf, int x, int y)
{
    if (a->float_surf) { SDL_DestroySurface(a->float_surf); a->float_surf = NULL; }
    if (a->float_tex) { SDL_DestroyTexture(a->float_tex); a->float_tex = NULL; }
    a->float_surf = surf;
    a->float_x = x;
    a->float_y = y;
    set_selection_from_surface(a, surf, x, y);
    a->sel_floating = true;
    rebuild_float_tex(a);
    mark_dirty(a);
}

static SDL_Surface *scale_skew_surface(SDL_Surface *src, int nw, int nh, float skx, float sky,
                                       Uint32 fill, int *off_x, int *off_y)
{
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    if (nw > MAX_DIM) nw = MAX_DIM;
    if (nh > MAX_DIM) nh = MAX_DIM;
    SDL_Surface *scaled = SDL_CreateSurface(nw, nh, SDL_PIXELFORMAT_ARGB8888);
    if (!scaled) return NULL;
    SDL_FillSurfaceRect(scaled, NULL, fill);
    raw_blit_scaled_ex(src, scaled,
                       surface_has_transparency(src) ? SDL_SCALEMODE_NEAREST : g_resample_mode);

    float tanx = tanf(skx * (float)M_PI / 180.0f);
    float tany = tanf(sky * (float)M_PI / 180.0f);

    float ex = (float)(nw - 1), ey = (float)(nh - 1);
    float cx[4] = { 0.0f, ex, 0.0f, ex };
    float cy[4] = { 0.0f, 0.0f, ey, ey };
    float minX = 0.0f, maxX = 0.0f, minY = 0.0f, maxY = 0.0f;
    for (int i = 0; i < 4; i++) {
        float X = cx[i] + tanx * cy[i];
        float Y = cy[i] + tany * X;
        if (i == 0) { minX = maxX = X; minY = maxY = Y; }
        else {
            if (X < minX) minX = X;
            if (X > maxX) maxX = X;
            if (Y < minY) minY = Y;
            if (Y > maxY) maxY = Y;
        }
    }
    int bx = (int)floorf(minX), by = (int)floorf(minY);
    int outw = (int)ceilf(maxX) - bx + 1;
    int outh = (int)ceilf(maxY) - by + 1;
    if (off_x) *off_x = bx;
    if (off_y) *off_y = by;

    int flat = (tanx == 0.0f && tany == 0.0f);
    if (flat && outw == nw && outh == nh) return scaled;

    if (outw < 1) outw = 1;
    if (outh < 1) outh = 1;
    if (outw > MAX_DIM) outw = MAX_DIM;
    if (outh > MAX_DIM) outh = MAX_DIM;
    SDL_Surface *dst = SDL_CreateSurface(outw, outh, SDL_PIXELFORMAT_ARGB8888);
    if (!dst) { SDL_DestroySurface(scaled); return NULL; }
    SDL_FillSurfaceRect(dst, NULL, fill);
    float det = 1.0f + tanx * tany;
    for (int y = 0; y < outh; y++) {
        for (int x = 0; x < outw; x++) {
            float X = (float)(x + bx), Y = (float)(y + by);
            float sy = Y - tany * X;
            float sx = X * det - tanx * Y;
            int ix = (int)lroundf(sx), iy = (int)lroundf(sy);
            if (ix >= 0 && iy >= 0 && ix < nw && iy < nh)
                setpx(dst, x, y, getpx(scaled, ix, iy));
        }
    }
    SDL_DestroySurface(scaled);
    return dst;
}

static SDL_Surface *rotate_surface(SDL_Surface *src, float deg, int *out_w, int *out_h, Uint32 fill)
{
    int sw = src->w, sh = src->h;
    float rad = deg * (float)M_PI / 180.0f;
    float cs = cosf(rad), sn = sinf(rad);
    int nw = (int)ceilf(fabsf((float)sw * cs) + fabsf((float)sh * sn));
    int nh = (int)ceilf(fabsf((float)sw * sn) + fabsf((float)sh * cs));
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    SDL_Surface *dst = SDL_CreateSurface(nw, nh, SDL_PIXELFORMAT_ARGB8888);
    if (!dst) return NULL;
    SDL_FillSurfaceRect(dst, NULL, fill);
    float scx = (float)sw * 0.5f, scy = (float)sh * 0.5f;
    float dcx = (float)nw * 0.5f, dcy = (float)nh * 0.5f;
    for (int y = 0; y < nh; y++) {
        for (int x = 0; x < nw; x++) {
            float rx = (float)x + 0.5f - dcx, ry = (float)y + 0.5f - dcy;
            float sx = scx + rx * cs + ry * sn;
            float sy = scy - rx * sn + ry * cs;
            int ix = (int)floorf(sx), iy = (int)floorf(sy);
            if (ix >= 0 && iy >= 0 && ix < sw && iy < sh)
                setpx(dst, x, y, getpx(src, ix, iy));
        }
    }
    *out_w = nw;
    *out_h = nh;
    return dst;
}

static void op_rotate_quarter(PaintApp *a, int quarter)
{
    history_push(a);
    if (!a->sel_active) {
        int W = a->cw, H = a->ch;
        SDL_Surface *src = copy_surface(a->canvas);
        int nw = W, nh = H;
        if (quarter == 1 || quarter == 3) { nw = H; nh = W; }
        SDL_Surface *dst = SDL_CreateSurface(nw, nh, SDL_PIXELFORMAT_ARGB8888);
        SDL_FillSurfaceRect(dst, NULL, 0);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                Uint32 c = getpx(src, x, y);
                int dx, dy;
                if (quarter == 1) { dx = H - 1 - y; dy = x; }
                else if (quarter == 3) { dx = y; dy = W - 1 - x; }
                else { dx = W - 1 - x; dy = H - 1 - y; }
                setpx(dst, dx, dy, c);
            }
        SDL_DestroySurface(src);
        set_canvas(a, dst);
        selection_clear(a);
        mark_dirty(a);
        return;
    }
    int ox, oy;
    bool was_floating = false;
    SDL_Surface *src = transform_source(a, &ox, &oy, &was_floating);
    if (!src) return;
    int w = src->w, h = src->h;
    int nw = w, nh = h;
    if (quarter == 1 || quarter == 3) { nw = h; nh = w; }
    SDL_Surface *dst = SDL_CreateSurface(nw, nh, SDL_PIXELFORMAT_ARGB8888);
    SDL_FillSurfaceRect(dst, NULL, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            Uint32 c = getpx(src, x, y);
            int dx, dy;
            if (quarter == 1) { dx = h - 1 - y; dy = x; }
            else if (quarter == 3) { dx = y; dy = w - 1 - x; }
            else { dx = w - 1 - x; dy = h - 1 - y; }
            setpx(dst, dx, dy, c);
        }
    if (!was_floating) clear_selection_area(a);
    int ccx = ox + w / 2, ccy = oy + h / 2;
    int px = ccx - nw / 2, py = ccy - nh / 2;
    selection_adopt_surface(a, dst, px, py);
    if (a->sel_freeform && a->path_n >= 2 && a->path_x && a->path_y) {
        for (int i = 0; i < a->path_n; i++) {
            int lx = a->path_x[i] - ox, ly = a->path_y[i] - oy, nx, ny;
            if (quarter == 1) { nx = h - 1 - ly; ny = lx; }
            else if (quarter == 3) { nx = ly; ny = w - 1 - lx; }
            else { nx = w - 1 - lx; ny = h - 1 - ly; }
            a->path_x[i] = px + nx;
            a->path_y[i] = py + ny;
        }
    }
    SDL_DestroySurface(src);
    mark_dirty(a);
}

static void op_rotate_angle(PaintApp *a, float deg)
{
    history_push(a);
    if (!a->sel_active) {
        SDL_Surface *src = copy_surface(a->canvas);
        int nw = 0, nh = 0;
        SDL_Surface *dst = rotate_surface(src, deg, &nw, &nh, packc(a->bg));
        SDL_DestroySurface(src);
        if (!dst) return;
        set_canvas(a, dst);
        selection_clear(a);
        mark_dirty(a);
        return;
    }
    int ox, oy;
    bool was_floating = false;
    SDL_Surface *src = transform_source(a, &ox, &oy, &was_floating);
    if (!src) return;
    int w = src->w, h = src->h;
    int nw = 0, nh = 0;
    SDL_Surface *dst = rotate_surface(src, deg, &nw, &nh, 0);
    if (!dst) { SDL_DestroySurface(src); return; }
    if (!was_floating) clear_selection_area(a);
    int ccx = ox + w / 2, ccy = oy + h / 2;
    int px = ccx - nw / 2, py = ccy - nh / 2;
    selection_adopt_surface(a, dst, px, py);
    if (a->sel_freeform && a->path_n >= 2 && a->path_x && a->path_y) {
        float rad = deg * (float)M_PI / 180.0f;
        float cs = cosf(rad), sn = sinf(rad);
        float scx = (float)w * 0.5f, scy = (float)h * 0.5f;
        float dcx = (float)nw * 0.5f, dcy = (float)nh * 0.5f;
        for (int i = 0; i < a->path_n; i++) {
            float lx = (float)(a->path_x[i] - ox) - scx;
            float ly = (float)(a->path_y[i] - oy) - scy;
            a->path_x[i] = px + (int)lroundf(dcx + lx * cs - ly * sn);
            a->path_y[i] = py + (int)lroundf(dcy + lx * sn + ly * cs);
        }
    }
    SDL_DestroySurface(src);
    mark_dirty(a);
}

static void op_scale_skew(PaintApp *a, int nw, int nh, float skx, float sky)
{
    history_push(a);
    if (!a->sel_active) {
        SDL_Surface *scaled = scale_skew_surface(a->canvas, nw, nh, skx, sky, packc(a->bg), NULL, NULL);
        if (!scaled) return;
        set_canvas(a, scaled);
        selection_clear(a);
        mark_dirty(a);
        return;
    }
    int ox, oy;
    bool was_floating = false;
    SDL_Surface *src = transform_source(a, &ox, &oy, &was_floating);
    if (!src) return;
    int w = src->w, h = src->h;
    int offx = 0, offy = 0;
    SDL_Surface *dst = scale_skew_surface(src, nw, nh, skx, sky, 0, &offx, &offy);
    if (!dst) { SDL_DestroySurface(src); return; }
    if (!was_floating) clear_selection_area(a);
    selection_adopt_surface(a, dst, ox, oy);
    if (a->sel_freeform && a->path_n >= 2 && a->path_x && a->path_y) {
        float sxr = (float)nw / (float)w, syr = (float)nh / (float)h;
        float tanx = tanf(skx * (float)M_PI / 180.0f);
        float tany = tanf(sky * (float)M_PI / 180.0f);
        for (int i = 0; i < a->path_n; i++) {
            float X = (float)(a->path_x[i] - ox) * sxr;
            float Y = (float)(a->path_y[i] - oy) * syr;
            X += tanx * Y;
            Y += tany * X;
            a->path_x[i] = ox + (int)lroundf(X) - offx;
            a->path_y[i] = oy + (int)lroundf(Y) - offy;
        }
    }
    SDL_DestroySurface(src);
    mark_dirty(a);
}

/* ---------------- resize interactions ---------------- */

static void rebuild_float_tex(PaintApp *a)
{
    if (a->float_tex) { SDL_DestroyTexture(a->float_tex); a->float_tex = NULL; }
    if (a->float_surf) {
        a->float_tex = SDL_CreateTexture(a->ren, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_STREAMING,
                                         a->float_surf->w, a->float_surf->h);
        if (a->float_tex) {
            SDL_SetTextureScaleMode(a->float_tex, SDL_SCALEMODE_NEAREST);
            SDL_SetTextureBlendMode(a->float_tex, SDL_BLENDMODE_BLEND);
            SDL_UpdateTexture(a->float_tex, NULL, a->float_surf->pixels, a->float_surf->pitch);
        }
    }
}

static void canvas_resize_begin(PaintApp *a, int handle, int cx, int cy)
{
    a->resize_prev_dirty = a->dirty;
    history_push(a);
    text_commit(a);
    if (a->sel_active && !a->sel_floating) selection_lift(a);
    a->canvas_resizing = true;
    a->canvas_handle = handle;
    a->cr_start_x = cx;
    a->cr_start_y = cy;
    a->cr_cw = a->cw;
    a->cr_ch = a->ch;
    if (a->cr_orig) SDL_DestroySurface(a->cr_orig);
    a->cr_orig = copy_surface(a->canvas);
}

static void canvas_resize_update(PaintApp *a, int cx, int cy)
{
    if (!a->cr_orig) return;
    int dx = cx - a->cr_start_x;
    int dy = cy - a->cr_start_y;
    int x0 = 0, y0 = 0, w = a->cr_cw, h = a->cr_ch;
    int H = a->canvas_handle;
    if (H == 0 || H == 6 || H == 7) { x0 += dx; w -= dx; }
    if (H == 2 || H == 3 || H == 4) { w += dx; }
    if (H == 0 || H == 1 || H == 2) { y0 += dy; h -= dy; }
    if (H == 4 || H == 5 || H == 6) { h += dy; }
    if (w < 1) { w = 1; x0 = a->cr_cw - 1; }
    if (h < 1) { h = 1; y0 = a->cr_ch - 1; }
    if (w > MAX_DIM) w = MAX_DIM;
    if (h > MAX_DIM) h = MAX_DIM;
    SDL_Surface *ns = make_canvas(w, h, a->bg);
    if (!ns) return;
    SDL_Rect dst = { -x0, -y0, 0, 0 };
    raw_blit(a->cr_orig, ns, &dst);
    set_canvas(a, ns);
}

static void canvas_resize_end(PaintApp *a)
{
    a->canvas_resizing = false;
    if (a->cr_orig) { SDL_DestroySurface(a->cr_orig); a->cr_orig = NULL; }
    clamp_view(a);
    char buf[64];
    snprintf(buf, sizeof buf, "Canvas %d x %d", a->cw, a->ch);
    set_status(a, buf);
}

static void canvas_resize_cancel(PaintApp *a)
{
    if (a->cr_orig) set_canvas(a, copy_surface(a->cr_orig));
    a->dirty = a->resize_prev_dirty;
    canvas_resize_end(a);
}

static SDL_Surface *mask_surface_from_sel(PaintApp *a)
{
    if (!a->sel_mask) return NULL;
    SDL_Surface *m = SDL_CreateSurface(a->sel.w, a->sel.h, SDL_PIXELFORMAT_ARGB8888);
    if (!m) return NULL;
    SDL_FillSurfaceRect(m, NULL, 0);
    for (int y = 0; y < a->sel.h; y++)
        for (int x = 0; x < a->sel.w; x++)
            if (a->sel_mask[y * a->sel.w + x]) setpx(m, x, y, 0xffffffffu);
    return m;
}

static void sel_resize_realize(PaintApp *a)
{
    if (a->sr_color) return;
    a->resize_prev_dirty = a->dirty;
    history_push(a);
    if (!a->sel_floating) selection_lift(a);
    if (!a->float_surf) return;
    a->sr_color = copy_surface(a->float_surf);
    a->sr_mask = mask_surface_from_sel(a);
    if (a->sr_path_x) { SDL_free(a->sr_path_x); a->sr_path_x = NULL; }
    if (a->sr_path_y) { SDL_free(a->sr_path_y); a->sr_path_y = NULL; }
    a->sr_path_n = 0;
    if (a->sel_freeform && a->path_n > 0 && a->path_x && a->path_y) {
        a->sr_path_x = SDL_malloc(sizeof(int) * (size_t)a->path_n);
        a->sr_path_y = SDL_malloc(sizeof(int) * (size_t)a->path_n);
        if (a->sr_path_x && a->sr_path_y) {
            memcpy(a->sr_path_x, a->path_x, sizeof(int) * (size_t)a->path_n);
            memcpy(a->sr_path_y, a->path_y, sizeof(int) * (size_t)a->path_n);
            a->sr_path_n = a->path_n;
        } else {
            SDL_free(a->sr_path_x); a->sr_path_x = NULL;
            SDL_free(a->sr_path_y); a->sr_path_y = NULL;
        }
    }
}

static void sel_resize_begin(PaintApp *a, int handle, int cx, int cy)
{
    a->resize_prev_dirty = a->dirty;
    a->sel_resizing = true;
    a->sel_handle = handle;
    a->sr_start_x = cx;
    a->sr_start_y = cy;
    a->sr_orig = a->sel;
    if (a->sr_color) { SDL_DestroySurface(a->sr_color); a->sr_color = NULL; }
    if (a->sr_mask) { SDL_DestroySurface(a->sr_mask); a->sr_mask = NULL; }
}

static void sel_resize_update(PaintApp *a, int cx, int cy, bool shift)
{
    if (!a->sr_color) sel_resize_realize(a);
    if (!a->sr_color) return;
    int dx = cx - a->sr_start_x;
    int dy = cy - a->sr_start_y;
    int x = a->sr_orig.x, y = a->sr_orig.y, w = a->sr_orig.w, h = a->sr_orig.h;
    int H = a->sel_handle;
    if (H == 0 || H == 6 || H == 7) { x += dx; w -= dx; }
    if (H == 2 || H == 3 || H == 4) { w += dx; }
    if (H == 0 || H == 1 || H == 2) { y += dy; h -= dy; }
    if (H == 4 || H == 5 || H == 6) { h += dy; }
    if (w < 2) w = 2;
    if (h < 2) h = 2;
    if (w > MAX_DIM) w = MAX_DIM;
    if (h > MAX_DIM) h = MAX_DIM;

    if (shift && (H == 0 || H == 2 || H == 4 || H == 6)) {
        int ow = a->sr_orig.w, oh = a->sr_orig.h;
        if (ow > 0 && oh > 0) {
            float ar = (float)ow / (float)oh;
            if ((float)w / (float)h > ar) w = (int)lroundf((float)h * ar);
            else h = (int)lroundf((float)w / ar);
            if (w < 2) w = 2;
            if (h < 2) h = 2;
            if (w > MAX_DIM) w = MAX_DIM;
            if (h > MAX_DIM) h = MAX_DIM;
            int ax = a->sr_orig.x, ay = a->sr_orig.y;
            int anchorX = (H == 0 || H == 6) ? ax + ow : ax;
            int anchorY = (H == 0 || H == 2) ? ay + oh : ay;
            x = (H == 0 || H == 6) ? anchorX - w : anchorX;
            y = (H == 0 || H == 2) ? anchorY - h : anchorY;
        }
    }

    SDL_Surface *ns = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    if (!ns) return;
    SDL_FillSurfaceRect(ns, NULL, 0);
    raw_blit_scaled_ex(a->sr_color, ns,
                       surface_has_transparency(a->sr_color) ? SDL_SCALEMODE_NEAREST : g_resample_mode);
    if (a->float_surf) SDL_DestroySurface(a->float_surf);
    a->float_surf = ns;

    if (a->sr_mask) {
        SDL_Surface *nm = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
        SDL_FillSurfaceRect(nm, NULL, 0);
        raw_blit_scaled_ex(a->sr_mask, nm, SDL_SCALEMODE_NEAREST);
        if (a->sel_mask) SDL_free(a->sel_mask);
        a->sel_mask = SDL_malloc((size_t)(w * h));
        for (int yy = 0; yy < h; yy++)
            for (int xx = 0; xx < w; xx++)
                a->sel_mask[yy * w + xx] = (getpx(nm, xx, yy) >> 24) ? 1 : 0;
        SDL_DestroySurface(nm);
    } else if (a->sel_mask) {
        SDL_free(a->sel_mask);
        a->sel_mask = NULL;
    }

    a->float_x = x;
    a->float_y = y;
    a->sel = (SDL_Rect){ x, y, w, h };
    if (a->sel_freeform && a->sr_path_n > 0 && a->sr_path_x && a->sr_path_y &&
        a->sr_orig.w > 0 && a->sr_orig.h > 0) {
        if (a->path_x) { SDL_free(a->path_x); a->path_x = NULL; }
        if (a->path_y) { SDL_free(a->path_y); a->path_y = NULL; }
        a->path_x = SDL_malloc(sizeof(int) * (size_t)a->sr_path_n);
        a->path_y = SDL_malloc(sizeof(int) * (size_t)a->sr_path_n);
        if (a->path_x && a->path_y) {
            for (int i = 0; i < a->sr_path_n; i++) {
                float fx = (float)(a->sr_path_x[i] - a->sr_orig.x) * (float)w / (float)a->sr_orig.w;
                float fy = (float)(a->sr_path_y[i] - a->sr_orig.y) * (float)h / (float)a->sr_orig.h;
                a->path_x[i] = x + (int)lroundf(fx);
                a->path_y[i] = y + (int)lroundf(fy);
            }
            a->path_n = a->sr_path_n;
            a->path_cap = a->sr_path_n;
        } else {
            SDL_free(a->path_x); SDL_free(a->path_y);
            a->path_x = a->path_y = NULL;
            a->path_n = a->path_cap = 0;
        }
    }
    rebuild_float_tex(a);
    mark_dirty(a);
}

static void sel_resize_end(PaintApp *a)
{
    a->sel_resizing = false;
    if (a->sr_color) { SDL_DestroySurface(a->sr_color); a->sr_color = NULL; }
    if (a->sr_mask) { SDL_DestroySurface(a->sr_mask); a->sr_mask = NULL; }
    if (a->sr_path_x) { SDL_free(a->sr_path_x); a->sr_path_x = NULL; }
    if (a->sr_path_y) { SDL_free(a->sr_path_y); a->sr_path_y = NULL; }
    a->sr_path_n = 0;
}

static void sel_resize_cancel(PaintApp *a)
{
    if (a->sr_color) {
        if (a->float_surf) SDL_DestroySurface(a->float_surf);
        a->float_surf = copy_surface(a->sr_color);
        a->sel = a->sr_orig;
        a->float_x = a->sel.x;
        a->float_y = a->sel.y;
        if (a->sel_mask) { SDL_free(a->sel_mask); a->sel_mask = NULL; }
        if (a->sr_mask) {
            a->sel_mask = SDL_malloc((size_t)(a->sel.w * a->sel.h));
            if (a->sel_mask) {
                for (int yy = 0; yy < a->sel.h; yy++)
                    for (int xx = 0; xx < a->sel.w; xx++)
                        a->sel_mask[yy * a->sel.w + xx] = (getpx(a->sr_mask, xx, yy) >> 24) ? 1 : 0;
            }
        }
        if (a->path_x) { SDL_free(a->path_x); a->path_x = NULL; }
        if (a->path_y) { SDL_free(a->path_y); a->path_y = NULL; }
        a->path_n = a->path_cap = 0;
        if (a->sr_path_n > 0 && a->sr_path_x && a->sr_path_y) {
            a->path_x = SDL_malloc(sizeof(int) * (size_t)a->sr_path_n);
            a->path_y = SDL_malloc(sizeof(int) * (size_t)a->sr_path_n);
            if (a->path_x && a->path_y) {
                memcpy(a->path_x, a->sr_path_x, sizeof(int) * (size_t)a->sr_path_n);
                memcpy(a->path_y, a->sr_path_y, sizeof(int) * (size_t)a->sr_path_n);
                a->path_n = a->path_cap = a->sr_path_n;
            } else {
                SDL_free(a->path_x); SDL_free(a->path_y);
                a->path_x = a->path_y = NULL;
            }
        }
        rebuild_float_tex(a);
        mark_dirty(a);
    }
    a->dirty = a->resize_prev_dirty;
    sel_resize_end(a);
}

/* ---------------- view ---------------- */

#define VIEW_PAD 10.0f
#define SCROLLBAR 14

static void scroll_metrics(PaintApp *a, SDL_Rect *inner, bool *hb_out, bool *vb_out)
{
    SDL_Rect R = a->canvas_widget ? a->canvas_widget->base.rect : (SDL_Rect){ 0, 0, 0, 0 };
    float cw = (float)a->cw * a->scale;
    float ch = (float)a->ch * a->scale;
    bool vb = ch > (float)R.h + 0.5f;
    bool hb = cw > (float)R.w + 0.5f;
    int iw = R.w - (vb ? SCROLLBAR : 0);
    int ih = R.h - (hb ? SCROLLBAR : 0);
    if (!hb && cw > (float)iw + 0.5f) { vb = true; iw = R.w - SCROLLBAR; }
    if (!vb && ch > (float)ih + 0.5f) { hb = true; ih = R.h - SCROLLBAR; }
    if (iw < 0) iw = 0;
    if (ih < 0) ih = 0;
    if (inner) *inner = (SDL_Rect){ R.x, R.y, iw, ih };
    if (hb_out) *hb_out = hb;
    if (vb_out) *vb_out = vb;
}

static void clamp_view(PaintApp *a)
{
    if (!a->canvas_widget) return;
    SDL_Rect vp;
    scroll_metrics(a, &vp, NULL, NULL);
    if (vp.w < 10 || vp.h < 10) return;
    float minvx = -VIEW_PAD / a->scale;
    float maxvx = (float)a->cw - ((float)vp.w - VIEW_PAD) / a->scale;
    if (maxvx < minvx) maxvx = minvx;
    if (a->view_x < minvx) a->view_x = minvx;
    if (a->view_x > maxvx) a->view_x = maxvx;
    float minvy = -VIEW_PAD / a->scale;
    float maxvy = (float)a->ch - ((float)vp.h - VIEW_PAD) / a->scale;
    if (maxvy < minvy) maxvy = minvy;
    if (a->view_y < minvy) a->view_y = minvy;
    if (a->view_y > maxvy) a->view_y = maxvy;
}

static void view_fit(PaintApp *a)
{
    if (!a->canvas_widget) return;
    SDL_Rect vp;
    scroll_metrics(a, &vp, NULL, NULL);
    if (vp.w < 10 || vp.h < 10) return;
    float sx = (float)(vp.w - (int)(2 * VIEW_PAD)) / (float)a->cw;
    float sy = (float)(vp.h - (int)(2 * VIEW_PAD)) / (float)a->ch;
    a->scale = sx < sy ? sx : sy;
    if (a->scale > 16.0f) a->scale = 16.0f;
    if (a->scale < 0.05f) a->scale = 0.05f;
    a->view_x = -VIEW_PAD / a->scale;
    a->view_y = -VIEW_PAD / a->scale;
    clamp_view(a);
}

static void view_zoom_at(PaintApp *a, float mx, float my, float factor)
{
    if (!a->canvas_widget) return;
    SDL_Rect vp;
    scroll_metrics(a, &vp, NULL, NULL);
    float ns = a->scale * factor;
    if (ns < 0.05f) ns = 0.05f;
    if (ns > 64.0f) ns = 64.0f;
    float cx = a->view_x + (mx - (float)vp.x) / a->scale;
    float cy = a->view_y + (my - (float)vp.y) / a->scale;
    a->scale = ns;
    a->view_x = cx - (mx - (float)vp.x) / ns;
    a->view_y = cy - (my - (float)vp.y) / ns;
    clamp_view(a);
}

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_KEEPALIVE void slopaint_web_zoom(int dir)
{
    PaintApp *a = g_web_app;
    if (!a) return;
    SDL_Rect vp;
    scroll_metrics(a, &vp, NULL, NULL);
    float cx = vp.x + vp.w / 2.0f;
    float cy = vp.y + vp.h / 2.0f;
    view_zoom_at(a, cx, cy, dir > 0 ? 1.25f : 1.0f / 1.25f);
}
#endif

static void canvas_to_screen(PaintApp *a, SDL_Rect vp, float cx, float cy, float *sx, float *sy)
{
    *sx = (float)vp.x + (cx - a->view_x) * a->scale;
    *sy = (float)vp.y + (cy - a->view_y) * a->scale;
}

static void screen_to_canvas(PaintApp *a, SDL_Rect vp, float sx, float sy, int *cx, int *cy)
{
    *cx = (int)floorf(a->view_x + (sx - (float)vp.x) / a->scale);
    *cy = (int)floorf(a->view_y + (sy - (float)vp.y) / a->scale);
}

/* Screen rect of the drawable canvas (image), as opposed to the gray workspace. */
static SDL_Rect canvas_screen_rect(PaintApp *a, SDL_Rect vp)
{
    float dx, dy;
    canvas_to_screen(a, vp, 0.0f, 0.0f, &dx, &dy);
    SDL_Rect r = {
        (int)floorf(dx), (int)floorf(dy),
        (int)ceilf((float)a->cw * a->scale), (int)ceilf((float)a->ch * a->scale)
    };
    return r;
}

static void get_handles(PaintApp *a, SDL_Rect vp, SDL_Rect cr, SDL_FPoint out[8])
{
    float xs[3] = { (float)cr.x, (float)(cr.x + cr.w / 2), (float)(cr.x + cr.w) };
    float ys[3] = { (float)cr.y, (float)(cr.y + cr.h / 2), (float)(cr.y + cr.h) };
    int order[8][2] = { {0,0}, {1,0}, {2,0}, {2,1}, {2,2}, {1,2}, {0,2}, {0,1} };
    SDL_Rect cb = canvas_screen_rect(a, vp);
    for (int i = 0; i < 8; i++) {
        float sx, sy;
        canvas_to_screen(a, vp, xs[order[i][0]], ys[order[i][1]], &sx, &sy);
        /* Handles belong to the drawable canvas only: hide any whose center
         * falls on the surrounding workspace. */
        if (sx < (float)cb.x || sx > (float)(cb.x + cb.w) ||
            sy < (float)cb.y || sy > (float)(cb.y + cb.h)) {
            out[i].x = -100000.0f;
            out[i].y = -100000.0f;
        } else {
            out[i].x = sx;
            out[i].y = sy;
        }
    }
}

static int hit_handle(SDL_FPoint out[8], int n, float mx, float my)
{
    for (int i = 0; i < n; i++) {
        float dx = out[i].x - mx, dy = out[i].y - my;
        if (dx * dx + dy * dy <= 49.0f) return i;
    }
    return -1;
}

static void draw_handles(Gui *g, SDL_FPoint out[8], int n)
{
    for (int i = 0; i < n; i++) {
        if (out[i].x < -1000.0f) continue;
        SDL_Rect r = { (int)out[i].x - 4, (int)out[i].y - 4, 8, 8 };
        gui_draw_rect(g, r, g->theme.accent);
        gui_draw_frame(g, r, (SDL_Color){ 255, 255, 255, 255 });
    }
}

/* canvas keeps only right (3), bottom-right (4), bottom (5) */
static const int canvas_handle_ids[3] = { 3, 4, 5 };

static int canvas_handles(PaintApp *a, SDL_Rect vp, SDL_FPoint out[8])
{
    static const float fxs[3] = { 1.0f, 1.0f, 0.5f };
    static const float fys[3] = { 0.5f, 1.0f, 1.0f };
    static const float oxs[3] = { 9.0f, 9.0f, 0.0f };
    static const float oys[3] = { 0.0f, 9.0f, 9.0f };
    for (int i = 0; i < 3; i++) {
        float sx, sy;
        canvas_to_screen(a, vp, fxs[i] * (float)a->cw, fys[i] * (float)a->ch, &sx, &sy);
        sx += oxs[i];
        sy += oys[i];
        if (sx < (float)vp.x - 10.0f || sx > (float)(vp.x + vp.w) + 10.0f ||
            sy < (float)vp.y - 10.0f || sy > (float)(vp.y + vp.h) + 10.0f) {
            out[i].x = -100000.0f;
            out[i].y = -100000.0f;
        } else {
            out[i].x = sx;
            out[i].y = sy;
        }
    }
    return 3;
}

/* ---------------- scrollbars ---------------- */

static int sb_thumb_size(int track, float content)
{
    int t = content > 0.0f ? (int)((float)track * (float)track / content) : track;
    if (t < 24) t = 24;
    if (t > track) t = track;
    return t;
}

static void hbar_geom(PaintApp *a, SDL_Rect inner, int *tx, int *ty, int *tw, int *thx, int *thw)
{
    SDL_Rect R = a->canvas_widget->base.rect;
    int w = inner.w;
    int thumb = sb_thumb_size(w, (float)a->cw * a->scale);
    float minv = -VIEW_PAD / a->scale;
    float maxv = (float)a->cw - ((float)inner.w - VIEW_PAD) / a->scale;
    if (maxv < minv) maxv = minv;
    float ratio = maxv > minv ? (a->view_x - minv) / (maxv - minv) : 0.0f;
    if (ratio < 0) ratio = 0;
    if (ratio > 1) ratio = 1;
    *tx = R.x;
    *ty = R.y + inner.h;
    *tw = w;
    *thx = R.x + (int)(ratio * (float)(w - thumb));
    *thw = thumb;
}

static void vbar_geom(PaintApp *a, SDL_Rect inner, int *tx, int *ty, int *th, int *thy, int *thh)
{
    SDL_Rect R = a->canvas_widget->base.rect;
    int h = inner.h;
    int thumb = sb_thumb_size(h, (float)a->ch * a->scale);
    float minv = -VIEW_PAD / a->scale;
    float maxv = (float)a->ch - ((float)inner.h - VIEW_PAD) / a->scale;
    if (maxv < minv) maxv = minv;
    float ratio = maxv > minv ? (a->view_y - minv) / (maxv - minv) : 0.0f;
    if (ratio < 0) ratio = 0;
    if (ratio > 1) ratio = 1;
    *tx = R.x + inner.w;
    *ty = R.y;
    *th = h;
    *thy = R.y + (int)(ratio * (float)(h - thumb));
    *thh = thumb;
}

static void set_hscroll(PaintApp *a, float ratio, SDL_Rect inner)
{
    float minv = -VIEW_PAD / a->scale;
    float maxv = (float)a->cw - ((float)inner.w - VIEW_PAD) / a->scale;
    if (maxv < minv) maxv = minv;
    a->view_x = minv + ratio * (maxv - minv);
    clamp_view(a);
}

static void set_vscroll(PaintApp *a, float ratio, SDL_Rect inner)
{
    float minv = -VIEW_PAD / a->scale;
    float maxv = (float)a->ch - ((float)inner.h - VIEW_PAD) / a->scale;
    if (maxv < minv) maxv = minv;
    a->view_y = minv + ratio * (maxv - minv);
    clamp_view(a);
}

/* ---------------- text ---------------- */

static void ensure_text_font(PaintApp *a)
{
    if (!a->text_font) return;
    if (a->text_font_size != a->text_size) {
        TTF_SetFontSize(a->text_font, (float)a->text_size);
        a->text_font_size = a->text_size;
    }
}

static int text_line_skip(PaintApp *a)
{
    ensure_text_font(a);
    if (!a->text_font) return a->text_size;
    int lh = TTF_GetFontLineSkip(a->text_font);
    if (lh <= 0) lh = a->text_size;
    return lh;
}

static void text_draw(PaintApp *a, bool commit, SDL_Rect vp)
{
    if (!a->text_font) return;
    ensure_text_font(a);
    int lh = text_line_skip(a);
    const char *s = a->text_buf;
    int start = 0, line = 0;
    for (int i = 0; ; i++) {
        if (s[i] == '\n' || s[i] == '\0') {
            int len = i - start;
            if (len > 0) {
                SDL_Surface *ts = TTF_RenderText_Blended(a->text_font, s + start, (size_t)len, a->fg);
                if (ts) {
                    if (commit) {
                        SDL_SetSurfaceBlendMode(ts, SDL_BLENDMODE_BLEND);
                        SDL_Rect dst = { a->tx, a->ty + line * lh, 0, 0 };
                        SDL_BlitSurface(ts, NULL, a->canvas, &dst);
                    } else {
                        SDL_Texture *tt = SDL_CreateTextureFromSurface(a->ren, ts);
                        if (tt) {
                            SDL_ScaleMode sm = a->scale < 1.0f ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
                            SDL_SetTextureScaleMode(tt, sm);
                            SDL_SetTextureBlendMode(tt, SDL_BLENDMODE_BLEND);
                            float sx, sy;
                            canvas_to_screen(a, vp, (float)a->tx, (float)(a->ty + line * lh), &sx, &sy);
                            SDL_FRect fr = { sx, sy, (float)ts->w * a->scale, (float)ts->h * a->scale };
                            SDL_RenderTexture(a->ren, tt, NULL, &fr);
                            SDL_DestroyTexture(tt);
                        }
                    }
                    SDL_DestroySurface(ts);
                }
            }
            if (s[i] == '\0') break;
            start = i + 1;
            line++;
        }
    }
}

static void text_blink_reset(PaintApp *a)
{
    a->text_blink_ms = SDL_GetTicks();
}

#define TEXT_HISTORY_MAX 128

static void text_history_reset(PaintApp *a)
{
    for (int i = 0; i < a->text_undo_n; i++) SDL_free(a->text_undo_buf[i]);
    for (int i = 0; i < a->text_redo_n; i++) SDL_free(a->text_redo_buf[i]);
    a->text_undo_n = 0;
    a->text_redo_n = 0;
}

/* Remember the current buffer before it is modified. */
static void text_history_push(PaintApp *a)
{
    if (a->text_undo_n == TEXT_HISTORY_MAX) {
        SDL_free(a->text_undo_buf[0]);
        memmove(a->text_undo_buf, a->text_undo_buf + 1, sizeof(char *) * (TEXT_HISTORY_MAX - 1));
        memmove(a->text_undo_len, a->text_undo_len + 1, sizeof(int) * (TEXT_HISTORY_MAX - 1));
        memmove(a->text_undo_cur, a->text_undo_cur + 1, sizeof(int) * (TEXT_HISTORY_MAX - 1));
        a->text_undo_n--;
    }
    char *copy = SDL_strdup(a->text_buf);
    if (!copy) return;
    a->text_undo_buf[a->text_undo_n] = copy;
    a->text_undo_len[a->text_undo_n] = a->text_len;
    a->text_undo_cur[a->text_undo_n] = a->text_cursor;
    a->text_undo_n++;
    for (int i = 0; i < a->text_redo_n; i++) SDL_free(a->text_redo_buf[i]);
    a->text_redo_n = 0;
}

static void text_restore(PaintApp *a, const char *buf, int len, int cur)
{
    int n = len < (int)sizeof(a->text_buf) - 1 ? len : (int)sizeof(a->text_buf) - 1;
    memcpy(a->text_buf, buf, (size_t)n);
    a->text_buf[n] = '\0';
    a->text_len = n;
    a->text_cursor = cur <= n ? cur : n;
    a->text_cursor = a->text_cursor < 0 ? 0 : a->text_cursor;
    text_blink_reset(a);
}

static void text_undo_step(PaintApp *a)
{
    if (a->text_undo_n <= 0) return;
    if (a->text_redo_n < TEXT_HISTORY_MAX) {
        char *copy = SDL_strdup(a->text_buf);
        if (copy) {
            a->text_redo_buf[a->text_redo_n] = copy;
            a->text_redo_len[a->text_redo_n] = a->text_len;
            a->text_redo_cur[a->text_redo_n] = a->text_cursor;
            a->text_redo_n++;
        }
    }
    a->text_undo_n--;
    char *buf = a->text_undo_buf[a->text_undo_n];
    int len = a->text_undo_len[a->text_undo_n];
    int cur = a->text_undo_cur[a->text_undo_n];
    text_restore(a, buf, len, cur);
    SDL_free(buf);
}

static void text_redo_step(PaintApp *a)
{
    if (a->text_redo_n <= 0) return;
    if (a->text_undo_n < TEXT_HISTORY_MAX) {
        char *copy = SDL_strdup(a->text_buf);
        if (copy) {
            a->text_undo_buf[a->text_undo_n] = copy;
            a->text_undo_len[a->text_undo_n] = a->text_len;
            a->text_undo_cur[a->text_undo_n] = a->text_cursor;
            a->text_undo_n++;
        }
    }
    a->text_redo_n--;
    char *buf = a->text_redo_buf[a->text_redo_n];
    int len = a->text_redo_len[a->text_redo_n];
    int cur = a->text_redo_cur[a->text_redo_n];
    text_restore(a, buf, len, cur);
    SDL_free(buf);
}

static void text_commit(PaintApp *a)
{
    if (!a->text_active) return;
    if (a->text_len > 0 && a->text_font) {
        history_push(a);
        text_draw(a, true, (SDL_Rect){ 0, 0, 0, 0 });
        mark_dirty(a);
    }
    a->text_active = false;
    a->text_len = 0;
    a->text_cursor = 0;
    a->text_buf[0] = '\0';
    text_history_reset(a);
    SDL_StopTextInput(a->window);
}

static void text_start(PaintApp *a, int x, int y)
{
    text_commit(a);
    text_history_reset(a);
    a->text_active = true;
    a->tx = x;
    a->ty = y;
    a->text_len = 0;
    a->text_cursor = 0;
    a->text_buf[0] = '\0';
    text_blink_reset(a);
    SDL_StartTextInput(a->window);
}

static void text_insert(PaintApp *a, const char *txt)
{
    int n = (int)SDL_strlen(txt);
    if (n <= 0) return;
    if (a->text_len + n >= (int)sizeof(a->text_buf))
        n = (int)sizeof(a->text_buf) - 1 - a->text_len;
    if (n <= 0) return;
    text_history_push(a);
    memmove(a->text_buf + a->text_cursor + n, a->text_buf + a->text_cursor,
            (size_t)(a->text_len - a->text_cursor) + 1);
    memcpy(a->text_buf + a->text_cursor, txt, (size_t)n);
    a->text_len += n;
    a->text_cursor += n;
    text_blink_reset(a);
}

static void text_backspace(PaintApp *a)
{
    if (a->text_cursor <= 0) return;
    text_history_push(a);
    int i = a->text_cursor - 1;
    while (i > 0 && ((unsigned char)a->text_buf[i] & 0xC0) == 0x80) i--;
    int n = a->text_cursor - i;
    memmove(a->text_buf + i, a->text_buf + a->text_cursor,
            (size_t)(a->text_len - a->text_cursor) + 1);
    a->text_len -= n;
    a->text_cursor = i;
    text_blink_reset(a);
}

static void text_delete(PaintApp *a)
{
    if (a->text_cursor >= a->text_len) return;
    text_history_push(a);
    int j = a->text_cursor + 1;
    while (j < a->text_len && ((unsigned char)a->text_buf[j] & 0xC0) == 0x80) j++;
    int n = j - a->text_cursor;
    memmove(a->text_buf + a->text_cursor, a->text_buf + j,
            (size_t)(a->text_len - j) + 1);
    a->text_len -= n;
    text_blink_reset(a);
}

static void text_caret_line_col(PaintApp *a, int *line, int *linestart)
{
    int l = 0, ls = 0;
    for (int i = 0; i < a->text_cursor; i++)
        if (a->text_buf[i] == '\n') { l++; ls = i + 1; }
    if (line) *line = l;
    if (linestart) *linestart = ls;
}

static TTF_Font *open_font_entry(const FontEntry *fe, float size)
{
#ifdef __EMSCRIPTEN__
    if (fe->data && fe->len > 0) {
        SDL_IOStream *io = SDL_IOFromConstMem(fe->data, fe->len);
        return io ? TTF_OpenFontIO(io, true, size) : NULL;
    }
#endif
    return TTF_OpenFont(fe->path, size);
}

static void set_text_font(PaintApp *a, int idx)
{
    if (idx < 0 || idx >= g_font_count) return;
    TTF_Font *nf = open_font_entry(&g_fonts[idx], (float)a->text_size);
    if (!nf) return;
    if (a->text_font) TTF_CloseFont(a->text_font);
    a->text_font = nf;
    a->text_font_size = a->text_size;
    SDL_strlcpy(a->text_font_path, g_fonts[idx].path, sizeof a->text_font_path);
    a->text_font_idx = idx;
    if (a->font_btn) {
        SDL_free(a->font_btn->text);
        a->font_btn->text = SDL_strdup(g_fonts[idx].name);
        widget_invalidate((Widget *)a->font_btn);
    }
}

/* ---------------- drawing input ---------------- */

static void stroke_begin(PaintApp *a)
{
    if (!a->stroke_base || a->stroke_base->w != a->cw || a->stroke_base->h != a->ch) {
        if (a->stroke_base) SDL_DestroySurface(a->stroke_base);
        a->stroke_base = SDL_CreateSurface(a->cw, a->ch, SDL_PIXELFORMAT_ARGB8888);
    }
    if (a->stroke_base) {
        SDL_SetSurfaceBlendMode(a->stroke_base, SDL_BLENDMODE_NONE);
        raw_blit(a->canvas, a->stroke_base, NULL);
    }
}

static void stroke_restore(PaintApp *a)
{
    if (a->stroke_base) {
        SDL_SetSurfaceBlendMode(a->stroke_base, SDL_BLENDMODE_NONE);
        raw_blit(a->stroke_base, a->canvas, NULL);
    }
}

static bool tool_is_shape(Tool t)
{
    return t == TOOL_LINE || t == TOOL_CURVE || t == TOOL_RECT || t == TOOL_ROUNDRECT ||
           t == TOOL_ELLIPSE || t == TOOL_TRIANGLE || t == TOOL_RTRIANGLE ||
           t == TOOL_DIAMOND || t == TOOL_PENTAGON || t == TOOL_HEXAGON ||
           t == TOOL_ARROW || t == TOOL_STAR;
}

static void freehand_stamp(PaintApp *a, SDL_Surface *dst, int x, int y, SDL_Color c)
{
    if (a->tool == TOOL_PENCIL) {
        paintpx(dst, x, y, packc(c));
    } else if (a->tool == TOOL_SPRAY) {
        int r = a->brush_size * 2;
        if (r < 2) r = 2;
        for (int i = 0; i < a->brush_size * 3; i++) {
            int dx = (rand() % (2 * r + 1)) - r;
            int dy = (rand() % (2 * r + 1)) - r;
            if (dx * dx + dy * dy > r * r) continue;
            paintpx(dst, x + dx, y + dy, packc(c));
        }
    } else {
        draw_disc(dst, x, y, a->brush_size / 2, c);
    }
}

static void freehand_segment(PaintApp *a, SDL_Surface *dst, int x0, int y0, int x1, int y1, SDL_Color c)
{
    if (a->tool == TOOL_PENCIL) {
        draw_line_thick(dst, x0, y0, x1, y1, 1, c);
        return;
    }
    if (a->tool == TOOL_SPRAY) {
        int dx = abs(x1 - x0), dy = abs(y1 - y0);
        int steps = dx > dy ? dx : dy;
        if (steps == 0) steps = 1;
        for (int i = 0; i <= steps; i++)
            freehand_stamp(a, dst, x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps, c);
        return;
    }
    draw_line_thick(dst, x0, y0, x1, y1, a->brush_size, c);
}

static void stroke_buf_ensure(PaintApp *a)
{
    if (!a->stroke_buf || a->stroke_buf->w != a->cw || a->stroke_buf->h != a->ch) {
        if (a->stroke_buf) SDL_DestroySurface(a->stroke_buf);
        a->stroke_buf = SDL_CreateSurface(a->cw, a->ch, SDL_PIXELFORMAT_ARGB8888);
    }
    if (a->stroke_buf) {
        SDL_SetSurfaceBlendMode(a->stroke_buf, SDL_BLENDMODE_NONE);
        SDL_FillSurfaceRect(a->stroke_buf, NULL, 0);
    }
}

static void composite_layer(PaintApp *a, SDL_Surface *layer)
{
    if (!layer) return;
    for (int y = 0; y < a->ch; y++) {
        Uint32 *row = (Uint32 *)((Uint8 *)layer->pixels + (size_t)y * layer->pitch);
        for (int x = 0; x < a->cw; x++) {
            Uint32 c = row[x];
            if ((c >> 24) != 0) paintpx(a->canvas, x, y, c);
        }
    }
}

static bool freehand_semi(PaintApp *a)
{
    return a->stroke_fg.a > 0 && a->stroke_fg.a < 255;
}

/* ---------------- canvas widget ---------------- */

static void start_move_selection(PaintApp *a, int cx, int cy)
{
    a->sel_move_armed = true;
    a->sel_moving = false;
    a->sel_grab_x = cx - a->sel.x;
    a->sel_grab_y = cy - a->sel.y;
}

static void selection_nudge(PaintApp *a, int dx, int dy)
{
    if (!a->sel_active) return;
    if (!a->sel_floating) selection_lift(a);
    if (!a->float_surf) return;
    a->float_x += dx;
    a->float_y += dy;
    a->sel.x = a->float_x;
    a->sel.y = a->float_y;
    if (a->path_n > 0 && a->path_x && a->path_y) {
        for (int i = 0; i < a->path_n; i++) {
            a->path_x[i] += dx;
            a->path_y[i] += dy;
        }
    }
    mark_dirty(a);
}

static void clamp_canvas_pt(PaintApp *a, int *x, int *y)
{
    if (*x < 0) *x = 0;
    else if (*x >= a->cw) *x = a->cw > 0 ? a->cw - 1 : 0;
    if (*y < 0) *y = 0;
    else if (*y >= a->ch) *y = a->ch > 0 ? a->ch - 1 : 0;
}

static void selection_move_update(PaintApp *a, int cx, int cy)
{
    int old_fx = a->float_x, old_fy = a->float_y;
    a->float_x = cx - a->sel_grab_x;
    a->float_y = cy - a->sel_grab_y;
    a->sel.x = a->float_x;
    a->sel.y = a->float_y;
    if (a->path_n > 0 && a->path_x && a->path_y) {
        int ddx = a->float_x - old_fx, ddy = a->float_y - old_fy;
        for (int i = 0; i < a->path_n; i++) {
            a->path_x[i] += ddx;
            a->path_y[i] += ddy;
        }
    }
}

static void selection_drag_update(PaintApp *a, int cx, int cy)
{
    if (a->sel_freeform) {
        clamp_canvas_pt(a, &cx, &cy);
        if (a->path_n == a->path_cap) {
            a->path_cap = a->path_cap ? a->path_cap * 2 : 64;
            a->path_x = SDL_realloc(a->path_x, sizeof(int) * (size_t)a->path_cap);
            a->path_y = SDL_realloc(a->path_y, sizeof(int) * (size_t)a->path_cap);
        }
        if (a->path_x && a->path_y && (a->path_n == 0 ||
            a->path_x[a->path_n - 1] != cx || a->path_y[a->path_n - 1] != cy)) {
            a->path_x[a->path_n] = cx;
            a->path_y[a->path_n] = cy;
            a->path_n++;
        }
    } else {
        a->lx = cx;
        a->ly = cy;
    }
}

static void selection_autoscroll(PaintApp *a, float dt)
{
    if (!a->canvas_widget) return;
    if (!a->sel_dragging && !a->sel_moving && !a->sel_resizing) return;
    if (a->sel_resizing && !a->sr_color) return;

    SDL_Rect vp;
    scroll_metrics(a, &vp, NULL, NULL);
    if (vp.w < 8 || vp.h < 8) return;

    const float edge = 24.0f;
    const float speed = 6.0f;
    float mx = a->gui->mouse_x, my = a->gui->mouse_y;
    float ox = 0.0f, oy = 0.0f;
    if (mx < (float)vp.x + edge) ox = mx - ((float)vp.x + edge);
    else if (mx > (float)(vp.x + vp.w) - edge) ox = mx - ((float)(vp.x + vp.w) - edge);
    if (my < (float)vp.y + edge) oy = my - ((float)vp.y + edge);
    else if (my > (float)(vp.y + vp.h) - edge) oy = my - ((float)(vp.y + vp.h) - edge);
    if (ox == 0.0f && oy == 0.0f) return;
    if (ox < -200.0f) ox = -200.0f;
    if (ox > 200.0f) ox = 200.0f;
    if (oy < -200.0f) oy = -200.0f;
    if (oy > 200.0f) oy = 200.0f;

    float old_x = a->view_x, old_y = a->view_y;
    a->view_x += ox * speed * dt / a->scale;
    a->view_y += oy * speed * dt / a->scale;
    clamp_view(a);
    if (a->view_x == old_x && a->view_y == old_y) return;

    int cx, cy;
    screen_to_canvas(a, vp, mx, my, &cx, &cy);
    if (a->sel_dragging) {
        selection_drag_update(a, cx, cy);
    } else if (a->sel_moving) {
        selection_move_update(a, cx, cy);
    } else if (a->sel_resizing) {
        sel_resize_update(a, cx, cy, (a->gui->mod & SDL_KMOD_SHIFT) != 0);
    }
}

static bool canvas_event(Widget *w, Gui *g, const SDL_Event *e)
{
    PaintApp *a = (PaintApp *)g->user;
    SDL_Rect R = w->rect;
    SDL_Rect vp;
    bool hb = false, vb = false;
    scroll_metrics(a, &vp, &hb, &vb);

    if (e->type == SDL_EVENT_MOUSE_WHEEL) {
        if (g->mod & SDL_KMOD_CTRL) {
            view_zoom_at(a, g->mouse_x, g->mouse_y, e->wheel.y > 0 ? 1.1f : 1.0f / 1.1f);
        } else if (g->mod & SDL_KMOD_SHIFT) {
            a->view_x -= e->wheel.y * 40.0f / a->scale;
        } else {
            a->view_y -= e->wheel.y * 40.0f / a->scale;
            a->view_x -= e->wheel.x * 40.0f / a->scale;
        }
        clamp_view(a);
        return true;
    }

    float mx = g->mouse_x, my = g->mouse_y;
    int cx, cy;
    screen_to_canvas(a, vp, mx, my, &cx, &cy);
    bool inside = mx >= vp.x && my >= vp.y && mx < vp.x + vp.w && my < vp.y + vp.h;

    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (a->sb_drag == 1) {
            int tx, ty, tw, thx, thw;
            hbar_geom(a, vp, &tx, &ty, &tw, &thx, &thw);
            float denom = (float)(tw - thw);
            float ratio = denom > 0 ? (mx - (float)tx - a->sb_grab) / denom : 0.0f;
            if (ratio < 0) ratio = 0;
            if (ratio > 1) ratio = 1;
            set_hscroll(a, ratio, vp);
            return true;
        }
        if (a->sb_drag == 2) {
            int tx, ty, th, thy, thh;
            vbar_geom(a, vp, &tx, &ty, &th, &thy, &thh);
            float denom = (float)(th - thh);
            float ratio = denom > 0 ? (my - (float)ty - a->sb_grab) / denom : 0.0f;
            if (ratio < 0) ratio = 0;
            if (ratio > 1) ratio = 1;
            set_vscroll(a, ratio, vp);
            return true;
        }
    }

    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        if (e->button.button == SDL_BUTTON_MIDDLE) {
            a->panning = true;
            a->pan_last_x = (int)mx;
            a->pan_last_y = (int)my;
            return true;
        }
        if (hb && my >= vp.y + vp.h && my < R.y + R.h && mx >= R.x && mx < R.x + R.w) {
            int tx, ty, tw, thx, thw;
            hbar_geom(a, vp, &tx, &ty, &tw, &thx, &thw);
            a->sb_drag = 1;
            if (mx >= thx && mx < thx + thw) {
                a->sb_grab = (int)mx - thx;
            } else {
                a->sb_grab = thw / 2;
                float denom = (float)(tw - thw);
                float ratio = denom > 0 ? (mx - (float)tx - a->sb_grab) / denom : 0.0f;
                if (ratio < 0) ratio = 0;
                if (ratio > 1) ratio = 1;
                set_hscroll(a, ratio, vp);
            }
            return true;
        }
        if (vb && mx >= vp.x + vp.w && mx < R.x + R.w && my >= R.y && my < R.y + R.h) {
            int tx, ty, th, thy, thh;
            vbar_geom(a, vp, &tx, &ty, &th, &thy, &thh);
            a->sb_drag = 2;
            if (my >= thy && my < thy + thh) {
                a->sb_grab = (int)my - thy;
            } else {
                a->sb_grab = thh / 2;
                float denom = (float)(th - thh);
                float ratio = denom > 0 ? (my - (float)ty - a->sb_grab) / denom : 0.0f;
                if (ratio < 0) ratio = 0;
                if (ratio > 1) ratio = 1;
                set_vscroll(a, ratio, vp);
            }
            return true;
        }
        if (!inside) return false;
        bool right = (e->button.button == SDL_BUTTON_RIGHT);
        SDL_Color col = right ? a->bg : a->fg;

        if (!right && !a->drawing) {
            SDL_FPoint h[8];
            if (a->sel_active) {
                get_handles(a, vp, a->sel, h);
                int hi = hit_handle(h, 8, mx, my);
                if (hi >= 0) { sel_resize_begin(a, hi, cx, cy); return true; }
            }
            int n = canvas_handles(a, vp, h);
            int hi = hit_handle(h, n, mx, my);
            if (hi >= 0) { canvas_resize_begin(a, canvas_handle_ids[hi], cx, cy); return true; }
        }

        /* Clicking the gray workspace around the canvas drops the selection. */
        if (a->sel_active) {
            float cl = (float)vp.x - a->view_x * a->scale;
            float ct = (float)vp.y - a->view_y * a->scale;
            float cr = cl + (float)a->cw * a->scale;
            float cb = ct + (float)a->ch * a->scale;
            if (mx < cl || mx >= cr || my < ct || my >= cb) {
                history_push(a);
                selection_commit(a);
                selection_clear(a);
                mark_dirty(a);
                return true;
            }
        }

        if (a->tool == TOOL_TEXT) {
            if (right) { text_commit(a); return true; }
            /* Text can only be started on the drawable canvas. */
            if (cx < 0 || cy < 0 || cx >= a->cw || cy >= a->ch) {
                text_commit(a);
                return true;
            }
            text_start(a, cx, cy);
            return true;
        }
        if (a->tool == TOOL_PICKER) {
            if (cx >= 0 && cy >= 0 && cx < a->cw && cy < a->ch) {
                SDL_Color c = unpackc(getpx(a->canvas, cx, cy));
                if (right) a->bg = c; else a->fg = c;
            }
            return true;
        }
        if (a->tool == TOOL_MAGNIFIER) {
            view_zoom_at(a, mx, my, right ? 1.0f / 1.5f : 1.5f);
            return true;
        }
        if (a->tool == TOOL_SELECT || a->tool == TOOL_FREESELECT) {
            clamp_canvas_pt(a, &cx, &cy);
            if (selection_contains(a, cx, cy)) {
                start_move_selection(a, cx, cy);
            } else {
                history_push(a);
                selection_commit(a);
                selection_clear(a);
                a->sel_dragging = true;
                a->sel_freeform = (a->tool == TOOL_FREESELECT);
                a->sx = cx; a->sy = cy;
                a->lx = cx; a->ly = cy;
                if (a->sel_freeform) {
                    if (a->path_x) SDL_free(a->path_x);
                    if (a->path_y) SDL_free(a->path_y);
                    a->path_cap = 128;
                    a->path_x = SDL_malloc(sizeof(int) * (size_t)a->path_cap);
                    a->path_y = SDL_malloc(sizeof(int) * (size_t)a->path_cap);
                    a->path_n = 0;
                    if (a->path_x && a->path_y) {
                        a->path_x[0] = cx;
                        a->path_y[0] = cy;
                        a->path_n = 1;
                    }
                    a->recording_path = true;
                }
            }
            return true;
        }

        if (a->tool == TOOL_FILL) {
            history_push(a);
            flood_fill(a, cx, cy, col);
            return true;
        }
        if (a->tool == TOOL_CURVE && a->curve_phase) {
            a->curve_phase = false;
            a->drawing = false;
            return true;
        }
        bool erase = (a->tool == TOOL_ERASER);
        a->stroke_fg = erase ? (right ? a->fg : a->bg) : (right ? a->bg : a->fg);
        a->stroke_bg = erase ? (right ? a->bg : a->fg) : (right ? a->fg : a->bg);
        history_push(a);
        a->drawing = true;
        a->sx = a->lx = cx;
        a->sy = a->ly = cy;
        if (tool_is_shape(a->tool) && a->tool != TOOL_CURVE) {
            stroke_begin(a);
            draw_shape(a, a->tool, a->sx, a->sy, cx, cy);
        } else if (a->tool == TOOL_CURVE) {
            a->curve_x0 = cx; a->curve_y0 = cy;
            a->curve_x1 = cx; a->curve_y1 = cy;
            stroke_begin(a);
        } else {
            if (freehand_semi(a)) {
                stroke_begin(a);
                stroke_buf_ensure(a);
                s_no_blend = true;
                freehand_stamp(a, a->stroke_buf, cx, cy, a->stroke_fg);
                s_no_blend = false;
                stroke_restore(a);
                composite_layer(a, a->stroke_buf);
            } else {
                freehand_stamp(a, a->canvas, cx, cy, a->stroke_fg);
            }
        }
        mark_dirty(a);
        return true;
    }

    if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (a->panning) {
            a->view_x -= (mx - a->pan_last_x) / a->scale;
            a->view_y -= (my - a->pan_last_y) / a->scale;
            a->pan_last_x = (int)mx;
            a->pan_last_y = (int)my;
            clamp_view(a);
            return true;
        }
        if (a->canvas_resizing) { canvas_resize_update(a, cx, cy); return true; }
        if (a->sel_resizing) { sel_resize_update(a, cx, cy, (g->mod & SDL_KMOD_SHIFT) != 0); return true; }
        if (a->sel_move_armed) {
            if (!a->sel_moving) {
                history_push(a);
                if (!a->sel_floating) selection_lift(a);
                a->sel_moving = true;
            }
            selection_move_update(a, cx, cy);
            return true;
        }
        if (a->sel_dragging) {
            selection_drag_update(a, cx, cy);
            return true;
        }
        if (a->drawing) {
            if (a->tool == TOOL_CURVE) {
                if (a->curve_phase) {
                    stroke_restore(a);
                    draw_shape(a, TOOL_CURVE, 0, 0, cx, cy);
                } else {
                    a->curve_x1 = cx;
                    a->curve_y1 = cy;
                    stroke_restore(a);
                    draw_shape(a, TOOL_CURVE, 0, 0, cx, cy);
                }
                mark_dirty(a);
                return true;
            }
            if (tool_is_shape(a->tool)) {
                int ex = cx, ey = cy;
                if (g->mod & SDL_KMOD_SHIFT) {
                    int dx = cx - a->sx, dy = cy - a->sy;
                    if (a->tool == TOOL_LINE || a->tool == TOOL_CURVE) {
                        float ang = atan2f((float)dy, (float)dx);
                        float step = (float)M_PI / 4.0f;
                        float snapped = roundf(ang / step) * step;
                        float len = sqrtf((float)(dx * dx + dy * dy));
                        ex = a->sx + (int)lroundf(cosf(snapped) * len);
                        ey = a->sy + (int)lroundf(sinf(snapped) * len);
                    } else {
                        int m = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
                        ex = a->sx + (dx < 0 ? -m : m);
                        ey = a->sy + (dy < 0 ? -m : m);
                    }
                }
                stroke_restore(a);
                draw_shape(a, a->tool, a->sx, a->sy, ex, ey);
            } else if (freehand_semi(a)) {
                s_no_blend = true;
                freehand_segment(a, a->stroke_buf, a->lx, a->ly, cx, cy, a->stroke_fg);
                s_no_blend = false;
                stroke_restore(a);
                composite_layer(a, a->stroke_buf);
            } else {
                freehand_segment(a, a->canvas, a->lx, a->ly, cx, cy, a->stroke_fg);
            }
            a->lx = cx; a->ly = cy;
            mark_dirty(a);
            return true;
        }
        return false;
    }

    if (e->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        if (e->button.button == SDL_BUTTON_MIDDLE) { a->panning = false; return true; }
        if (a->sb_drag) { a->sb_drag = 0; return true; }
        if (a->canvas_resizing) { canvas_resize_end(a); return true; }
        if (a->sel_resizing) { sel_resize_end(a); return true; }
        if (a->sel_move_armed) { a->sel_move_armed = false; a->sel_moving = false; return true; }
        if (a->sel_dragging) {
            a->sel_dragging = false;
            if (a->sel_freeform) {
                if (a->path_n >= 3) {
                    int minx = a->path_x[0], maxx = a->path_x[0];
                    int miny = a->path_y[0], maxy = a->path_y[0];
                    for (int i = 1; i < a->path_n; i++) {
                        if (a->path_x[i] < minx) minx = a->path_x[i];
                        if (a->path_x[i] > maxx) maxx = a->path_x[i];
                        if (a->path_y[i] < miny) miny = a->path_y[i];
                        if (a->path_y[i] > maxy) maxy = a->path_y[i];
                    }
                    if (minx < 0) minx = 0;
                    if (miny < 0) miny = 0;
                    if (maxx >= a->cw) maxx = a->cw - 1;
                    if (maxy >= a->ch) maxy = a->ch - 1;
                    int W = maxx - minx + 1, H = maxy - miny + 1;
                    if (W > 0 && H > 0) {
                        if (a->sel_mask) SDL_free(a->sel_mask);
                        a->sel_mask = SDL_calloc((size_t)(W * H), 1);
                        float *fx = SDL_malloc(sizeof(float) * (size_t)a->path_n);
                        float *fy = SDL_malloc(sizeof(float) * (size_t)a->path_n);
                        for (int i = 0; i < a->path_n; i++) {
                            fx[i] = (float)(a->path_x[i] - minx) + 0.5f;
                            fy[i] = (float)(a->path_y[i] - miny) + 0.5f;
                        }
                        if (a->sel_mask && fx && fy) {
                            SDL_Surface *tmp = SDL_CreateSurface(W, H, SDL_PIXELFORMAT_ARGB8888);
                            SDL_FillSurfaceRect(tmp, NULL, 0);
                            poly_fill(tmp, fx, fy, a->path_n, (SDL_Color){255,255,255,255});
                            for (int y = 0; y < H; y++)
                                for (int x = 0; x < W; x++)
                                    if (getpx(tmp, x, y) != 0) a->sel_mask[y * W + x] = 1;
                            SDL_DestroySurface(tmp);
                        }
                        SDL_free(fx); SDL_free(fy);
                        a->sel = (SDL_Rect){ minx, miny, W, H };
                        a->sel_active = true;
                        a->sel_floating = false;
                        a->sel_freeform = true;
                        a->recording_path = false;
                    }
                } else {
                    selection_clear(a);
                }
            } else {
                if (a->lx != a->sx || a->ly != a->sy)
                    selection_set_rect(a, a->sx, a->sy, a->lx, a->ly);
                else
                    selection_clear(a);
            }
            return true;
        }
        if (a->drawing) {
            if (a->tool == TOOL_CURVE && !a->curve_phase) {
                a->curve_phase = true;
                return true;
            }
            if (a->tool == TOOL_CURVE && a->curve_phase) {
                a->curve_phase = false;
            }
            a->drawing = false;
            return true;
        }
    }
    return false;
}

static void canvas_measure(Widget *w, Gui *g, int *ow, int *oh) { (void)w; (void)g; *ow = 0; *oh = 0; }
static void canvas_layout(Widget *w, Gui *g, SDL_Rect r) { (void)w; (void)g; (void)r; }

static void draw_checker(PaintApp *a, SDL_Rect vp, SDL_Rect inter)
{
    (void)vp;
    int cell = 12;
    SDL_Color c1 = { 255, 255, 255, 255 };
    SDL_Color c2 = { 205, 205, 205, 255 };
    for (int y = inter.y; y < inter.y + inter.h; y += cell) {
        for (int x = inter.x; x < inter.x + inter.w; x += cell) {
            int bx = (x - inter.x) / cell;
            int by = (y - inter.y) / cell;
            SDL_Color c = ((bx + by) & 1) ? c2 : c1;
            SDL_Rect r = { x, y, cell, cell };
            if (r.x + r.w > inter.x + inter.w) r.w = inter.x + inter.w - r.x;
            if (r.y + r.h > inter.y + inter.h) r.h = inter.y + inter.h - r.y;
            gui_draw_rect(a->gui, r, c);
        }
    }
}

static void dashed_line_screen(SDL_Renderer *ren, float x0, float y0, float x1, float y1, bool dark)
{
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f) return;
    int seg = 6;
    float ux = dx / len, uy = dy / len;
    float pos = 0;
    int i = 0;
    while (pos < len) {
        float e = pos + seg;
        if (e > len) e = len;
        int on = (i & 1) == 0;
        int black = dark ? on : !on;
        SDL_SetRenderDrawColor(ren, black ? 0 : 255, black ? 0 : 255, black ? 0 : 255, 255);
        SDL_RenderLine(ren, x0 + ux * pos, y0 + uy * pos, x0 + ux * e, y0 + uy * e);
        pos = e;
        i++;
    }
}

static void canvas_render(Widget *w, Gui *g, SDL_Rect clip)
{
    PaintApp *a = (PaintApp *)g->user;
    SDL_Rect R = w->rect;
    SDL_Rect vp;
    bool hb = false, vb = false;
    scroll_metrics(a, &vp, &hb, &vb);
    gui_draw_rect(g, R, (SDL_Color){ 200, 200, 200, 255 });
    ensure_tex(a);
    SDL_ScaleMode sm = a->scale < 1.0f ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
    if (a->tex) SDL_SetTextureScaleMode(a->tex, sm);
    if (a->float_tex) SDL_SetTextureScaleMode(a->float_tex, sm);

    float dx, dy, dw, dh;
    canvas_to_screen(a, vp, 0, 0, &dx, &dy);
    dw = (float)a->cw * a->scale;
    dh = (float)a->ch * a->scale;
    SDL_Rect dst = { (int)floorf(dx), (int)floorf(dy), (int)ceilf(dw), (int)ceilf(dh) };
    SDL_Rect inter;
    SDL_GetRectIntersection(&dst, &vp, &inter);
    if (inter.w > 0 && inter.h > 0 && a->tex) {
        draw_checker(a, vp, inter);
        float u0 = ((float)inter.x - dx) / a->scale;
        float v0 = ((float)inter.y - dy) / a->scale;
        SDL_FRect srf = { u0, v0, (float)inter.w / a->scale, (float)inter.h / a->scale };
        SDL_FRect drf = { (float)inter.x, (float)inter.y, (float)inter.w, (float)inter.h };
        SDL_RenderTexture(a->ren, a->tex, &srf, &drf);
    }

    if (a->gridlines && a->scale >= 6.0f) {
        SDL_SetRenderDrawColor(a->ren, 180, 180, 180, 120);
        for (int x = 0; x <= a->cw; x++) {
            float sx; float sy;
            canvas_to_screen(a, vp, (float)x, 0, &sx, &sy);
            if (sx >= inter.x && sx <= inter.x + inter.w) SDL_RenderLine(a->ren, sx, (float)vp.y, sx, (float)(vp.y + vp.h));
        }
        for (int y = 0; y <= a->ch; y++) {
            float sx; float sy;
            canvas_to_screen(a, vp, 0, (float)y, &sx, &sy);
            if (sy >= inter.y && sy <= inter.y + inter.h) SDL_RenderLine(a->ren, (float)vp.x, sy, (float)(vp.x + vp.w), sy);
        }
    }

    SDL_Rect cb = canvas_screen_rect(a, vp);

    if (a->sel_floating && a->float_tex) {
        SDL_Rect fclip;
        SDL_GetRectIntersection(&vp, &cb, &fclip);
        SDL_SetRenderClipRect(a->ren, &fclip);
        float sx, sy;
        canvas_to_screen(a, vp, (float)a->float_x, (float)a->float_y, &sx, &sy);
        SDL_FRect fr = { sx, sy, (float)a->float_surf->w * a->scale, (float)a->float_surf->h * a->scale };
        SDL_RenderTexture(a->ren, a->float_tex, NULL, &fr);
        SDL_SetRenderClipRect(a->ren, &clip);
    }

    if (a->text_active && a->text_font) {
        /* Live text preview stays inside the drawable canvas. */
        SDL_Rect tclip;
        SDL_GetRectIntersection(&vp, &cb, &tclip);
        SDL_SetRenderClipRect(a->ren, &tclip);
        text_draw(a, false, vp);
        if ((SDL_GetTicks() - a->text_blink_ms) % 1000 < 500) {
            int line = 0, ls = 0;
            text_caret_line_col(a, &line, &ls);
            int cw = 0, chh = 0;
            if (a->text_cursor > ls)
                TTF_GetStringSize(a->text_font, a->text_buf + ls,
                                  (size_t)(a->text_cursor - ls), &cw, &chh);
            int lh = text_line_skip(a);
            int fh = TTF_GetFontHeight(a->text_font);
            float sx, sy;
            canvas_to_screen(a, vp, (float)(a->tx + cw), (float)(a->ty + line * lh), &sx, &sy);
            SDL_SetRenderDrawColor(a->ren, 0, 0, 0, 255);
            SDL_FRect cr = { sx, sy, 2, (float)fh * a->scale };
            SDL_RenderFillRect(a->ren, &cr);
        }
        SDL_SetRenderClipRect(a->ren, &vp);
    }

    /* Keep the selection outline and its handles inside the drawable canvas,
     * never on the surrounding workspace. */
    SDL_Rect marker_clip;
    SDL_GetRectIntersection(&vp, &cb, &marker_clip);
    SDL_SetRenderClipRect(a->ren, &marker_clip);

    if (a->sel_active) {
        if (a->sel_freeform && a->path_n >= 2 && a->path_x && a->path_y) {
            for (int i = 0; i < a->path_n; i++) {
                int j = (i + 1) % a->path_n;
                float ax, ay, bx, by;
                canvas_to_screen(a, vp, (float)a->path_x[i], (float)a->path_y[i], &ax, &ay);
                canvas_to_screen(a, vp, (float)a->path_x[j], (float)a->path_y[j], &bx, &by);
                dashed_line_screen(a->ren, ax, ay, bx, by, i & 1 ? false : true);
            }
        } else if (a->sel_floating) {
            float sx, sy;
            canvas_to_screen(a, vp, (float)a->float_x, (float)a->float_y, &sx, &sy);
            float ex = sx + (float)a->float_surf->w * a->scale;
            float ey = sy + (float)a->float_surf->h * a->scale;
            dashed_line_screen(a->ren, sx, sy, ex, sy, true);
            dashed_line_screen(a->ren, ex, sy, ex, ey, false);
            dashed_line_screen(a->ren, ex, ey, sx, ey, true);
            dashed_line_screen(a->ren, sx, ey, sx, sy, false);
        } else {
            float sx, sy, ex, ey;
            canvas_to_screen(a, vp, (float)a->sel.x, (float)a->sel.y, &sx, &sy);
            canvas_to_screen(a, vp, (float)(a->sel.x + a->sel.w), (float)(a->sel.y + a->sel.h), &ex, &ey);
            dashed_line_screen(a->ren, sx, sy, ex, sy, true);
            dashed_line_screen(a->ren, ex, sy, ex, ey, false);
            dashed_line_screen(a->ren, ex, ey, sx, ey, true);
            dashed_line_screen(a->ren, sx, ey, sx, sy, false);
        }
    }

    if (a->sel_dragging) {
        if (a->sel_freeform) {
            for (int i = 0; i + 1 < a->path_n; i++) {
                float ax, ay, bx, by;
                canvas_to_screen(a, vp, (float)a->path_x[i], (float)a->path_y[i], &ax, &ay);
                canvas_to_screen(a, vp, (float)a->path_x[i + 1], (float)a->path_y[i + 1], &bx, &by);
                dashed_line_screen(a->ren, ax, ay, bx, by, (i & 1) ? false : true);
            }
        } else {
            int x0 = a->sx < a->lx ? a->sx : a->lx;
            int y0 = a->sy < a->ly ? a->sy : a->ly;
            int x1 = (a->sx > a->lx ? a->sx : a->lx) + 1;
            int y1 = (a->sy > a->ly ? a->sy : a->ly) + 1;
            float ax, ay, bx, by;
            canvas_to_screen(a, vp, (float)x0, (float)y0, &ax, &ay);
            canvas_to_screen(a, vp, (float)x1, (float)y1, &bx, &by);
            dashed_line_screen(a->ren, ax, ay, bx, ay, true);
            dashed_line_screen(a->ren, bx, ay, bx, by, false);
            dashed_line_screen(a->ren, bx, by, ax, by, true);
            dashed_line_screen(a->ren, ax, by, ax, ay, false);
        }
    }

    {
        SDL_FPoint h[8];
        if (a->sel_active && !gui_get_modal(g) && !gui_get_dialog(g)) {
            get_handles(a, vp, a->sel, h);
            draw_handles(g, h, 8);
        }
    }

    SDL_SetRenderClipRect(a->ren, &vp);

    {
        SDL_FPoint h[8];
        int n = canvas_handles(a, vp, h);
        draw_handles(g, h, n);
    }

    SDL_SetRenderClipRect(a->ren, &clip);

    if (hb) {
        int tx, ty, tw, thx, thw;
        hbar_geom(a, vp, &tx, &ty, &tw, &thx, &thw);
        gui_draw_rect(g, (SDL_Rect){ tx, ty, tw, SCROLLBAR }, g->theme.panel_alt);
        SDL_Rect thumb = { thx, ty + 2, thw, SCROLLBAR - 4 };
        gui_draw_rect(g, thumb, (SDL_Color){ 160, 160, 160, 255 });
        gui_draw_frame(g, thumb, g->theme.border);
    }
    if (vb) {
        int tx, ty, th, thy, thh;
        vbar_geom(a, vp, &tx, &ty, &th, &thy, &thh);
        gui_draw_rect(g, (SDL_Rect){ tx, ty, SCROLLBAR, th }, g->theme.panel_alt);
        SDL_Rect thumb = { tx + 2, thy, SCROLLBAR - 4, thh };
        gui_draw_rect(g, thumb, (SDL_Color){ 160, 160, 160, 255 });
        gui_draw_frame(g, thumb, g->theme.border);
    }
    if (hb && vb) {
        gui_draw_rect(g, (SDL_Rect){ R.x + vp.w, R.y + vp.h, SCROLLBAR, SCROLLBAR },
                      g->theme.panel_alt);
    }

    gui_draw_frame(g, R, g->theme.border);
}

/* ---------------- icons ---------------- */

static void iset(SDL_Renderer *r, SDL_Color c) { SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a); }
static void ifill(SDL_Renderer *r, float x, float y, float w, float h)
{ SDL_FRect q = { x, y, w, h }; SDL_RenderFillRect(r, &q); }
static void iframe(SDL_Renderer *r, float x, float y, float w, float h)
{ SDL_FRect q = { x, y, w, h }; SDL_RenderRect(r, &q); }
static void iline(SDL_Renderer *r, float x0, float y0, float x1, float y1)
{ SDL_RenderLine(r, x0, y0, x1, y1); }

static void icon_poly(SDL_Renderer *r, SDL_Rect a, const float *px, const float *py, int n)
{
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        iline(r, a.x + px[i] * a.w, a.y + py[i] * a.h, a.x + px[j] * a.w, a.y + py[j] * a.h);
    }
}

/* Map normalized icon coordinates onto a centered square inside the icon rect. */
static void icon_map_pts(SDL_Rect a, const float *u, const float *v, float *xs, float *ys, int n)
{
    float s = a.w < a.h ? (float)a.w : (float)a.h;
    float ox = a.x + (a.w - s) * 0.5f, oy = a.y + (a.h - s) * 0.5f;
    for (int i = 0; i < n; i++) {
        xs[i] = ox + s * u[i];
        ys[i] = oy + s * v[i];
    }
}

/* Filled convex polygon; vertices must be in winding order. */
static void ifill_poly(SDL_Renderer *r, SDL_Color c, const float *xs, const float *ys, int n)
{
    SDL_Vertex v[8];
    int idx[18];
    if (n < 3 || n > 8) return;
    SDL_FColor fc = { c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f };
    for (int i = 0; i < n; i++) {
        v[i].position.x = xs[i];
        v[i].position.y = ys[i];
        v[i].color = fc;
        v[i].tex_coord.x = 0.0f;
        v[i].tex_coord.y = 0.0f;
    }
    for (int i = 0; i < n - 2; i++) {
        idx[i * 3 + 0] = 0;
        idx[i * 3 + 1] = i + 1;
        idx[i * 3 + 2] = i + 2;
    }
    SDL_RenderGeometry(r, NULL, v, n, idx, (n - 2) * 3);
}

static void draw_icon(SDL_Renderer *r, SDL_Rect a, SDL_Color c, void *user)
{
    int tool = (int)(intptr_t)user;
    iset(r, c);
    float px[16], py[16];
    int n = 0;
    switch (tool) {
        case TOOL_PENCIL: {
            /* Pencil: hollow hexagonal body, solid ferrule and graphite tip. */
            float tipx[3], tipy[3], erx[4], ery[4];
            float k1x = a.x + a.w*0.410f, k1y = a.y + a.h*0.810f;
            float k2x = a.x + a.w*0.190f, k2y = a.y + a.h*0.590f;
            float e1x = a.x + a.w*0.950f, e1y = a.y + a.h*0.270f;
            float e2x = a.x + a.w*0.730f, e2y = a.y + a.h*0.050f;
            float g1x = a.x + a.w*0.855f, g1y = a.y + a.h*0.365f;
            float g2x = a.x + a.w*0.635f, g2y = a.y + a.h*0.145f;
            tipx[0] = a.x + a.w*0.155f; tipy[0] = a.y + a.h*0.845f;
            tipx[1] = k1x; tipy[1] = k1y;
            tipx[2] = k2x; tipy[2] = k2y;
            ifill_poly(r, c, tipx, tipy, 3);
            erx[0] = e1x; ery[0] = e1y;
            erx[1] = e2x; ery[1] = e2y;
            erx[2] = g2x; ery[2] = g2y;
            erx[3] = g1x; ery[3] = g1y;
            ifill_poly(r, c, erx, ery, 4);
            iline(r, k1x, k1y, e1x, e1y);
            iline(r, k2x, k2y, e2x, e2y);
            iline(r, k1x, k1y, k2x, k2y);
            break;
        }
        case TOOL_BRUSH: {
            /* Paintbrush: straight handle, solid ferrule and bristle head. */
            float hx[4], hy[4], bx[3], by[3];
            float e1x = a.x + a.w*0.935f, e1y = a.y + a.h*0.215f;
            float e2x = a.x + a.w*0.785f, e2y = a.y + a.h*0.065f;
            float f1x = a.x + a.w*0.595f, f1y = a.y + a.h*0.555f;
            float f2x = a.x + a.w*0.445f, f2y = a.y + a.h*0.405f;
            float b1x = a.x + a.w*0.615f, b1y = a.y + a.h*0.575f;
            float b2x = a.x + a.w*0.425f, b2y = a.y + a.h*0.385f;
            float g1x = a.x + a.w*0.513f, g1y = a.y + a.h*0.657f;
            float g2x = a.x + a.w*0.343f, g2y = a.y + a.h*0.487f;
            iline(r, e1x, e1y, f1x, f1y);
            iline(r, e2x, e2y, f2x, f2y);
            iline(r, e1x, e1y, e2x, e2y);
            hx[0] = b1x; hy[0] = b1y;
            hx[1] = b2x; hy[1] = b2y;
            hx[2] = g2x; hy[2] = g2y;
            hx[3] = g1x; hy[3] = g1y;
            ifill_poly(r, c, hx, hy, 4);
            bx[0] = g1x; by[0] = g1y;
            bx[1] = g2x; by[1] = g2y;
            bx[2] = a.x + a.w*0.155f; by[2] = a.y + a.h*0.855f;
            ifill_poly(r, c, bx, by, 3);
            break;
        }
        case TOOL_ERASER: {
            /* Eraser: tilted block with a solid holder band at one end. */
            const float ux = 0.7071f, uy = -0.7071f; /* long axis */
            const float vx = 0.7071f, vy = 0.7071f;  /* across it */
            float nx[6], ny[6], xs[6], ys[6];
            float cx = 0.48f, cy = 0.52f, L = 0.31f, W = 0.17f;
            nx[0] = cx - ux*L - vx*W; ny[0] = cy - uy*L - vy*W; /* A */
            nx[1] = cx + ux*L - vx*W; ny[1] = cy + uy*L - vy*W; /* B */
            nx[2] = cx + ux*L + vx*W; ny[2] = cy + uy*L + vy*W; /* C */
            nx[3] = cx - ux*L + vx*W; ny[3] = cy - uy*L + vy*W; /* D */
            nx[4] = nx[0] + ux*0.16f; ny[4] = ny[0] + uy*0.16f; /* band start */
            nx[5] = nx[3] + ux*0.16f; ny[5] = ny[3] + uy*0.16f; /* band end */
            icon_map_pts(a, nx, ny, xs, ys, 6);
            float hx[4] = { xs[0], xs[3], xs[5], xs[4] };
            float hy[4] = { ys[0], ys[3], ys[5], ys[4] };
            ifill_poly(r, c, hx, hy, 4);
            iline(r, xs[0], ys[0], xs[1], ys[1]);
            iline(r, xs[1], ys[1], xs[2], ys[2]);
            iline(r, xs[2], ys[2], xs[3], ys[3]);
            iline(r, xs[3], ys[3], xs[0], ys[0]);
            break;
        }
        case TOOL_FILL:
            px[0]=0.15f; py[0]=0.45f; px[1]=0.5f; py[1]=0.1f; px[2]=0.85f; py[2]=0.45f;
            px[3]=0.5f; py[3]=0.85f; n=4; icon_poly(r,a,px,py,n);
            ifill(r, a.x + a.w*0.78f, a.y + a.h*0.55f, a.w*0.12f, a.h*0.3f);
            break;
        case TOOL_PICKER: {
            /* Eyedropper: pointed tip, collar, slim barrel and squeeze bulb. */
            const float ux = 0.7071f, uy = -0.7071f;  /* toward the bulb */
            const float vx = 0.7071f, vy = 0.7071f;   /* across it */
            float nx[17], ny[17], xs[17], ys[17];
            /* graphite tip */
            nx[0] = 0.12f;             ny[0] = 0.88f;
            nx[1] = 0.2473f + vx*0.05f;  ny[1] = 0.7527f + vy*0.05f;
            nx[2] = 0.2473f - vx*0.05f;  ny[2] = 0.7527f - vy*0.05f;
            /* collar */
            nx[3] = 0.2473f + vx*0.072f; ny[3] = 0.7527f + vy*0.072f;
            nx[4] = 0.2473f - vx*0.072f; ny[4] = 0.7527f - vy*0.072f;
            nx[5] = 0.3109f - vx*0.072f; ny[5] = 0.6891f - vy*0.072f;
            nx[6] = 0.3109f + vx*0.072f; ny[6] = 0.6891f + vy*0.072f;
            /* barrel */
            nx[7]  = 0.3109f + vx*0.045f; ny[7]  = 0.6891f + vy*0.045f;
            nx[8]  = 0.3109f - vx*0.045f; ny[8]  = 0.6891f - vy*0.045f;
            nx[9]  = 0.6493f - vx*0.045f; ny[9]  = 0.3507f - vy*0.045f;
            nx[10] = 0.6493f + vx*0.045f; ny[10] = 0.3507f + vy*0.045f;
            /* bulb */
            nx[11] = 0.72f + ux*0.15f;  ny[11] = 0.28f + uy*0.15f;
            nx[12] = 0.72f + ux*0.06f + vx*0.12f; ny[12] = 0.28f + uy*0.06f + vy*0.12f;
            nx[13] = 0.72f - ux*0.06f + vx*0.12f; ny[13] = 0.28f - uy*0.06f + vy*0.12f;
            nx[14] = 0.72f - ux*0.15f;  ny[14] = 0.28f - uy*0.15f;
            nx[15] = 0.72f - ux*0.06f - vx*0.12f; ny[15] = 0.28f - uy*0.06f - vy*0.12f;
            nx[16] = 0.72f + ux*0.06f - vx*0.12f; ny[16] = 0.28f + uy*0.06f - vy*0.12f;
            icon_map_pts(a, nx, ny, xs, ys, 17);
            ifill_poly(r, c, xs + 0, ys + 0, 3);
            ifill_poly(r, c, xs + 3, ys + 3, 4);
            ifill_poly(r, c, xs + 7, ys + 7, 4);
            ifill_poly(r, c, xs + 11, ys + 11, 6);
            break;
        }
        case TOOL_SPRAY:
            for (int i = 0; i < 8; i++) {
                float fx = 0.25f + (i % 3) * 0.22f;
                float fy = 0.25f + (i / 3) * 0.22f;
                ifill(r, a.x + a.w*fx, a.y + a.h*fy, 2, 2);
            }
            break;
        case TOOL_TEXT:
            iline(r, a.x + a.w*0.2f, a.y + a.h*0.85f, a.x + a.w*0.5f, a.y + a.h*0.15f);
            iline(r, a.x + a.w*0.8f, a.y + a.h*0.85f, a.x + a.w*0.5f, a.y + a.h*0.15f);
            iline(r, a.x + a.w*0.33f, a.y + a.h*0.62f, a.x + a.w*0.67f, a.y + a.h*0.62f);
            break;
        case TOOL_MAGNIFIER:
            for (int i = 0; i < 20; i++) {
                float ang = 2*3.14159f*i/20;
                float x = a.x + a.w*0.42f + a.w*0.26f*cosf(ang);
                float y = a.y + a.h*0.42f + a.h*0.26f*sinf(ang);
                ifill(r, x, y, 1.6f, 1.6f);
            }
            iline(r, a.x + a.w*0.62f, a.y + a.h*0.62f, a.x + a.w*0.85f, a.y + a.h*0.85f);
            break;
        case TOOL_ARROW:
            px[0]=0.1f; py[0]=0.4f; px[1]=0.55f; py[1]=0.4f; px[2]=0.55f; py[2]=0.2f;
            px[3]=0.9f; py[3]=0.5f; px[4]=0.55f; py[4]=0.8f; px[5]=0.55f; py[5]=0.6f;
            px[6]=0.1f; py[6]=0.6f; n=7; icon_poly(r,a,px,py,n);
            break;
        case TOOL_DIAMOND:
            /* Symmetrical rhombus centered on the icon. */
            px[0] = 0.50f; py[0] = 0.13f;
            px[1] = 0.86f; py[1] = 0.50f;
            px[2] = 0.50f; py[2] = 0.87f;
            px[3] = 0.14f; py[3] = 0.50f;
            icon_poly(r, a, px, py, 4);
            break;
        case TOOL_FREESELECT: {
            /* Lasso: hand-drawn loop with a loose rope end. */
            float cx = a.x + a.w*0.46f, cy = a.y + a.h*0.39f;
            float rx = a.w*0.30f, ry = a.h*0.23f;
            const int seg = 32;
            float lx = cx + rx * (1.0f + 0.05f * sinf(0.6f)), ly = cy;
            for (int i = 1; i <= seg; i++) {
                float t = 2.0f * (float)M_PI * (float)i / (float)seg;
                float wob = 1.0f + 0.05f * sinf(3.0f*t + 0.6f);
                float x = cx + rx * wob * cosf(t);
                float y = cy + ry * wob * sinf(t);
                iline(r, lx, ly, x, y);
                lx = x; ly = y;
            }
            float t0 = 2.0f * (float)M_PI * 5.0f / (float)seg;
            float wt = 1.0f + 0.05f * sinf(3.0f*t0 + 0.6f);
            float p0x = cx + rx * wt * cosf(t0), p0y = cy + ry * wt * sinf(t0);
            float p1x = a.x + a.w*0.72f, p1y = a.y + a.h*0.78f;
            float p2x = a.x + a.w*0.84f, p2y = a.y + a.h*0.88f;
            float qx = p0x, qy = p0y;
            for (int i = 1; i <= 8; i++) {
                float t = (float)i / 8.0f, it = 1.0f - t;
                float x = it*it*p0x + 2.0f*it*t*p1x + t*t*p2x;
                float y = it*it*p0y + 2.0f*it*t*p1y + t*t*p2y;
                iline(r, qx, qy, x, y);
                qx = x; qy = y;
            }
            break;
        }
        case TOOL_SELECT:
            iframe(r, a.x + a.w*0.15f, a.y + a.h*0.15f, a.w*0.5f, a.h*0.5f);
            iframe(r, a.x + a.w*0.35f, a.y + a.h*0.35f, a.w*0.5f, a.h*0.5f);
            break;
        default: {
            float x0 = a.x + a.w*0.15f, y0 = a.y + a.h*0.15f;
            float x1 = a.x + a.w*0.85f, y1 = a.y + a.h*0.85f;
            if (tool == TOOL_LINE) { iline(r, x0, y1, x1, y0); }
            else if (tool == TOOL_CURVE) {
                float bx=x0, by=y1, ex=x1, ey=y0, ccx=(x0+x1)/2, ccy=(y0+y1)/2 - a.h*0.35f;
                int lx=(int)bx, ly=(int)by;
                for (int i=1;i<=24;i++){float u=i/24.0f,iu=1-u;
                    float x=iu*iu*bx+2*iu*u*ccx+u*u*ex, y=iu*iu*by+2*iu*u*ccy+u*u*ey;
                    iline(r,lx,ly,x,y); lx=(int)x; ly=(int)y;}
            }
            else {
                float px2[128], py2[128];
                int nn = gen_polygon((Tool)tool, (int)x0, (int)y0, (int)x1, (int)y1, 0, px2, py2);
                for (int i = 0; i < nn; i++) {
                    int j = (i + 1) % nn;
                    iline(r, px2[i], py2[i], px2[j], py2[j]);
                }
            }
            break;
        }
    }
}

static void draw_dir_icon(SDL_Renderer *r, SDL_Rect a, SDL_Color c, void *user)
{
    int d = (int)(intptr_t)user;
    iset(r, c);
    float cx = a.x + a.w * 0.5f, cy = a.y + a.h * 0.5f;
    float L = a.w * 0.30f, hw = a.w * 0.16f;
    float x0 = cx, y0 = cy, x1 = cx, y1 = cy;
    if (d == 0) { x0 -= L; x1 += L; }
    else if (d == 1) { x0 += L; x1 -= L; }
    else if (d == 2) { y0 += L; y1 -= L; }
    else { y0 -= L; y1 += L; }
    iline(r, x0, y0, x1, y1);
    if (d == 0) { iline(r, x1, y1, x1 - hw, y1 - hw); iline(r, x1, y1, x1 - hw, y1 + hw); }
    else if (d == 1) { iline(r, x1, y1, x1 + hw, y1 - hw); iline(r, x1, y1, x1 + hw, y1 + hw); }
    else if (d == 2) { iline(r, x1, y1, x1 - hw, y1 + hw); iline(r, x1, y1, x1 + hw, y1 + hw); }
    else { iline(r, x1, y1, x1 - hw, y1 - hw); iline(r, x1, y1, x1 + hw, y1 - hw); }
}

/* ---------------- actions ---------------- */

static void file_cb(void *userdata, const char * const *filelist, int filter)
{
    (void)userdata; (void)filter;
    PendingFile *p = &g_pending;
    if (!p->m) return;
    SDL_LockMutex(p->m);
    p->path[0] = '\0';
    if (filelist && filelist[0]) snprintf(p->path, sizeof p->path, "%s", filelist[0]);
    p->ready = true;
    SDL_UnlockMutex(p->m);
}

static void adopt_opened_surface(PaintApp *a, SDL_Surface *conv, const char *path)
{
    if (conv->w > MAX_DIM || conv->h > MAX_DIM) {
        SDL_DestroySurface(conv);
        set_status(a, "Image too large (max 8192)");
        return;
    }
    text_commit(a);
    selection_clear(a);
    history_clear(a);
    set_canvas(a, conv);
    if (path) {
        snprintf(a->path, sizeof a->path, "%s", path);
        a->path_set = true;
    } else {
        a->path[0] = '\0';
        a->path_set = false;
    }
    a->dirty = false;
    view_fit(a);
    set_status(a, "Opened image");
}

static void do_open_path(PaintApp *a, const char *path)
{
#ifndef __EMSCRIPTEN__
    SDL_Surface *s = IMG_Load(path);
    if (!s) { set_status(a, "Failed to open image"); return; }
    SDL_Surface *conv = SDL_ConvertSurface(s, SDL_PIXELFORMAT_ARGB8888);
    SDL_DestroySurface(s);
    if (!conv) { set_status(a, "Unsupported image format"); return; }
    adopt_opened_surface(a, conv, path);
#else
    (void)a;
    (void)path;
#endif
}

#ifdef __EMSCRIPTEN__
EM_JS(void, slopaint_web_pick_file, (void), {
    var input = document.createElement('input');
    input.type = 'file';
    input.accept = 'image/*';
    input.style.display = 'none';
    document.body.appendChild(input);
    input.onchange = async function() {
        var file = input.files && input.files[0];
        input.remove();
        if (!file) return;
        try {
            var bmp = await createImageBitmap(file);
            var canvas = document.createElement('canvas');
            canvas.width = bmp.width;
            canvas.height = bmp.height;
            var ctx = canvas.getContext('2d');
            ctx.drawImage(bmp, 0, 0);
            var img = ctx.getImageData(0, 0, bmp.width, bmp.height);
            var ptr = _malloc(img.data.length);
            HEAPU8.set(img.data, ptr);
            _slopaint_web_open(ptr, bmp.width, bmp.height);
            _free(ptr);
            if (bmp.close) bmp.close();
        } catch (e) {
            console.error('sloPaint: failed to open image', e);
        }
    };
    input.click();
});

EM_JS(void, slopaint_web_download_png, (const unsigned char *rgba, int w, int h), {
    var ptr = rgba >>> 0;
    var width = w;
    var height = h;
    var bytes = HEAPU8.slice(ptr, ptr + width * height * 4);
    var canvas = document.createElement('canvas');
    canvas.width = width;
    canvas.height = height;
    var ctx = canvas.getContext('2d');
    var img = ctx.createImageData(width, height);
    img.data.set(bytes);
    ctx.putImageData(img, 0, 0);
    canvas.toBlob(function(blob) {
        var a = document.createElement('a');
        a.href = URL.createObjectURL(blob);
        a.download = 'slopaint.png';
        document.body.appendChild(a);
        a.click();
        a.remove();
        setTimeout(function() { URL.revokeObjectURL(a.href); }, 1000);
    }, 'image/png');
});

EMSCRIPTEN_KEEPALIVE void slopaint_web_open(const unsigned char *rgba, int w, int h)
{
    PaintApp *a = g_web_app;
    if (!a || !rgba || w <= 0 || h <= 0 || w > MAX_DIM || h > MAX_DIM) return;
    SDL_Surface *s = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888);
    if (!s) return;
    for (int y = 0; y < h; y++) {
        const unsigned char *src = rgba + (size_t)y * (size_t)w * 4;
        Uint32 *dst = (Uint32 *)((Uint8 *)s->pixels + (size_t)y * s->pitch);
        for (int x = 0; x < w; x++) {
            dst[x] = ((Uint32)src[3] << 24) | ((Uint32)src[0] << 16) |
                     ((Uint32)src[1] << 8) | (Uint32)src[2];
            src += 4;
        }
    }
    adopt_opened_surface(a, s, NULL);
}

static bool web_save_png(PaintApp *a)
{
    size_t n = (size_t)a->cw * (size_t)a->ch * 4;
    unsigned char *rgba = SDL_malloc(n);
    if (!rgba) return false;
    for (int y = 0; y < a->ch; y++) {
        unsigned char *dst = rgba + (size_t)y * (size_t)a->cw * 4;
        for (int x = 0; x < a->cw; x++) {
            Uint32 c = getpx(a->canvas, x, y);
            dst[0] = (unsigned char)((c >> 16) & 0xff);
            dst[1] = (unsigned char)((c >> 8) & 0xff);
            dst[2] = (unsigned char)(c & 0xff);
            dst[3] = (unsigned char)((c >> 24) & 0xff);
            dst += 4;
        }
    }
    slopaint_web_download_png(rgba, a->cw, a->ch);
    SDL_free(rgba);
    return true;
}
#endif

static bool do_save_path(PaintApp *a, const char *path)
{
    /* A floating selection lives only in the renderer, so bake it into the
       canvas first or the saved image gets a hole where it was lifted. */
    if (a->sel_floating) selection_commit(a);
#ifdef __EMSCRIPTEN__
    (void)path;
    bool ok = web_save_png(a);
    if (ok) {
        SDL_strlcpy(a->path, "slopaint.png", sizeof a->path);
        a->path_set = true;
        a->dirty = false;
        set_status(a, "Downloaded");
    } else {
        set_status(a, "Save failed");
    }
    return ok;
#else
    char file[1024];
    SDL_strlcpy(file, path, sizeof file);
    const char *dot = strrchr(file, '.');
    bool ok = false;
    if (dot) {
        if (!SDL_strcasecmp(dot, ".jpg") || !SDL_strcasecmp(dot, ".jpeg"))
            ok = IMG_SaveJPG(a->canvas, file, 92);
        else if (!SDL_strcasecmp(dot, ".bmp"))
            ok = SDL_SaveBMP(a->canvas, file);
        else
            ok = IMG_SavePNG(a->canvas, file);
    } else {
        ok = IMG_SavePNG(a->canvas, file);
    }
    if (ok) {
        SDL_strlcpy(a->path, file, sizeof a->path);
        a->path_set = true;
        a->dirty = false;
        set_status(a, "Saved");
    } else {
        set_status(a, "Save failed");
    }
    return ok;
#endif
}

void paint_open(PaintApp *a, const char *path)
{
    if (a && path) do_open_path(a, path);
}

void paint_save(PaintApp *a, const char *path)
{
    if (a && path) do_save_path(a, path);
}

#ifndef __EMSCRIPTEN__
static void show_open_dialog(PaintApp *a)
{
    static const SDL_DialogFileFilter filters[] = {
        { "Images", "png;jpg;jpeg;bmp;gif;webp;tga" },
        { "All files", "*" }
    };
    SDL_ShowOpenFileDialog(file_cb, a, a->window, filters, 2, NULL, false);
}

static void show_save_dialog(PaintApp *a)
{
    static const SDL_DialogFileFilter filters[] = {
        { "PNG image", "png" },
        { "JPEG image", "jpg;jpeg" },
        { "Bitmap", "bmp" }
    };
    SDL_ShowSaveFileDialog(file_cb, a, a->window, filters, 3, NULL);
}
#endif

static void open_file_dialog(PaintApp *a)
{
#ifdef __EMSCRIPTEN__
    (void)a;
    slopaint_web_pick_file();
#else
    g_pending.kind = 1;
    a->request_open_dialog = true;
#endif
}

static void save_file_dialog(PaintApp *a)
{
#ifdef __EMSCRIPTEN__
    (void)a;
    static const char *files[2] = { "slopaint.png", NULL };
    g_pending.kind = 2;
    file_cb(NULL, files, 0);
#else
    g_pending.kind = 2;
    a->request_save_dialog = true;
#endif
}

static void do_new(PaintApp *a)
{
    text_commit(a);
    selection_commit(a);
    selection_clear(a);
    history_clear(a);
    set_canvas(a, make_canvas(DEFAULT_W, DEFAULT_H, (SDL_Color){ 255, 255, 255, 255 }));
    a->path_set = false;
    a->dirty = false;
    view_fit(a);
    set_status(a, "New image");
}

#ifndef __EMSCRIPTEN__
static void spawn_new_instance(PaintApp *a)
{
    if (getenv("SLOPAINT_NO_FORK")) {
        do_new(a);
        return;
    }
#if defined(__unix__) || defined(__APPLE__)
    char exe[1024];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) {
        do_new(a);
        set_status(a, "New image");
        return;
    }
    exe[n] = '\0';
    pid_t pid = fork();
    if (pid == 0) {
        execl(exe, exe, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        do_new(a);
        set_status(a, "New image");
    } else {
        set_status(a, "Opened a new window");
    }
#else
    do_new(a);
#endif
}
#endif

static void run_pending(PaintApp *a)
{
    int p = a->pending_action;
    a->pending_action = 0;
    a->pending_after_save = false;
    if (p == 1) do_new(a);
    else if (p == 2) open_file_dialog(a);
    else if (p == 3) gui_quit(a->gui);
}

static void request_action(PaintApp *a, int action, const char *msg)
{
    if (gui_get_dialog(a->gui)) return;
    if (a->dirty) {
        a->pending_action = action;
        if (a->confirm_msg) label_set_text(a->confirm_msg, msg);
        gui_open_dialog(a->gui, (Widget *)a->dlg_confirm, -1, -1, 480, 210);
        SDL_RaiseWindow(a->window);
    } else if (action == 1) {
        do_new(a);
    } else if (action == 2) {
        open_file_dialog(a);
    } else if (action == 3) {
        gui_quit(a->gui);
    }
}

static void request_open(PaintApp *a)
{
    request_action(a, 2, "Save changes before opening another image?");
}

static void request_quit(PaintApp *a)
{
    request_action(a, 3, "Save changes before closing?");
}

void paint_request_quit(PaintApp *a)
{
    if (a) request_quit(a);
}

static void confirm_save_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    gui_close_dialog(w->gui);
    if (a->path_set) {
        if (do_save_path(a, a->path)) run_pending(a);
    } else {
        a->pending_after_save = true;
        save_file_dialog(a);
    }
}

static void confirm_discard_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    gui_close_dialog(w->gui);
    run_pending(a);
}

static void confirm_cancel_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    gui_close_dialog(w->gui);
    a->pending_action = 0;
    a->pending_after_save = false;
}

static void action_cb(Widget *w, void *user)
{
    Gui *g = w->gui;
    PaintApp *a = (PaintApp *)g->user;
    Action act = (Action)(intptr_t)user;
    switch (act) {
        case ACT_NEW:
#ifdef __EMSCRIPTEN__
            request_action(a, 1, "Save changes before creating a new image?");
#else
            if (getenv("SLOPAINT_NO_FORK"))
                request_action(a, 1, "Save changes before creating a new image?");
            else
                spawn_new_instance(a);
#endif
            break;
        case ACT_OPEN: request_open(a); break;
        case ACT_SAVE:
            if (a->path_set) {
                if (do_save_path(a, a->path) && a->pending_after_save) run_pending(a);
            } else {
                save_file_dialog(a);
            }
            break;
        case ACT_SAVEAS: save_file_dialog(a); break;
        case ACT_EXIT: request_quit(a); break;
        case ACT_UNDO: text_commit(a); do_undo(a); if (a->sel_active) set_tool(a, a->sel_freeform ? TOOL_FREESELECT : TOOL_SELECT); break;
        case ACT_REDO: text_commit(a); do_redo(a); if (a->sel_active) set_tool(a, a->sel_freeform ? TOOL_FREESELECT : TOOL_SELECT); break;
        case ACT_CUT: selection_copy(a, true); break;
        case ACT_COPY: selection_copy(a, false); break;
        case ACT_PASTE: selection_paste(a); break;
        case ACT_DELETE: selection_delete(a); break;
        case ACT_SELECT_ALL: set_tool(a, TOOL_SELECT); history_push(a); selection_select_all(a); break;
        case ACT_INVERT_SEL: set_tool(a, TOOL_SELECT); history_push(a); selection_invert(a); break;
        case ACT_DESELECT: history_push(a); selection_commit(a); selection_clear(a); break;
        case ACT_CROP: selection_crop(a); break;
        case ACT_CLEAR:
            text_commit(a);
            history_push(a);
            selection_clear(a);
            SDL_FillSurfaceRect(a->canvas, NULL, packc((SDL_Color){255,255,255,255}));
            mark_dirty(a);
            break;
        case ACT_RESIZE:
            if (a->rs_w) {
                char buf[32];
                int bw = a->sel_active ? a->sel.w : a->cw;
                int bh = a->sel_active ? a->sel.h : a->ch;
                snprintf(buf, sizeof buf, "%d", a->rs_percent->checked ? 100 : bw);
                text_input_set(a->rs_w, buf);
                snprintf(buf, sizeof buf, "%d", a->rs_percent->checked ? 100 : bh);
                text_input_set(a->rs_h, buf);
                text_input_set(a->rs_skewx, "0");
                text_input_set(a->rs_skewy, "0");
                checkbox_set(a->rs_aspect, true);
                checkbox_set(a->rs_percent, false);
                if (a->rs_target) {
                    char t[80];
                    if (a->sel_active) snprintf(t, sizeof t, "Target: selection (%dx%d)", bw, bh);
                    else snprintf(t, sizeof t, "Target: whole canvas (%dx%d)", bw, bh);
                    label_set_text(a->rs_target, t);
                }
                gui_open_dialog(g, (Widget *)a->dlg_resize, -1, -1, 380, 400);
            }
            break;
        case ACT_FLIP_H: flip_canvas(a, true); break;
        case ACT_FLIP_V: flip_canvas(a, false); break;
        case ACT_ROT_CW: op_rotate_quarter(a, 1); break;
        case ACT_ROT_CCW: op_rotate_quarter(a, 3); break;
        case ACT_ROT_180: op_rotate_quarter(a, 2); break;
        case ACT_ROTATE_CUSTOM: {
            char b[32];
            snprintf(b, sizeof b, "0");
            if (a->rot_angle) text_input_set(a->rot_angle, b);
            if (a->rot_target) {
                char t[64];
                if (a->sel_active) snprintf(t, sizeof t, "Target: selection (%dx%d)", a->sel.w, a->sel.h);
                else snprintf(t, sizeof t, "Target: whole canvas (%dx%d)", a->cw, a->ch);
                label_set_text(a->rot_target, t);
            }
            gui_open_dialog(g, (Widget *)a->dlg_rotate, -1, -1, 400, 230);
            break;
        }
        case ACT_INVERT_COLORS: invert_region(a, a->sel_active); break;
        case ACT_SCALE_SMOOTH: {
            a->smooth_scale = !a->smooth_scale;
            g_resample_mode = a->smooth_scale ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST;
            const char *lbl = a->smooth_scale ? "Scaling: Bilinear" : "Scaling: Nearest";
            if (a->scale_item) {
                SDL_free(a->scale_item->text);
                a->scale_item->text = SDL_strdup(lbl);
                widget_invalidate((Widget *)a->scale_item);
            }
            set_status(a, lbl);
            break;
        }
        case ACT_EDIT_COLORS:
            open_edit_colors(a, 0);
            break;
        case ACT_ZOOM_IN: case ACT_ZOOM_OUT: case ACT_ZOOM_100: {
            SDL_Rect vp;
            scroll_metrics(a, &vp, NULL, NULL);
            float cxp = vp.x + vp.w / 2.0f;
            float cyp = vp.y + vp.h / 2.0f;
            float fac = (act == ACT_ZOOM_IN) ? 1.25f : (act == ACT_ZOOM_OUT) ? 1.0f / 1.25f : 1.0f / a->scale;
            view_zoom_at(a, cxp, cyp, fac);
            break;
        }
        case ACT_ZOOM_FIT: view_fit(a); break;
        case ACT_GRIDLINES: a->gridlines = !a->gridlines; break;
        case ACT_ABOUT: gui_open_dialog(g, (Widget *)a->dlg_about, -1, -1, a->about_w ? a->about_w : 680, 340); break;
        default: break;
    }
}

static void tool_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    Tool t = (Tool)(intptr_t)((Button *)w)->icon_user;
    if (t == a->tool && (t == TOOL_SELECT || t == TOOL_FREESELECT)) {
        if (a->sel_active) {
            history_push(a);
            selection_commit(a);
            selection_clear(a);
            mark_dirty(a);
        }
        return;
    }
    set_tool(a, t);
}

static void fill_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    a->fill_mode = (FillMode)(intptr_t)((Button *)w)->icon_user;
}

static void arrow_dir_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    a->arrow_dir = (int)(intptr_t)((Button *)w)->icon_user;
}

static void arrow_double_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    a->arrow_double = !a->arrow_double;
}

static void palette_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    ColorGrid *cg = (ColorGrid *)w;
    if (cg->selected < 0 || cg->selected >= cg->count) return;
    SDL_Color c = cg->colors[cg->selected];
    if (cg->clicks >= 2 && cg->last_button == SDL_BUTTON_LEFT) {
        open_edit_colors(a, 2 + cg->selected);
        return;
    }
    if (cg->last_button == SDL_BUTTON_RIGHT) a->bg = c;
    else a->fg = c;
}

static void swatch_checker(Gui *g, SDL_Rect r)
{
    int cell = 6;
    for (int y = r.y; y < r.y + r.h; y += cell) {
        for (int x = r.x; x < r.x + r.w; x += cell) {
            SDL_Rect t = { x, y, cell, cell };
            if (t.x + t.w > r.x + r.w) t.w = r.x + r.w - t.x;
            if (t.y + t.h > r.y + r.h) t.h = r.y + r.h - t.y;
            int bx = (x - r.x) / cell, by = (y - r.y) / cell;
            gui_draw_rect(g, t, ((bx + by) & 1) ? (SDL_Color){ 190, 190, 190, 255 }
                                                : (SDL_Color){ 255, 255, 255, 255 });
        }
    }
}

static void color_preview_render(Widget *w, Gui *g, SDL_Rect clip)
{
    (void)clip;
    PaintApp *a = (PaintApp *)g->user;
    int s = (w->rect.w < w->rect.h ? w->rect.w : w->rect.h) - 6;
    if (s > 46) s = 46;
    if (s < 10) s = 10;
    SDL_Rect back = { w->rect.x + 24, w->rect.y + 2, s, s };
    SDL_Rect front = { w->rect.x + 2, w->rect.y + w->rect.h - s - 2, s, s };
    if (a->bg.a < 255) swatch_checker(g, back);
    if (a->bg.a > 0) gui_draw_rect(g, back, a->bg);
    gui_draw_frame(g, back, g->theme.border);
    if (a->fg.a < 255) swatch_checker(g, front);
    if (a->fg.a > 0) gui_draw_rect(g, front, a->fg);
    gui_draw_frame(g, front, g->theme.border);
}

static bool color_preview_event(Widget *w, Gui *g, const SDL_Event *e)
{
    if (e->type != SDL_EVENT_MOUSE_BUTTON_DOWN || e->button.button != SDL_BUTTON_LEFT)
        return false;
    PaintApp *a = (PaintApp *)g->user;
    int s = (w->rect.w < w->rect.h ? w->rect.w : w->rect.h) - 6;
    if (s > 46) s = 46;
    if (s < 10) s = 10;
    SDL_Rect back = { w->rect.x + 24, w->rect.y + 2, s, s };
    SDL_Rect front = { w->rect.x + 2, w->rect.y + w->rect.h - s - 2, s, s };
    float mx = g->mouse_x, my = g->mouse_y;
    if (mx >= front.x && mx < front.x + front.w && my >= front.y && my < front.y + front.h) {
        open_edit_colors(a, 0);
        return true;
    }
    if (mx >= back.x && mx < back.x + back.w && my >= back.y && my < back.y + back.h) {
        open_edit_colors(a, 1);
        return true;
    }
    return false;
}

static void swap_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    SDL_Color t = a->fg;
    a->fg = a->bg;
    a->bg = t;
}

static void font_btn_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    if (a->font_menu)
        gui_open_modal(w->gui, (Widget *)a->font_menu, w->rect.x, w->rect.y + w->rect.h);
}

static void font_item_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    int idx = (int)(intptr_t)((Button *)w)->icon_user;
    set_text_font(a, idx);
}

#ifdef __EMSCRIPTEN__
static void register_font_data(PaintApp *a, const char *filename,
                               const unsigned char *data, int len, bool select)
{
    if (!a || !filename || !data || len <= 0) return;

    char name[128];
    const char *base = strrchr(filename, '/');
    base = base ? base + 1 : filename;
    SDL_strlcpy(name, base, sizeof name);
    char *dot = strrchr(name, '.');
    if (dot) *dot = '\0';
    if (name[0] == '\0') return;

    FontEntry probe;
    SDL_zero(probe);
    SDL_strlcpy(probe.name, name, sizeof probe.name);
    probe.data = (Uint8 *)data;
    probe.len = (size_t)len;
    TTF_Font *test = open_font_entry(&probe, (float)a->text_size);
    if (!test) return;
    /* Show the font's spaced family name instead of the file stem. */
    const char *family = TTF_GetFontFamilyName(test);
    if (family && family[0]) SDL_strlcpy(name, family, sizeof name);
    TTF_CloseFont(test);

    int idx = -1;
    for (int i = 0; i < g_font_count; i++) {
        if (SDL_strcasecmp(g_fonts[i].name, name) == 0) { idx = i; break; }
    }
    if (idx < 0) {
        if (g_font_count >= SCAN_MAX) return;
        idx = g_font_count++;
        SDL_strlcpy(g_fonts[idx].name, name, sizeof g_fonts[0].name);
        g_fonts[idx].path[0] = '\0';
        g_font_names[idx] = g_fonts[idx].name;
        if (a->font_menu) {
            Button *mi = menu_item_create(a->gui, g_font_names[idx], NULL, font_item_cb, NULL);
            mi->icon_user = (void *)(intptr_t)idx;
            widget_add((Widget *)a->font_menu, (Widget *)mi);
        } else if (a->font_btn) {
            Menu *fm = menu_create(a->gui, "fontmenu");
            for (int i = 0; i < g_font_count; i++) {
                Button *mi = menu_item_create(a->gui, g_font_names[i], NULL, font_item_cb, NULL);
                mi->icon_user = (void *)(intptr_t)i;
                widget_add((Widget *)fm, (Widget *)mi);
            }
            a->font_menu = fm;
            widget_add((Widget *)a->font_btn, (Widget *)fm);
        }
    }

    bool was_active = (a->text_font && a->text_font_idx == idx);
    if (was_active) {
        TTF_CloseFont(a->text_font);
        a->text_font = NULL;
    }

    SDL_free(g_fonts[idx].data);
    g_fonts[idx].data = SDL_malloc((size_t)len);
    if (!g_fonts[idx].data) {
        g_fonts[idx].len = 0;
        return;
    }
    memcpy(g_fonts[idx].data, data, (size_t)len);
    g_fonts[idx].len = (size_t)len;
    if (select || was_active) set_text_font(a, idx);
}

EMSCRIPTEN_KEEPALIVE void slopaint_web_add_font(const unsigned char *data, int len,
                                                const char *name, int select)
{
    register_font_data((PaintApp *)g_web_app, name, data, len, select != 0);
}

static void font_import_cb(Widget *w, void *user)
{
    (void)w;
    (void)user;
    slopaint_web_import_fonts();
}
#endif

static void set_tool(PaintApp *a, Tool t)
{
    if (a->tool == TOOL_TEXT && t != TOOL_TEXT) text_commit(a);
    if (a->tool == TOOL_CURVE && t != TOOL_CURVE) {
        if (a->drawing) {
            stroke_restore(a);
            mark_dirty(a);
        }
        a->curve_phase = false;
        a->drawing = false;
    }
    if (t != TOOL_SELECT && t != TOOL_FREESELECT) {
        selection_commit(a);
        selection_clear(a);
    }
    a->tool = t;
}

static void on_rs_check(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    if (w == (Widget *)a->rs_percent) {
        char b[32];
        if (a->rs_percent->checked) {
            snprintf(b, sizeof b, "100");
            text_input_set(a->rs_w, b);
            text_input_set(a->rs_h, b);
        } else {
            snprintf(b, sizeof b, "%d", a->cw);
            text_input_set(a->rs_w, b);
            snprintf(b, sizeof b, "%d", a->ch);
            text_input_set(a->rs_h, b);
        }
    }
}

static void on_rs_dim(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    if (!a->rs_aspect || !a->rs_aspect->checked) return;
    int bw = a->sel_active ? a->sel.w : a->cw;
    int bh = a->sel_active ? a->sel.h : a->ch;
    if (bw <= 0 || bh <= 0) return;
    char b[32];
    if (w == (Widget *)a->rs_w) {
        double vw = strtod(a->rs_w->buf, NULL);
        if (vw <= 0) return;
        if (a->rs_percent->checked) snprintf(b, sizeof b, "%d", (int)lround(vw));
        else snprintf(b, sizeof b, "%d", (int)lround(vw * (double)bh / (double)bw));
        text_input_set(a->rs_h, b);
    } else if (w == (Widget *)a->rs_h) {
        double vh = strtod(a->rs_h->buf, NULL);
        if (vh <= 0) return;
        if (a->rs_percent->checked) snprintf(b, sizeof b, "%d", (int)lround(vh));
        else snprintf(b, sizeof b, "%d", (int)lround(vh * (double)bw / (double)bh));
        text_input_set(a->rs_w, b);
    }
}

static void resize_ok(Widget *w, void *user)
{
    PaintApp *a = (PaintApp *)((Gui *)w->gui)->user;
    char *end;
    double vw = strtod(a->rs_w->buf, &end);
    double vh = strtod(a->rs_h->buf, &end);
    double skx = strtod(a->rs_skewx->buf, &end);
    double sky = strtod(a->rs_skewy->buf, &end);
    int bw = a->sel_active ? a->sel.w : a->cw;
    int bh = a->sel_active ? a->sel.h : a->ch;
    int nw, nh;
    if (a->rs_percent->checked) {
        if (vw <= 0) vw = 100;
        nw = (int)lround(bw * vw / 100.0);
        if (a->rs_aspect->checked) nh = (int)lround(bh * vw / 100.0);
        else nh = (int)lround(bh * (vh > 0 ? vh : 100) / 100.0);
    } else {
        nw = (int)lround(vw);
        if (a->rs_aspect->checked) nh = bw > 0 ? (int)lround((double)nw * bh / bw) : (int)lround(vh);
        else nh = (int)lround(vh);
    }
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    op_scale_skew(a, nw, nh, (float)skx, (float)sky);
    clamp_view(a);
    gui_close_dialog(a->gui);
}

static void rotate_ok(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    char *end;
    double deg = strtod(a->rot_angle->buf, &end);
    op_rotate_angle(a, (float)deg);
    clamp_view(a);
    gui_close_dialog(a->gui);
}

static void rgb_to_hsv(int r, int g, int b, int *h, int *s, int *v)
{
    float rf = r / 255.0f, gf = g / 255.0f, bf = b / 255.0f;
    float mx = fmaxf(rf, fmaxf(gf, bf));
    float mn = fminf(rf, fminf(gf, bf));
    float d = mx - mn, hh = 0.0f;
    if (d > 1e-6f) {
        if (mx == rf) hh = fmodf((gf - bf) / d, 6.0f);
        else if (mx == gf) hh = (bf - rf) / d + 2.0f;
        else hh = (rf - gf) / d + 4.0f;
        hh *= 60.0f;
        if (hh < 0.0f) hh += 360.0f;
    }
    *h = (int)lroundf(hh);
    *s = (int)lroundf(mx <= 0.0f ? 0.0f : (d / mx) * 100.0f);
    *v = (int)lroundf(mx * 100.0f);
}

static void hsv_to_rgb(int h, int s, int v, int *r, int *g, int *b)
{
    float hh = (float)(((h % 360) + 360) % 360);
    float ss = s / 100.0f, vv = v / 100.0f;
    float c = vv * ss;
    float x = c * (1.0f - fabsf(fmodf(hh / 60.0f, 2.0f) - 1.0f));
    float m = vv - c, rp = 0, gp = 0, bp = 0;
    int seg = (int)(hh / 60.0f) % 6;
    if (seg == 0) { rp = c; gp = x; }
    else if (seg == 1) { rp = x; gp = c; }
    else if (seg == 2) { gp = c; bp = x; }
    else if (seg == 3) { gp = x; bp = c; }
    else if (seg == 4) { rp = x; bp = c; }
    else { rp = c; bp = x; }
    *r = (int)lroundf((rp + m) * 255.0f);
    *g = (int)lroundf((gp + m) * 255.0f);
    *b = (int)lroundf((bp + m) * 255.0f);
}

static void rgb_to_hsl(int r, int g, int b, int *h, int *s, int *l)
{
    float rf = r / 255.0f, gf = g / 255.0f, bf = b / 255.0f;
    float mx = fmaxf(rf, fmaxf(gf, bf));
    float mn = fminf(rf, fminf(gf, bf));
    float d = mx - mn, hh = 0.0f;
    if (d > 1e-6f) {
        if (mx == rf) hh = fmodf((gf - bf) / d, 6.0f);
        else if (mx == gf) hh = (bf - rf) / d + 2.0f;
        else hh = (rf - gf) / d + 4.0f;
        hh *= 60.0f;
        if (hh < 0.0f) hh += 360.0f;
    }
    float ll = (mx + mn) * 0.5f;
    float denom = 1.0f - fabsf(2.0f * ll - 1.0f);
    *h = (int)lroundf(hh);
    *s = (int)lroundf(denom <= 0.0f ? 0.0f : (d / denom) * 100.0f);
    *l = (int)lroundf(ll * 100.0f);
}

static void hsl_to_rgb(int h, int s, int l, int *r, int *g, int *b)
{
    float hh = (float)(((h % 360) + 360) % 360);
    float ss = s / 100.0f, ll = l / 100.0f;
    float c = (1.0f - fabsf(2.0f * ll - 1.0f)) * ss;
    float x = c * (1.0f - fabsf(fmodf(hh / 60.0f, 2.0f) - 1.0f));
    float m = ll - c * 0.5f, rp = 0, gp = 0, bp = 0;
    int seg = (int)(hh / 60.0f) % 6;
    if (seg == 0) { rp = c; gp = x; }
    else if (seg == 1) { rp = x; gp = c; }
    else if (seg == 2) { gp = c; bp = x; }
    else if (seg == 3) { gp = x; bp = c; }
    else if (seg == 4) { rp = x; bp = c; }
    else { rp = c; bp = x; }
    *r = (int)lroundf((rp + m) * 255.0f);
    *g = (int)lroundf((gp + m) * 255.0f);
    *b = (int)lroundf((bp + m) * 255.0f);
}

static void rgb_to_cmyk(int r, int g, int b, int *c, int *m, int *y, int *k)
{
    float rf = r / 255.0f, gf = g / 255.0f, bf = b / 255.0f;
    float kk = 1.0f - fmaxf(rf, fmaxf(gf, bf));
    if (kk >= 1.0f - 1e-6f) {
        *c = *m = *y = 0;
        *k = 100;
        return;
    }
    *c = (int)lroundf((1.0f - rf - kk) / (1.0f - kk) * 100.0f);
    *m = (int)lroundf((1.0f - gf - kk) / (1.0f - kk) * 100.0f);
    *y = (int)lroundf((1.0f - bf - kk) / (1.0f - kk) * 100.0f);
    *k = (int)lroundf(kk * 100.0f);
}

static void cmyk_to_rgb(int c, int m, int y, int k, int *r, int *g, int *b)
{
    float cf = c / 100.0f, mf = m / 100.0f, yf = y / 100.0f, kf = k / 100.0f;
    *r = (int)lroundf(255.0f * (1.0f - cf) * (1.0f - kf));
    *g = (int)lroundf(255.0f * (1.0f - mf) * (1.0f - kf));
    *b = (int)lroundf(255.0f * (1.0f - yf) * (1.0f - kf));
}

static void colors_update_hex(PaintApp *a)
{
    char hex[16];
    if (a->dlg_color.a == 255)
        snprintf(hex, sizeof hex, "%02X%02X%02X", a->dlg_color.r, a->dlg_color.g, a->dlg_color.b);
    else
        snprintf(hex, sizeof hex, "%02X%02X%02X%02X", a->dlg_color.r, a->dlg_color.g,
                 a->dlg_color.b, a->dlg_color.a);
    if (a->cl_hex) text_input_set(a->cl_hex, hex);
}

static void colors_sync_sliders(PaintApp *a)
{
    int r = a->dlg_color.r, g = a->dlg_color.g, b = a->dlg_color.b;
    int v1 = 0, v2 = 0, v3 = 0, v4 = 0;
    switch (a->color_space) {
        case SPACE_HSV: rgb_to_hsv(r, g, b, &v1, &v2, &v3); break;
        case SPACE_HSL: rgb_to_hsl(r, g, b, &v1, &v2, &v3); break;
        case SPACE_CMYK: rgb_to_cmyk(r, g, b, &v1, &v2, &v3, &v4); break;
        default: v1 = r; v2 = g; v3 = b; break;
    }
    if (a->cl_v1) a->cl_v1->value = v1;
    if (a->cl_v2) a->cl_v2->value = v2;
    if (a->cl_v3) a->cl_v3->value = v3;
    if (a->cl_v4) a->cl_v4->value = v4;
    if (a->cl_a) a->cl_a->value = a->dlg_color.a;
}

static void colors_apply_space(PaintApp *a)
{
    static const char *names[SPACE_COUNT][4] = {
        { "Red", "Green", "Blue", NULL },
        { "Hue", "Sat", "Value", NULL },
        { "Hue", "Sat", "Light", NULL },
        { "Cyan", "Magenta", "Yellow", "Black" },
    };
    static const int maxs[SPACE_COUNT][4] = {
        { 255, 255, 255, 0 },
        { 360, 100, 100, 0 },
        { 360, 100, 100, 0 },
        { 100, 100, 100, 100 },
    };
    Slider *slots[4] = { a->cl_v1, a->cl_v2, a->cl_v3, a->cl_v4 };
    int space = a->color_space;
    if (space < 0 || space >= SPACE_COUNT) space = SPACE_RGB;
    for (int i = 0; i < 4; i++) {
        if (!slots[i]) continue;
        bool used = names[space][i] != NULL;
        widget_set_visible((Widget *)slots[i], used);
        if (used) {
            slider_set_label(slots[i], names[space][i]);
            slots[i]->min = 0;
            slots[i]->max = maxs[space][i];
        }
    }
    colors_sync_sliders(a);
}

static void colors_slider_cb(Widget *w, void *user)
{
    (void)w; (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    int r = a->dlg_color.r, g = a->dlg_color.g, b = a->dlg_color.b;
    int v1 = a->cl_v1 ? a->cl_v1->value : 0;
    int v2 = a->cl_v2 ? a->cl_v2->value : 0;
    int v3 = a->cl_v3 ? a->cl_v3->value : 0;
    int v4 = a->cl_v4 ? a->cl_v4->value : 0;
    switch (a->color_space) {
        case SPACE_HSV: hsv_to_rgb(v1, v2, v3, &r, &g, &b); break;
        case SPACE_HSL: hsl_to_rgb(v1, v2, v3, &r, &g, &b); break;
        case SPACE_CMYK: cmyk_to_rgb(v1, v2, v3, v4, &r, &g, &b); break;
        default: r = v1; g = v2; b = v3; break;
    }
    a->dlg_color.r = (Uint8)r;
    a->dlg_color.g = (Uint8)g;
    a->dlg_color.b = (Uint8)b;
    if (a->cl_a) a->dlg_color.a = (Uint8)a->cl_a->value;
    colors_update_hex(a);
}

static void colors_hex_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    const char *s = a->cl_hex->buf;
    while (*s == '#') s++;
    unsigned r = 0, gg = 0, b = 0, al = 255;
    int n = (int)SDL_strlen(s);
    if (n >= 8 && sscanf(s, "%2x%2x%2x%2x", &r, &gg, &b, &al) == 4) {
        /* rgba */
    } else if (sscanf(s, "%2x%2x%2x", &r, &gg, &b) == 3) {
        al = 255;
    } else {
        return;
    }
    a->dlg_color = (SDL_Color){ (Uint8)r, (Uint8)gg, (Uint8)b, (Uint8)al };
    colors_sync_sliders(a);
}

static void colors_space_item_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    int sp = (int)(intptr_t)((Button *)w)->icon_user;
    if (sp < 0 || sp >= SPACE_COUNT) return;
    a->color_space = sp;
    static const char *labels[SPACE_COUNT] = { "RGB", "HSV", "HSL", "CMYK" };
    if (a->cl_space_btn) {
        SDL_free(a->cl_space_btn->text);
        a->cl_space_btn->text = SDL_strdup(labels[sp]);
        widget_invalidate((Widget *)a->cl_space_btn);
    }
    colors_apply_space(a);
    colors_update_hex(a);
    gui_open_dialog(a->gui, (Widget *)a->dlg_colors, -1, -1, 340, 480);
}

static void colors_space_btn_cb(Widget *w, void *user)
{
    (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    if (a->cl_space_menu)
        gui_open_modal(w->gui, (Widget *)a->cl_space_menu, w->rect.x, w->rect.y + w->rect.h);
}

static void colors_ok(Widget *w, void *user)
{
    (void)w; (void)user;
    PaintApp *a = (PaintApp *)w->gui->user;
    if (a->edit_target == 1) a->bg = a->dlg_color;
    else if (a->edit_target >= 2) {
        int idx = a->edit_target - 2;
        if (a->palette && idx >= 0 && idx < a->palette->count)
            a->palette->colors[idx] = a->dlg_color;
    } else a->fg = a->dlg_color;
    gui_close_dialog(a->gui);
}

static void open_edit_colors(PaintApp *a, int target)
{
    a->edit_target = target;
    SDL_Color c = a->fg;
    const char *what = "Editing Color 1 (foreground)";
    if (target == 1) { c = a->bg; what = "Editing Color 2 (background)"; }
    else if (target >= 2) {
        int idx = target - 2;
        if (a->palette && idx >= 0 && idx < a->palette->count) c = a->palette->colors[idx];
        what = "Editing palette swatch";
    }
    a->dlg_color = c;
    colors_apply_space(a);
    colors_update_hex(a);
    if (a->cl_target) label_set_text(a->cl_target, what);
    gui_open_dialog(a->gui, (Widget *)a->dlg_colors, -1, -1, 340, 480);
}

static void colors_preview_render(Widget *w, Gui *g, SDL_Rect clip)
{
    (void)clip;
    PaintApp *a = (PaintApp *)g->user;
    if (a->dlg_color.a < 255) swatch_checker(g, w->rect);
    if (a->dlg_color.a > 0) gui_draw_rect(g, w->rect, a->dlg_color);
    gui_draw_frame(g, w->rect, g->theme.border);
}

static void dlg_close_cb(Widget *w, void *user)
{
    (void)user;
    gui_close_dialog(w->gui);
}

static void dlg_action_cb(Widget *w, void *user)
{
    Action act = (Action)(intptr_t)user;
    action_cb(w, (void *)(intptr_t)act);
}

/* ---------------- UI construction ---------------- */

static Button *add_menu_item(Gui *g, Menu *m, const char *label, const char *sc, Action act)
{
    Button *b = menu_item_create(g, label, sc, dlg_action_cb, (void *)(intptr_t)act);
    widget_add((Widget *)m, (Widget *)b);
    return b;
}

static Menu *menu_build(Gui *g, const char *name, const char *title, MenuBar *bar,
                        void (*fill)(Gui *, Menu *))
{
    Menu *m = menu_create(g, name);
    fill(g, m);
    menu_bar_add(bar, title, m);
    return m;
}

static void file_menu_fill(Gui *g, Menu *m)
{
    (void)g;
#ifdef __EMSCRIPTEN__
    add_menu_item(g, m, "New", NULL, ACT_NEW);
#else
    add_menu_item(g, m, "New", "Ctrl+N", ACT_NEW);
#endif
    add_menu_item(g, m, "Open...", "Ctrl+O", ACT_OPEN);
    add_menu_item(g, m, "Save", "Ctrl+S", ACT_SAVE);
#ifndef __EMSCRIPTEN__
    add_menu_item(g, m, "Save As...", "Ctrl+Shift+S", ACT_SAVEAS);
    add_menu_item(g, m, "Exit", "Alt+F4", ACT_EXIT);
#endif
}

static void edit_menu_fill(Gui *g, Menu *m)
{
    PaintApp *a = (PaintApp *)g->user;
    a->undo_item = add_menu_item(g, m, "Undo", "Ctrl+Z", ACT_UNDO);
    a->redo_item = add_menu_item(g, m, "Redo", "Ctrl+Y", ACT_REDO);
    add_menu_item(g, m, "Cut", "Ctrl+X", ACT_CUT);
    add_menu_item(g, m, "Copy", "Ctrl+C", ACT_COPY);
    add_menu_item(g, m, "Paste", "Ctrl+V", ACT_PASTE);
    a->delete_item = add_menu_item(g, m, "Delete Selection", "Del", ACT_DELETE);
    add_menu_item(g, m, "Select All", "Ctrl+A", ACT_SELECT_ALL);
    add_menu_item(g, m, "Invert Selection", "Ctrl+I", ACT_INVERT_SEL);
    add_menu_item(g, m, "Clear Image", "Ctrl+Shift+Del", ACT_CLEAR);
}

static void image_menu_fill(Gui *g, Menu *m)
{
    PaintApp *a = (PaintApp *)g->user;
#ifdef __EMSCRIPTEN__
    add_menu_item(g, m, "Resize & Skew...", NULL, ACT_RESIZE);
#else
    add_menu_item(g, m, "Resize & Skew...", "Ctrl+W", ACT_RESIZE);
#endif
    add_menu_item(g, m, "Crop to Selection", "Ctrl+Shift+X", ACT_CROP);
    add_menu_item(g, m, "Flip Horizontal", NULL, ACT_FLIP_H);
    add_menu_item(g, m, "Flip Vertical", NULL, ACT_FLIP_V);
    add_menu_item(g, m, "Rotate 90 CW", NULL, ACT_ROT_CW);
    add_menu_item(g, m, "Rotate 90 CCW", NULL, ACT_ROT_CCW);
    add_menu_item(g, m, "Rotate 180", NULL, ACT_ROT_180);
    add_menu_item(g, m, "Rotate (custom angle)...", "Ctrl+R", ACT_ROTATE_CUSTOM);
    add_menu_item(g, m, "Invert Colors", "Ctrl+Shift+I", ACT_INVERT_COLORS);
    a->scale_item = add_menu_item(g, m,
        a->smooth_scale ? "Scaling: Bilinear" : "Scaling: Nearest", NULL, ACT_SCALE_SMOOTH);
}

static void colors_menu_fill(Gui *g, Menu *m)
{
    add_menu_item(g, m, "Edit Colors...", NULL, ACT_EDIT_COLORS);
}

static void view_menu_fill(Gui *g, Menu *m)
{
    add_menu_item(g, m, "Zoom In", "Ctrl++", ACT_ZOOM_IN);
    add_menu_item(g, m, "Zoom Out", "Ctrl+-", ACT_ZOOM_OUT);
    add_menu_item(g, m, "100%", "Ctrl+0", ACT_ZOOM_100);
    add_menu_item(g, m, "Fit to Window", NULL, ACT_ZOOM_FIT);
    add_menu_item(g, m, "Gridlines", "Ctrl+G", ACT_GRIDLINES);
}

static void help_menu_fill(Gui *g, Menu *m)
{
    add_menu_item(g, m, "About sloPaint", NULL, ACT_ABOUT);
}

static void build_dialog_resize(PaintApp *a)
{
    Gui *g = a->gui;
    Dialog *d = dialog_create(g, "Resize and Skew", 380, 400);
    a->dlg_resize = d;
    Box *c = dialog_content(d);

    a->rs_target = label_create(g, "Target: whole canvas");
    a->rs_target->has_color = true;
    a->rs_target->color = g->theme.text_muted;
    widget_add((Widget *)c, (Widget *)a->rs_target);

    Box *r0 = box_create(g, "rr0", GUI_ROW);
    r0->cross = GUI_ALIGN_CENTER;
    r0->gap = 20;
    a->rs_percent = checkbox_create(g, "Percentage (%)", false, on_rs_check, NULL);
    widget_add((Widget *)r0, (Widget *)a->rs_percent);
    a->rs_aspect = checkbox_create(g, "Maintain aspect ratio", true, NULL, NULL);
    widget_add((Widget *)r0, (Widget *)a->rs_aspect);
    widget_add((Widget *)c, (Widget *)r0);

    Box *r1 = box_create(g, "rr1", GUI_ROW);
    r1->cross = GUI_ALIGN_CENTER;
    r1->gap = 8;
    Label *lw = label_create(g, "Horizontal:");
    widget_add((Widget *)r1, (Widget *)lw);
    a->rs_w = text_input_create(g, "rw", 32, on_rs_dim, NULL);
    a->rs_w->base.size_hint = 90;
    widget_add((Widget *)r1, (Widget *)a->rs_w);
    Label *lh = label_create(g, "Vertical:");
    widget_add((Widget *)r1, (Widget *)lh);
    a->rs_h = text_input_create(g, "rh", 32, on_rs_dim, NULL);
    a->rs_h->base.size_hint = 90;
    widget_add((Widget *)r1, (Widget *)a->rs_h);
    widget_add((Widget *)c, (Widget *)r1);

    Box *sep = box_create(g, "rsep", GUI_COLUMN);
    sep->base.draw_bg = true;
    sep->base.bg = g->theme.border;
    sep->base.size_hint = 1;
    widget_add((Widget *)c, (Widget *)sep);

    Label *ls = label_create(g, "Skew (degrees)");
    ls->has_color = true;
    widget_add((Widget *)c, (Widget *)ls);

    Box *r2 = box_create(g, "rr2", GUI_ROW);
    r2->cross = GUI_ALIGN_CENTER;
    r2->gap = 8;
    Label *lsx = label_create(g, "Horizontal:");
    widget_add((Widget *)r2, (Widget *)lsx);
    a->rs_skewx = text_input_create(g, "rsx", 32, NULL, NULL);
    a->rs_skewx->base.size_hint = 90;
    widget_add((Widget *)r2, (Widget *)a->rs_skewx);
    Label *lsy = label_create(g, "Vertical:");
    widget_add((Widget *)r2, (Widget *)lsy);
    a->rs_skewy = text_input_create(g, "rsy", 32, NULL, NULL);
    a->rs_skewy->base.size_hint = 90;
    widget_add((Widget *)r2, (Widget *)a->rs_skewy);
    widget_add((Widget *)c, (Widget *)r2);

    Button *cancel = dialog_add_button(d, "Cancel", dlg_close_cb, NULL);
    (void)cancel;
    Button *ok = dialog_add_button(d, "OK", resize_ok, NULL);
    dialog_set_default(d, ok);
}

static void build_dialog_rotate(PaintApp *a)
{
    Gui *g = a->gui;
    Dialog *d = dialog_create(g, "Rotate", 400, 230);
    a->dlg_rotate = d;
    Box *c = dialog_content(d);

    a->rot_target = label_create(g, "Target: whole canvas");
    a->rot_target->has_color = true;
    a->rot_target->color = g->theme.text_muted;
    widget_add((Widget *)c, (Widget *)a->rot_target);

    Box *r = box_create(g, "rr", GUI_ROW);
    r->cross = GUI_ALIGN_CENTER;
    r->gap = 8;
    Label *la = label_create(g, "Angle (degrees, + = clockwise):");
    widget_add((Widget *)r, (Widget *)la);
    a->rot_angle = text_input_create(g, "rotang", 32, NULL, NULL);
    a->rot_angle->base.size_hint = 90;
    widget_add((Widget *)r, (Widget *)a->rot_angle);
    widget_add((Widget *)c, (Widget *)r);

    Label *hint = label_create(g, "Tip: use 90 / 180 / 270 for exact quarter turns.");
    hint->has_color = true;
    hint->font = g->font_small;
    hint->color = g->theme.text_muted;
    widget_add((Widget *)c, (Widget *)hint);

    Button *cancel = dialog_add_button(d, "Cancel", dlg_close_cb, NULL);
    (void)cancel;
    Button *ok = dialog_add_button(d, "Rotate", rotate_ok, NULL);
    dialog_set_default(d, ok);
}

static void build_dialog_colors(PaintApp *a)
{
    Gui *g = a->gui;
    Dialog *d = dialog_create(g, "Edit Colors", 340, 400);
    a->dlg_colors = d;
    Box *c = dialog_content(d);

    a->cl_target = label_create(g, "Editing Color 1 (foreground)");
    a->cl_target->has_color = true;
    a->cl_target->color = g->theme.text_muted;
    widget_add((Widget *)c, (Widget *)a->cl_target);

    Custom *prev = custom_create(g, "cpv", NULL, NULL, colors_preview_render, NULL, NULL);
    prev->base.size_hint = 54;
    widget_add((Widget *)c, (Widget *)prev);

    Box *rm = box_create(g, "crm", GUI_ROW);
    rm->cross = GUI_ALIGN_CENTER;
    rm->gap = 8;
    Label *lm = label_create(g, "Model:");
    widget_add((Widget *)rm, (Widget *)lm);
    a->cl_space_btn = button_create(g, "RGB", colors_space_btn_cb, NULL);
    a->cl_space_btn->base.draw_bg = true;
    a->cl_space_btn->base.bg = g->theme.panel_alt;
    a->cl_space_btn->base.border = true;
    a->cl_space_btn->base.size_hint = 140;
    a->cl_space_btn->show_arrow = true;
    a->cl_space_btn->open_on_press = true;
    widget_add((Widget *)rm, (Widget *)a->cl_space_btn);
    Menu *sm = menu_create(g, "colorspacemenu");
    static const char *spnames[SPACE_COUNT] = { "RGB", "HSV", "HSL", "CMYK" };
    for (int i = 0; i < SPACE_COUNT; i++) {
        Button *mi = menu_item_create(g, spnames[i], NULL, colors_space_item_cb, NULL);
        mi->icon_user = (void *)(intptr_t)i;
        widget_add((Widget *)sm, (Widget *)mi);
    }
    a->cl_space_menu = sm;
    widget_add((Widget *)a->cl_space_btn, (Widget *)sm);
    widget_add((Widget *)c, (Widget *)rm);

    a->cl_v1 = slider_create(g, "Red", 0, 255, a->fg.r, colors_slider_cb, NULL);
    a->cl_v2 = slider_create(g, "Green", 0, 255, a->fg.g, colors_slider_cb, NULL);
    a->cl_v3 = slider_create(g, "Blue", 0, 255, a->fg.b, colors_slider_cb, NULL);
    a->cl_v4 = slider_create(g, "Black", 0, 100, 0, colors_slider_cb, NULL);
    a->cl_v1->base.size_hint = 30;
    a->cl_v2->base.size_hint = 30;
    a->cl_v3->base.size_hint = 30;
    a->cl_v4->base.size_hint = 30;
    a->cl_v1->label_w = a->cl_v2->label_w = a->cl_v3->label_w = a->cl_v4->label_w = 64;
    widget_add((Widget *)c, (Widget *)a->cl_v1);
    widget_add((Widget *)c, (Widget *)a->cl_v2);
    widget_add((Widget *)c, (Widget *)a->cl_v3);
    widget_add((Widget *)c, (Widget *)a->cl_v4);
    a->cl_a = slider_create(g, "Alpha", 0, 255, a->fg.a, colors_slider_cb, NULL);
    a->cl_a->base.size_hint = 30;
    a->cl_a->label_w = 64;
    widget_add((Widget *)c, (Widget *)a->cl_a);

    Box *rh = box_create(g, "crh", GUI_ROW);
    rh->cross = GUI_ALIGN_CENTER;
    rh->gap = 8;
    Label *lh = label_create(g, "Hex:");
    widget_add((Widget *)rh, (Widget *)lh);
    a->cl_hex = text_input_create(g, "chex", 16, colors_hex_cb, NULL);
    a->cl_hex->base.size_hint = 120;
    widget_add((Widget *)rh, (Widget *)a->cl_hex);
    widget_add((Widget *)c, (Widget *)rh);

    colors_apply_space(a);

    Button *cancel = dialog_add_button(d, "Cancel", dlg_close_cb, NULL);
    (void)cancel;
    Button *ok = dialog_add_button(d, "OK", colors_ok, NULL);
    dialog_set_default(d, ok);
}

static void build_dialog_about(PaintApp *a)
{
    Gui *g = a->gui;
    Dialog *d = dialog_create(g, "About sloPaint", 680, 340);
    a->dlg_about = d;
    Box *c = dialog_content(d);
    Label *l1 = label_create(g, "sloPaint");
    l1->font = g->font_bold;
    l1->has_color = true;
    widget_add((Widget *)c, (Widget *)l1);
    Label *l2 = label_create(g, "A raster paint program built on a retained, responsive GUI");
    l2->has_color = true;
    l2->color = g->theme.text_muted;
    widget_add((Widget *)c, (Widget *)l2);
    Label *l2b = label_create(g, "toolkit written in C with SDL3.");
    l2b->has_color = true;
    l2b->color = g->theme.text_muted;
    widget_add((Widget *)c, (Widget *)l2b);
    const char *feat[3] = {
        "Tools: pencil, brush, eraser, fill, eyedropper, airbrush, text, magnifier.",
        "Shapes: line, curve, rect, rounded rect, ellipse, triangle, diamond,",
        "pentagon, hexagon, arrow, star. Selection, undo/redo, clipboard."
    };
    for (int i = 0; i < 3; i++) {
        Label *lf = label_create(g, feat[i]);
        lf->has_color = true;
        lf->font = g->font_small;
        widget_add((Widget *)c, (Widget *)lf);
    }
    const char *vd = SDL_GetCurrentVideoDriver();
    const char *rd = SDL_GetRendererName(g->renderer);
    char drv[192];
    SDL_snprintf(drv, sizeof drv, "Video driver: %s    Render driver: %s",
                 vd ? vd : "unknown", rd ? rd : "unknown");
    Label *ldrv = label_create(g, drv);
    ldrv->has_color = true;
    ldrv->color = g->theme.text_muted;
    ldrv->font = g->font_small;
    widget_add((Widget *)c, (Widget *)ldrv);

    int maxw = 0, tw = 0;
    gui_get_text_size(g, g->font_bold, "sloPaint", &tw, NULL); if (tw > maxw) maxw = tw;
    gui_get_text_size(g, g->font, "A raster paint program built on a retained, responsive GUI", &tw, NULL); if (tw > maxw) maxw = tw;
    gui_get_text_size(g, g->font, "toolkit written in C with SDL3.", &tw, NULL); if (tw > maxw) maxw = tw;
    for (int i = 0; i < 3; i++) { gui_get_text_size(g, g->font_small, feat[i], &tw, NULL); if (tw > maxw) maxw = tw; }
    gui_get_text_size(g, g->font_small, drv, &tw, NULL); if (tw > maxw) maxw = tw;
    gui_get_text_size(g, g->font_bold, "About sloPaint", &tw, NULL); if (tw > maxw) maxw = tw;
    a->about_w = maxw + 24 + 8;
    if (a->about_w < 360) a->about_w = 360;

    Button *close = dialog_add_button(d, "Close", dlg_close_cb, NULL);
    dialog_set_default(d, close);
}

static void build_dialog_confirm(PaintApp *a)
{
    Gui *g = a->gui;
    Dialog *d = dialog_create(g, "Unsaved Changes", 480, 210);
    a->dlg_confirm = d;
    Box *c = dialog_content(d);
    a->confirm_msg = label_create(g, "Save changes before continuing?");
    a->confirm_msg->has_color = true;
    widget_add((Widget *)c, (Widget *)a->confirm_msg);
    Button *cancel = dialog_add_button(d, "Cancel", confirm_cancel_cb, NULL);
    (void)cancel;
    Button *discard = dialog_add_button(d, "Don't Save", confirm_discard_cb, NULL);
    (void)discard;
    Button *save = dialog_add_button(d, "Save", confirm_save_cb, NULL);
    dialog_set_default(d, save);
}

static void build_ui(PaintApp *a)
{
    Gui *g = a->gui;

    Box *root = box_create(g, "root", GUI_COLUMN);
    root->base.draw_bg = true;
    root->base.bg = g->theme.window_bg;
    root->cross = GUI_ALIGN_STRETCH;
    root->gap = 0;

    MenuBar *bar = menu_bar_create(g, "menubar");
    bar->base.base.size_hint = 28;
    menu_build(g, "m_file", "File", bar, file_menu_fill);
    menu_build(g, "m_edit", "Edit", bar, edit_menu_fill);
    menu_build(g, "m_image", "Image", bar, image_menu_fill);
    menu_build(g, "m_colors", "Colors", bar, colors_menu_fill);
    menu_build(g, "m_view", "View", bar, view_menu_fill);
    menu_build(g, "m_help", "Help", bar, help_menu_fill);
    widget_add((Widget *)root, (Widget *)bar);

    Box *body = box_create(g, "body", GUI_ROW);
    body->base.flex = 1;
    body->cross = GUI_ALIGN_STRETCH;
    body->gap = 0;
    widget_add((Widget *)root, (Widget *)body);

    /* tool panel */
    Box *tools = box_create(g, "toolpanel", GUI_COLUMN);
    tools->base.size_hint = 96;
    tools->base.draw_bg = true;
    tools->base.bg = g->theme.panel_alt;
    tools->base.border = true;
    tools->cross = GUI_ALIGN_CENTER;
    tools->gap = 4;
    tools->pad_t = 6; tools->pad_b = 6; tools->pad_l = 6; tools->pad_r = 6;
    widget_add((Widget *)body, (Widget *)tools);

    Box *row = NULL;
    for (int t = 0; t < TOOL_COUNT; t++) {
        if (t % TOOLS_PER_ROW == 0) {
            row = box_create(g, "trow", GUI_ROW);
            row->cross = GUI_ALIGN_CENTER;
            row->gap = 4;
            widget_add((Widget *)tools, (Widget *)row);
        }
        Button *b = icon_button_create(g, "tool", draw_icon, (void *)(intptr_t)t, 22,
                                       tool_cb, NULL);
        b->base.size_hint = 38;
        b->base.cross_hint = 38;
        b->base.draw_bg = true;
        b->base.bg = g->theme.panel;
        b->base.border = true;
        b->modal_link = NULL;
        widget_add((Widget *)row, (Widget *)b);
        a->tool_btns[t] = b;
    }

    /* center column */
    Box *center = box_create(g, "center", GUI_COLUMN);
    center->base.flex = 1;
    center->cross = GUI_ALIGN_STRETCH;
    center->gap = 0;
    widget_add((Widget *)body, (Widget *)center);

    Box *opts = box_create(g, "options", GUI_ROW);
    opts->base.size_hint = 46;
    opts->base.draw_bg = true;
    opts->base.bg = g->theme.panel;
    opts->base.border = true;
    opts->cross = GUI_ALIGN_CENTER;
    opts->gap = 6;
    opts->pad_t = 4; opts->pad_b = 4; opts->pad_l = 8; opts->pad_r = 8;
    widget_add((Widget *)center, (Widget *)opts);

    Label *lf = label_create(g, "Fill:");
    lf->has_color = true;
    widget_add((Widget *)opts, (Widget *)lf);
    a->opts_fill_label = (Widget *)lf;
    const char *fill_names[3] = { "Outline", "Fill", "Both" };
    for (int i = 0; i < 3; i++) {
        Button *b = button_create(g, fill_names[i], fill_cb, (void *)(intptr_t)i);
        b->base.draw_bg = true;
        b->base.bg = g->theme.panel_alt;
        b->base.border = true;
        b->icon_user = (void *)(intptr_t)i;
        b->base.size_hint = 58;
        widget_add((Widget *)opts, (Widget *)b);
        a->fill_btns[i] = b;
    }

    Box *vsep = box_create(g, "vsep", GUI_COLUMN);
    vsep->base.draw_bg = true;
    vsep->base.bg = g->theme.border;
    vsep->base.size_hint = 1;
    vsep->base.cross_hint = 26;
    widget_add((Widget *)opts, (Widget *)vsep);
    a->opts_fill_sep = (Widget *)vsep;

    a->size_slider = slider_create(g, "Size", 1, 64, a->brush_size, NULL, NULL);
    a->size_slider->base.size_hint = 120;
    widget_add((Widget *)opts, (Widget *)a->size_slider);

    Box *text_opts = box_create(g, "textopts", GUI_ROW);
    text_opts->cross = GUI_ALIGN_CENTER;
    text_opts->gap = 8;
    {
        Box *sep = box_create(g, "tsep", GUI_COLUMN);
        sep->base.draw_bg = true; sep->base.bg = g->theme.border;
        sep->base.size_hint = 1; sep->base.cross_hint = 26;
        widget_add((Widget *)text_opts, (Widget *)sep);
        Label *lt = label_create(g, "Text");
        lt->has_color = true;
        widget_add((Widget *)text_opts, (Widget *)lt);
        a->textsize_slider = slider_create(g, NULL, 8, 144, a->text_size, NULL, NULL);
        a->textsize_slider->base.size_hint = 120;
        widget_add((Widget *)text_opts, (Widget *)a->textsize_slider);

        Label *lf = label_create(g, "Font");
        lf->has_color = true;
        widget_add((Widget *)text_opts, (Widget *)lf);
        a->font_btn = button_create(g, "Font", font_btn_cb, NULL);
        a->font_btn->base.draw_bg = true;
        a->font_btn->base.bg = g->theme.panel_alt;
        a->font_btn->base.border = true;
        a->font_btn->base.size_hint = 170;
        a->font_btn->show_arrow = true;
        a->font_btn->open_on_press = true;
        if (a->text_font_idx >= 0 && a->text_font_idx < g_font_count) {
            SDL_free(a->font_btn->text);
            a->font_btn->text = SDL_strdup(g_fonts[a->text_font_idx].name);
        } else if (a->text_font_path[0]) {
            const char *base = strrchr(a->text_font_path, '/');
            base = base ? base + 1 : a->text_font_path;
            char nm[128];
            SDL_strlcpy(nm, base, sizeof nm);
            char *dot = strrchr(nm, '.');
            if (dot) *dot = '\0';
            const char *family = a->text_font ? TTF_GetFontFamilyName(a->text_font) : NULL;
            SDL_free(a->font_btn->text);
            a->font_btn->text = SDL_strdup((family && family[0]) ? family : nm);
        }
        widget_add((Widget *)text_opts, (Widget *)a->font_btn);
        if (g_font_count > 0) {
            Menu *fm = menu_create(g, "fontmenu");
            for (int i = 0; i < g_font_count; i++) {
                Button *mi = menu_item_create(g, g_font_names[i], NULL, font_item_cb, NULL);
                mi->icon_user = (void *)(intptr_t)i;
                widget_add((Widget *)fm, (Widget *)mi);
            }
            a->font_menu = fm;
            widget_add((Widget *)a->font_btn, (Widget *)fm);
        }
#ifdef __EMSCRIPTEN__
        Button *import_btn = button_create(g, "Import TTF...", font_import_cb, NULL);
        import_btn->base.draw_bg = true;
        import_btn->base.bg = g->theme.panel_alt;
        import_btn->base.border = true;
        import_btn->base.size_hint = 120;
        widget_add((Widget *)text_opts, (Widget *)import_btn);
#endif
    }
    text_opts->base.visible = false;
    a->text_opts = text_opts;
    widget_add((Widget *)opts, (Widget *)text_opts);

    Box *arrow_opts = box_create(g, "arrowopts", GUI_ROW);
    arrow_opts->cross = GUI_ALIGN_CENTER;
    arrow_opts->gap = 4;
    {
        Box *sep = box_create(g, "asep", GUI_COLUMN);
        sep->base.draw_bg = true; sep->base.bg = g->theme.border;
        sep->base.size_hint = 1; sep->base.cross_hint = 26;
        widget_add((Widget *)arrow_opts, (Widget *)sep);
        Label *la = label_create(g, "Orient");
        la->has_color = true;
        widget_add((Widget *)arrow_opts, (Widget *)la);
        for (int d = 0; d < 4; d++) {
            Button *b = icon_button_create(g, "ad", draw_dir_icon, (void *)(intptr_t)d, 16,
                                           arrow_dir_cb, NULL);
            b->base.size_hint = 28;
            b->base.cross_hint = 28;
            b->base.draw_bg = true;
            b->base.bg = g->theme.panel_alt;
            b->base.border = true;
            widget_add((Widget *)arrow_opts, (Widget *)b);
            a->arrow_btns[d] = b;
        }
        a->arrow_double_btn = button_create(g, "Dbl", arrow_double_cb, NULL);
        a->arrow_double_btn->base.draw_bg = true;
        a->arrow_double_btn->base.bg = g->theme.panel_alt;
        a->arrow_double_btn->base.border = true;
        widget_add((Widget *)arrow_opts, (Widget *)a->arrow_double_btn);
    }
    arrow_opts->base.visible = false;
    a->arrow_opts = arrow_opts;
    widget_add((Widget *)opts, (Widget *)arrow_opts);

    Box *spacer = box_create(g, "spacer", GUI_ROW);
    spacer->base.flex = 1;
    widget_add((Widget *)opts, (Widget *)spacer);

    Button *zo = button_create(g, "-", dlg_action_cb, (void *)(intptr_t)ACT_ZOOM_OUT);
    zo->base.draw_bg = true; zo->base.bg = g->theme.panel_alt; zo->base.border = true;
    zo->base.size_hint = 30;
    widget_add((Widget *)opts, (Widget *)zo);
    Button *zi = button_create(g, "+", dlg_action_cb, (void *)(intptr_t)ACT_ZOOM_IN);
    zi->base.draw_bg = true; zi->base.bg = g->theme.panel_alt; zi->base.border = true;
    zi->base.size_hint = 30;
    widget_add((Widget *)opts, (Widget *)zi);
    Button *zfit = button_create(g, "Fit", dlg_action_cb, (void *)(intptr_t)ACT_ZOOM_FIT);
    zfit->base.draw_bg = true; zfit->base.bg = g->theme.panel_alt; zfit->base.border = true;
    widget_add((Widget *)opts, (Widget *)zfit);
    a->canvas_widget->base.rect = (SDL_Rect){0,0,0,0};
    a->canvas_widget->base.accept_mouse = true;

    Custom *cv = a->canvas_widget;
    cv->base.flex = 1;
    widget_add((Widget *)center, (Widget *)cv);

    /* color panel */
    Box *cpanel = box_create(g, "colorpanel", GUI_COLUMN);
    cpanel->base.size_hint = 190;
    cpanel->base.draw_bg = true;
    cpanel->base.bg = g->theme.panel;
    cpanel->base.border = true;
    cpanel->cross = GUI_ALIGN_STRETCH;
    cpanel->gap = 8;
    cpanel->pad_t = 8; cpanel->pad_b = 8; cpanel->pad_l = 8; cpanel->pad_r = 8;
    widget_add((Widget *)body, (Widget *)cpanel);

    Label *lcol = label_create(g, "Colors 1 / 2");
    lcol->font = g->font_bold;
    widget_add((Widget *)cpanel, (Widget *)lcol);

    Custom *prev = custom_create(g, "preview", NULL, NULL, color_preview_render, color_preview_event, NULL);
    prev->base.size_hint = 54;
    widget_add((Widget *)cpanel, (Widget *)prev);

    Box *cbtnrow = box_create(g, "cbtnrow", GUI_ROW);
    cbtnrow->cross = GUI_ALIGN_CENTER;
    cbtnrow->gap = 6;
    Button *swap = button_create(g, "Swap", swap_cb, NULL);
    swap->base.draw_bg = true; swap->base.bg = g->theme.panel_alt; swap->base.border = true;
    widget_add((Widget *)cbtnrow, (Widget *)swap);
    widget_add((Widget *)cpanel, (Widget *)cbtnrow);

    Label *lpal = label_create(g, "Palette");
    lpal->has_color = true;
    lpal->color = g->theme.text_muted;
    widget_add((Widget *)cpanel, (Widget *)lpal);

    a->palette = color_grid_create(g, "palette", palette_colors, 28, 7, palette_cb, NULL);
    widget_add((Widget *)cpanel, (Widget *)a->palette);

    Box *sp = box_create(g, "cspacer", GUI_COLUMN);
    sp->base.flex = 1;
    widget_add((Widget *)cpanel, (Widget *)sp);

    /* status bar */
    Box *status = box_create(g, "status", GUI_ROW);
    status->base.size_hint = 24;
    status->base.draw_bg = true;
    status->base.bg = g->theme.panel_alt;
    status->base.border = true;
    status->cross = GUI_ALIGN_CENTER;
    status->gap = 16;
    status->pad_l = 8; status->pad_r = 8;
    status->base.above_overlay = true;
    widget_add((Widget *)root, (Widget *)status);
    a->status_bar = (Widget *)status;

    a->st_tool = label_create(g, "Pencil");
    a->st_tool->base.size_hint = 160;
    widget_add((Widget *)status, (Widget *)a->st_tool);
    a->st_pos = label_create(g, "--");
    a->st_pos->base.size_hint = 110;
    widget_add((Widget *)status, (Widget *)a->st_pos);
    a->st_size = label_create(g, "1000 x 700");
    a->st_size->base.size_hint = 120;
    widget_add((Widget *)status, (Widget *)a->st_size);
    a->st_zoom = label_create(g, "100%");
    a->st_zoom->base.size_hint = 70;
    widget_add((Widget *)status, (Widget *)a->st_zoom);
    a->st_sel = label_create(g, "");
    a->st_sel->base.size_hint = 220;
    widget_add((Widget *)status, (Widget *)a->st_sel);
    a->st_msg = label_create(g, "");
    a->st_msg->base.flex = 1;
    widget_add((Widget *)status, (Widget *)a->st_msg);
    a->st_sel->base.no_clip = false;
    a->st_msg->base.no_clip = false;

    gui_set_root(g, (Widget *)root);
}

/* ---------------- create / destroy ---------------- */

static const char *tool_names[TOOL_COUNT] = {
    "Pencil", "Brush", "Eraser", "Fill", "Color Picker", "Airbrush",
    "Text", "Magnifier",
    "Line", "Curve", "Rectangle", "Rounded Rectangle", "Ellipse",
    "Triangle", "Right Triangle", "Diamond", "Pentagon", "Hexagon",
    "Arrow", "Star",
    "Select", "Free-form Select"
};

PaintApp *paint_create(SDL_Window *window, SDL_Renderer *renderer, Gui *gui, const char *font_path)
{
    PaintApp *a = SDL_calloc(1, sizeof(PaintApp));
    a->gui = gui;
    a->window = window;
    a->ren = renderer;
    a->tool = TOOL_PENCIL;
    a->fill_mode = FILL_OUTLINE;
    a->brush_size = 4;
    a->fg = (SDL_Color){0,0,0,255};
    a->bg = (SDL_Color){255,255,255,255};
    a->smooth_scale = true;
    a->text_size = 24;
    a->scale = 1.0f;
    a->gridlines = false;
    a->canvas = make_canvas(DEFAULT_W, DEFAULT_H, (SDL_Color){255,255,255,255});
    a->cw = DEFAULT_W;
    a->ch = DEFAULT_H;
    a->tex_dirty = true;
    a->text_font = font_path ? TTF_OpenFont(font_path, (float)a->text_size) : NULL;
    a->text_font_size = a->text_size;
    scan_fonts();
    a->text_font_idx = -1;
    if (font_path) {
        SDL_strlcpy(a->text_font_path, font_path, sizeof a->text_font_path);
        for (int i = 0; i < g_font_count; i++)
            if (SDL_strcmp(g_fonts[i].path, font_path) == 0) { a->text_font_idx = i; break; }
    }
    g_pending.m = SDL_CreateMutex();

    gui->user = a;
#ifdef __EMSCRIPTEN__
    g_web_app = a;
#endif

    a->canvas_widget = custom_create(gui, "canvas", canvas_measure, canvas_layout, canvas_render, canvas_event, a);

    build_dialog_resize(a);
    build_dialog_colors(a);
    build_dialog_about(a);
    build_dialog_confirm(a);
    build_dialog_rotate(a);

    a->cur_default = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    a->cur_ew = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_EW_RESIZE);
    a->cur_ns = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NS_RESIZE);
    a->cur_nwse = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NWSE_RESIZE);
    a->cur_nesw = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_NESW_RESIZE);
    a->cur_move = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_MOVE);
    a->cur_text = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
    a->cur_applied = -1;

    build_ui(a);

#ifdef __EMSCRIPTEN__
    slopaint_web_bind_zoom_keys();
    slopaint_web_load_fonts();
#endif

    srand((unsigned)time(NULL));
    view_fit(a);
    return a;
}

void paint_destroy(PaintApp *a)
{
    if (!a) return;
    if (a->canvas) SDL_DestroySurface(a->canvas);
    if (a->tex) SDL_DestroyTexture(a->tex);
    if (a->stroke_base) SDL_DestroySurface(a->stroke_base);
    if (a->stroke_buf) SDL_DestroySurface(a->stroke_buf);
    if (a->float_surf) SDL_DestroySurface(a->float_surf);
    if (a->float_tex) SDL_DestroyTexture(a->float_tex);
    if (a->clipboard) SDL_DestroySurface(a->clipboard);
    if (a->cr_orig) SDL_DestroySurface(a->cr_orig);
    if (a->sr_color) SDL_DestroySurface(a->sr_color);
    if (a->sr_mask) SDL_DestroySurface(a->sr_mask);
    if (a->sel_mask) SDL_free(a->sel_mask);
    if (a->path_x) SDL_free(a->path_x);
    if (a->path_y) SDL_free(a->path_y);
    history_clear(a);
    SDL_free(a->undo);
    SDL_free(a->redo);
    if (a->text_font) TTF_CloseFont(a->text_font);
    text_history_reset(a);
    if (g_pending.m) { SDL_DestroyMutex(g_pending.m); g_pending.m = NULL; }
    if (a->dlg_resize) widget_destroy((Widget *)a->dlg_resize);
    if (a->dlg_colors) widget_destroy((Widget *)a->dlg_colors);
    if (a->dlg_about) widget_destroy((Widget *)a->dlg_about);
    if (a->dlg_confirm) widget_destroy((Widget *)a->dlg_confirm);
    if (a->dlg_rotate) widget_destroy((Widget *)a->dlg_rotate);
    if (a->cur_default) SDL_DestroyCursor(a->cur_default);
    if (a->cur_ew) SDL_DestroyCursor(a->cur_ew);
    if (a->cur_ns) SDL_DestroyCursor(a->cur_ns);
    if (a->cur_nwse) SDL_DestroyCursor(a->cur_nwse);
    if (a->cur_nesw) SDL_DestroyCursor(a->cur_nesw);
    if (a->cur_move) SDL_DestroyCursor(a->cur_move);
    if (a->cur_text) SDL_DestroyCursor(a->cur_text);
    SDL_free(a);
}

/* ---------------- event handling ---------------- */

static void handle_global_key(PaintApp *a, const SDL_Event *e)
{
    Gui *g = a->gui;
    if (gui_get_dialog(g) || gui_get_modal(g)) return;
    SDL_Keycode k = e->key.key;
    Uint16 mod = e->key.mod;

    if (a->text_active) {
        bool tctrl = (mod & SDL_KMOD_CTRL) != 0;
        bool tshift = (mod & SDL_KMOD_SHIFT) != 0;
        if (tctrl && (k == SDLK_Z || k == SDLK_Y)) {
            if (k == SDLK_Y || tshift) text_redo_step(a);
            else text_undo_step(a);
            return;
        }
        if (k == SDLK_BACKSPACE) { text_backspace(a); return; }
        if (k == SDLK_DELETE) { text_delete(a); return; }
        if (k == SDLK_LEFT) {
            if (a->text_cursor > 0) {
                int i = a->text_cursor - 1;
                while (i > 0 && ((unsigned char)a->text_buf[i] & 0xC0) == 0x80) i--;
                a->text_cursor = i;
                text_blink_reset(a);
            }
            return;
        }
        if (k == SDLK_RIGHT) {
            if (a->text_cursor < a->text_len) {
                int j = a->text_cursor + 1;
                while (j < a->text_len && ((unsigned char)a->text_buf[j] & 0xC0) == 0x80) j++;
                a->text_cursor = j;
                text_blink_reset(a);
            }
            return;
        }
        if (k == SDLK_HOME) {
            int line = 0, ls = 0;
            text_caret_line_col(a, &line, &ls);
            a->text_cursor = ls;
            text_blink_reset(a);
            return;
        }
        if (k == SDLK_END) {
            int line = 0, ls = 0;
            text_caret_line_col(a, &line, &ls);
            int e = ls;
            while (e < a->text_len && a->text_buf[e] != '\n') e++;
            a->text_cursor = e;
            text_blink_reset(a);
            return;
        }
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER) { text_insert(a, "\n"); return; }
        if (k == SDLK_ESCAPE) { text_commit(a); return; }
        return;
    }

    bool ctrl = (mod & SDL_KMOD_CTRL) != 0;
    bool shift = (mod & SDL_KMOD_SHIFT) != 0;
    if (ctrl) {
        switch (k) {
#ifndef __EMSCRIPTEN__
            case SDLK_N: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_NEW); return;
#endif
            case SDLK_O: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_OPEN); return;
            case SDLK_S:
#ifdef __EMSCRIPTEN__
                if (!shift) action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_SAVE);
#else
                action_cb((Widget *)a->gui->root, (void *)(intptr_t)(shift ? ACT_SAVEAS : ACT_SAVE));
#endif
                return;
            case SDLK_Z:
                action_cb((Widget *)a->gui->root, (void *)(intptr_t)(shift ? ACT_REDO : ACT_UNDO));
                return;
            case SDLK_Y: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_REDO); return;
            case SDLK_X:
                action_cb((Widget *)a->gui->root, (void *)(intptr_t)(shift ? ACT_CROP : ACT_CUT));
                return;
            case SDLK_C: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_COPY); return;
            case SDLK_V: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_PASTE); return;
            case SDLK_A: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_SELECT_ALL); return;
            case SDLK_I:
                action_cb((Widget *)a->gui->root, (void *)(intptr_t)(shift ? ACT_INVERT_COLORS : ACT_INVERT_SEL));
                return;
#ifndef __EMSCRIPTEN__
            case SDLK_W: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_RESIZE); return;
#endif
            case SDLK_R: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_ROTATE_CUSTOM); return;
            case SDLK_G: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_GRIDLINES); return;
#ifndef __EMSCRIPTEN__
            case SDLK_EQUALS: case SDLK_PLUS: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_ZOOM_IN); return;
            case SDLK_MINUS: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_ZOOM_OUT); return;
#endif
            case SDLK_0: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_ZOOM_100); return;
            case SDLK_DELETE:
                if (shift) action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_CLEAR);
                return;
            default: break;
        }
        return;
    }

    switch (k) {
        case SDLK_P: set_tool(a, TOOL_PENCIL); break;
        case SDLK_B: set_tool(a, TOOL_BRUSH); break;
        case SDLK_E: set_tool(a, TOOL_ERASER); break;
        case SDLK_F: set_tool(a, TOOL_FILL); break;
        case SDLK_I: set_tool(a, TOOL_PICKER); break;
        case SDLK_A: set_tool(a, TOOL_SPRAY); break;
        case SDLK_T: set_tool(a, TOOL_TEXT); break;
        case SDLK_L: set_tool(a, TOOL_LINE); break;
        case SDLK_R: set_tool(a, TOOL_RECT); break;
        case SDLK_O: set_tool(a, TOOL_ELLIPSE); break;
        case SDLK_S: set_tool(a, TOOL_SELECT); break;
        case SDLK_M: set_tool(a, TOOL_MAGNIFIER); break;
        case SDLK_DELETE: action_cb((Widget *)a->gui->root, (void *)(intptr_t)ACT_DELETE); break;
        case SDLK_LEFT: case SDLK_RIGHT: case SDLK_UP: case SDLK_DOWN: {
            if (!a->sel_active) break;
            int dx = (k == SDLK_LEFT) ? -1 : (k == SDLK_RIGHT) ? 1 : 0;
            int dy = (k == SDLK_UP) ? -1 : (k == SDLK_DOWN) ? 1 : 0;
            if (!e->key.repeat) history_push(a);
            selection_nudge(a, dx, dy);
            break;
        }
        case SDLK_ESCAPE:
            if (a->canvas_resizing) { canvas_resize_cancel(a); }
            else if (a->sel_resizing) { sel_resize_cancel(a); }
            else if (a->drawing) { stroke_restore(a); a->drawing = false; a->curve_phase = false; mark_dirty(a); }
            else if (a->sel_active) { history_push(a); selection_clear(a); }
            break;
        case SDLK_LEFTBRACKET:
            if (a->brush_size > 1) a->brush_size--;
            if (a->size_slider) slider_set_value(a->size_slider, a->brush_size);
            break;
        case SDLK_RIGHTBRACKET:
            if (a->brush_size < 64) a->brush_size++;
            if (a->size_slider) slider_set_value(a->size_slider, a->brush_size);
            break;
        default: break;
    }
}

void paint_on_event(PaintApp *a, const SDL_Event *e)
{
    if (!a) return;
    Gui *g = a->gui;
    if (e->type == SDL_EVENT_KEY_DOWN) {
        handle_global_key(a, e);
        return;
    }
    /* Wheel over the closed font dropdown cycles through the available fonts. */
    if (e->type == SDL_EVENT_MOUSE_WHEEL && e->wheel.y != 0.0f &&
        a->font_btn && a->font_btn->base.visible && g_font_count > 0 &&
        !gui_get_dialog(g) && !gui_get_modal(g)) {
        SDL_Rect br = a->font_btn->base.rect;
        float mx = g->mouse_x, my = g->mouse_y;
        if (mx >= br.x && mx < br.x + br.w && my >= br.y && my < br.y + br.h) {
            int dir = e->wheel.y > 0.0f ? -1 : 1;
            int idx = a->text_font_idx;
            if (idx < 0 || idx >= g_font_count) idx = dir > 0 ? 0 : g_font_count - 1;
            else idx = (idx + dir + g_font_count) % g_font_count;
            set_text_font(a, idx);
            return;
        }
    }
    if (e->type == SDL_EVENT_TEXT_INPUT && a->text_active && !gui_get_dialog(g) &&
        !gui_get_modal(g) && !gui_get_focus(g)) {
        if (e->text.text) text_insert(a, e->text.text);
    }
}

static int sel_handle_cursor(int i)
{
    static const int m[8] = { 3, 2, 4, 1, 3, 2, 4, 1 };
    return m[i];
}

static void update_cursor(PaintApp *a)
{
    Gui *g = a->gui;
    int want = 0;
    if (a->canvas_resizing) {
        int id = a->canvas_handle;
        want = (id == 3) ? 1 : (id == 5) ? 2 : 3;
    } else if (a->sel_resizing) {
        want = sel_handle_cursor(a->sel_handle);
    } else if (a->sel_moving) {
        want = 5;
    } else if (g->hovered && g->hovered->cursor_icon == 1) {
        want = 6;
    } else if (a->canvas_widget && !gui_get_dialog(g) && !gui_get_modal(g)) {
        SDL_Rect R = a->canvas_widget->base.rect;
        float mx = g->mouse_x, my = g->mouse_y;
        SDL_Rect vp;
        scroll_metrics(a, &vp, NULL, NULL);
        SDL_Rect cb = canvas_screen_rect(a, vp);
        /* Never change the cursor on the workspace covering the canvas. */
        bool on_canvas = mx >= (float)cb.x && mx < (float)(cb.x + cb.w) &&
                         my >= (float)cb.y && my < (float)(cb.y + cb.h);
        if (on_canvas && mx >= R.x && mx < R.x + R.w && my >= R.y && my < R.y + R.h) {
            SDL_FPoint h[8];
            if (a->sel_active) {
                get_handles(a, vp, a->sel, h);
                int hi = hit_handle(h, 8, mx, my);
                if (hi >= 0) want = sel_handle_cursor(hi);
            }
            if (want == 0) {
                int n = canvas_handles(a, vp, h);
                int hi = hit_handle(h, n, mx, my);
                if (hi >= 0) {
                    int id = canvas_handle_ids[hi];
                    want = (id == 3) ? 1 : (id == 5) ? 2 : 3;
                }
            }
            if (want == 0 && a->sel_active && !a->sel_dragging &&
                (a->tool == TOOL_SELECT || a->tool == TOOL_FREESELECT)) {
                int cx, cy;
                screen_to_canvas(a, vp, mx, my, &cx, &cy);
                if (selection_contains(a, cx, cy)) want = 5;
            }
        }
    }
    if (want != a->cur_applied) {
        SDL_Cursor *c = a->cur_default;
        if (want == 1) c = a->cur_ew;
        else if (want == 2) c = a->cur_ns;
        else if (want == 3) c = a->cur_nwse;
        else if (want == 4) c = a->cur_nesw;
        else if (want == 5) c = a->cur_move;
        else if (want == 6) c = a->cur_text;
        SDL_SetCursor(c);
        a->cur_applied = want;
    }
}

static void update_title(PaintApp *a)
{
    const char *p = a->path_set ? a->path : "Untitled";
    const char *base = strrchr(p, '/');
    base = base ? base + 1 : p;
    char t[1200];
    snprintf(t, sizeof t, "%s%s - sloPaint", a->dirty ? "* " : "", base);
    if (strcmp(t, a->title) != 0) {
        SDL_SetWindowTitle(a->window, t);
        SDL_strlcpy(a->title, t, sizeof a->title);
    }
}

void paint_update(PaintApp *a)
{
    if (!a) return;
    Gui *g = a->gui;

    Uint64 now = SDL_GetTicks();
    float dt = a->last_frame_ms ? (float)(now - a->last_frame_ms) * 0.001f : 0.0f;
    a->last_frame_ms = now;
    if (dt > 0.1f) dt = 0.1f;

#ifdef __EMSCRIPTEN__
    bool web_unsaved = a->dirty || (a->text_active && a->text_len > 0);
    if (web_unsaved != g_web_dirty) {
        g_web_dirty = web_unsaved;
        slopaint_web_set_dirty(g_web_dirty ? 1 : 0);
    }
#endif

    if (g_pending.m) {
        SDL_LockMutex(g_pending.m);
        bool ready = g_pending.ready;
        int kind = g_pending.kind;
        char path[1024];
        snprintf(path, sizeof path, "%s", g_pending.path);
        g_pending.ready = false;
        SDL_UnlockMutex(g_pending.m);
        if (ready) {
            if (path[0] == '\0') {
                if (kind == 2 && a->pending_after_save) {
                    a->pending_after_save = false;
                    a->pending_action = 0;
                }
            } else if (kind == 1) {
                do_open_path(a, path);
            } else if (do_save_path(a, path) && a->pending_after_save) {
                run_pending(a);
            }
        }
    }

#ifndef __EMSCRIPTEN__
    if (a->request_save_dialog) {
        a->request_save_dialog = false;
        show_save_dialog(a);
    } else if (a->request_open_dialog) {
        a->request_open_dialog = false;
        show_open_dialog(a);
    }
#endif

    if (a->size_slider) a->brush_size = a->size_slider->value;
    if (a->textsize_slider) a->text_size = a->textsize_slider->value;

    if (!a->did_fit && a->canvas_widget && a->canvas_widget->base.rect.w > 10) {
        view_fit(a);
        a->did_fit = true;
    }
    if (!gui_get_dialog(g) && !gui_get_modal(g))
        selection_autoscroll(a, dt);

    for (int t = 0; t < TOOL_COUNT; t++)
        if (a->tool_btns[t]) a->tool_btns[t]->selected = (a->tool == (Tool)t);
    for (int i = 0; i < 3; i++)
        if (a->fill_btns[i]) a->fill_btns[i]->selected = (a->fill_mode == (FillMode)i);
    if (a->undo_item) a->undo_item->base.enabled = (a->undo_n > 0);
    if (a->redo_item) a->redo_item->base.enabled = (a->redo_n > 0);
    if (a->delete_item) a->delete_item->base.enabled = a->sel_active;

    {
        bool is_shape = tool_is_shape(a->tool);
        bool closed = is_shape && a->tool != TOOL_LINE && a->tool != TOOL_CURVE;
        bool use_size = is_shape || a->tool == TOOL_BRUSH ||
                        a->tool == TOOL_ERASER || a->tool == TOOL_SPRAY;
        if (a->opts_fill_label && a->opts_fill_label->visible != closed)
            widget_set_visible(a->opts_fill_label, closed);
        if (a->opts_fill_sep && a->opts_fill_sep->visible != closed)
            widget_set_visible(a->opts_fill_sep, closed);
        for (int i = 0; i < 3; i++)
            if (a->fill_btns[i] && a->fill_btns[i]->base.visible != closed)
                widget_set_visible((Widget *)a->fill_btns[i], closed);
        if (a->size_slider && a->size_slider->base.visible != use_size)
            widget_set_visible((Widget *)a->size_slider, use_size);
    }
    if (a->text_opts) {
        bool on = (a->tool == TOOL_TEXT);
        if (a->text_opts->base.visible != on) widget_set_visible((Widget *)a->text_opts, on);
    }
    if (a->arrow_opts) {
        bool on = (a->tool == TOOL_ARROW || a->tool == TOOL_TRIANGLE ||
                   a->tool == TOOL_RTRIANGLE);
        if (a->arrow_opts->base.visible != on) widget_set_visible((Widget *)a->arrow_opts, on);
    }
    if (a->arrow_double_btn) {
        bool on = (a->tool == TOOL_ARROW);
        if (a->arrow_double_btn->base.visible != on)
            widget_set_visible((Widget *)a->arrow_double_btn, on);
    }
    for (int i = 0; i < 4; i++)
        if (a->arrow_btns[i]) a->arrow_btns[i]->selected = (a->arrow_dir == i);
    if (a->arrow_double_btn) a->arrow_double_btn->selected = a->arrow_double;

    a->hover = false;
    if (a->canvas_widget && !gui_get_dialog(g) && !gui_get_modal(g)) {
        SDL_Rect vp;
        scroll_metrics(a, &vp, NULL, NULL);
        if (g->mouse_x >= vp.x && g->mouse_y >= vp.y &&
            g->mouse_x < vp.x + vp.w && g->mouse_y < vp.y + vp.h) {
            a->hover = true;
            screen_to_canvas(a, vp, g->mouse_x, g->mouse_y, &a->hover_x, &a->hover_y);
        }
    }

    char buf[64];
    if (a->st_tool) label_set_text(a->st_tool, tool_names[a->tool]);
    if (a->st_pos) {
        if (a->hover) snprintf(buf, sizeof buf, "%d, %d", a->hover_x, a->hover_y);
        else snprintf(buf, sizeof buf, "--");
        label_set_text(a->st_pos, buf);
    }
    if (a->st_size) {
        snprintf(buf, sizeof buf, "%d x %d", a->cw, a->ch);
        label_set_text(a->st_size, buf);
    }
    if (a->st_zoom) {
        snprintf(buf, sizeof buf, "%d%%", (int)lroundf(a->scale * 100.0f));
        label_set_text(a->st_zoom, buf);
    }
    if (a->st_sel) {
        if (a->sel_active)
            snprintf(buf, sizeof buf, "Sel %d,%d %dx%d%s", a->sel.x, a->sel.y, a->sel.w, a->sel.h,
                     a->sel_floating ? " (floating)" : "");
        else snprintf(buf, sizeof buf, "No selection");
        label_set_text(a->st_sel, buf);
    }
    if (a->st_msg) label_set_text(a->st_msg, a->status);

    update_cursor(a);
    update_title(a);
}
