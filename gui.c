#include "gui.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

static SDL_Rect rect_intersect(SDL_Rect a, SDL_Rect b)
{
    SDL_Rect r;
    int x1 = a.x > b.x ? a.x : b.x;
    int y1 = a.y > b.y ? a.y : b.y;
    int x2 = (a.x + a.w) < (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int y2 = (a.y + a.h) < (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    r.x = x1;
    r.y = y1;
    r.w = x2 - x1;
    r.h = y2 - y1;
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

static bool rect_has_point(SDL_Rect r, float x, float y)
{
    return x >= (float)r.x && x < (float)(r.x + r.w) &&
           y >= (float)r.y && y < (float)(r.y + r.h);
}

void gui_draw_rect(Gui *g, SDL_Rect r, SDL_Color c)
{
    if (!g || r.w <= 0 || r.h <= 0) return;
    SDL_FRect fr = { (float)r.x, (float)r.y, (float)r.w, (float)r.h };
    SDL_SetRenderDrawColor(g->renderer, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(g->renderer, &fr);
}

void gui_draw_frame(Gui *g, SDL_Rect r, SDL_Color c)
{
    if (!g || r.w <= 0 || r.h <= 0) return;
    SDL_FRect fr = { (float)r.x, (float)r.y, (float)r.w, (float)r.h };
    SDL_SetRenderDrawColor(g->renderer, c.r, c.g, c.b, c.a);
    SDL_RenderRect(g->renderer, &fr);
}

static void gui_fill_quad(Gui *g, float x0, float y0, float x1, float y1,
                          float x2, float y2, float x3, float y3, SDL_Color c)
{
    SDL_Vertex v[4];
    int idx[6] = { 0, 1, 2, 0, 2, 3 };
    SDL_FColor fc = { c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f };
    float xs[4] = { x0, x1, x2, x3 };
    float ys[4] = { y0, y1, y2, y3 };
    for (int i = 0; i < 4; i++) {
        v[i].position.x = xs[i];
        v[i].position.y = ys[i];
        v[i].color = fc;
        v[i].tex_coord.x = 0.0f;
        v[i].tex_coord.y = 0.0f;
    }
    SDL_RenderGeometry(g->renderer, NULL, v, 4, idx, 6);
}

static void gui_thick_segment(Gui *g, float x0, float y0, float x1, float y1,
                              float width, SDL_Color c)
{
    float dx = x1 - x0, dy = y1 - y0;
    float len = sqrtf(dx * dx + dy * dy);
    if (len <= 0.0001f) return;
    float nx = -dy / len * (width * 0.5f);
    float ny =  dx / len * (width * 0.5f);
    gui_fill_quad(g, x0 + nx, y0 + ny, x1 + nx, y1 + ny,
                  x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
}

static float gui_content_scale(Gui *g);

/* Ratio of window pixels to logical (layout) pixels. Layout uses the window's
 * coordinate space and the renderer stretches it onto the back buffer, so text
 * is rasterized at `base * ratio` pixels and drawn at `base` logical units to
 * land 1:1 on the framebuffer instead of being resampled (which makes small
 * text look cramped and blurry on HiDPI / fractionally scaled displays). */
static float gui_font_px_ratio(Gui *g)
{
    if (!g || !g->window) return 1.0f;
    int pw = 0, ph = 0, sw = 0, sh = 0;
    SDL_GetWindowSizeInPixels(g->window, &pw, &ph);
    SDL_GetWindowSize(g->window, &sw, &sh);
    if (sw < 1) return 1.0f;
    float ratio = (float)pw / (float)sw;
    return ratio > 1.0f ? ratio : 1.0f;
}

static float gui_content_scale(Gui *g)
{
    if (!g || !g->window) return 1.0f;
    float d = SDL_GetWindowDisplayScale(g->window);
    float p = SDL_GetWindowPixelDensity(g->window);
    if (d > 0.0f && p > 0.0f) return d / p;
    float c = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(g->window));
    return c > 0.0f ? c : 1.0f;
}

/* Glyphs are rasterized at a whole pixel size: at fractional display scales
 * (125%, 150%...) a fractional pixel size makes the hinter round each glyph to
 * a different grid, which shows up as uneven, cramped letter spacing. */
static float gui_font_raster_size(float base, float fs)
{
    float px = roundf(base * fs);
    return px < 1.0f ? 1.0f : px;
}

static bool gui_refresh_scale(Gui *g)
{
    if (!g) return false;
    bool changed = false;
    float fs = gui_font_px_ratio(g);
    g->dpi_scale = fs;
    if (fabsf(fs - g->font_scale) > 0.001f) {
        g->font_scale = fs;
        if (g->font) TTF_SetFontSize(g->font, gui_font_raster_size(g->base_font_size, fs));
        if (g->font_bold) TTF_SetFontSize(g->font_bold, gui_font_raster_size(g->base_font_bold_size, fs));
        if (g->font_small) TTF_SetFontSize(g->font_small, gui_font_raster_size(g->base_font_small_size, fs));
        g->layout_dirty = true;
        changed = true;
    }
    g->ui_scale = gui_content_scale(g);
    return changed;
}

void gui_on_display_changed(Gui *g)
{
    if (!g) return;
    (void)gui_refresh_scale(g);
    g->win_w = 0;
    g->win_h = 0;
    g->layout_dirty = true;
}

static void gui_logical_size(Gui *g, int *w, int *h)
{
    int sw = 0, sh = 0;
    if (!g || !g->window) {
        if (w) *w = 0;
        if (h) *h = 0;
        return;
    }
    /* Window coordinates already carry the display's content scale. */
    SDL_GetWindowSize(g->window, &sw, &sh);
    if (sw < 1) sw = 1;
    if (sh < 1) sh = 1;
    if (w) *w = sw;
    if (h) *h = sh;
}

void gui_get_text_size(Gui *g, TTF_Font *font, const char *text, int *w, int *h)
{
    int tw = 0, th = 0;
    if (font && text && *text) TTF_GetStringSize(font, text, 0, &tw, &th);
    float s = (g && g->font_scale > 0.0f) ? g->font_scale : 1.0f;
    if (w) *w = (int)lroundf((float)tw / s);
    if (h) *h = (int)lroundf((float)th / s);
}

void gui_draw_text(Gui *g, TTF_Font *font, const char *text, SDL_Rect r, SDL_Color c, GuiTextAlign align)
{
    if (!g || !font || !text || !*text) return;
    int tw = 0, th = 0;
    gui_get_text_size(g, font, text, &tw, &th);
    int x = r.x;
    if (align == GUI_TEXT_CENTER) x = r.x + (r.w - tw) / 2;
    else if (align == GUI_TEXT_RIGHT) x = r.x + r.w - tw;
    int y = r.y + (r.h - th) / 2;
    SDL_Surface *s = TTF_RenderText_Blended(font, text, 0, c);
    if (!s) return;
    SDL_Texture *t = SDL_CreateTextureFromSurface(g->renderer, s);
    if (t) {
        float fs = g->font_scale > 0.0f ? g->font_scale : 1.0f;
        /* Snap both edges of the text to whole output pixels so the glyph
         * texture is blitted 1:1 instead of being resampled (which blurs and
         * crams letters) at fractional display scales. */
        float x0 = roundf((float)x * fs) / fs;
        float y0 = roundf((float)y * fs) / fs;
        float x1 = roundf(((float)x + (float)s->w / fs) * fs) / fs;
        float y1 = roundf(((float)y + (float)s->h / fs) * fs) / fs;
        SDL_FRect dst = { x0, y0, x1 - x0, y1 - y0 };
        SDL_RenderTexture(g->renderer, t, NULL, &dst);
        SDL_DestroyTexture(t);
    }
    SDL_DestroySurface(s);
}

void gui_push_clip(Gui *g, SDL_Rect r)
{
    SDL_Rect prev = { 0, 0, 0, 0 };
    SDL_GetRenderClipRect(g->renderer, &prev);
    if (g->clip_depth < 32) {
        g->clip_stack[g->clip_depth] = prev;
        g->clip_depth++;
    }
    SDL_Rect inter = rect_intersect(prev, r);
    SDL_SetRenderClipRect(g->renderer, &inter);
}

void gui_pop_clip(Gui *g)
{
    if (g->clip_depth > 0) {
        g->clip_depth--;
        SDL_SetRenderClipRect(g->renderer, &g->clip_stack[g->clip_depth]);
    }
}

static void widget_init(Widget *w, Gui *g, const WidgetClass *klass, const char *name)
{
    memset(w, 0, sizeof(*w));
    w->klass = klass;
    w->gui = g;
    w->name = name ? SDL_strdup(name) : NULL;
    w->visible = true;
    w->enabled = true;
    w->bg = (SDL_Color){ 0, 0, 0, 0 };
}

Widget *widget_create(Gui *g, const WidgetClass *klass, const char *name)
{
    Widget *w = SDL_calloc(1, sizeof(Widget));
    if (!w) return NULL;
    widget_init(w, g, klass, name);
    return w;
}

void widget_invalidate(Widget *w)
{
    if (w && w->gui) w->gui->layout_dirty = true;
}

void gui_invalidate(Gui *g)
{
    if (g) g->layout_dirty = true;
}

void widget_add(Widget *parent, Widget *child)
{
    if (!parent || !child) return;
    if (parent->nchildren == parent->cap) {
        parent->cap = parent->cap ? parent->cap * 2 : 8;
        parent->children = SDL_realloc(parent->children, parent->cap * sizeof(Widget *));
    }
    parent->children[parent->nchildren++] = child;
    child->parent = parent;
    if (parent->gui) parent->gui->layout_dirty = true;
}

void widget_clear_children(Widget *w)
{
    if (!w) return;
    for (int i = 0; i < w->nchildren; i++) widget_destroy(w->children[i]);
    w->nchildren = 0;
    if (w->gui) w->gui->layout_dirty = true;
}

void widget_remove(Widget *w)
{
    if (!w || !w->parent) return;
    Widget *p = w->parent;
    for (int i = 0; i < p->nchildren; i++) {
        if (p->children[i] == w) {
            memmove(&p->children[i], &p->children[i + 1], (p->nchildren - i - 1) * sizeof(Widget *));
            p->nchildren--;
            break;
        }
    }
    w->parent = NULL;
    if (p->gui) p->gui->layout_dirty = true;
}

void widget_destroy(Widget *w)
{
    if (!w) return;
    for (int i = 0; i < w->nchildren; i++) widget_destroy(w->children[i]);
    SDL_free(w->children);
    if (w->klass && w->klass->destroy) w->klass->destroy(w);
    Gui *g = w->gui;
    if (g) {
        if (g->hovered == w) g->hovered = NULL;
        if (g->captured == w) g->captured = NULL;
        if (g->modal == w) g->modal = NULL;
        if (g->focused == w) gui_set_focus(g, NULL);
        if (g->root == w) g->root = NULL;
    }
    SDL_free(w->name);
    SDL_free(w);
}

void widget_set_flex(Widget *w, int flex) { if (w) { w->flex = flex; widget_invalidate(w); } }
void widget_set_size_hint(Widget *w, int h) { if (w) { w->size_hint = h; widget_invalidate(w); } }
void widget_set_cross_hint(Widget *w, int h) { if (w) { w->cross_hint = h; widget_invalidate(w); } }
void widget_set_bg(Widget *w, SDL_Color c) { if (w) { w->bg = c; w->draw_bg = true; } }

void widget_set_visible(Widget *w, bool visible)
{
    if (!w) return;
    w->visible = visible;
    widget_invalidate(w);
}

void gui_measure_widget(Gui *g, Widget *w, int *out_w, int *out_h)
{
    int mw = w ? w->rect.w : 0, mh = w ? w->rect.h : 0;
    if (w && w->klass && w->klass->measure) w->klass->measure(w, g, &mw, &mh);
    if (out_w) *out_w = mw;
    if (out_h) *out_h = mh;
}

void widget_layout(Widget *w, Gui *g, SDL_Rect rect)
{
    if (!w) return;
    w->rect = rect;
    if (w->klass && w->klass->layout) w->klass->layout(w, g, rect);
}

static Widget *widget_hit(Widget *w, float x, float y)
{
    if (!w || !w->visible) return NULL;
    if (!rect_has_point(w->rect, x, y)) return NULL;
    for (int i = w->nchildren - 1; i >= 0; i--) {
        Widget *c = w->children[i];
        if (c->floating) continue;
        Widget *r = widget_hit(c, x, y);
        if (r) return r;
    }
    return w->accept_mouse ? w : NULL;
}

static bool widget_dispatch_to(Widget *w, Widget *stop, Gui *g, const SDL_Event *e)
{
    while (w) {
        if (w->enabled && w->klass && w->klass->event && w->klass->event(w, g, e)) return true;
        if (w == stop) break;
        w = w->parent;
    }
    return false;
}

static void gui_track_hover(Gui *g)
{
    if (g->modal) g->hovered = widget_hit(g->modal, g->mouse_x, g->mouse_y);
    else if (g->dialog) g->hovered = widget_hit(g->dialog, g->mouse_x, g->mouse_y);
    else g->hovered = g->root ? widget_hit(g->root, g->mouse_x, g->mouse_y) : NULL;
}

static void widget_render(Gui *g, Widget *w, SDL_Rect clip)
{
    if (!w || !w->visible) return;
    SDL_Rect ec = clip;
    if (!w->no_clip) {
        ec = rect_intersect(clip, w->rect);
        if (ec.w <= 0 || ec.h <= 0) return;
    }
    SDL_SetRenderClipRect(g->renderer, &ec);
    if (w->klass && w->klass->render) w->klass->render(w, g, ec);
    for (int i = 0; i < w->nchildren; i++) {
        Widget *c = w->children[i];
        if (c->floating) continue;
        widget_render(g, c, ec);
    }
}

static void render_above_overlay(Gui *g, Widget *w, SDL_Rect clip)
{
    if (!w || !w->visible) return;
    if (w->above_overlay) { widget_render(g, w, clip); return; }
    for (int i = 0; i < w->nchildren; i++) {
        Widget *c = w->children[i];
        if (c->floating) continue;
        render_above_overlay(g, c, clip);
    }
}

static void box_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    Box *b = (Box *)w;
    int main = 0, cross = 0, n = 0;
    for (int i = 0; i < w->nchildren; i++) {
        Widget *c = w->children[i];
        if (!c->visible || c->floating) continue;
        int cw = 0, ch = 0;
        gui_measure_widget(g, c, &cw, &ch);
        int cm = c->size_hint > 0 ? c->size_hint : (b->axis == GUI_ROW ? cw : ch);
        int cc = c->cross_hint > 0 ? c->cross_hint : (b->axis == GUI_ROW ? ch : cw);
        main += cm;
        if (cc > cross) cross = cc;
        n++;
    }
    if (n > 1) main += b->gap * (n - 1);
    if (b->axis == GUI_ROW) {
        *ow = main + b->pad_l + b->pad_r;
        *oh = cross + b->pad_t + b->pad_b;
    } else {
        *oh = main + b->pad_t + b->pad_b;
        *ow = cross + b->pad_l + b->pad_r;
    }
}

static void box_layout(Widget *w, Gui *g, SDL_Rect r)
{
    Box *b = (Box *)w;
    SDL_Rect content = {
        r.x + b->pad_l,
        r.y + b->pad_t,
        r.w - b->pad_l - b->pad_r,
        r.h - b->pad_t - b->pad_b
    };
    if (content.w < 0) content.w = 0;
    if (content.h < 0) content.h = 0;

    int n = 0;
    for (int i = 0; i < w->nchildren; i++) {
        Widget *c = w->children[i];
        if (c->visible && !c->floating) n++;
    }
    if (n == 0) return;

    Widget **kids = SDL_malloc(sizeof(Widget *) * n);
    int *main_sz = SDL_malloc(sizeof(int) * n);
    int *cross_sz = SDL_malloc(sizeof(int) * n);
    int *flex = SDL_malloc(sizeof(int) * n);
    if (!kids || !main_sz || !cross_sz || !flex) {
        SDL_free(kids); SDL_free(main_sz); SDL_free(cross_sz); SDL_free(flex);
        return;
    }

    int total = 0, flexsum = 0, k = 0;
    for (int i = 0; i < w->nchildren; i++) {
        Widget *c = w->children[i];
        if (!c->visible || c->floating) continue;
        int cw = 0, ch = 0;
        gui_measure_widget(g, c, &cw, &ch);
        int intrinsic = b->axis == GUI_ROW ? cw : ch;
        int cm;
        if (c->flex > 0) cm = c->size_hint > 0 ? c->size_hint : 0;
        else cm = c->size_hint > 0 ? c->size_hint : intrinsic;
        int cc = c->cross_hint > 0 ? c->cross_hint : (b->axis == GUI_ROW ? ch : cw);
        kids[k] = c;
        main_sz[k] = cm;
        cross_sz[k] = cc;
        flex[k] = c->flex;
        total += cm;
        flexsum += c->flex;
        k++;
    }

    int main_avail = b->axis == GUI_ROW ? content.w : content.h;
    int cross_avail = b->axis == GUI_ROW ? content.h : content.w;
    int used = total + b->gap * (n - 1);
    int free_space = main_avail - used;
    if (free_space < 0) free_space = 0;

    if (flexsum > 0) {
        for (int i = 0; i < n; i++)
            if (flex[i] > 0) main_sz[i] += free_space * flex[i] / flexsum;
    }

    int pos = 0, gap_extra = 0;
    if (flexsum == 0) {
        int leftover = main_avail - used;
        if (leftover < 0) leftover = 0;
        if (b->align == GUI_ALIGN_CENTER) pos = leftover / 2;
        else if (b->align == GUI_ALIGN_END) pos = leftover;
        else if (b->align == GUI_ALIGN_SPACE_BETWEEN) {
            pos = 0;
            if (n > 1) gap_extra = leftover / (n - 1);
        }
    }

    int cursor = pos;
    for (int i = 0; i < n; i++) {
        int cm = main_sz[i];
        int cc = cross_sz[i];
        int cpos = 0;
        if (b->cross == GUI_ALIGN_STRETCH) {
            cc = cross_avail;
            cpos = 0;
        } else if (b->cross == GUI_ALIGN_CENTER) {
            cpos = (cross_avail - cc) / 2;
        } else if (b->cross == GUI_ALIGN_END) {
            cpos = cross_avail - cc;
        }
        if (cc > cross_avail) cc = cross_avail;

        SDL_Rect cr;
        if (b->axis == GUI_ROW) {
            cr.x = content.x + cursor;
            cr.y = content.y + cpos;
            cr.w = cm;
            cr.h = cc;
        } else {
            cr.x = content.x + cpos;
            cr.y = content.y + cursor;
            cr.w = cc;
            cr.h = cm;
        }
        widget_layout(kids[i], g, cr);
        cursor += cm + b->gap + gap_extra;
    }

    SDL_free(kids);
    SDL_free(main_sz);
    SDL_free(cross_sz);
    SDL_free(flex);
}

static void box_render(Widget *w, Gui *g, SDL_Rect clip)
{
    if (w->draw_bg) gui_draw_rect(g, w->rect, w->bg);
    if (w->border) gui_draw_frame(g, w->rect, g->theme.border);
}

static const WidgetClass box_class = {
    "box", box_measure, box_layout, box_render, NULL, NULL
};

Box *box_create(Gui *g, const char *name, GuiAxis axis)
{
    Box *b = SDL_calloc(1, sizeof(Box));
    widget_init(&b->base, g, &box_class, name);
    b->axis = axis;
    b->align = GUI_ALIGN_START;
    b->cross = GUI_ALIGN_STRETCH;
    return b;
}

static void label_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    Label *l = (Label *)w;
    TTF_Font *f = l->font ? l->font : g->font;
    int tw = 0, th = 0;
    gui_get_text_size(g, f, l->text, &tw, &th);
    *ow = tw + l->pad * 2;
    *oh = th + 2;
}

static void label_render(Widget *w, Gui *g, SDL_Rect clip)
{
    Label *l = (Label *)w;
    TTF_Font *f = l->font ? l->font : g->font;
    SDL_Rect r = w->rect;
    r.x += l->pad;
    r.w -= l->pad * 2;
    gui_draw_text(g, f, l->text ? l->text : "", r,
                  l->has_color ? l->color : g->theme.text, l->align);
}

static void label_destroy(Widget *w)
{
    Label *l = (Label *)w;
    SDL_free(l->text);
}

static const WidgetClass label_class = {
    "label", label_measure, NULL, label_render, NULL, label_destroy
};

Label *label_create(Gui *g, const char *text)
{
    Label *l = SDL_calloc(1, sizeof(Label));
    widget_init(&l->base, g, &label_class, text);
    l->text = text ? SDL_strdup(text) : SDL_strdup("");
    l->align = GUI_TEXT_LEFT;
    l->base.no_clip = true;
    return l;
}

void label_set_text(Label *l, const char *text)
{
    if (!l) return;
    const char *nt = text ? text : "";
    if (l->text && strcmp(l->text, nt) == 0) return;
    SDL_free(l->text);
    l->text = SDL_strdup(nt);
    widget_invalidate(&l->base);
}

static void button_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    Button *b = (Button *)w;
    int tw = 0, th = 0;
    if (b->text) gui_get_text_size(g, g->font, b->text, &tw, &th);
    if (b->shortcut) {
        int sw = 0, sh = 0;
        gui_get_text_size(g, g->font_small ? g->font_small : g->font, b->shortcut, &sw, &sh);
        tw += sw + 28;
        if (sh > th) th = sh;
    }
    if (b->draw_icon) {
        int s = b->icon_size > 0 ? b->icon_size : 20;
        if (s > tw) tw = s;
        if (s > th) th = s;
    }
    *ow = tw + b->pad_x * 2;
    *oh = th + b->pad_y * 2;
}

static void button_render(Widget *w, Gui *g, SDL_Rect clip)
{
    Button *b = (Button *)w;
    bool hovered = (g->hovered == w);
    bool modal_on = (b->modal_link && g->modal == b->modal_link);
    SDL_Color bgc;
    bool fill = false;

    if (!w->enabled) {
        bgc = g->theme.panel_alt;
        fill = w->draw_bg;
    } else if (b->selected || modal_on) {
        bgc = g->theme.button_selected;
        fill = true;
    } else if (w->pressed) {
        bgc = g->theme.button_active;
        fill = true;
    } else if (hovered) {
        bgc = g->theme.button_hover;
        fill = true;
    } else {
        bgc = w->bg;
        fill = w->draw_bg;
    }
    if (fill) gui_draw_rect(g, w->rect, bgc);
    if (w->border) gui_draw_frame(g, w->rect, g->theme.border);

    SDL_Color fg = w->enabled ? g->theme.text : g->theme.text_muted;
    if (b->selected || modal_on) fg = g->theme.accent;

    if (b->draw_icon) {
        int s = b->icon_size > 0 ? b->icon_size : 20;
        if (s > w->rect.w - 6) s = w->rect.w - 6;
        if (s > w->rect.h - 6) s = w->rect.h - 6;
        SDL_Rect ic = {
            w->rect.x + (w->rect.w - s) / 2,
            w->rect.y + (w->rect.h - s) / 2,
            s, s
        };
        if (b->icon_tex) {
            SDL_SetTextureColorMod(b->icon_tex, fg.r, fg.g, fg.b);
            SDL_SetTextureAlphaMod(b->icon_tex, fg.a);
            SDL_FRect dst = { (float)ic.x, (float)ic.y, (float)ic.w, (float)ic.h };
            SDL_RenderTexture(g->renderer, b->icon_tex, NULL, &dst);
        } else {
            b->draw_icon(g->renderer, ic, fg, b->icon_user);
        }
    } else if (b->text) {
        if (b->shortcut) {
            SDL_Rect tr = w->rect;
            tr.x += b->pad_x;
            tr.w -= b->pad_x * 2;
            gui_draw_text(g, g->font, b->text, tr, fg, GUI_TEXT_LEFT);
            gui_draw_text(g, g->font_small ? g->font_small : g->font, b->shortcut, tr,
                          g->theme.text_muted, GUI_TEXT_RIGHT);
        } else if (b->show_arrow) {
            SDL_Rect tr = w->rect;
            tr.x += b->pad_x;
            tr.w -= b->pad_x + 18;
            gui_draw_text(g, g->font, b->text, tr, fg, GUI_TEXT_LEFT);
        } else if (w->parent && w->parent->klass && w->parent->klass->name &&
                   strcmp(w->parent->klass->name, "menu") == 0) {
            SDL_Rect tr = w->rect;
            tr.x += b->pad_x;
            tr.w -= b->pad_x * 2;
            gui_draw_text(g, g->font, b->text, tr, fg, GUI_TEXT_LEFT);
        } else {
            gui_draw_text(g, g->font, b->text, w->rect, fg, GUI_TEXT_CENTER);
        }
    }
    if (b->show_arrow) {
        int tw = 9, th = 5;
        int ax = w->rect.x + w->rect.w - 14;
        int ay = w->rect.y + (w->rect.h - th) / 2;
        for (int r = 0; r < th; r++) {
            int x0 = ax + r, x1 = ax + tw - 1 - r;
            gui_draw_rect(g, (SDL_Rect){ x0, ay + r, x1 - x0 + 1, 1 }, fg);
        }
    }
}

static bool button_event(Widget *w, Gui *g, const SDL_Event *e)
{
    Button *b = (Button *)w;
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
        if (e->button.button == SDL_BUTTON_LEFT && rect_has_point(w->rect, g->mouse_x, g->mouse_y)) {
            if (b->open_on_press) {
                if (w->on_click) w->on_click(w, w->user);
                g->captured = NULL;
                return true;
            }
            w->pressed = true;
            return true;
        }
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        if (e->button.button == SDL_BUTTON_LEFT && w->pressed) {
            w->pressed = false;
            if (rect_has_point(w->rect, g->mouse_x, g->mouse_y)) {
                if (b->is_toggle) b->selected = !b->selected;
                if (w->on_click) w->on_click(w, w->user);
                if (b->dismiss_modal) gui_close_modal(g);
            }
            return true;
        }
    }
    return false;
}

static void button_destroy(Widget *w)
{
    Button *b = (Button *)w;
    if (b->icon_tex) SDL_DestroyTexture(b->icon_tex);
    SDL_free(b->text);
    SDL_free(b->shortcut);
}

static const WidgetClass button_class = {
    "button", button_measure, NULL, button_render, button_event, button_destroy
};

Button *button_create(Gui *g, const char *text, WidgetClickFn on_click, void *user)
{
    Button *b = SDL_calloc(1, sizeof(Button));
    widget_init(&b->base, g, &button_class, text);
    b->text = text ? SDL_strdup(text) : NULL;
    b->base.accept_mouse = true;
    b->base.on_click = on_click;
    b->base.user = user;
    b->pad_x = 12;
    b->pad_y = 6;
    return b;
}

#define ICON_SUPERSAMPLE 4

static void icon_button_build_texture(Gui *g, Button *b)
{
    if (!g || !g->renderer || !b || !b->draw_icon) return;
    int base = b->icon_size > 0 ? b->icon_size : 20;
    int px = base * ICON_SUPERSAMPLE;
    SDL_Texture *tex = SDL_CreateTexture(g->renderer, SDL_PIXELFORMAT_ARGB8888,
                                         SDL_TEXTUREACCESS_TARGET, px, px);
    if (!tex) return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
    SDL_Texture *prev = SDL_GetRenderTarget(g->renderer);
    if (!SDL_SetRenderTarget(g->renderer, tex)) {
        SDL_DestroyTexture(tex);
        return;
    }
    SDL_SetRenderLogicalPresentation(g->renderer, px, px, SDL_LOGICAL_PRESENTATION_DISABLED);
    SDL_SetRenderScale(g->renderer, (float)ICON_SUPERSAMPLE, (float)ICON_SUPERSAMPLE);
    SDL_SetRenderDrawColor(g->renderer, 0, 0, 0, 0);
    SDL_RenderClear(g->renderer);
    b->draw_icon(g->renderer, (SDL_Rect){ 0, 0, base, base },
                 (SDL_Color){ 255, 255, 255, 255 }, b->icon_user);
    SDL_SetRenderTarget(g->renderer, prev);
    b->icon_tex = tex;
}

Button *icon_button_create(Gui *g, const char *name, IconDrawFn draw, void *icon_user,
                           int icon_size, WidgetClickFn on_click, void *user)
{
    Button *b = button_create(g, NULL, on_click, user);
    b->base.name = name ? SDL_strdup(name) : NULL;
    b->draw_icon = draw;
    b->icon_user = icon_user;
    b->icon_size = icon_size;
    b->pad_x = 4;
    b->pad_y = 4;
    icon_button_build_texture(g, b);
    return b;
}

static void slider_geom(Widget *w, Gui *g, SDL_Rect *track, int *label_w, int *value_w)
{
    Slider *s = (Slider *)w;
    int lw = 0;
    if (s->label) {
        int tw = 0, th = 0;
        gui_get_text_size(g, g->font, s->label, &tw, &th);
        lw = tw + 8;
    }
    if (s->label_w > lw) lw = s->label_w;
    char vbuf[16];
    snprintf(vbuf, sizeof vbuf, "%d", s->max);
    int vw = 0;
    gui_get_text_size(g, g->font_small ? g->font_small : g->font, vbuf, &vw, NULL);
    SDL_Rect t = w->rect;
    t.x += lw;
    t.w -= lw + vw + 10;
    if (t.w < 1) t.w = 1;
    *track = t;
    if (label_w) *label_w = lw;
    if (value_w) *value_w = vw;
}

static void slider_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    Slider *s = (Slider *)w;
    int lw = 0, vw = 0, th = 0;
    if (s->label) {
        int tw = 0, h = 0;
        gui_get_text_size(g, g->font, s->label, &tw, &h);
        lw = tw + 8;
        if (h > th) th = h;
    }
    if (s->label_w > lw) lw = s->label_w;
    char vbuf[16];
    snprintf(vbuf, sizeof vbuf, "%d", s->max);
    gui_get_text_size(g, g->font_small ? g->font_small : g->font, vbuf, &vw, NULL);
    *ow = lw + s->track_w + vw + 10;
    *oh = th + 10;
    if (*oh < 24) *oh = 24;
}

static void slider_render(Widget *w, Gui *g, SDL_Rect clip)
{
    Slider *s = (Slider *)w;
    SDL_Rect track;
    int lw = 0, vw = 0;
    slider_geom(w, g, &track, &lw, &vw);
    if (s->label) {
        SDL_Rect lr = w->rect;
        lr.w = lw;
        gui_draw_text(g, g->font, s->label, lr, g->theme.text, GUI_TEXT_LEFT);
    }
    int cy = track.y + track.h / 2;
    SDL_Rect bar = { track.x, cy - 2, track.w, 4 };
    gui_draw_rect(g, bar, g->theme.panel_alt);
    gui_draw_frame(g, bar, g->theme.border);
    float t = s->max > s->min ? (float)(s->value - s->min) / (float)(s->max - s->min) : 0.0f;
    int kx = track.x + (int)(t * (float)(track.w - 1));
    gui_draw_rect(g, (SDL_Rect){ kx - 5, cy - 8, 10, 16 }, g->theme.accent);

    char vbuf[16];
    snprintf(vbuf, sizeof vbuf, "%d", s->value);
    SDL_Rect vr = { track.x + track.w + 6, w->rect.y, vw + 4, w->rect.h };
    gui_draw_text(g, g->font_small ? g->font_small : g->font, vbuf, vr,
                  g->theme.text_muted, GUI_TEXT_LEFT);
}

static int slider_value_at(Widget *w, Gui *g, float mx)
{
    Slider *s = (Slider *)w;
    SDL_Rect track;
    slider_geom(w, g, &track, NULL, NULL);
    float t = (mx - (float)track.x) / (float)track.w;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    return s->min + (int)(t * (float)(s->max - s->min) + 0.5f);
}

static bool slider_event(Widget *w, Gui *g, const SDL_Event *e)
{
    Slider *s = (Slider *)w;
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT) {
        if (rect_has_point(w->rect, g->mouse_x, g->mouse_y)) {
            int nv = slider_value_at(w, g, g->mouse_x);
            if (nv != s->value) {
                s->value = nv;
                if (w->on_change) w->on_change(w, w->user);
            }
            w->pressed = true;
            return true;
        }
    } else if (e->type == SDL_EVENT_MOUSE_MOTION) {
        if (w->pressed && g->captured == w) {
            int nv = slider_value_at(w, g, g->mouse_x);
            if (nv != s->value) {
                s->value = nv;
                if (w->on_change) w->on_change(w, w->user);
            }
            return true;
        }
    } else if (e->type == SDL_EVENT_MOUSE_BUTTON_UP && e->button.button == SDL_BUTTON_LEFT) {
        w->pressed = false;
    }
    return false;
}

static void slider_destroy(Widget *w)
{
    Slider *s = (Slider *)w;
    SDL_free(s->label);
}

static const WidgetClass slider_class = {
    "slider", slider_measure, NULL, slider_render, slider_event, slider_destroy
};

Slider *slider_create(Gui *g, const char *label, int min, int max, int value, WidgetClickFn on_change, void *user)
{
    Slider *s = SDL_calloc(1, sizeof(Slider));
    widget_init(&s->base, g, &slider_class, label);
    s->label = label ? SDL_strdup(label) : NULL;
    s->min = min;
    s->max = max;
    s->value = value;
    s->track_w = 110;
    s->base.accept_mouse = true;
    s->base.on_change = on_change;
    s->base.user = user;
    return s;
}

void slider_set_value(Slider *s, int value)
{
    if (!s) return;
    if (value < s->min) value = s->min;
    if (value > s->max) value = s->max;
    s->value = value;
}

void slider_set_label(Slider *s, const char *label)
{
    if (!s) return;
    const char *nl = label ? label : "";
    if (s->label && strcmp(s->label, nl) == 0) return;
    SDL_free(s->label);
    s->label = SDL_strdup(nl);
    widget_invalidate(&s->base);
}

static int utf8_prev(const char *s, int i)
{
    i--;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
    return i;
}

static int utf8_next(const char *s, int i, int len)
{
    if (i >= len) return len;
    i++;
    while (i < len && ((unsigned char)s[i] & 0xC0) == 0x80) i++;
    return i;
}

static void text_input_render(Widget *w, Gui *g, SDL_Rect clip)
{
    TextInput *t = (TextInput *)w;
    bool focused = (g->focused == w);
    gui_draw_rect(g, w->rect, g->theme.input_bg);
    gui_draw_frame(g, w->rect, focused ? g->theme.accent : g->theme.border);

    SDL_Rect inner = { w->rect.x + 7, w->rect.y + 2, w->rect.w - 14, w->rect.h - 4 };
    if (inner.w < 1 || inner.h < 1) return;

    TTF_Font *f = g->font;
    int cursor_w = 0;
    if (t->cursor > 0 && t->buf) {
        int pw = 0;
        TTF_GetStringSize(f, t->buf, (size_t)t->cursor, &pw, NULL);
        float fs = g->font_scale > 0.0f ? g->font_scale : 1.0f;
        cursor_w = (int)lroundf((float)pw / fs);
    }

    if (cursor_w - t->scroll > inner.w) t->scroll = cursor_w - inner.w;
    if (cursor_w - t->scroll < 0) t->scroll = cursor_w;
    if (t->scroll < 0) t->scroll = 0;

    SDL_Rect tc = rect_intersect(clip, inner);
    SDL_SetRenderClipRect(g->renderer, &tc);
    if (t->len == 0 && t->placeholder && !focused) {
        gui_draw_text(g, f, t->placeholder,
                      (SDL_Rect){ inner.x, inner.y, inner.w, inner.h },
                      g->theme.text_muted, GUI_TEXT_LEFT);
    } else {
        gui_draw_text(g, f, t->buf ? t->buf : "",
                      (SDL_Rect){ inner.x - t->scroll, inner.y, 100000, inner.h },
                      g->theme.text, GUI_TEXT_LEFT);
    }
    if (focused && (SDL_GetTicks() - t->blink_ms) % 1000 < 500) {
        int cx = inner.x - t->scroll + cursor_w;
        gui_draw_rect(g, (SDL_Rect){ cx, inner.y + 1, 1, inner.h - 2 }, g->theme.text);
    }
    SDL_SetRenderClipRect(g->renderer, &clip);
}

static int text_input_index_at(TextInput *t, Gui *g, float mx)
{
    if (!t->buf || t->len == 0) return 0;
    TTF_Font *f = g->font;
    int inner_x = t->base.rect.x + 7;
    float target = mx - (float)inner_x + (float)t->scroll;
    if (target <= 0) return 0;
    int best = 0, best_d = 1 << 30;
    for (int i = 0; i <= t->len; ) {
        int pw = 0;
        if (i > 0) {
            int phys = 0;
            TTF_GetStringSize(f, t->buf, (size_t)i, &phys, NULL);
            float fs = g->font_scale > 0.0f ? g->font_scale : 1.0f;
            pw = (int)lroundf((float)phys / fs);
        }
        int d = pw - (int)target;
        if (d < 0) d = -d;
        if (d < best_d) { best_d = d; best = i; }
        if (i == t->len) break;
        i = utf8_next(t->buf, i, t->len);
    }
    return best;
}

static void text_input_insert(TextInput *t, const char *txt)
{
    if (!t->buf || !txt) return;
    int n = (int)SDL_strlen(txt);
    if (t->len + n >= t->cap) n = t->cap - 1 - t->len;
    if (n <= 0) return;
    memmove(t->buf + t->cursor + n, t->buf + t->cursor, (size_t)(t->len - t->cursor) + 1);
    memcpy(t->buf + t->cursor, txt, (size_t)n);
    t->len += n;
    t->cursor += n;
    t->blink_ms = SDL_GetTicks();
}

static bool text_input_event(Widget *w, Gui *g, const SDL_Event *e)
{
    TextInput *t = (TextInput *)w;
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT) {
        if (rect_has_point(w->rect, g->mouse_x, g->mouse_y)) {
            gui_set_focus(g, w);
            t->cursor = text_input_index_at(t, g, g->mouse_x);
            t->blink_ms = SDL_GetTicks();
            return true;
        }
        return false;
    }
    if (g->focused != w) return false;

    if (e->type == SDL_EVENT_TEXT_INPUT) {
        if (e->text.text && e->text.text[0]) {
            text_input_insert(t, e->text.text);
            if (w->on_change) w->on_change(w, w->user);
        }
        return true;
    }
    if (e->type == SDL_EVENT_KEY_DOWN) {
        SDL_Keycode k = e->key.key;
        if (k == SDLK_BACKSPACE) {
            if (t->cursor > 0) {
                int ps = utf8_prev(t->buf, t->cursor);
                int n = t->cursor - ps;
                memmove(t->buf + ps, t->buf + t->cursor, (size_t)(t->len - t->cursor) + 1);
                t->len -= n;
                t->cursor = ps;
                t->blink_ms = SDL_GetTicks();
                if (w->on_change) w->on_change(w, w->user);
            }
            return true;
        }
        if (k == SDLK_DELETE) {
            if (t->cursor < t->len) {
                int ne = utf8_next(t->buf, t->cursor, t->len);
                int n = ne - t->cursor;
                memmove(t->buf + t->cursor, t->buf + ne, (size_t)(t->len - ne) + 1);
                t->len -= n;
                t->blink_ms = SDL_GetTicks();
                if (w->on_change) w->on_change(w, w->user);
            }
            return true;
        }
        if (k == SDLK_LEFT) { if (t->cursor > 0) t->cursor = utf8_prev(t->buf, t->cursor); t->blink_ms = SDL_GetTicks(); return true; }
        if (k == SDLK_RIGHT) { if (t->cursor < t->len) t->cursor = utf8_next(t->buf, t->cursor, t->len); t->blink_ms = SDL_GetTicks(); return true; }
        if (k == SDLK_HOME) { t->cursor = 0; t->blink_ms = SDL_GetTicks(); return true; }
        if (k == SDLK_END) { t->cursor = t->len; t->blink_ms = SDL_GetTicks(); return true; }
        if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
            if (w->on_submit) { w->on_submit(w, w->user); return true; }
            return false;
        }
        if (k == SDLK_ESCAPE) { gui_set_focus(g, NULL); return true; }
        return true;
    }
    return false;
}

static void text_input_destroy(Widget *w)
{
    TextInput *t = (TextInput *)w;
    SDL_free(t->buf);
    SDL_free(t->placeholder);
}

static const WidgetClass text_input_class = {
    "text_input", NULL, NULL, text_input_render, text_input_event, text_input_destroy
};

TextInput *text_input_create(Gui *g, const char *name, int cap, WidgetClickFn on_change, void *user)
{
    if (cap < 2) cap = 2;
    TextInput *t = SDL_calloc(1, sizeof(TextInput));
    widget_init(&t->base, g, &text_input_class, name);
    t->cap = cap;
    t->buf = SDL_calloc(1, (size_t)cap);
    t->base.accept_mouse = true;
    t->base.focusable = true;
    t->base.cursor_icon = 1;
    t->base.cross_hint = 26;
    t->base.on_change = on_change;
    t->base.user = user;
    return t;
}

void text_input_set(TextInput *t, const char *text)
{
    if (!t || !t->buf) return;
    int n = text ? (int)SDL_strlen(text) : 0;
    if (n > t->cap - 1) n = t->cap - 1;
    if (n > 0) memcpy(t->buf, text, (size_t)n);
    t->buf[n] = '\0';
    t->len = n;
    t->cursor = n;
    t->scroll = 0;
    t->blink_ms = SDL_GetTicks();
}

static void menu_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    Menu *m = (Menu *)w;
    int cw = 0, chh = 0;
    Box *b = (Box *)w;
    int main = 0, cross = 0, n = 0;
    for (int i = 0; i < w->nchildren; i++) {
        Widget *c = w->children[i];
        if (!c->visible || c->floating) continue;
        gui_measure_widget(g, c, &cw, &chh);
        int cm = c->size_hint > 0 ? c->size_hint : chh;
        int cc = c->cross_hint > 0 ? c->cross_hint : cw;
        main += cm;
        if (cc > cross) cross = cc;
        n++;
    }
    if (n > 1) main += b->gap * (n - 1);
    *oh = main + b->pad_t + b->pad_b;
    *ow = cross + b->pad_l + b->pad_r;
    if (m->min_width > 0 && *ow < m->min_width) *ow = m->min_width;
}

static void menu_layout(Widget *w, Gui *g, SDL_Rect r)
{
    Menu *m = (Menu *)w;
    int cw = 0, ch = 0;
    menu_measure(w, g, &cw, &ch);
    m->content_h = ch;
    box_layout(w, g, r);
    if (m->content_h > r.h) {
        /* Reserve room for the scrollbar only when the menu actually scrolls. */
        int right = r.x + r.w - 8;
        for (int i = 0; i < w->nchildren; i++) {
            Widget *c = w->children[i];
            if (c->floating) continue;
            if (c->rect.x + c->rect.w > right) c->rect.w = right - c->rect.x;
        }
    }
    int maxscroll = m->content_h - r.h;
    if (maxscroll < 0) maxscroll = 0;
    if (m->scroll > maxscroll) m->scroll = maxscroll;
    if (m->scroll < 0) m->scroll = 0;
    if (m->scroll != 0) {
        for (int i = 0; i < w->nchildren; i++) {
            if (w->children[i]->floating) continue;
            w->children[i]->rect.y -= m->scroll;
        }
    }
}

static void menu_scrollbar(Menu *m, int *track_x, int *track_y, int *track_h, int *thumb_h, int *maxscroll)
{
    SDL_Rect r = m->base.base.rect;
    *track_x = r.x + r.w - 8;
    *track_y = r.y + 2;
    *track_h = r.h - 4;
    int th = (int)((float)(*track_h) * (float)r.h / (float)m->content_h);
    if (th < 24) th = 24;
    if (th > *track_h) th = *track_h;
    *thumb_h = th;
    int ms = m->content_h - r.h;
    *maxscroll = ms > 0 ? ms : 0;
}

static bool menu_event(Widget *w, Gui *g, const SDL_Event *e)
{
    Menu *m = (Menu *)w;
    if (e->type == SDL_EVENT_MOUSE_WHEEL) {
        int maxscroll = m->content_h - w->rect.h;
        if (maxscroll < 0) maxscroll = 0;
        int ns = m->scroll - (int)(e->wheel.y * 40.0f);
        if (ns < 0) ns = 0;
        if (ns > maxscroll) ns = maxscroll;
        if (ns != m->scroll) {
            m->scroll = ns;
            widget_layout(w, g, w->rect);
        }
        return true;
    }
    if (m->content_h > w->rect.h) {
        int tx, ty, thh, thumbh, ms;
        menu_scrollbar(m, &tx, &ty, &thh, &thumbh, &ms);
        if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT) {
            if (g->mouse_x >= (float)(tx - 2) && g->mouse_x <= (float)(tx + 8)) {
                int tyy = ty + (ms > 0 && thh > thumbh ? (int)((float)(thh - thumbh) * m->scroll / ms) : 0);
                if (g->mouse_y >= (float)tyy && g->mouse_y < (float)(tyy + thumbh)) {
                    m->drag_off = (int)g->mouse_y - tyy;
                } else {
                    int t2 = (int)g->mouse_y - ty - thumbh / 2;
                    if (t2 < 0) t2 = 0;
                    if (thh > thumbh && t2 > thh - thumbh) t2 = thh - thumbh;
                    m->scroll = (ms > 0 && thh > thumbh) ? (int)((float)t2 * ms / (thh - thumbh)) : 0;
                    m->drag_off = thumbh / 2;
                    widget_layout(w, g, w->rect);
                }
                m->dragging = true;
            }
        } else if (e->type == SDL_EVENT_MOUSE_MOTION && m->dragging) {
            int t2 = (int)g->mouse_y - m->drag_off - ty;
            if (t2 < 0) t2 = 0;
            if (thh > thumbh && t2 > thh - thumbh) t2 = thh - thumbh;
            int ns = (ms > 0 && thh > thumbh) ? (int)((float)t2 * ms / (thh - thumbh)) : 0;
            if (ns != m->scroll) {
                m->scroll = ns;
                widget_layout(w, g, w->rect);
            }
            return true;
        }
    }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_UP) {
        m->dragging = false;
        return true;
    }
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN) return true;
    return false;
}

static void menu_render(Widget *w, Gui *g, SDL_Rect clip)
{
    Menu *m = (Menu *)w;
    box_render(w, g, clip);
    if (m->content_h > w->rect.h) {
        int track_x, track_y, track_h, th, ms;
        menu_scrollbar(m, &track_x, &track_y, &track_h, &th, &ms);
        gui_draw_rect(g, (SDL_Rect){ track_x, track_y, 6, track_h }, g->theme.panel_alt);
        int ty = track_y;
        if (ms > 0 && track_h > th) ty += (int)((float)(track_h - th) * m->scroll / ms);
        gui_draw_rect(g, (SDL_Rect){ track_x, ty, 6, th }, (SDL_Color){ 160, 160, 160, 255 });
    }
}

static const WidgetClass menu_class = {
    "menu", menu_measure, menu_layout, menu_render, menu_event, NULL
};

Menu *menu_create(Gui *g, const char *name)
{
    Menu *m = SDL_calloc(1, sizeof(Menu));
    widget_init(&m->base.base, g, &menu_class, name);
    m->base.base.floating = true;
    m->base.base.draw_bg = true;
    m->base.base.bg = g->theme.panel;
    m->base.base.border = true;
    m->base.base.accept_mouse = true;
    m->base.align = GUI_ALIGN_START;
    m->base.cross = GUI_ALIGN_STRETCH;
    m->base.axis = GUI_COLUMN;
    m->base.gap = 2;
    m->base.pad_t = 5;
    m->base.pad_b = 5;
    m->base.pad_l = 5;
    m->base.pad_r = 5;
    return m;
}

void menu_set_min_width(Menu *m, int w) { if (m) m->min_width = w; }

Button *menu_item_create(Gui *g, const char *label, const char *shortcut, WidgetClickFn on_click, void *user)
{
    Button *b = button_create(g, label, on_click, user);
    b->shortcut = shortcut ? SDL_strdup(shortcut) : NULL;
    b->dismiss_modal = true;
    b->pad_x = 10;
    b->pad_y = 5;
    b->base.draw_bg = false;
    return b;
}

static void menu_title_clicked(Widget *w, void *user)
{
    MenuTitle *mt = (MenuTitle *)user;
    Gui *g = w->gui;
    if (g->modal == mt->menu) {
        gui_close_modal(g);
        return;
    }
    gui_open_modal(g, mt->menu, w->rect.x, w->rect.y + w->rect.h);
}

static const WidgetClass menu_bar_class = {
    "menu_bar", box_measure, box_layout, box_render, NULL, NULL
};

MenuBar *menu_bar_create(Gui *g, const char *name)
{
    MenuBar *mb = SDL_calloc(1, sizeof(MenuBar));
    widget_init(&mb->base.base, g, &menu_bar_class, name);
    mb->base.base.draw_bg = true;
    mb->base.base.bg = g->theme.panel_alt;
    mb->base.base.border = true;
    mb->base.cross = GUI_ALIGN_STRETCH;
    mb->base.axis = GUI_ROW;
    mb->base.gap = 0;
    return mb;
}

void menu_bar_add(MenuBar *bar, const char *title, Menu *menu)
{
    MenuTitle *mt = SDL_calloc(1, sizeof(MenuTitle));
    widget_init(&mt->base.base, bar->base.base.gui, &button_class, title);
    mt->base.text = SDL_strdup(title);
    mt->base.pad_x = 14;
    mt->base.pad_y = 4;
    mt->base.base.accept_mouse = true;
    mt->base.base.is_menu_title = true;
    mt->base.modal_link = (Widget *)menu;
    mt->menu = (Widget *)menu;
    mt->bar = bar;
    mt->base.base.on_click = menu_title_clicked;
    mt->base.base.user = mt;
    mt->base.open_on_press = true;
    widget_add((Widget *)bar, (Widget *)mt);
    widget_add((Widget *)bar, (Widget *)menu);
}

static void color_grid_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    ColorGrid *cg = (ColorGrid *)w;
    int rows = cg->cols > 0 ? (cg->count + cg->cols - 1) / cg->cols : 0;
    *ow = cg->cols * cg->cell + (cg->cols > 0 ? cg->cols - 1 : 0) * cg->gap;
    *oh = rows * cg->cell + (rows > 0 ? rows - 1 : 0) * cg->gap;
}

static void checker_tiles(Gui *g, SDL_Rect r, int cell, SDL_Color c1, SDL_Color c2)
{
    if (cell < 2) cell = 2;
    for (int y = r.y; y < r.y + r.h; y += cell) {
        for (int x = r.x; x < r.x + r.w; x += cell) {
            SDL_Rect t = { x, y, cell, cell };
            if (t.x + t.w > r.x + r.w) t.w = r.x + r.w - t.x;
            if (t.y + t.h > r.y + r.h) t.h = r.y + r.h - t.y;
            int bx = (x - r.x) / cell, by = (y - r.y) / cell;
            gui_draw_rect(g, t, ((bx + by) & 1) ? c2 : c1);
        }
    }
}

static void color_grid_render(Widget *w, Gui *g, SDL_Rect clip)
{
    ColorGrid *cg = (ColorGrid *)w;
    int rows = cg->cols > 0 ? (cg->count + cg->cols - 1) / cg->cols : 0;
    int gw = cg->cols * cg->cell + (cg->cols > 0 ? cg->cols - 1 : 0) * cg->gap;
    int gh = rows * cg->cell + (rows > 0 ? rows - 1 : 0) * cg->gap;
    int ox = w->rect.x + (w->rect.w - gw) / 2;
    int oy = w->rect.y + (w->rect.h - gh) / 2;
    for (int i = 0; i < cg->count; i++) {
        int col = i % cg->cols;
        int row = i / cg->cols;
        SDL_Rect cr = {
            ox + col * (cg->cell + cg->gap),
            oy + row * (cg->cell + cg->gap),
            cg->cell, cg->cell
        };
        if (cg->colors[i].a < 255) {
            checker_tiles(g, cr, cg->cell / 2,
                          (SDL_Color){ 255, 255, 255, 255 },
                          (SDL_Color){ 190, 190, 190, 255 });
            if (cg->colors[i].a > 0) gui_draw_rect(g, cr, cg->colors[i]);
        } else {
            gui_draw_rect(g, cr, cg->colors[i]);
        }
        gui_draw_frame(g, cr, (SDL_Color){ 90, 90, 90, 255 });
        if (i == cg->selected) {
            gui_draw_frame(g, (SDL_Rect){ cr.x - 1, cr.y - 1, cr.w + 2, cr.h + 2 }, g->theme.accent);
            gui_draw_frame(g, (SDL_Rect){ cr.x - 2, cr.y - 2, cr.w + 4, cr.h + 4 }, g->theme.accent);
        }
    }
}

static bool color_grid_event(Widget *w, Gui *g, const SDL_Event *e)
{
    ColorGrid *cg = (ColorGrid *)w;
    if (e->type != SDL_EVENT_MOUSE_BUTTON_DOWN) return false;
    if (e->button.button != SDL_BUTTON_LEFT && e->button.button != SDL_BUTTON_RIGHT) return false;
    if (!rect_has_point(w->rect, g->mouse_x, g->mouse_y)) return false;
    int rows = cg->cols > 0 ? (cg->count + cg->cols - 1) / cg->cols : 0;
    int gw = cg->cols * cg->cell + (cg->cols > 0 ? cg->cols - 1 : 0) * cg->gap;
    int gh = rows * cg->cell + (rows > 0 ? rows - 1 : 0) * cg->gap;
    int ox = w->rect.x + (w->rect.w - gw) / 2;
    int oy = w->rect.y + (w->rect.h - gh) / 2;
    int gx = (int)g->mouse_x - ox;
    int gy = (int)g->mouse_y - oy;
    if (gx < 0 || gy < 0) return false;
    int col = gx / (cg->cell + cg->gap);
    int row = gy / (cg->cell + cg->gap);
    if (col >= cg->cols || row >= rows) return false;
    if (gx - col * (cg->cell + cg->gap) >= cg->cell) return false;
    if (gy - row * (cg->cell + cg->gap) >= cg->cell) return false;
    int idx = row * cg->cols + col;
    if (idx < 0 || idx >= cg->count) return false;
    cg->last_button = e->button.button;
    Uint64 now = e->button.timestamp;
    const char *hint = SDL_GetHint(SDL_HINT_MOUSE_DOUBLE_CLICK_TIME);
    Uint64 ms = (hint && *hint) ? SDL_strtoull(hint, NULL, 10) : 500;
    Uint64 span = (ms ? ms : 500) * 1000000ULL;
    bool dbl = cg->last_click_ticks != 0 && idx == cg->last_idx
               && now >= cg->last_click_ticks && now - cg->last_click_ticks <= span;
    cg->clicks = dbl ? 2 : 1;
    cg->last_idx = idx;
    cg->last_click_ticks = now;
    cg->selected = idx;
    if (w->on_change) w->on_change(w, w->user);
    return true;
}

static void color_grid_destroy(Widget *w)
{
    ColorGrid *cg = (ColorGrid *)w;
    SDL_free(cg->colors);
}

static const WidgetClass color_grid_class = {
    "color_grid", color_grid_measure, NULL, color_grid_render, color_grid_event, color_grid_destroy
};

ColorGrid *color_grid_create(Gui *g, const char *name, const SDL_Color *colors, int count, int cols,
                             WidgetClickFn on_change, void *user)
{
    ColorGrid *cg = SDL_calloc(1, sizeof(ColorGrid));
    widget_init(&cg->base, g, &color_grid_class, name);
    cg->colors = SDL_malloc(sizeof(SDL_Color) * (size_t)(count > 0 ? count : 1));
    if (colors && count > 0) memcpy(cg->colors, colors, sizeof(SDL_Color) * (size_t)count);
    cg->count = count;
    cg->cols = cols > 0 ? cols : 1;
    cg->selected = -1;
    cg->cell = 20;
    cg->gap = 4;
    cg->base.accept_mouse = true;
    cg->base.no_clip = true;
    cg->base.on_change = on_change;
    cg->base.user = user;
    return cg;
}

void color_grid_set_selected(ColorGrid *cg, int index)
{
    if (cg) cg->selected = index;
}

static void custom_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    Custom *c = (Custom *)w;
    if (c->c_measure) c->c_measure(w, g, ow, oh);
    else { *ow = w->rect.w; *oh = w->rect.h; }
}

static void custom_layout(Widget *w, Gui *g, SDL_Rect r)
{
    Custom *c = (Custom *)w;
    if (c->c_layout) c->c_layout(w, g, r);
}

static void custom_render(Widget *w, Gui *g, SDL_Rect clip)
{
    Custom *c = (Custom *)w;
    if (c->c_render) c->c_render(w, g, clip);
}

static bool custom_event(Widget *w, Gui *g, const SDL_Event *e)
{
    Custom *c = (Custom *)w;
    if (c->c_event) return c->c_event(w, g, e);
    return false;
}

static const WidgetClass custom_class = {
    "custom", custom_measure, custom_layout, custom_render, custom_event, NULL
};

Custom *custom_create(Gui *g, const char *name, WidgetMeasureFn measure, WidgetLayoutFn layout,
                      WidgetRenderFn render, WidgetEventFn event, void *user)
{
    Custom *c = SDL_calloc(1, sizeof(Custom));
    widget_init(&c->base, g, &custom_class, name);
    c->c_measure = measure;
    c->c_layout = layout;
    c->c_render = render;
    c->c_event = event;
    c->user = user;
    c->base.accept_mouse = true;
    return c;
}

static void checkbox_measure(Widget *w, Gui *g, int *ow, int *oh)
{
    Checkbox *c = (Checkbox *)w;
    int tw = 0, th = 0;
    gui_get_text_size(g, g->font, c->label, &tw, &th);
    *ow = 18 + 6 + tw;
    *oh = th > 18 ? th : 18;
}

static void checkbox_render(Widget *w, Gui *g, SDL_Rect clip)
{
    Checkbox *c = (Checkbox *)w;
    int box = 16;
    int by = w->rect.y + (w->rect.h - box) / 2;
    SDL_Rect br = { w->rect.x, by, box, box };
    gui_draw_rect(g, br, g->theme.input_bg);
    gui_draw_frame(g, br, g->theme.border);
    SDL_Color ac = g->theme.accent;
    if (c->checked) {
        /* Clean two-stroke check mark, joined at the elbow. */
        float x0 = (float)br.x + 3.5f, y0 = (float)br.y + 8.5f;
        float x1 = (float)br.x + 6.7f, y1 = (float)br.y + 11.7f;
        float x2 = (float)br.x + 12.8f, y2 = (float)br.y + 4.9f;
        gui_thick_segment(g, x0, y0, x1, y1, 2.2f, ac);
        gui_thick_segment(g, x1, y1, x2, y2, 2.2f, ac);
        gui_fill_quad(g, x1 - 1.1f, y1 - 1.1f, x1 + 1.1f, y1 - 1.1f,
                      x1 + 1.1f, y1 + 1.1f, x1 - 1.1f, y1 + 1.1f, ac);
    }
    SDL_Rect lr = { br.x + box + 6, w->rect.y, w->rect.w - box - 6, w->rect.h };
    gui_draw_text(g, g->font, c->label ? c->label : "", lr, g->theme.text, GUI_TEXT_LEFT);
}

static bool checkbox_event(Widget *w, Gui *g, const SDL_Event *e)
{
    Checkbox *c = (Checkbox *)w;
    if (e->type == SDL_EVENT_MOUSE_BUTTON_DOWN && e->button.button == SDL_BUTTON_LEFT &&
        rect_has_point(w->rect, g->mouse_x, g->mouse_y)) {
        c->checked = !c->checked;
        if (w->on_change) w->on_change(w, w->user);
        return true;
    }
    return false;
}

static void checkbox_destroy(Widget *w)
{
    Checkbox *c = (Checkbox *)w;
    SDL_free(c->label);
}

static const WidgetClass checkbox_class = {
    "checkbox", checkbox_measure, NULL, checkbox_render, checkbox_event, checkbox_destroy
};

Checkbox *checkbox_create(Gui *g, const char *label, bool checked, WidgetClickFn on_change, void *user)
{
    Checkbox *c = SDL_calloc(1, sizeof(Checkbox));
    widget_init(&c->base, g, &checkbox_class, label);
    c->label = label ? SDL_strdup(label) : NULL;
    c->checked = checked;
    c->base.accept_mouse = true;
    c->base.on_change = on_change;
    c->base.user = user;
    return c;
}

void checkbox_set(Checkbox *c, bool checked) { if (c) c->checked = checked; }
bool checkbox_checked(Checkbox *c) { return c ? c->checked : false; }

static void dialog_render(Widget *w, Gui *g, SDL_Rect clip)
{
    SDL_Rect sh = w->rect;
    sh.x += 4;
    sh.y += 4;
    gui_draw_rect(g, sh, g->theme.shadow);
    gui_draw_rect(g, w->rect, g->theme.panel);
    gui_draw_frame(g, w->rect, g->theme.border);
    SDL_Rect tb = { w->rect.x, w->rect.y, w->rect.w, 30 };
    gui_draw_rect(g, tb, g->theme.panel_alt);
    gui_draw_rect(g, (SDL_Rect){ tb.x, tb.y + tb.h - 1, tb.w, 1 }, g->theme.border);
}

static void dialog_destroy(Widget *w)
{
    Dialog *d = (Dialog *)w;
    SDL_free(d->title);
}

static const WidgetClass dialog_class = {
    "dialog", box_measure, box_layout, dialog_render, NULL, dialog_destroy
};

Dialog *dialog_create(Gui *g, const char *title, int width, int height)
{
    Dialog *d = SDL_calloc(1, sizeof(Dialog));
    widget_init(&d->base.base, g, &dialog_class, title);
    d->title = SDL_strdup(title ? title : "");
    d->base.base.draw_bg = true;
    d->base.base.bg = g->theme.panel;
    d->base.base.border = true;
    d->base.cross = GUI_ALIGN_STRETCH;
    d->base.axis = GUI_COLUMN;
    d->base.gap = 10;
    d->base.pad_t = 0;
    d->base.pad_b = 12;
    d->base.pad_l = 12;
    d->base.pad_r = 12;

    Label *t = label_create(g, d->title);
    t->base.size_hint = 30;
    t->font = g->font_bold;
    t->has_color = true;
    t->color = g->theme.text;
    t->pad = 12;
    widget_add(&d->base.base, &t->base);

    d->content = box_create(g, "dialog_content", GUI_COLUMN);
    d->content->base.flex = 1;
    d->content->cross = GUI_ALIGN_STRETCH;
    d->content->gap = 8;
    widget_add(&d->base.base, &d->content->base);

    d->buttons = box_create(g, "dialog_buttons", GUI_ROW);
    d->buttons->base.size_hint = 40;
    d->buttons->cross = GUI_ALIGN_STRETCH;
    d->buttons->align = GUI_ALIGN_END;
    d->buttons->gap = 8;
    widget_add(&d->base.base, &d->buttons->base);

    (void)width;
    (void)height;
    return d;
}

Box *dialog_content(Dialog *d) { return d ? d->content : NULL; }

Button *dialog_add_button(Dialog *d, const char *label, WidgetClickFn on_click, void *user)
{
    if (!d) return NULL;
    Button *b = button_create(d->base.base.gui, label, on_click, user);
    b->base.draw_bg = true;
    b->base.bg = d->base.base.gui->theme.button;
    b->base.border = true;
    widget_add(&d->buttons->base, &b->base);
    return b;
}

void dialog_set_default(Dialog *d, Button *b) { if (d) d->default_button = b ? &b->base : NULL; }
void dialog_close(Dialog *d) { if (d) gui_close_dialog(d->base.base.gui); }

void gui_open_dialog(Gui *g, Widget *d, int x, int y, int w, int h)
{
    if (!g || !d) return;
    /* Opening a dialog dismisses any open toolbar/menu popup underneath it. */
    gui_close_modal(g);
    int ww = 0, wh = 0;
    gui_logical_size(g, &ww, &wh);
    g->dialog_centered = (x < 0 && y < 0);
    if (x < 0) x = (ww - w) / 2;
    if (y < 0) y = (wh - h) / 2;
    g->dialog = d;
    widget_layout(d, g, (SDL_Rect){ x, y, w, h });
    g->hovered = NULL;
}

void gui_close_dialog(Gui *g)
{
    if (!g) return;
    if (g->focused) gui_set_focus(g, NULL);
    g->dialog = NULL;
    g->captured = NULL;
}

Widget *gui_get_dialog(Gui *g) { return g ? g->dialog : NULL; }

static void gui_dialog_event(Gui *g, const SDL_Event *e)
{
    Dialog *d = (Dialog *)g->dialog;
    switch (e->type) {
        case SDL_EVENT_KEY_DOWN: {
            if (e->key.key == SDLK_ESCAPE) { gui_close_dialog(g); return; }
            bool consumed = false;
            if (g->focused) consumed = widget_dispatch_to(g->focused, g->dialog, g, e);
            if (!consumed && (e->key.key == SDLK_RETURN || e->key.key == SDLK_KP_ENTER) &&
                d->default_button && d->default_button->on_click) {
                d->default_button->on_click(d->default_button, d->default_button->user);
            }
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
            if (g->focused) widget_dispatch_to(g->focused, g->dialog, g, e);
            break;
        case SDL_EVENT_MOUSE_MOTION:
            if (g->captured) widget_dispatch_to(g->captured, g->dialog, g, e);
            else if (g->hovered) widget_dispatch_to(g->hovered, g->dialog, g, e);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            Widget *hit = widget_hit(g->dialog, g->mouse_x, g->mouse_y);
            if (hit) {
                g->captured = hit;
                Widget *ft = NULL;
                for (Widget *w = hit; w; w = w->parent) if (w->focusable) { ft = w; break; }
                if (ft) gui_set_focus(g, ft);
                widget_dispatch_to(hit, g->dialog, g, e);
            }
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (g->captured) {
                widget_dispatch_to(g->captured, g->dialog, g, e);
                g->captured = NULL;
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (g->hovered) widget_dispatch_to(g->hovered, g->dialog, g, e);
            break;
        default:
            break;
    }
}

static void gui_modal_event(Gui *g, const SDL_Event *e)
{
    switch (e->type) {
        case SDL_EVENT_KEY_DOWN:
            if (e->key.key == SDLK_ESCAPE) { gui_close_modal(g); return; }
            if (g->focused) widget_dispatch_to(g->focused, g->modal, g, e);
            break;
        case SDL_EVENT_TEXT_INPUT:
            if (g->focused) widget_dispatch_to(g->focused, g->modal, g, e);
            break;
        case SDL_EVENT_MOUSE_MOTION: {
            Widget *rh = (!g->dialog && g->root) ? widget_hit(g->root, g->mouse_x, g->mouse_y) : NULL;
            if (rh && rh->is_menu_title) {
                MenuTitle *mt = (MenuTitle *)rh;
                if (g->modal != mt->menu) {
                    gui_close_modal(g);
                if (mt->menu)
                    gui_open_modal(g, mt->menu, mt->base.base.rect.x,
                                   mt->base.base.rect.y + mt->base.base.rect.h);
                }
                g->hovered = rh;
                break;
            }
            if (g->captured) widget_dispatch_to(g->captured, g->modal, g, e);
            else if (g->hovered) widget_dispatch_to(g->hovered, g->modal, g, e);
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            if (!g->dialog && g->root) {
                Widget *rh = widget_hit(g->root, g->mouse_x, g->mouse_y);
                if (rh && rh->is_menu_title) {
                    MenuTitle *mt = (MenuTitle *)rh;
                    if (mt->menu == g->modal)
                        gui_close_modal(g);
                    else
                        gui_open_modal(g, mt->menu, rh->rect.x, rh->rect.y + rh->rect.h);
                    break;
                }
            }
            Widget *hit = g->modal ? widget_hit(g->modal, g->mouse_x, g->mouse_y) : NULL;
            if (hit) {
                g->captured = hit;
                widget_dispatch_to(hit, g->modal, g, e);
            } else {
                gui_close_modal(g);
            }
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (g->captured) {
                widget_dispatch_to(g->captured, g->modal, g, e);
                g->captured = NULL;
            } else if (g->modal) {
                Widget *hit = widget_hit(g->modal, g->mouse_x, g->mouse_y);
                if (hit && hit->on_click && hit->accept_mouse) {
                    if (hit->klass == &button_class && ((Button *)hit)->is_toggle)
                        ((Button *)hit)->selected = !((Button *)hit)->selected;
                    hit->on_click(hit, hit->user);
                    if (hit->klass == &button_class && ((Button *)hit)->dismiss_modal)
                        gui_close_modal(g);
                }
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (g->hovered) widget_dispatch_to(g->hovered, g->modal, g, e);
            break;
        default:
            break;
    }
}

void gui_handle_event(Gui *g, const SDL_Event *e)
{
    float s = gui_content_scale(g);
    if (s <= 0.0f) s = 1.0f;
    switch (e->type) {
        case SDL_EVENT_MOUSE_MOTION:
            g->mouse_x = e->motion.x / s;
            g->mouse_y = e->motion.y / s;
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            g->mouse_x = e->button.x / s;
            g->mouse_y = e->button.y / s;
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            g->mouse_x = e->wheel.mouse_x / s;
            g->mouse_y = e->wheel.mouse_y / s;
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            g->mod = e->key.mod;
            break;
        case SDL_EVENT_QUIT:
            g->running = false;
            return;
        default:
            break;
    }

    if (e->type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED ||
        e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
        e->type == SDL_EVENT_WINDOW_RESIZED) {
        gui_on_display_changed(g);
        return;
    }

    gui_track_hover(g);

    if (g->modal) {
        gui_modal_event(g, e);
        return;
    }

    if (g->dialog) {
        gui_dialog_event(g, e);
        return;
    }

    switch (e->type) {
        case SDL_EVENT_MOUSE_MOTION:
            if (g->captured) widget_dispatch_to(g->captured, NULL, g, e);
            else if (g->hovered) widget_dispatch_to(g->hovered, NULL, g, e);
            break;
        case SDL_EVENT_MOUSE_BUTTON_DOWN: {
            Widget *hit = g->root ? widget_hit(g->root, g->mouse_x, g->mouse_y) : NULL;
            if (hit) {
                g->captured = hit;
                Widget *focus_target = NULL;
                for (Widget *w = hit; w; w = w->parent) {
                    if (w->focusable) { focus_target = w; break; }
                }
                if (focus_target) {
                    gui_set_focus(g, focus_target);
                } else if (g->focused) {
                    bool inside = false;
                    for (Widget *w = g->focused; w; w = w->parent) {
                        if (w == hit) { inside = true; break; }
                    }
                    if (!inside) gui_set_focus(g, NULL);
                }
                widget_dispatch_to(hit, NULL, g, e);
            } else {
                gui_set_focus(g, NULL);
            }
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (g->captured) {
                widget_dispatch_to(g->captured, NULL, g, e);
                g->captured = NULL;
            }
            break;
        case SDL_EVENT_MOUSE_WHEEL:
            if (g->hovered) widget_dispatch_to(g->hovered, NULL, g, e);
            break;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_TEXT_INPUT:
            if (g->focused) widget_dispatch_to(g->focused, NULL, g, e);
            break;
        default:
            break;
    }
}

void gui_set_focus(Gui *g, Widget *w)
{
    if (!g || g->focused == w) return;
    if (g->focused && g->focused->klass == &text_input_class && g->window)
        SDL_StopTextInput(g->window);
    g->focused = w;
    if (w && w->klass == &text_input_class && g->window) {
        ((TextInput *)w)->blink_ms = SDL_GetTicks();
        SDL_StartTextInput(g->window);
    }
}

Widget *gui_get_focus(Gui *g) { return g ? g->focused : NULL; }
Widget *gui_get_modal(Gui *g) { return g ? g->modal : NULL; }

bool gui_is_blocked(Gui *g, float x, float y)
{
    if (!g) return false;
    if (g->dialog) return true;
    if (!g->modal) return false;
    return rect_has_point(g->modal->rect, x, y);
}

void gui_close_modal(Gui *g)
{
    if (!g) return;
    g->modal = NULL;
    g->captured = NULL;
}

void gui_open_modal(Gui *g, Widget *w, int x, int y)
{
    if (!g || !w) return;
    int mw = 0, mh = 0;
    gui_measure_widget(g, w, &mw, &mh);
    if (w->klass == &menu_class) {
        int ww = 0, wh = 0;
        gui_logical_size(g, &ww, &wh);
        int avail = wh - y - 6;
        if (avail < 40) avail = 40;
        if (mh > avail) mh = avail;
        if (x + mw > ww) x = ww - mw;
        if (x < 0) x = 0;
    }
    g->modal = w;
    widget_layout(w, g, (SDL_Rect){ x, y, mw, mh });
    g->hovered = NULL;
}

Gui *gui_create(SDL_Window *window, SDL_Renderer *renderer)
{
    Gui *g = SDL_calloc(1, sizeof(Gui));
    if (!g) return NULL;
    g->window = window;
    g->renderer = renderer;
    g->theme = gui_default_theme();
    g->running = true;
    g->layout_dirty = true;
    return g;
}

void gui_destroy(Gui *g)
{
    if (!g) return;
    if (g->root) widget_destroy(g->root);
    SDL_free(g);
}

void gui_set_fonts(Gui *g, TTF_Font *regular, TTF_Font *bold, TTF_Font *small)
{
    if (!g) return;
    g->font = regular;
    g->font_bold = bold;
    g->font_small = small;
    g->base_font_size = regular ? TTF_GetFontSize(regular) : 15.0f;
    g->base_font_bold_size = bold ? TTF_GetFontSize(bold) : 15.0f;
    g->base_font_small_size = small ? TTF_GetFontSize(small) : 12.0f;
    g->dpi_scale = 0.0f;
    g->font_scale = 0.0f;
    (void)gui_refresh_scale(g);
    g->layout_dirty = true;
}

void gui_set_root(Gui *g, Widget *root)
{
    if (!g) return;
    g->root = root;
    g->layout_dirty = true;
}

void gui_set_theme(Gui *g, GuiTheme theme) { if (g) g->theme = theme; }

void gui_quit(Gui *g) { if (g) g->running = false; }

void gui_render(Gui *g)
{
    if (!g || !g->renderer) return;
    bool scale_changed = gui_refresh_scale(g);
    int ww = 0, wh = 0;
    gui_logical_size(g, &ww, &wh);
    if (ww != g->win_w || wh != g->win_h || scale_changed) {
        bool resized = (ww != g->win_w || wh != g->win_h);
        g->win_w = ww;
        g->win_h = wh;
        if (resized)
            SDL_SetRenderLogicalPresentation(g->renderer, ww, wh, SDL_LOGICAL_PRESENTATION_STRETCH);
        g->layout_dirty = true;
        if (g->dialog && g->dialog_centered) {
            SDL_Rect r = g->dialog->rect;
            widget_layout(g->dialog, g,
                          (SDL_Rect){ (ww - r.w) / 2, (wh - r.h) / 2, r.w, r.h });
        } else if (g->dialog) {
            widget_layout(g->dialog, g, g->dialog->rect);
        }
    }
    if (g->layout_dirty && g->root) {
        widget_layout(g->root, g, (SDL_Rect){ 0, 0, ww, wh });
        g->layout_dirty = false;
    }

    SDL_SetRenderDrawBlendMode(g->renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(g->renderer, g->theme.window_bg.r, g->theme.window_bg.g,
                           g->theme.window_bg.b, g->theme.window_bg.a);
    SDL_RenderClear(g->renderer);

    if (g->root) {
        SDL_Rect full = { 0, 0, ww, wh };
        widget_render(g, g->root, full);
        if (g->dialog) {
            gui_draw_rect(g, full, (SDL_Color){ 0, 0, 0, 90 });
            widget_render(g, g->dialog, full);
        }
        if (g->modal) {
            gui_draw_rect(g, g->modal->rect, (SDL_Color){ 0, 0, 0, 30 });
            widget_render(g, g->modal, full);
        }
        render_above_overlay(g, g->root, full);
    }
    SDL_SetRenderClipRect(g->renderer, NULL);
}

GuiTheme gui_default_theme(void)
{
    GuiTheme t;
    t.window_bg = (SDL_Color){ 238, 238, 238, 255 };
    t.panel = (SDL_Color){ 248, 248, 248, 255 };
    t.panel_alt = (SDL_Color){ 232, 232, 232, 255 };
    t.border = (SDL_Color){ 200, 200, 200, 255 };
    t.text = (SDL_Color){ 32, 32, 32, 255 };
    t.text_muted = (SDL_Color){ 128, 128, 128, 255 };
    t.accent = (SDL_Color){ 0, 120, 215, 255 };
    t.button = (SDL_Color){ 250, 250, 250, 255 };
    t.button_hover = (SDL_Color){ 230, 240, 250, 255 };
    t.button_active = (SDL_Color){ 205, 225, 245, 255 };
    t.button_selected = (SDL_Color){ 204, 226, 247, 255 };
    t.input_bg = (SDL_Color){ 255, 255, 255, 255 };
    t.shadow = (SDL_Color){ 0, 0, 0, 60 };
    t.tooltip_bg = (SDL_Color){ 50, 50, 50, 255 };
    return t;
}
