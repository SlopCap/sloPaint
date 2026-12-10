#ifndef GUI_H
#define GUI_H

#include <SDL3/SDL.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <stdbool.h>

typedef struct Gui Gui;
typedef struct Widget Widget;
typedef struct WidgetClass WidgetClass;

typedef enum { GUI_ROW, GUI_COLUMN } GuiAxis;
typedef enum {
    GUI_ALIGN_START,
    GUI_ALIGN_CENTER,
    GUI_ALIGN_END,
    GUI_ALIGN_SPACE_BETWEEN,
    GUI_ALIGN_STRETCH
} GuiAlign;
typedef enum { GUI_TEXT_LEFT, GUI_TEXT_CENTER, GUI_TEXT_RIGHT } GuiTextAlign;

typedef struct GuiTheme {
    SDL_Color window_bg;
    SDL_Color panel;
    SDL_Color panel_alt;
    SDL_Color border;
    SDL_Color text;
    SDL_Color text_muted;
    SDL_Color accent;
    SDL_Color button;
    SDL_Color button_hover;
    SDL_Color button_active;
    SDL_Color button_selected;
    SDL_Color input_bg;
    SDL_Color shadow;
    SDL_Color tooltip_bg;
} GuiTheme;

typedef void (*WidgetMeasureFn)(Widget *, Gui *, int *, int *);
typedef void (*WidgetLayoutFn)(Widget *, Gui *, SDL_Rect);
typedef void (*WidgetRenderFn)(Widget *, Gui *, SDL_Rect);
typedef bool (*WidgetEventFn)(Widget *, Gui *, const SDL_Event *);
typedef void (*WidgetDestroyFn)(Widget *);
typedef void (*WidgetClickFn)(Widget *, void *);
typedef void (*IconDrawFn)(SDL_Renderer *, SDL_Rect, SDL_Color, void *);

struct WidgetClass {
    const char *name;
    WidgetMeasureFn measure;
    WidgetLayoutFn layout;
    WidgetRenderFn render;
    WidgetEventFn event;
    WidgetDestroyFn destroy;
};

struct Widget {
    const WidgetClass *klass;
    Gui *gui;
    Widget *parent;
    char *name;
    SDL_Rect rect;
    bool visible;
    bool enabled;
    bool floating;
    bool accept_mouse;
    bool focusable;
    bool is_menu_title;
    bool no_clip;
    bool above_overlay;
    int cursor_icon;
    bool pressed;
    int flex;
    int size_hint;
    int cross_hint;
    SDL_Color bg;
    bool draw_bg;
    bool border;
    Widget **children;
    int nchildren;
    int cap;
    WidgetClickFn on_click;
    WidgetClickFn on_change;
    WidgetClickFn on_submit;
    void *user;
};

struct Gui {
    SDL_Window *window;
    SDL_Renderer *renderer;
    TTF_Font *font;
    TTF_Font *font_bold;
    TTF_Font *font_small;
    GuiTheme theme;
    Widget *root;
    Widget *modal;
    Widget *dialog;
    bool dialog_centered;
    Widget *captured;
    Widget *hovered;
    Widget *focused;
    float mouse_x;
    float mouse_y;
    SDL_Keymod mod;
    bool running;
    bool layout_dirty;
    int win_w;
    int win_h;
    float ui_scale;
    float dpi_scale;
    float font_scale;
    float base_font_size;
    float base_font_bold_size;
    float base_font_small_size;
    SDL_Rect clip_stack[32];
    int clip_depth;
    void *user;
};

typedef struct Label {
    Widget base;
    char *text;
    GuiTextAlign align;
    TTF_Font *font;
    SDL_Color color;
    bool has_color;
    int pad;
} Label;

typedef struct Button {
    Widget base;
    char *text;
    char *shortcut;
    bool selected;
    bool is_toggle;
    bool dismiss_modal;
    bool show_arrow;
    bool open_on_press;
    IconDrawFn draw_icon;
    void *icon_user;
    int icon_size;
    SDL_Texture *icon_tex;
    int pad_x;
    int pad_y;
    Widget *modal_link;
} Button;

typedef struct Slider {
    Widget base;
    char *label;
    int min;
    int max;
    int value;
    int track_w;
    int label_w;
} Slider;

typedef struct TextInput {
    Widget base;
    char *buf;
    int cap;
    int len;
    int cursor;
    char *placeholder;
    int scroll;
    Uint64 blink_ms;
} TextInput;

typedef struct Box {
    Widget base;
    GuiAxis axis;
    GuiAlign align;
    GuiAlign cross;
    int gap;
    int pad_t;
    int pad_b;
    int pad_l;
    int pad_r;
} Box;

typedef struct Menu {
    Box base;
    int min_width;
    int content_h;
    int scroll;
    bool dragging;
    int drag_off;
} Menu;

typedef struct MenuBar {
    Box base;
} MenuBar;

typedef struct MenuTitle {
    Button base;
    Widget *menu;
    MenuBar *bar;
} MenuTitle;

typedef struct ColorGrid {
    Widget base;
    SDL_Color *colors;
    int count;
    int cols;
    int selected;
    int cell;
    int gap;
    int last_button;
    int clicks;
    int last_idx;
    Uint64 last_click_ticks;
} ColorGrid;

typedef struct Custom {
    Widget base;
    WidgetMeasureFn c_measure;
    WidgetLayoutFn c_layout;
    WidgetRenderFn c_render;
    WidgetEventFn c_event;
    void *user;
} Custom;

typedef struct Checkbox {
    Widget base;
    char *label;
    bool checked;
} Checkbox;

typedef struct Dialog {
    Box base;
    char *title;
    Box *content;
    Box *buttons;
    Widget *default_button;
} Dialog;

Gui *gui_create(SDL_Window *window, SDL_Renderer *renderer);
void gui_destroy(Gui *g);
void gui_set_fonts(Gui *g, TTF_Font *regular, TTF_Font *bold, TTF_Font *small);
void gui_set_root(Gui *g, Widget *root);
void gui_set_theme(Gui *g, GuiTheme theme);
GuiTheme gui_default_theme(void);

void gui_handle_event(Gui *g, const SDL_Event *e);
void gui_render(Gui *g);
void gui_invalidate(Gui *g);
void gui_on_display_changed(Gui *g);
void gui_set_focus(Gui *g, Widget *w);
void gui_close_modal(Gui *g);
void gui_open_modal(Gui *g, Widget *w, int x, int y);
Widget *gui_get_focus(Gui *g);
Widget *gui_get_modal(Gui *g);
bool gui_is_blocked(Gui *g, float x, float y);
void gui_quit(Gui *g);

Widget *widget_create(Gui *g, const WidgetClass *klass, const char *name);
void widget_destroy(Widget *w);
void widget_remove(Widget *w);
void widget_add(Widget *parent, Widget *child);
void widget_clear_children(Widget *w);
void widget_set_flex(Widget *w, int flex);
void widget_set_size_hint(Widget *w, int hint);
void widget_set_cross_hint(Widget *w, int hint);
void widget_set_bg(Widget *w, SDL_Color color);
void widget_set_visible(Widget *w, bool visible);
void widget_invalidate(Widget *w);
void gui_measure_widget(Gui *g, Widget *w, int *out_w, int *out_h);
void widget_layout(Widget *w, Gui *g, SDL_Rect rect);

void gui_draw_rect(Gui *g, SDL_Rect r, SDL_Color c);
void gui_draw_frame(Gui *g, SDL_Rect r, SDL_Color c);
void gui_draw_text(Gui *g, TTF_Font *font, const char *text, SDL_Rect r, SDL_Color c, GuiTextAlign align);
void gui_get_text_size(Gui *g, TTF_Font *font, const char *text, int *w, int *h);
void gui_push_clip(Gui *g, SDL_Rect r);
void gui_pop_clip(Gui *g);

Box *box_create(Gui *g, const char *name, GuiAxis axis);
Label *label_create(Gui *g, const char *text);
void label_set_text(Label *l, const char *text);
Button *button_create(Gui *g, const char *text, WidgetClickFn on_click, void *user);
Button *icon_button_create(Gui *g, const char *name, IconDrawFn draw, void *icon_user, int icon_size, WidgetClickFn on_click, void *user);
Slider *slider_create(Gui *g, const char *label, int min, int max, int value, WidgetClickFn on_change, void *user);
void slider_set_value(Slider *s, int value);
void slider_set_label(Slider *s, const char *label);
TextInput *text_input_create(Gui *g, const char *name, int cap, WidgetClickFn on_change, void *user);
void text_input_set(TextInput *t, const char *text);
MenuBar *menu_bar_create(Gui *g, const char *name);
void menu_bar_add(MenuBar *bar, const char *title, Menu *menu);
Menu *menu_create(Gui *g, const char *name);
void menu_set_min_width(Menu *m, int w);
Button *menu_item_create(Gui *g, const char *label, const char *shortcut, WidgetClickFn on_click, void *user);
ColorGrid *color_grid_create(Gui *g, const char *name, const SDL_Color *colors, int count, int cols, WidgetClickFn on_change, void *user);
void color_grid_set_selected(ColorGrid *cg, int index);
Custom *custom_create(Gui *g, const char *name, WidgetMeasureFn measure, WidgetLayoutFn layout, WidgetRenderFn render, WidgetEventFn event, void *user);

Checkbox *checkbox_create(Gui *g, const char *label, bool checked, WidgetClickFn on_change, void *user);
void checkbox_set(Checkbox *c, bool checked);
bool checkbox_checked(Checkbox *c);

Dialog *dialog_create(Gui *g, const char *title, int width, int height);
Box *dialog_content(Dialog *d);
Button *dialog_add_button(Dialog *d, const char *label, WidgetClickFn on_click, void *user);
void dialog_set_default(Dialog *d, Button *b);
void dialog_close(Dialog *d);
void gui_open_dialog(Gui *g, Widget *d, int x, int y, int w, int h);
void gui_close_dialog(Gui *g);
Widget *gui_get_dialog(Gui *g);

#endif
