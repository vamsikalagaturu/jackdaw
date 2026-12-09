#include "widgets.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "core/util.h"
#include "fx.h"
#include "icons.h"
#include "platform.h"
#include "rlgl.h"

static const jd_fonts *role(jd_ui *ui)
{
    return ui->active ? ui->active : &ui->fonts;
}

static jd_face *face(jd_ui *ui, int bold)
{
    return bold ? role(ui)->semibold : role(ui)->regular;
}

static Font font(jd_ui *ui, int bold, float size)
{
    return jd_font_at(face(ui, bold), size);
}

void jd_ui_use(jd_ui *ui, const jd_fonts *r)
{
    ui->active = r;
}

/* on a whole screen pixel, so glyphs rasterised for their size land texel on pixel */
static float snap(float v)
{
    float d = jd_text_density();
    return floorf(v * d + 0.5f) / d;
}

void jd_text(jd_ui *ui, const char *s, float x, float y, float size, Color c, int bold)
{
    size = jd_text_size(size);
    jd_text_draw(bold ? role(ui)->semibold : role(ui)->regular, s, (Vector2){snap(x), snap(y)}, size, c);
}

Rectangle jd_text_ink(jd_ui *ui, const char *s, float size, int bold)
{
    size = jd_text_size(size);
    Font f = font(ui, bold, size);
    float scale = size / (float)f.baseSize, x = 0;
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; s[i];) {
        int n = 0, cp = GetCodepointNext(s + i, &n);
        i += n > 0 ? n : 1;
        int g = GetGlyphIndex(f, cp);
        if (f.glyphs[g].value != cp && cp >= 0x20) {
            /* from a fallback font: its ink taken as its advance */
            float adv = jd_glyph_advance(face(ui, bold), size, cp);
            x0 = fminf(x0, x), y0 = fminf(y0, 0), x1 = fmaxf(x1, x + adv), y1 = fmaxf(y1, size);
            x += adv;
            continue;
        }
        Rectangle r = f.recs[g];
        float gx = x + (float)f.glyphs[g].offsetX * scale, gy = (float)f.glyphs[g].offsetY * scale;
        if (r.width > 0 && r.height > 0) {
            x0 = fminf(x0, gx), y0 = fminf(y0, gy);
            x1 = fmaxf(x1, gx + r.width * scale), y1 = fmaxf(y1, gy + r.height * scale);
        }
        x += (f.glyphs[g].advanceX ? (float)f.glyphs[g].advanceX : r.width) * scale;
    }
    return x1 < x0 ? (Rectangle){0} : (Rectangle){x0, y0, x1 - x0, y1 - y0};
}

float jd_text_width(jd_ui *ui, const char *s, float size, int bold)
{
    size = jd_text_size(size);
    return jd_text_measure(face(ui, bold), s, size);
}

static int utf8_prev(const char *s, int i)
{
    do i--;
    while (i > 0 && ((unsigned char)s[i] & 0xc0) == 0x80);
    return i < 0 ? 0 : i;
}

static int utf8_next(const char *s, int len, int i)
{
    do i++;
    while (i < len && ((unsigned char)s[i] & 0xc0) == 0x80);
    return i > len ? len : i;
}

void jd_text_fit(jd_ui *ui, const char *s, float x, float y, float width, float size, Color c, int bold)
{
    if (jd_text_width(ui, s, size, bold) <= width) {
        jd_text(ui, s, x, y, size, c, bold);
        return;
    }
    /* one pass over the advances: cutting a character at a time and measuring again cost a phone most of its frame */
    size = jd_text_size(size);
    float room = width - jd_text_width(ui, "...", size, bold), w = 0;
    int n = (int)strlen(s), cut = 0;
    for (int i = 0; i < n;) {
        int len;
        w += jd_glyph_advance(face(ui, bold), size, GetCodepointNext(s + i, &len));
        if (w > room) break;
        i += len;
        cut = i;
    }
    char buf[1024];
    if (cut > (int)sizeof buf - 4) cut = (int)sizeof buf - 4;
    memcpy(buf, s, (size_t)cut);
    memcpy(buf + cut, "...", 4);
    jd_text(ui, buf, x, y, size, c, bold);
}

/* room for n bytes and the terminating 0; a secret's old buffer is wiped before it is let go */
static void field_room(jd_field *f, int n)
{
    if (f->text && n < f->cap) return;
    int cap = f->cap ? f->cap : 64;
    while (cap <= n) cap *= 2;
    char *grown = jd_alloc((size_t)cap);
    if (f->text) {
        memcpy(grown, f->text, (size_t)f->len + 1);
        if (f->secret) jd_wipe(f->text, (size_t)f->cap);
        free(f->text);
    }
    f->text = grown;
    f->cap = cap;
}

void jd_field_set(jd_field *f, const char *s)
{
    int n = s ? (int)strlen(s) : 0;
    field_room(f, n);
    if (f->secret) jd_wipe(f->text, (size_t)f->cap);
    memcpy(f->text, s ? s : "", (size_t)n);
    f->text[n] = 0;
    f->len = f->cursor = n;
    f->selecting = 0;
}

void jd_field_free(jd_field *f)
{
    if (f->text && f->secret) jd_wipe(f->text, (size_t)f->cap);
    free(f->text);
    f->text = NULL;
    f->len = f->cursor = f->cap = f->selecting = f->anchor = 0;
}

static float span_width(jd_ui *ui, const char *s, int from, int to, float size);
static int word_char(char c);

int jd_click_count(void)
{
    static double last_t;
    static Vector2 last_at;
    static int clicks;
    double now = GetTime();
    Vector2 mp = GetMousePosition();
    int near = fabsf(mp.x - last_at.x) + fabsf(mp.y - last_at.y) < 6;
    clicks = now - last_t < 0.4 && near ? clicks % 3 + 1 : 1;
    last_t = now, last_at = mp;
    return clicks;
}

static int field_selection(const jd_field *f, int *from, int *to)
{
    if (!f->selecting || f->anchor == f->cursor) return 0;
    *from = f->anchor < f->cursor ? f->anchor : f->cursor;
    *to = f->anchor < f->cursor ? f->cursor : f->anchor;
    return 1;
}

/* removes the selection; 1 when there was one */
static int delete_selection(jd_field *f)
{
    int from = 0, to = 0;
    int had = field_selection(f, &from, &to);
    f->selecting = 0;
    if (!had) return 0;
    memmove(f->text + from, f->text + to, (size_t)(f->len - to + 1));
    f->len -= to - from;
    f->cursor = from;
    return 1;
}

/* the cursor moved to pos; with shift the selection follows it, else it ends */
static void field_move(jd_field *f, int pos, int shift)
{
    if (shift && !f->selecting) f->selecting = 1, f->anchor = f->cursor;
    else if (!shift) f->selecting = 0;
    f->cursor = pos;
}

static void insert(jd_field *f, const char *s, int n)
{
    delete_selection(f);
    field_room(f, f->len + n);
    memmove(f->text + f->cursor + n, f->text + f->cursor, (size_t)(f->len - f->cursor + 1));
    memcpy(f->text + f->cursor, s, (size_t)n);
    f->len += n;
    f->cursor += n;
}

static int pressed(int key)
{
    return IsKeyPressed(key) || IsKeyPressedRepeat(key);
}

void jd_field_input(jd_field *f)
{
    int ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    int shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    for (int c; (c = GetCharPressed());) {
        int n;
        const char *u = CodepointToUTF8(c, &n);
        if (c >= 0x20 && !ctrl) insert(f, u, n);
    }
    int from = 0, to = 0, sel = field_selection(f, &from, &to);
    if (ctrl && IsKeyPressed(KEY_A)) {
        f->selecting = 1, f->anchor = 0, f->cursor = f->len;
        return;
    }
    if (ctrl && (IsKeyPressed(KEY_C) || IsKeyPressed(KEY_X)) && sel && !f->secret) {
        char *copy = jd_strndup(f->text + from, (size_t)(to - from));
        SetClipboardText(copy);
        free(copy);
        if (IsKeyPressed(KEY_X)) delete_selection(f);
        return;
    }
    if (ctrl && IsKeyPressed(KEY_V)) {
        const char *clip = GetClipboardText();
        delete_selection(f);
        for (const char *p = clip; p && *p; p++)
            if ((unsigned char)*p >= 0x20) insert(f, p, 1);
    }
    if ((pressed(KEY_BACKSPACE) || pressed(KEY_DELETE)) && delete_selection(f)) return;
    if (pressed(KEY_BACKSPACE) && f->cursor > 0) {
        int start = ctrl ? 0 : utf8_prev(f->text, f->cursor);
        memmove(f->text + start, f->text + f->cursor, (size_t)(f->len - f->cursor + 1));
        f->len -= f->cursor - start;
        f->cursor = start;
    }
    if (pressed(KEY_DELETE) && f->cursor < f->len) {
        int end = utf8_next(f->text, f->len, f->cursor);
        memmove(f->text + f->cursor, f->text + end, (size_t)(f->len - end + 1));
        f->len -= end - f->cursor;
    }
    /* without shift, Left and Right end a selection at its own edge */
    if (pressed(KEY_LEFT)) field_move(f, sel && !shift ? from : utf8_prev(f->text, f->cursor), shift);
    if (pressed(KEY_RIGHT)) field_move(f, sel && !shift ? to : utf8_next(f->text, f->len, f->cursor), shift);
    if (IsKeyPressed(KEY_HOME)) field_move(f, 0, shift);
    if (IsKeyPressed(KEY_END)) field_move(f, f->len, shift);
}

/* the one text field menu: its field must be drawn every frame it stays open, or it closes */
static struct {
    jd_field *f;
    int seen;
    jd_popup pop;
} field_menu;

static struct {
    const void *field; /* the last field that reported, to notice a new one */
    int pending, have;
    Rectangle at;
    float view_h;
} follow;

void jd_follow_field(const void *field, Rectangle r)
{
    if (field != follow.field) follow.field = field, follow.pending = 1;
    follow.have = 1;
    follow.at = r;
}

void jd_follow_begin(void) { follow.have = 0; }

void jd_follow_end(float *scroll, Rectangle view)
{
    if (follow.have && (follow.pending || view.height < follow.view_h - 1)) {
        const float margin = 12;
        if (follow.at.y + follow.at.height + margin > view.y + view.height)
            *scroll += follow.at.y + follow.at.height + margin - (view.y + view.height);
        else if (follow.at.y - margin < view.y)
            *scroll -= view.y - (follow.at.y - margin);
        if (*scroll < 0) *scroll = 0;
        follow.pending = 0;
    }
    follow.view_h = view.height;
    follow.have = 0;
}

int jd_field_draw(jd_ui *ui, jd_field *f, Rectangle r, int focused)
{
    const float size = 15, pad = f->bare ? 4 : 10;
    if (focused) jd_follow_field(f, r);
    if (!f->bare) {
        DrawRectangleRounded(r, 0.2f, 6, JD_NORD1);
        DrawRectangleRoundedLinesEx(r, 0.2f, 6, 1.5f, focused ? JD_NORD8 : JD_NORD2);
    }
    /* a secret shows one '*' per character */
    char *shown = NULL;
    const char *text = jd_field_text(f);
    if (f->secret) {
        int n = 0;
        shown = jd_alloc((size_t)f->len + 1);
        for (int i = 0; i < f->len; i = utf8_next(f->text, f->len, i)) shown[n++] = '*';
        text = shown;
    }
    float ty = r.y + (r.height - size) / 2;
    jd_scissor(r.x, r.y, r.width, r.height);
    if (!f->len && f->placeholder) jd_text(ui, f->placeholder, r.x + pad, ty, size, JD_MUTED, 0);
    int cut = f->secret ? 0 : f->cursor;
    if (f->secret)
        for (int i = 0; i < f->cursor; i = utf8_next(f->text, f->len, i)) cut++;
    float cx = span_width(ui, text, 0, cut, size);
    float shift = cx > r.width - 2 * pad ? cx - (r.width - 2 * pad) : 0;
    int sf, st;
    if (focused && field_selection(f, &sf, &st)) {
        int a = sf, b = st; /* in shown's bytes: one '*' per character of a secret */
        if (f->secret) {
            a = b = 0;
            for (int i = 0; i < st; i = utf8_next(f->text, f->len, i)) a += i < sf, b++;
        }
        float xa = span_width(ui, text, 0, a, size), xb = span_width(ui, text, 0, b, size);
        DrawRectangleRec((Rectangle){r.x + pad - shift + xa, ty - 2, xb - xa, size + 4}, ColorAlpha(JD_NORD10, 0.55f));
    }
    jd_text(ui, text, r.x + pad - shift, ty, size, JD_NORD6, 0);
    if (focused && (int)(GetTime() * 2) % 2 == 0)
        DrawRectangle((int)(r.x + pad + cx - shift), (int)ty, 1, (int)size + 2, JD_NORD8);
    jd_scissor_end();
    int over = !f->inert && CheckCollisionPointRec(GetMousePosition(), r) &&
               !(field_menu.pop.open && CheckCollisionPointRec(GetMousePosition(), field_menu.pop.box));
    if (f == field_menu.f) field_menu.seen = 1;
    /* a phone's long press arrives as a right click */
    if (over && IsMouseButtonPressed(MOUSE_BUTTON_RIGHT)) {
        field_menu.f = f, field_menu.seen = 1;
        jd_popup_open(&field_menu.pop);
        free(shown);
        return 1;
    }
    /* the byte of f->text under the mouse: the character whose middle is right of it */
    static jd_field *dragging;
    int pos = 0;
    if (dragging == f || (over && IsMouseButtonPressed(MOUSE_BUTTON_LEFT))) {
        float mx = GetMousePosition().x - (r.x + pad - shift), left = 0;
        for (int i = 0, k = 0; i < f->len; k++) {
            int next = utf8_next(f->text, f->len, i);
            int si = f->secret ? k : i, sn = f->secret ? k + 1 : next;
            float right = left + span_width(ui, text, si, sn, size);
            if ((left + right) / 2 > mx) break;
            left = right;
            i = pos = next;
        }
    }
    free(shown);
    /* a press puts the cursor, a drag selects, a double press selects the word, a triple one everything */
    if (dragging == f) {
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT)) f->cursor = pos;
        else {
            dragging = NULL;
            if (f->anchor == f->cursor) f->selecting = 0;
        }
    }
    if (over && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        int clicks = jd_click_count(), a = pos, b = pos;
        if (clicks == 2 && !f->secret) {
            while (a > 0 && word_char(f->text[a - 1])) a--;
            while (b < f->len && word_char(f->text[b])) b++;
        } else if (clicks >= 2) {
            a = 0, b = f->len;
        }
        f->selecting = 1, f->anchor = a, f->cursor = b;
        dragging = clicks == 1 ? f : NULL;
        return 1;
    }
    return 0;
}

void jd_field_menu_draw(jd_ui *ui)
{
    jd_field *f = field_menu.f;
    if (!f || !field_menu.seen) {
        field_menu.f = NULL, field_menu.pop.open = 0;
        return;
    }
    field_menu.seen = 0;
    const char *clip = GetClipboardText();
    jd_popup_item items[] = {
        {"Paste", "clipboard", "Ctrl+V", !clip || !clip[0]},
        {"Copy", "copy", NULL, f->secret || !f->len},
        {"Cut", "scissors", NULL, f->secret || !f->len},
        {"Clear", "x", NULL, !f->len},
    };
    int k = jd_popup_draw(ui, &field_menu.pop, items, 4);
    if (k == 0)
        for (const char *p = clip; p && *p; p++)
            if ((unsigned char)*p >= 0x20) insert(f, p, 1);
    /* Copy and Cut take the selection when there is one, else the whole text */
    int from, to;
    if (!field_selection(f, &from, &to)) from = 0, to = f->len;
    if (k == 1 || k == 2) {
        char *copy = jd_strndup(jd_field_text(f) + from, (size_t)(to - from));
        SetClipboardText(copy);
        free(copy);
    }
    if (k == 2) {
        f->selecting = 1, f->anchor = from, f->cursor = to;
        delete_selection(f);
    }
    if (k == 3) jd_field_set(f, "");
    if (!field_menu.pop.open) field_menu.f = NULL;
}

/* width of bytes [from, to), summed per glyph so a long line costs one pass */
static float span_width(jd_ui *ui, const char *s, int from, int to, float size)
{
    size = jd_text_size(size);
    float w = 0;
    for (int i = from; i < to;) {
        int len;
        w += jd_glyph_advance(face(ui, 0), size, GetCodepointNext(s + i, &len));
        i += len;
    }
    return w;
}

int *jd_wrap(jd_ui *ui, const char *text, float width, float size, int *nlines)
{
    int len = (int)strlen(text), cap = 64, n = 0;
    int *starts = malloc(sizeof *starts * (size_t)cap);
    int start = 0;
    while (start <= len) {
        if (n == cap) starts = realloc(starts, sizeof *starts * (size_t)(cap *= 2));
        starts[n++] = start;
        int end = start;
        while (end < len && text[end] != '\n') end++;
        if (span_width(ui, text, start, end, size) <= width) {
            start = end + 1;
            continue;
        }
        int fit = start, last_space = -1;
        float w = 0, tsize = jd_text_size(size);
        while (fit < end) {
            int clen;
            w += jd_glyph_advance(face(ui, 0), tsize, GetCodepointNext(text + fit, &clen));
            if (w > width && fit > start) break;
            if (text[fit] == ' ') last_space = fit;
            fit += clen;
        }
        start = last_space > start ? last_space + 1 : fit;
    }
    *nlines = n;
    return starts;
}

void jd_text_range(jd_ui *ui, const char *text, int from, int to, float x, float y, float size, Color c, int bold)
{
    while (to > from && (text[to - 1] == '\n' || text[to - 1] == ' ' || text[to - 1] == '\r')) to--;
    if (to <= from) return;
    char stack[512], *buf = to - from < (int)sizeof stack ? stack : malloc((size_t)(to - from + 1));
    memcpy(buf, text + from, (size_t)(to - from));
    buf[to - from] = 0;
    jd_text(ui, buf, x, y, size, c, bold);
    if (buf != stack) free(buf);
}

enum { ED_SIZE = 15, ED_LINE = 21 };

void jd_editor_set(jd_editor *e, const char *s)
{
    e->len = e->cursor = 0;
    e->selecting = 0;
    if (e->text) e->text[0] = 0;
    e->wrapped_for = 0;
    if (s) jd_editor_insert(e, s, (int)strlen(s));
    e->cursor = 0;
    e->scroll = 0;
    e->changed = 0;
}

int jd_editor_selection(const jd_editor *e, int *from, int *to)
{
    if (!e->selecting || e->anchor == e->cursor) return 0;
    int a = e->anchor < e->len ? e->anchor : e->len;
    *from = a < e->cursor ? a : e->cursor;
    *to = a < e->cursor ? e->cursor : a;
    return 1;
}

void jd_editor_select_from(jd_editor *e, int anchor)
{
    e->selecting = 1;
    e->anchor = anchor;
}

void jd_editor_deselect(jd_editor *e)
{
    e->selecting = 0;
}

static void editor_delete(jd_editor *e, int from, int to);

void jd_editor_delete_range(jd_editor *e, int from, int to)
{
    e->selecting = 0;
    editor_delete(e, from, to);
}

void jd_editor_insert(jd_editor *e, const char *s, int n)
{
    int from, to;
    if (jd_editor_selection(e, &from, &to)) jd_editor_delete_range(e, from, to);
    e->selecting = 0;
    if (e->len + n + 1 > e->cap) {
        e->cap = (e->len + n + 1) * 2;
        e->text = realloc(e->text, (size_t)e->cap);
    }
    int k = 0;
    for (int i = 0; i < n; i++) k += s[i] != '\r';
    memmove(e->text + e->cursor + k, e->text + e->cursor, (size_t)(e->len - e->cursor));
    for (int i = 0, j = 0; i < n; i++)
        if (s[i] != '\r') e->text[e->cursor + j++] = s[i];
    e->len += k;
    e->cursor += k;
    e->text[e->len] = 0;
    e->wrapped_for = 0;
    e->changed = 1;
}

static void editor_delete(jd_editor *e, int from, int to)
{
    if (from >= to) return;
    memmove(e->text + from, e->text + to, (size_t)(e->len - to + 1));
    e->len -= to - from;
    e->cursor = from;
    e->wrapped_for = 0;
    e->changed = 1;
}

static int line_of(const jd_editor *e, int pos)
{
    int l = 0;
    while (l + 1 < e->nlines && e->starts[l + 1] <= pos) l++;
    return l;
}

static int line_end(const jd_editor *e, int l)
{
    int end = l + 1 < e->nlines ? e->starts[l + 1] : e->len;
    if (end > e->starts[l] && end <= e->len && (e->text[end - 1] == '\n' || (end < e->len && e->text[end - 1] == ' ')))
        end--;
    return end;
}

/* the byte in line l closest to x pixels from its start */
static int at_x(jd_ui *ui, const jd_editor *e, int l, float x)
{
    int i = e->starts[l], end = line_end(e, l);
    while (i < end) {
        int n = utf8_next(e->text, e->len, i);
        float w = span_width(ui, e->text, e->starts[l], n, ED_SIZE);
        if (w > x + (span_width(ui, e->text, i, n, ED_SIZE) / 2)) break;
        i = n;
    }
    return i;
}

int jd_editor_line_start(const jd_editor *e, int pos)
{
    while (pos > 0 && e->text[pos - 1] != '\n') pos--;
    return pos;
}

int jd_editor_line_stop(const jd_editor *e, int pos)
{
    while (pos < e->len && e->text[pos] != '\n') pos++;
    return pos;
}

static int word_char(char c)
{
    return (unsigned char)c >= 0x80 || c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z');
}

/* a cursor move; with select (Shift, or visual mode) the selection follows it, else the selection ends */
static void move_to(jd_editor *e, int pos, int select)
{
    if (select && !e->selecting) jd_editor_select_from(e, e->cursor);
    if (!select) e->selecting = 0;
    e->cursor = pos < 0 ? 0 : pos > e->len ? e->len : pos;
}

static int vertical(jd_ui *ui, jd_editor *e, int dir)
{
    if (!e->nlines) return e->cursor;
    int l = line_of(e, e->cursor), to = l + dir;
    if (to < 0 || to >= e->nlines) return e->cursor;
    return at_x(ui, e, to, span_width(ui, e->text, e->starts[l], e->cursor, ED_SIZE));
}

int jd_editor_motion(jd_ui *ui, jd_editor *e, int key, int shift, int select)
{
    if (!e->text) return 0;
    int pos = e->cursor;
    switch (key) {
    case KEY_H: case KEY_LEFT: pos = utf8_prev(e->text, pos); break;
    case KEY_L: case KEY_RIGHT: pos = utf8_next(e->text, e->len, pos); break;
    case KEY_J: case KEY_DOWN: pos = vertical(ui, e, 1); break;
    case KEY_K: case KEY_UP: pos = vertical(ui, e, -1); break;
    case KEY_W:
        while (pos < e->len && word_char(e->text[pos])) pos++;
        while (pos < e->len && !word_char(e->text[pos])) pos++;
        break;
    case KEY_B:
        while (pos > 0 && !word_char(e->text[pos - 1])) pos--;
        while (pos > 0 && word_char(e->text[pos - 1])) pos--;
        break;
    case KEY_ZERO: case KEY_HOME: pos = jd_editor_line_start(e, pos); break;
    case KEY_FOUR: /* $ */
        if (!shift) return 0;
        pos = jd_editor_line_stop(e, pos);
        break;
    case KEY_END: pos = jd_editor_line_stop(e, pos); break;
    case KEY_G: pos = shift ? e->len : 0; break;
    default: return 0;
    }
    move_to(e, pos, select);
    return 1;
}

void jd_editor_input(jd_ui *ui, jd_editor *e)
{
    int ctrl = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);
    int shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
    if (!e->text) jd_editor_insert(e, "", 0);
    for (int c; (c = GetCharPressed());) {
        int n;
        const char *u = CodepointToUTF8(c, &n);
        if (c >= 0x20 && !ctrl) jd_editor_insert(e, u, n);
    }
    int from, to, sel = jd_editor_selection(e, &from, &to);
    if (ctrl && IsKeyPressed(KEY_A)) {
        jd_editor_select_from(e, 0);
        e->cursor = e->len;
        return;
    }
    if (ctrl && (IsKeyPressed(KEY_C) || IsKeyPressed(KEY_X)) && sel) {
        char *copy = malloc((size_t)(to - from + 1));
        memcpy(copy, e->text + from, (size_t)(to - from));
        copy[to - from] = 0;
        SetClipboardText(copy);
        free(copy);
        if (IsKeyPressed(KEY_X)) jd_editor_delete_range(e, from, to);
        return;
    }
    if (ctrl && IsKeyPressed(KEY_V)) {
        const char *clip = GetClipboardText();
        if (clip) jd_editor_insert(e, clip, (int)strlen(clip));
    }
    if (pressed(KEY_ENTER) && !ctrl) jd_editor_insert(e, "\n", 1);
    if (pressed(KEY_BACKSPACE) || pressed(KEY_DELETE)) {
        if (sel) jd_editor_delete_range(e, from, to);
        else if (pressed(KEY_BACKSPACE) && e->cursor > 0) editor_delete(e, utf8_prev(e->text, e->cursor), e->cursor);
        else if (pressed(KEY_DELETE) && e->cursor < e->len) editor_delete(e, e->cursor, utf8_next(e->text, e->len, e->cursor));
    }
    int moves[] = {KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN};
    for (int i = 0; i < 4; i++)
        if (pressed(moves[i])) {
            int pos = i == 0 ? utf8_prev(e->text, e->cursor) : i == 1 ? utf8_next(e->text, e->len, e->cursor)
                                                                     : vertical(ui, e, i == 2 ? -1 : 1);
            /* without Shift, Left and Right first close a selection at its edge */
            if (sel && !shift && i < 2) pos = i == 0 ? from : to;
            move_to(e, pos, shift);
        }
    if (IsKeyPressed(KEY_HOME) && e->nlines) move_to(e, ctrl ? 0 : e->starts[line_of(e, e->cursor)], shift);
    if (IsKeyPressed(KEY_END) && e->nlines) move_to(e, ctrl ? e->len : line_end(e, line_of(e, e->cursor)), shift);
}

int jd_editor_draw(jd_ui *ui, jd_editor *e, Rectangle r, int focused)
{
    const float pad = 10;
    if (!e->text) jd_editor_insert(e, "", 0), e->changed = 0;
    float w = r.width - 2 * pad;
    if (e->wrapped_for != w) {
        free(e->starts);
        e->starts = jd_wrap(ui, e->text, w, ED_SIZE, &e->nlines);
        e->wrapped_for = w;
    }
    int cl = line_of(e, e->cursor);
    float cy = (float)cl * ED_LINE;
    /* only once the cursor moved, the focus came or the box got shorter, so the wheel can scroll away from it */
    if (focused && (e->cursor != e->drawn_cursor || r.height < e->drawn_h - 1)) {
        if (cy < e->scroll) e->scroll = cy;
        if (cy + ED_LINE > e->scroll + r.height - 2 * pad) e->scroll = cy + ED_LINE - (r.height - 2 * pad);
    }
    e->drawn_cursor = focused ? e->cursor : -1;
    e->drawn_h = r.height;
    if (focused) jd_follow_field(e, (Rectangle){r.x, r.y + pad + cy - e->scroll, r.width, ED_LINE});
    int hover = CheckCollisionPointRec(GetMousePosition(), r);
    if (hover) {
        e->scroll -= jd_wheel_y(ED_LINE * 3);
        float max = (float)e->nlines * ED_LINE - (r.height - 2 * pad);
        if (e->scroll > max) e->scroll = max;
        if (e->scroll < 0) e->scroll = 0;
    }
    DrawRectangleRounded(r, 0.02f, 6, JD_NORD1);
    DrawRectangleRoundedLinesEx(r, 0.02f, 6, 1.5f, focused ? JD_NORD8 : JD_NORD2);
    jd_scissor(r.x, r.y, r.width, r.height);
    int sf, st, sel = jd_editor_selection(e, &sf, &st);
    for (int l = 0; l < e->nlines; l++) {
        float y = r.y + pad + (float)l * ED_LINE - e->scroll;
        if (y + ED_LINE < r.y || y > r.y + r.height) continue;
        int ls = e->starts[l], le = l + 1 < e->nlines ? e->starts[l + 1] : e->len;
        if (sel && sf < le + (l + 1 == e->nlines) && st > ls) {
            int a = sf > ls ? sf : ls, b = st < le ? st : le;
            float x0 = span_width(ui, e->text, ls, a, ED_SIZE), x1 = span_width(ui, e->text, ls, b, ED_SIZE);
            if (st > b || x1 - x0 < 4) x1 += 6; /* the selection runs on past the line's end */
            DrawRectangleV((Vector2){r.x + pad + x0, y + ED_SIZE * 0.5f - ED_SIZE * 0.625f}, (Vector2){x1 - x0, ED_SIZE * 1.25f},
                           ColorAlpha(JD_NORD10, 0.55f));
        }
        /* a quote wrapped onto more rows keeps the quote colour: what counts is where its line starts */
        int src = ls;
        while (src > 0 && e->text[src - 1] != '\n') src--;
        jd_text_range(ui, e->text, ls, le, r.x + pad, y, ED_SIZE, e->text[src] == '>' ? JD_NORD9 : JD_NORD6, 0);
    }
    if (focused && (int)(GetTime() * 2) % 2 == 0) {
        float cx = span_width(ui, e->text, e->starts[cl], e->cursor, ED_SIZE);
        DrawRectangle((int)(r.x + pad + cx), (int)(r.y + pad + cy - e->scroll), 1, ED_SIZE + 2, JD_NORD8);
    }
    jd_scissor_end();
    jd_scrollbar(r, (float)e->nlines * ED_LINE + 2 * pad, &e->scroll);
    int click = hover && !e->inert && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && GetMousePosition().x < r.x + r.width - 12;
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT) && e->dragging) {
        e->dragging = 0;
        if (e->anchor == e->cursor) e->selecting = 0;
    }
    if ((click || e->dragging) && e->nlines) {
        /* a press puts the cursor (Shift+click selects up to it); dragging selects */
        Vector2 m = GetMousePosition();
        int l = (int)((m.y - r.y - pad + e->scroll) / ED_LINE);
        if (l < 0) l = 0;
        if (l >= e->nlines) l = e->nlines - 1;
        int pos = at_x(ui, e, l, m.x - r.x - pad);
        int shift = IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT);
        int clicks = click && !shift ? jd_click_count() : 1;
        if (clicks > 1) {
            /* a double press selects the word, a triple one the line (up to its line breaks) */
            int a = pos, b = pos;
            if (clicks == 2) {
                while (a > 0 && word_char(e->text[a - 1])) a--;
                while (b < e->len && word_char(e->text[b])) b++;
            } else {
                while (a > 0 && e->text[a - 1] != '\n') a--;
                while (b < e->len && e->text[b] != '\n') b++;
            }
            jd_editor_select_from(e, a);
            e->cursor = b;
            e->dragging = 0;
            return click;
        }
        if (click) {
            if (shift && !e->selecting) jd_editor_select_from(e, e->cursor);
            else if (!shift) jd_editor_select_from(e, pos);
            e->dragging = 1;
        }
        e->cursor = pos;
    }
    return click;
}

void jd_editor_free(jd_editor *e)
{
    free(e->text), free(e->starts);
    *e = (jd_editor){0};
}

static int touch_ui;

void jd_set_touch(int touch) { touch_ui = touch; }

/* What floats over the page (toasts, the search results) is drawn after it, and the page takes its clicks in the same
   frame: each records its box, and the page's widgets leave the mouse alone over the ones drawn last frame. */
enum { MAX_COVERS = 8 };
static Rectangle covers[2][MAX_COVERS];
static int ncovers[2], covers_now;

void jd_cover(Rectangle r)
{
    if (ncovers[covers_now] < MAX_COVERS) covers[covers_now][ncovers[covers_now]++] = r;
}

int jd_covered(void)
{
    int last = !covers_now;
    for (int i = 0; i < ncovers[last]; i++)
        if (CheckCollisionPointRec(GetMousePosition(), covers[last][i])) return 1;
    return 0;
}

void jd_cover_frame(void)
{
    covers_now = !covers_now;
    ncovers[covers_now] = 0;
}

static int ctrl_held(void)
{
    return !touch_ui && (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL));
}

/* Ctrl + wheel: a magnifier around the pointer while Ctrl is held (the wheel scrolls nothing then); letting go of
   Ctrl glides back. Text is rasterised at the wheel's step (1.25^k, to 5) at or above the enlargement, so it is
   only ever drawn a little smaller than rasterised, never stretched, and each step's glyphs are reused; rasterising
   only once the glide stopped showed blurred text that sharpened with a jump. */
static RenderTexture2D shot;
static int shoot;

void jd_magnifier_frame(void)
{
    static float want = 1, now = 1, settled = 1;
    if (ctrl_held()) {
        float wheel = GetMouseWheelMove();
        if (wheel != 0) want = fminf(5, fmaxf(1, want * powf(1.25f, wheel)));
    } else {
        want = 1;
    }
    /* the frame the magnification starts on is still drawn as laid out, for jd_magnifier_draw to take as its picture */
    if (now == 1 && want > 1 && !shot.id && !shoot) {
        shoot = 1;
        return;
    }
    now += (want - now) * (1 - expf(-GetFrameTime() / 0.06f));
    if (fabsf(now - want) < 0.003f) now = want;
    float sharp = 1;
    while (sharp < now - 0.003f) sharp *= 1.25f;
    if (sharp > 5) sharp = 5;
    if (sharp != settled) jd_text_magnify(settled = sharp);
    jd_magnify(now);
}

/* the window as drawn, copied on the GPU, mipmapped so it shrinks into the box without shimmering */
static void take_shot(void)
{
    int w = GetRenderWidth(), h = GetRenderHeight();
    shot = LoadRenderTexture(w, h);
    rlDrawRenderBatchActive();
    rlBindFramebuffer(RL_READ_FRAMEBUFFER, 0);
    rlBindFramebuffer(RL_DRAW_FRAMEBUFFER, shot.id);
    rlBlitFramebuffer(0, 0, w, h, 0, 0, w, h, 0x00004000); /* GL_COLOR_BUFFER_BIT */
    rlDisableFramebuffer();
    GenTextureMipmaps(&shot.texture);
    SetTextureFilter(shot.texture, TEXTURE_FILTER_TRILINEAR);
}

void jd_magnifier_draw(void)
{
    if (shoot) {
        shoot = 0;
        take_shot();
        return;
    }
    Vector2 at;
    float m = jd_magnified(&at);
    if (m <= 1) {
        if (shot.id) UnloadRenderTexture(shot), shot = (RenderTexture2D){0};
        return;
    }
    float fade = fminf(1, (m - 1) / 0.25f), s = jd_scale;
    float lw = jd_screen_w(), lh = jd_screen_h();
    float bw = 220, bh = bw * lh / lw, gap = 16;
    Rectangle box = {lw - bw - gap, lh - bh - gap, bw, bh};
    /* it would hide what is magnified with the pointer over its corner: it moves to the other one */
    if (at.x > box.x - gap && at.y > box.y - gap) box.x = gap;
    float k = bw / lw;
    Rectangle seen = {box.x + at.x * (1 - 1 / m) * k, box.y + at.y * (1 - 1 / m) * k, bw / m, bh / m};
    box = (Rectangle){box.x * s, box.y * s, box.width * s, box.height * s};
    seen = (Rectangle){seen.x * s, seen.y * s, seen.width * s, seen.height * s};
    DrawRectangleRec(box, ColorAlpha(JD_NORD1, fade));
    if (shot.id) {
        Texture2D t = shot.texture;
        DrawTexturePro(t, (Rectangle){0, 0, (float)t.width, -(float)t.height}, box, (Vector2){0}, 0, ColorAlpha(WHITE, fade));
    }
    DrawRectangleLinesEx(box, s, ColorAlpha(JD_NORD3, fade));
    DrawRectangleRec(seen, ColorAlpha(JD_NORD8, 0.15f * fade));
    DrawRectangleLinesEx(seen, 1.5f * s, ColorAlpha(JD_NORD8, fade));
}

float jd_wheel_y(float notch)
{
    float dx, dy;
    if (plat_scroll(&dx, &dy)) return dy;
    if (ctrl_held()) return 0;
    return GetMouseWheelMove() * notch;
}

float jd_wheel_x(float notch)
{
    float dx, dy;
    if (plat_scroll(&dx, &dy)) return dx;
    if (ctrl_held()) return 0;
    Vector2 m = GetMouseWheelMoveV();
    return (fabsf(m.x) > fabsf(m.y) ? m.x : m.y) * notch;
}

void jd_scrollbar(Rectangle view, float content, float *scroll)
{
    /* the scroll position being dragged, and where in the thumb it was grabbed */
    static float *dragging;
    static float grab;
    float max = content - view.height;
    if (max <= 0) {
        *scroll = 0;
        if (dragging == scroll) dragging = NULL;
        return;
    }
    if (*scroll > max) *scroll = max;
    if (*scroll < 0) *scroll = 0;
    Rectangle track = {view.x + view.width - 10, view.y + 2, 8, view.height - 4};
    float th = track.height * view.height / content;
    if (th < 32) th = 32;
    float ty = track.y + (track.height - th) * (*scroll / max);
    Rectangle thumb = {track.x, ty, track.width, th};
    Vector2 m = GetMousePosition();
    int near = CheckCollisionPointRec(m, (Rectangle){track.x - 4, track.y, track.width + 6, track.height});
    /* a touch screen's pointer stays where the last finger was: no hover, and a swipe starting at the edge must not
       page */
    int over = near && !touch_ui;
    if (near && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
        if (CheckCollisionPointRec(m, thumb)) {
            dragging = scroll;
            grab = m.y - ty;
        } else if (!touch_ui) {
            *scroll += (m.y < ty ? -1 : 1) * view.height * 0.9f;
        }
    }
    if (dragging == scroll) {
        if (IsMouseButtonDown(MOUSE_BUTTON_LEFT)) *scroll = (m.y - grab - track.y) / (track.height - th) * max;
        else dragging = NULL;
    }
    if (*scroll > max) *scroll = max;
    if (*scroll < 0) *scroll = 0;
    ty = track.y + (track.height - th) * (*scroll / max);
    Color c = dragging == scroll ? JD_NORD8 : over ? JD_NORD4 : JD_NORD3;
    DrawRectangleRounded((Rectangle){track.x + (over || dragging == scroll ? 0 : 2), ty,
                                     over || dragging == scroll ? 8 : 4, th}, 1, 6, ColorAlpha(c, 0.85f));
}

/* Buttons and switches in motion (fx_enabled): the hover colour eases in and out, a held button sinks a little, a
   click sends a ripple out from where it landed, a switch's knob slides. Immediate-mode widgets keep no state, so
   it is kept here by the widget's rectangle, for the few dozen on screen; one that moves just starts afresh. */
typedef struct {
    Rectangle r;
    double seen, ripple_at;
    float hover, sink, knob;
    Vector2 ripple;
    int held;
} motion;

static motion *motion_of(Rectangle r, float knob)
{
    static motion all[48];
    double now = GetTime();
    motion *oldest = &all[0];
    for (int i = 0; i < 48; i++) {
        motion *m = &all[i];
        if (m->r.x == r.x && m->r.y == r.y && m->r.width == r.width && m->r.height == r.height && now - m->seen < 0.5) {
            m->seen = now;
            return m;
        }
        if (m->seen < oldest->seen) oldest = m;
    }
    *oldest = (motion){.r = r, .seen = now, .knob = knob};
    return oldest;
}

static float ease_to(float from, float to, float tau)
{
    return from + (to - from) * (1 - expf(-GetFrameTime() / tau));
}

int jd_switch(jd_ui *ui, float x, float y, int on)
{
    Rectangle r = {x, y, 42, 24};
    int hover = CheckCollisionPointRec(GetMousePosition(), r) && !jd_covered();
    float k = (float)on;
    Color off_bg = hover ? JD_NORD3 : JD_NORD2;
    if (fx_enabled()) {
        motion *m = motion_of(r, (float)on);
        m->knob = ease_to(m->knob, (float)on, 0.05f);
        k = m->knob;
        m->hover = ease_to(m->hover, (float)hover, 0.06f);
        off_bg = ColorLerp(JD_NORD2, JD_NORD3, m->hover);
    }
    DrawRectangleRounded(r, 1, 12, ColorLerp(off_bg, JD_NORD10, k));
    DrawCircleV((Vector2){x + 12 + 18 * k, y + 12}, 9, ColorLerp(JD_NORD4, JD_ON_ACCENT, k));
    return hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
}

int jd_segmented(jd_ui *ui, float x, float y, const char *const *labels, int n, int selected)
{
    float total = 0, widths[8];
    for (int i = 0; i < n && i < 8; i++) total += widths[i] = jd_text_width(ui, labels[i], 13, 1) + 28;
    Rectangle all = {x, y, total + 4, 32};
    DrawRectangleRounded(all, 0.3f, 6, JD_NORD1);
    DrawRectangleRoundedLinesEx(all, 0.3f, 6, 1, JD_NORD2);
    int picked = selected;
    float cx = x + 2;
    for (int i = 0; i < n && i < 8; i++) {
        Rectangle seg = {cx, y + 2, widths[i], 28};
        int hover = CheckCollisionPointRec(GetMousePosition(), seg) && !jd_covered();
        if (i == selected) DrawRectangleRounded(seg, 0.3f, 6, JD_NORD10);
        else if (hover) DrawRectangleRounded(seg, 0.3f, 6, JD_NORD2);
        jd_text(ui, labels[i], cx + 14, y + 9, 13, i == selected ? JD_ON_ACCENT : JD_NORD6, 1);
        if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) picked = i;
        cx += widths[i];
    }
    return picked;
}

/* a press on r starts its ripple and holds it down; the hover and the sink ease toward where they are going */
static motion *press_motion(Rectangle r, int hover, int on)
{
    motion *m = motion_of(r, 0);
    if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) m->held = 1, m->ripple_at = GetTime(), m->ripple = GetMousePosition();
    if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) m->held = 0;
    m->hover = ease_to(m->hover, hover || on ? 1.0f : 0.0f, 0.07f);
    m->sink = ease_to(m->sink, m->held && hover ? 1.0f : 0.0f, 0.04f);
    return m;
}

static void ripple(motion *m, Rectangle face, Color c)
{
    float u = (float)(GetTime() - m->ripple_at) / 0.45f;
    if (u >= 1) return;
    float reach = hypotf(face.width, face.height) * (1 - (1 - u) * (1 - u));
    jd_scissor(face.x, face.y, face.width, face.height);
    DrawCircleV(m->ripple, reach, ColorAlpha(c, 0.25f * (1 - u)));
    jd_scissor_end();
}

float jd_tap_face(Rectangle r, int hover, int on, float roundness)
{
    hover = hover && !jd_covered();
    if (!fx_enabled()) {
        if (hover || on) DrawRectangleRounded(r, roundness, 6, JD_NORD2);
        return hover ? 1 : 0;
    }
    motion *m = press_motion(r, hover, on);
    float in = roundf(1.2f * m->sink);
    Rectangle face = {r.x + in, r.y + in, r.width - 2 * in, r.height - 2 * in};
    if (m->hover > 0.01f) DrawRectangleRounded(face, roundness, 6, ColorAlpha(JD_NORD2, m->hover));
    ripple(m, face, JD_NORD8);
    return m->hover;
}

void jd_tap_icon(const char *icon, Rectangle r, float size, float hover, Color rest, Color lit)
{
    float s = size * (1 + 0.1f * hover);
    jd_icon(icon, r.x + (r.width - s) / 2, r.y + (r.height - s) / 2, s, ColorLerp(rest, lit, hover));
}

int jd_icon_button(jd_ui *ui, const char *icon, const char *label, Rectangle r, int primary)
{
    int hover = CheckCollisionPointRec(GetMousePosition(), r) && !jd_covered();
    int clicked = hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT);
    Color base = primary ? JD_NORD10 : JD_NORD2, lit = primary ? ColorBrightness(JD_NORD10, 0.14f) : JD_NORD3;
    Color fg = primary ? JD_ON_ACCENT : JD_NORD6;
    Rectangle face = r;
    if (fx_enabled()) {
        /* raised: a soft shadow under it, a lit top edge; hovered it rises onto a deeper shadow, pressed it sinks */
        motion *m = press_motion(r, hover, 0);
        /* whole pixels: the label is drawn snapped to them, so a fraction would move the face ahead of it */
        float rise = m->hover * (1 - m->sink), in = roundf(1.2f * m->sink);
        face = (Rectangle){r.x + in, r.y + in - roundf(1.2f * rise), r.width - 2 * in, r.height - 2 * in};
        fx_shadow(face, 0.2f, 0.05f + 0.12f * rise, primary ? 0.9f + 0.5f * rise : 0.5f + 0.4f * rise);
        DrawRectangleRounded(face, 0.2f, 6, ColorLerp(base, lit, m->hover));
        float rad = fminf(face.width, face.height) * 0.1f;
        DrawLineEx((Vector2){face.x + rad + 1, face.y + 1}, (Vector2){face.x + face.width - rad - 1, face.y + 1}, 1,
                   ColorAlpha(WHITE, primary ? 0.22f + 0.1f * m->hover : 0.07f + 0.05f * m->hover));
        if (!primary) DrawRectangleRoundedLinesEx(face, 0.2f, 6, 1, ColorLerp(JD_NORD3, JD_NORD8, 0.45f * m->hover));
        ripple(m, face, fg);
    } else {
        DrawRectangleRounded(r, 0.2f, 6, hover ? lit : base);
    }
    const float size = 15, isz = 16, gap = label && icon ? 8 : 0;
    float w = (label ? jd_text_width(ui, label, size, 1) : 0) + (icon ? isz + gap : 0);
    float x = face.x + (face.width - w) / 2;
    if (icon) {
        jd_icon(icon, x, face.y + (face.height - isz) / 2, isz, fg);
        x += isz + gap;
    }
    if (label) jd_text(ui, label, x, face.y + (face.height - size) / 2, size, fg, 1);
    return clicked;
}

int jd_button(jd_ui *ui, const char *label, Rectangle r, int primary)
{
    return jd_icon_button(ui, NULL, label, r, primary);
}

int jd_key_went_down(void)
{
    for (int k = KEY_SPACE; k <= KEY_KP_EQUAL; k++) {
        if (k >= KEY_LEFT_SHIFT && k <= KEY_RIGHT_SUPER) continue;
        if (IsKeyPressed(k)) return 1;
    }
    return 0;
}

static char tip_text[256];
static Vector2 tip_at;

void jd_tooltip(const char *text, float x, float y)
{
    snprintf(tip_text, sizeof tip_text, "%s", text ? text : "");
    tip_at = (Vector2){x, y};
}

void jd_tooltip_draw(jd_ui *ui)
{
    if (!tip_text[0]) return;
    float tw = jd_text_width(ui, tip_text, 12, 0) + 16, x = tip_at.x;
    if (x + tw > jd_screen_w() - 4) x = jd_screen_w() - tw - 4;
    DrawRectangleRounded((Rectangle){x, tip_at.y, tw, 24}, 0.3f, 6, JD_NORD3);
    jd_text(ui, tip_text, x + 8, tip_at.y + 6, 12, JD_NORD6, 0);
    tip_text[0] = 0;
}

void jd_popup_open(jd_popup *p)
{
    p->open = 1;
    p->at = GetMousePosition();
    p->box = (Rectangle){0};
}

int jd_popup_draw(jd_ui *ui, jd_popup *p, const jd_popup_item *items, int n)
{
    if (!p->open) {
        p->box = (Rectangle){0};
        return -1;
    }
    float h = 8, w = 240;
    for (int i = 0; i < n; i++) {
        h += items[i].label ? 30 : 9;
        /* as wide as its longest row: icon, label, then its keys apart from it */
        float need = items[i].label ? 8 + 34 + jd_text_width(ui, items[i].label, 14, 0) + 16 : 0;
        if (items[i].label && items[i].keys && !ui->touch) need += jd_text_width(ui, items[i].keys, 12, 0) + 20;
        if (need > w) w = need;
    }
    if (w > jd_screen_w() - 8) w = jd_screen_w() - 8;
    float x = p->at.x, y = p->at.y;
    if (x + w > jd_screen_w() - 4) x = jd_screen_w() - w - 4;
    if (y + h > jd_screen_h() - 4) y = jd_screen_h() - h - 4;
    Rectangle box = {x, y, w, h};
    p->box = box;
    /* the page drawn before it takes no tap meant for it (a phone's tap lands when the finger lifts, in one frame) */
    jd_cover(box);
    DrawRectangleRounded((Rectangle){x + 3, y + 4, w, h}, 0.04f, 6, ColorAlpha(BLACK, 0.25f));
    DrawRectangleRounded(box, 0.04f, 6, JD_NORD1);
    DrawRectangleRoundedLinesEx(box, 0.04f, 6, 1, JD_NORD2);
    float yy = y + 4;
    int chosen = -1;
    for (int i = 0; i < n; i++) {
        if (!items[i].label) {
            DrawRectangle((int)x + 8, (int)yy + 4, (int)w - 16, 1, JD_NORD2);
            yy += 9;
            continue;
        }
        Rectangle row = {x + 4, yy, w - 8, 28};
        int hover = !items[i].disabled && CheckCollisionPointRec(GetMousePosition(), row);
        Color fg = items[i].disabled ? JD_MUTED : JD_NORD6;
        if (hover) DrawRectangleRounded(row, 0.2f, 6, JD_NORD2);
        if (items[i].icon) jd_icon(items[i].icon, row.x + 8, yy + 6, 16, items[i].disabled ? JD_MUTED : hover ? JD_NORD8 : JD_NORD4);
        /* the label stops short of the keys on a screen too narrow for both */
        float kw = items[i].keys && !ui->touch ? jd_text_width(ui, items[i].keys, 12, 0) : 0;
        jd_text_fit(ui, items[i].label, row.x + 34, yy + 7, row.width - 34 - 8 - (kw ? kw + 20 : 0), 14, fg, 0);
        if (kw) jd_text(ui, items[i].keys, row.x + row.width - kw - 8, yy + 8, 12, JD_MUTED, 0);
        if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) chosen = i;
        yy += 30;
    }
    int outside = !CheckCollisionPointRec(GetMousePosition(), box);
    if (chosen >= 0 || IsKeyPressed(KEY_ESCAPE) ||
        (outside && (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) || IsMouseButtonPressed(MOUSE_BUTTON_RIGHT))))
        p->open = 0;
    return chosen;
}
