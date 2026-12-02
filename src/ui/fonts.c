#ifndef __ANDROID__
#include <fontconfig/fontconfig.h>
#endif
#include <fcntl.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "theme.h"
#include "platform.h"
#include "rlgl.h"

/* raylib's copy of stb_truetype is static to it; its directory is not on the include path, where its Windows
   dirent.h would stand in for the system's */
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "../../thirdparty/raylib/src/external/stb_truetype.h"
#pragma GCC diagnostic pop

extern const unsigned char jd_font_regular[], jd_font_semibold[];
extern const int jd_font_regular_size, jd_font_semibold_size;

/* Latin, Greek, Cyrillic, punctuation, currency, and the symbols block (arrows, circled letters such as the
   university lists' "Ⓘ", checks, stars); a codepoint the font file lacks costs nothing */
static const int ranges[][2] = {
    {0x20, 0x7e}, {0xa0, 0x24f}, {0x370, 0x3ff}, {0x400, 0x4ff}, {0x1e00, 0x1eff}, {0x2000, 0x20bf},
    {0x2100, 0x27ff}, {0xfeff, 0xfeff}, {0xfffd, 0xfffd},
};

/* Unicode's spaces (Zs) other than U+0020, and its invisible characters: format (Cf), the soft hyphen, the grapheme
   joiner, variation selectors, the object replacement. Mail pads its preview text with them (U+2007, U+200C,
   U+FEFF...); raylib keeps no glyph for what the font file lacks (Inter has no U+200C), and draws its '?' for it. */
static const int blanks[][2] = {
    {0xad, 0xad},       {0x34f, 0x34f},     {0x180e, 0x180e}, {0x2000, 0x200f}, {0x2028, 0x202f},
    {0x205f, 0x206f},   {0xfe00, 0xfe0f},   {0xfeff, 0xfeff}, {0xfffc, 0xfffc},
};

static int is_space(int cp)
{
    return (cp >= 0x2000 && cp <= 0x200a) || cp == 0x202f || cp == 0x205f;
}

/* those glyphs as a space's width without ink, and as nothing; added where the font has none */
static void blank_glyphs(Font *font)
{
    int space = GetGlyphIndex(*font, ' ');
    float space_w = (float)font->glyphs[space].advanceX;
    for (size_t r = 0; r < sizeof blanks / sizeof *blanks; r++)
        for (int cp = blanks[r][0]; cp <= blanks[r][1]; cp++) {
            int i = 0;
            while (i < font->glyphCount && font->glyphs[i].value != cp) i++;
            if (i == font->glyphCount) {
                font->glyphs = RL_REALLOC(font->glyphs, sizeof *font->glyphs * (size_t)(i + 1));
                font->recs = RL_REALLOC(font->recs, sizeof *font->recs * (size_t)(i + 1));
                font->glyphs[i] = (GlyphInfo){.value = cp};
                font->glyphCount++;
            }
            font->glyphs[i].advanceX = is_space(cp) ? (int)space_w : 0;
            font->glyphs[i].offsetX = font->glyphs[i].offsetY = 0;
            font->recs[i] = (Rectangle){0};
        }
}

static int *codepoints(int *n)
{
    static int *cps, count;
    if (!cps) {
        for (size_t i = 0; i < sizeof ranges / sizeof *ranges; i++) count += ranges[i][1] - ranges[i][0] + 1;
        cps = malloc(sizeof *cps * (size_t)count);
        int k = 0;
        for (size_t i = 0; i < sizeof ranges / sizeof *ranges; i++)
            for (int c = ranges[i][0]; c <= ranges[i][1]; c++) cps[k++] = c;
    }
    *n = count;
    return cps;
}

/* rasterised per pixel size: glyphs scaled from one large atlas came out thin and soft at reading sizes */
struct jd_face {
    unsigned char *data; /* the font file; NULL for the built-in Inter, whose bytes are embedded */
    const unsigned char *bytes;
    int len;
    size_t mapped; /* a fallback's file, mmap()ed: its length */
    char ext[8];
    int asc, desc, upem; /* hhea ascender and descender, head unitsPerEm; upem 0 until read */
    int color;           /* color bitmaps (CBDT), no outlines */
    struct {
        int px;
        Font font;
    } *sizes;
    int nsizes;
};

/* ---- the font file's own tables (OpenType: https://learn.microsoft.com/typography/opentype/spec/) ---- */

static unsigned be16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t be32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

/* a table of the font, or of a collection's (TTC) first font, which is the one raylib reads */
static const unsigned char *sfnt_table(const jd_face *f, const char *tag, size_t *tlen)
{
    const unsigned char *d = f->bytes;
    size_t len = (size_t)f->len, base = 0;
    if (len >= 16 && !memcmp(d, "ttcf", 4)) base = be32(d + 12);
    if (base + 12 > len) return NULL;
    unsigned n = be16(d + base + 4);
    for (unsigned i = 0; i < n && base + 12 + 16 * (i + 1) <= len; i++) {
        const unsigned char *r = d + base + 12 + 16 * i;
        if (memcmp(r, tag, 4) != 0) continue;
        size_t off = be32(r + 8), l = be32(r + 12);
        if (off > len || l > len - off) return NULL;
        *tlen = l;
        return d + off;
    }
    return NULL;
}

static int sfnt_has(const jd_face *f, const char *tag)
{
    size_t n;
    return sfnt_table(f, tag, &n) != NULL;
}

/* the glyph cmap gives cp (format 12, else 4, of a Unicode subtable); 0 when the font has none */
static int sfnt_glyph(const jd_face *f, int cp)
{
    size_t n;
    const unsigned char *t = sfnt_table(f, "cmap", &n), *best = NULL;
    if (!t || n < 4) return 0;
    const unsigned char *end = t + n;
    unsigned fmt = 0;
    for (unsigned i = 0, subs = be16(t + 2); i < subs && 4 + 8 * (i + 1) <= n; i++) {
        const unsigned char *e = t + 4 + 8 * i;
        unsigned plat = be16(e), enc = be16(e + 2);
        uint32_t off = be32(e + 4);
        if (!(plat == 0 || (plat == 3 && (enc == 1 || enc == 10))) || off + 4 > n) continue;
        unsigned f2 = be16(t + off);
        if (f2 == 12 || (f2 == 4 && fmt != 12)) best = t + off, fmt = f2;
    }
    if (fmt == 12 && best + 16 <= end) {
        uint32_t lo = 0, hi = be32(best + 12);
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            const unsigned char *g = best + 16 + 12 * (size_t)mid;
            if (g + 12 > end) return 0;
            if ((uint32_t)cp < be32(g)) hi = mid;
            else if ((uint32_t)cp > be32(g + 4)) lo = mid + 1;
            else return (int)(be32(g + 8) + (uint32_t)cp - be32(g));
        }
    } else if (fmt == 4 && cp <= 0xffff && best + 14 <= end) {
        unsigned segs2 = be16(best + 6);
        const unsigned char *ends = best + 14, *starts = ends + segs2 + 2, *deltas = starts + segs2, *offs = deltas + segs2;
        if (offs + segs2 > end) return 0;
        for (unsigned i = 0; i < segs2; i += 2) {
            if ((unsigned)cp > be16(ends + i)) continue;
            unsigned start = be16(starts + i), delta = be16(deltas + i), ro = be16(offs + i);
            if ((unsigned)cp < start) return 0;
            if (!ro) return (int)((cp + delta) & 0xffff);
            const unsigned char *gp = offs + i + ro + 2 * ((unsigned)cp - start);
            if (gp + 2 > end) return 0;
            unsigned g = be16(gp);
            return g ? (int)((g + delta) & 0xffff) : 0;
        }
    }
    return 0;
}

/* the vertical metrics stb_truetype (and so raylib) sizes glyphs by: a pixel size is ascender - descender */
static void face_metrics(jd_face *f)
{
    if (f->upem) return;
    size_t n;
    const unsigned char *hhea = sfnt_table(f, "hhea", &n);
    if (hhea && n >= 8) f->asc = (int16_t)be16(hhea + 4), f->desc = (int16_t)be16(hhea + 6);
    const unsigned char *head = sfnt_table(f, "head", &n);
    f->upem = head && n >= 20 ? (int)be16(head + 18) : 0;
    if (f->upem <= 0) f->upem = 1000;
    if (f->asc - f->desc <= 0) f->asc = f->upem * 4 / 5, f->desc = -f->upem / 5;
}

/* where raylib puts the baseline, from the line's top, in a face rasterised at px */
static int baseline_px(jd_face *f, int px)
{
    face_metrics(f);
    return (int)((float)f->asc * (float)px / (float)(f->asc - f->desc));
}

/* the pixel size giving fb the em that base has at px: text in two fonts reads as one size */
static int matched_px(jd_face *base, jd_face *fb, int px)
{
    face_metrics(base), face_metrics(fb);
    float em = (float)px * (float)base->upem / (float)(base->asc - base->desc);
    int p = (int)(em * (float)(fb->asc - fb->desc) / (float)fb->upem + 0.5f);
    return p < 4 ? 4 : p > 400 ? 400 : p;
}

/* A fallback's glyph at px as raylib's LoadFontData makes one (offsetY from the line's top), with stb_truetype
   itself: LoadFontData reads only a file's first font from offset 0, which a collection (TTC) does not start at. */
static unsigned char *stb_glyph(jd_face *f, int px, int cp, int *w, int *h, int *ox, int *oy, int *adv)
{
    stbtt_fontinfo info;
    int at = stbtt_GetFontOffsetForIndex(f->bytes, 0);
    if (at < 0 || !stbtt_InitFont(&info, f->bytes, at)) return NULL;
    float scale = stbtt_ScaleForPixelHeight(&info, (float)px);
    int ascent, descent, gap, advance;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
    stbtt_GetCodepointHMetrics(&info, cp, &advance, NULL);
    *adv = (int)((float)advance * scale);
    unsigned char *bitmap = stbtt_GetCodepointBitmap(&info, scale, scale, cp, w, h, ox, oy);
    *oy += (int)((float)ascent * scale);
    return bitmap;
}

/* Sizes, widths and positions come from the font rasterised without the magnification, so text stays where it was
   laid out; a magnification only draws each glyph rasterised for it, at those same places. */
static float text_zoom = 1, text_magnify = 1;

void jd_text_zoom(float zoom) { text_zoom = zoom > 0 ? zoom : 1; }

/* Glyphs rasterised one at a time as they are first drawn, into an atlas: the magnifier's (dropped when the
   magnification ends: a whole font per zoom step took up to 16 ms to build and stayed in memory), and the
   fallback fonts' (what the reading font lacks, kept). */
enum { SLOTS = 1 << 13 };
struct zglyph {
    jd_face *face;
    int px, cp;
    Rectangle rec; /* in the atlas, with a clear texel around the ink so bilinear sampling does not bleed */
    float ox, oy, adv;
};
typedef struct {
    int w, h;
    struct zglyph *slots;
    int nslots, shelf_x, shelf_y, shelf_h;
    Texture2D atlas;
} glyph_atlas;
static glyph_atlas zoomed = {.w = 4096, .h = 2048}, fallen = {.w = 1024, .h = 1024};

static void atlas_clear(glyph_atlas *a)
{
    rlDrawRenderBatchActive(); /* what is queued still samples the atlas as it was */
    memset(a->slots, 0, sizeof *a->slots * SLOTS);
    a->nslots = a->shelf_x = a->shelf_y = a->shelf_h = 0;
}

static void atlas_drop(glyph_atlas *a)
{
    rlDrawRenderBatchActive();
    if (a->atlas.id) UnloadTexture(a->atlas);
    a->atlas = (Texture2D){0};
    free(a->slots);
    a->slots = NULL;
    a->nslots = a->shelf_x = a->shelf_y = a->shelf_h = 0;
}

static struct zglyph *slot_of(glyph_atlas *a, jd_face *f, int px, int cp)
{
    unsigned h = (unsigned)((uintptr_t)f >> 4) * 2654435761u ^ (unsigned)px * 40503u ^ (unsigned)cp * 2246822519u;
    unsigned i = h & (SLOTS - 1);
    while (a->slots[i].face && !(a->slots[i].face == f && a->slots[i].px == px && a->slots[i].cp == cp))
        i = (i + 1) & (SLOTS - 1);
    return &a->slots[i];
}

static const struct zglyph *atlas_glyph(glyph_atlas *a, jd_face *f, int px, int cp)
{
    if (!a->slots) {
        a->slots = calloc(SLOTS, sizeof *a->slots);
        Image im = {calloc((size_t)a->w * (size_t)a->h, 2), a->w, a->h, 1, PIXELFORMAT_UNCOMPRESSED_GRAY_ALPHA};
        a->atlas = LoadTextureFromImage(im);
        free(im.data);
        SetTextureFilter(a->atlas, TEXTURE_FILTER_BILINEAR);
    }
    struct zglyph *z = slot_of(a, f, px, cp);
    if (z->face) return z;
    if (a->nslots > SLOTS * 3 / 4) atlas_clear(a);
    struct zglyph g = {.face = f, .px = px, .cp = cp};
    int got = 0;
    GlyphInfo *info = NULL, one = {0};
    if (f->mapped) {
        one.image.data = stb_glyph(f, px, cp, &one.image.width, &one.image.height, &one.offsetX, &one.offsetY, &one.advanceX);
        info = &one, got = 1;
    } else {
        info = LoadFontData(f->bytes, f->len, px, &cp, 1, FONT_DEFAULT, &got);
    }
    if (info && got == 1) {
        Image im = info->image;
        int w = im.width + 2, h = im.height + 2;
        g.adv = (float)info->advanceX;
        if (im.data && im.width > 0 && im.height > 0 && w <= a->w && h <= a->h) {
            if (a->shelf_x + w > a->w) a->shelf_y += a->shelf_h, a->shelf_x = a->shelf_h = 0;
            if (a->shelf_y + h > a->h) atlas_clear(a);
            unsigned char *texels = calloc((size_t)(w * h), 2);
            const unsigned char *ink = im.data;
            for (int y = 0; y < im.height; y++)
                for (int x = 0; x < im.width; x++) {
                    unsigned char *p = texels + ((y + 1) * w + x + 1) * 2;
                    p[0] = 255, p[1] = ink[y * im.width + x];
                }
            g.rec = (Rectangle){(float)a->shelf_x, (float)a->shelf_y, (float)w, (float)h};
            UpdateTextureRec(a->atlas, g.rec, texels);
            free(texels);
            a->shelf_x += w;
            if (h > a->shelf_h) a->shelf_h = h;
            g.ox = (float)info->offsetX - 1, g.oy = (float)info->offsetY - 1;
        }
    }
    if (info == &one) stbtt_FreeBitmap(one.image.data, NULL);
    else if (info) UnloadFontData(info, got);
    z = slot_of(a, f, px, cp);
    *z = g;
    a->nslots++;
    return z;
}

void jd_text_magnify(float m)
{
    text_magnify = m > 1 ? m : 1;
    if (text_magnify == 1) atlas_drop(&zoomed);
}

/* ---- color emoji: the PNG images of a CBDT/CBLC font (Noto Color Emoji), which stb_truetype cannot draw ---- */

typedef struct {
    const unsigned char *png;
    uint32_t png_len;
    int ppem, w, h, bx, by, adv; /* in the strike's pixels; bx, by from the pen and the baseline to the top left */
} bitmap_glyph;

static int cbdt_glyph(const jd_face *f, int gid, bitmap_glyph *b)
{
    size_t ln, dn;
    const unsigned char *c = sfnt_table(f, "CBLC", &ln), *d = sfnt_table(f, "CBDT", &dn);
    if (!c || !d || ln < 8) return 0;
    const unsigned char *strike = NULL;
    for (uint32_t i = 0, n = be32(c + 4); i < n && 8 + 48 * (size_t)(i + 1) <= ln; i++) {
        const unsigned char *r = c + 8 + 48 * i;
        if ((unsigned)gid >= be16(r + 40) && (unsigned)gid <= be16(r + 42) && (!strike || r[45] > strike[45])) strike = r;
    }
    if (!strike) return 0;
    uint32_t arr = be32(strike), nsub = be32(strike + 8);
    for (uint32_t j = 0; j < nsub && (size_t)arr + 8 * (j + 1) <= ln; j++) {
        const unsigned char *e = c + arr + 8 * j;
        unsigned first = be16(e), last = be16(e + 2);
        if ((unsigned)gid < first || (unsigned)gid > last) continue;
        size_t hoff = (size_t)arr + be32(e + 4);
        if (hoff + 20 > ln) return 0;
        const unsigned char *h = c + hoff;
        unsigned ifmt = be16(h), imgfmt = be16(h + 2), k = (unsigned)gid - first;
        uint32_t img = be32(h + 4), o0, o1;
        const unsigned char *big = NULL;
        if (ifmt == 1 && hoff + 8 + 4 * (size_t)(k + 2) <= ln) o0 = be32(h + 8 + 4 * k), o1 = be32(h + 12 + 4 * k);
        else if (ifmt == 3 && hoff + 8 + 2 * (size_t)(k + 2) <= ln) o0 = be16(h + 8 + 2 * k), o1 = be16(h + 10 + 2 * k);
        else if (ifmt == 2) o0 = be32(h + 8) * k, o1 = o0 + be32(h + 8), big = h + 12;
        else return 0;
        if (o1 <= o0 || (size_t)img + o1 > dn) return 0;
        const unsigned char *g = d + img + o0;
        size_t glen = o1 - o0, at;
        if (imgfmt == 17 && glen >= 9) {
            b->h = g[0], b->w = g[1], b->bx = (int8_t)g[2], b->by = (int8_t)g[3], b->adv = g[4], at = 5;
        } else if (imgfmt == 18 && glen >= 12) {
            b->h = g[0], b->w = g[1], b->bx = (int8_t)g[2], b->by = (int8_t)g[3], b->adv = g[4], at = 8;
        } else if (imgfmt == 19 && big && glen >= 4) {
            b->h = big[0], b->w = big[1], b->bx = (int8_t)big[2], b->by = (int8_t)big[3], b->adv = big[4], at = 0;
        } else {
            return 0;
        }
        b->png_len = be32(g + at);
        b->png = g + at + 4;
        b->ppem = strike[45];
        return b->png_len && at + 4 + b->png_len <= glen && b->ppem > 0;
    }
    return 0;
}

/* an emoji's image at a pixel height, made once: a strike's 128 pixels drawn at 20 would alias */
static struct emoji {
    jd_face *face;
    int cp, px;
    Texture2D tex;
    int baseline, advance; /* the system's (plat_emoji) */
} emojis[256];
static int nemojis;

static void emojis_room(void)
{
    if (nemojis < (int)(sizeof emojis / sizeof *emojis)) return;
    rlDrawRenderBatchActive();
    for (int i = 0; i < nemojis; i++) UnloadTexture(emojis[i].tex);
    nemojis = 0;
}

/* Android 15's emoji font is COLRv1 (layered outlines and gradients), which only the system draws: the face standing
   for it, and its emoji at an em of px pixels */
static jd_face system_emoji = {.color = 2};

static const struct emoji *system_emoji_at(int cp, int px)
{
    for (int i = 0; i < nemojis; i++)
        if (emojis[i].face == &system_emoji && emojis[i].cp == cp && emojis[i].px == px) return &emojis[i];
    emojis_room();
    struct emoji e = {&system_emoji, cp, px, {0}, 0, 0};
    int w, h;
    unsigned char *rgba = plat_emoji(cp, px, &w, &h, &e.baseline, &e.advance);
    if (rgba) {
        Image im = {rgba, w, h, 1, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8};
        e.tex = LoadTextureFromImage(im);
        SetTextureFilter(e.tex, TEXTURE_FILTER_BILINEAR);
        free(rgba);
    }
    emojis[nemojis] = e;
    return &emojis[nemojis++];
}

static Texture2D emoji_texture(jd_face *f, int cp, const bitmap_glyph *b, int w, int h)
{
    for (int i = 0; i < nemojis; i++)
        if (emojis[i].face == f && emojis[i].cp == cp && emojis[i].px == h) return emojis[i].tex;
    emojis_room();
    Image im = LoadImageFromMemory(".png", b->png, (int)b->png_len);
    Texture2D tex = {0};
    if (im.data) {
        ImageFormat(&im, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        ImageResize(&im, w < 1 ? 1 : w, h < 1 ? 1 : h);
        tex = LoadTextureFromImage(im);
        SetTextureFilter(tex, TEXTURE_FILTER_BILINEAR);
        UnloadImage(im);
    }
    emojis[nemojis++] = (struct emoji){f, cp, h, tex, 0, 0};
    return tex;
}

float jd_text_density(void)
{
#ifdef __ANDROID__
    return jd_scale * text_zoom; /* the screen density is part of jd_scale there */
#else
    return jd_scale * text_zoom * GetWindowScaleDPI().x;
#endif
}

float jd_text_size(float size)
{
    float d = jd_text_density();
    float px = floorf(size * d + 0.5f);
    return (px < 4 ? 4 : px) / d;
}

static Font at_px(jd_face *f, int px)
{
    if (px < 4) px = 4;
    if (px > 200) px = 200;
    for (int i = 0; i < f->nsizes; i++)
        if (f->sizes[i].px == px) return f->sizes[i].font;
    int n;
    int *cps = codepoints(&n);
    Font font = LoadFontFromMemory(f->ext, f->bytes, f->len, px, cps, n);
    if (!font.texture.id || !font.glyphCount) return GetFontDefault();
    blank_glyphs(&font);
    SetTextureFilter(font.texture, TEXTURE_FILTER_BILINEAR);
    f->sizes = realloc(f->sizes, sizeof *f->sizes * (size_t)(f->nsizes + 1));
    f->sizes[f->nsizes].px = px;
    f->sizes[f->nsizes++].font = font;
    return font;
}

Font jd_font_at(jd_face *f, float size)
{
    return at_px(f, (int)(size * jd_text_density() + 0.5f));
}

void jd_face_free(jd_face *f)
{
    if (!f) return;
    for (int i = 0; i < f->nsizes; i++) UnloadFont(f->sizes[i].font);
    free(f->sizes);
    if (f->data) UnloadFileData(f->data);
    free(f);
}

static jd_face *embedded(int bold)
{
    jd_face *f = calloc(1, sizeof *f);
    f->bytes = bold ? jd_font_semibold : jd_font_regular;
    f->len = bold ? jd_font_semibold_size : jd_font_regular_size;
    strcpy(f->ext, ".ttf");
    return f;
}

#ifdef __ANDROID__
/* Android has no fontconfig: its fonts are files in /system/fonts named Family-Style.ttf (NotoSerif-Bold.ttf,
   DroidSansMono.ttf), and a family is that name's part before the dash. */
#include <dirent.h>

#define SYSTEM_FONTS "/system/fonts"
enum { FC_WEIGHT_REGULAR = 80, FC_WEIGHT_DEMIBOLD = 180 };

static char *lookup(const char *family, int weight, int mono)
{
    (void)mono;
    static const char *const regular[] = {"-Regular", "", NULL}, *const bold[] = {"-SemiBold", "-Medium", "-Bold", NULL};
    const char *const *styles = weight >= FC_WEIGHT_DEMIBOLD ? bold : regular;
    char path[512];
    for (int i = 0; styles[i]; i++)
        for (int ext = 0; ext < 2; ext++) {
            snprintf(path, sizeof path, SYSTEM_FONTS "/%s%s.%s", family, styles[i], ext ? "otf" : "ttf");
            if (access(path, R_OK) == 0) return strdup(path);
        }
    /* a family with no bold of its own draws its bold in the regular face */
    return weight >= FC_WEIGHT_DEMIBOLD ? lookup(family, FC_WEIGHT_REGULAR, mono) : NULL;
}
#else
/* the file fontconfig picks for family at weight; NULL when it has nothing of that family (fontconfig always
   answers with some font, so the family it gives is compared) */
static char *lookup(const char *family, int weight, int mono)
{
    if (!FcInit()) return NULL;
    FcPattern *pat = FcPatternCreate();
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)family);
    FcPatternAddInteger(pat, FC_WEIGHT, weight);
    if (mono) FcPatternAddInteger(pat, FC_SPACING, FC_MONO);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern *match = FcFontMatch(NULL, pat, &res);
    char *path = NULL;
    FcChar8 *file = NULL, *got = NULL;
    if (match && FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch &&
        FcPatternGetString(match, FC_FAMILY, 0, &got) == FcResultMatch && strcasecmp((const char *)got, family) == 0) {
        const char *ext = strrchr((const char *)file, '.');
        if (ext && (!strcasecmp(ext, ".ttf") || !strcasecmp(ext, ".otf"))) path = strdup((const char *)file);
    }
    if (match) FcPatternDestroy(match);
    FcPatternDestroy(pat);
    return path;
}
#endif

/* the font file at path, NULL when raylib cannot read it */
static jd_face *from_file(const char *path)
{
    int len = 0;
    unsigned char *data = LoadFileData(path, &len);
    if (!data) return NULL;
    const char *ext = strrchr(path, '.');
    jd_face *f = calloc(1, sizeof *f);
    f->data = data, f->bytes = data, f->len = len;
    snprintf(f->ext, sizeof f->ext, "%s", ext ? ext : ".ttf");
    Font probe = LoadFontFromMemory(f->ext, data, len, 16, NULL, 95);
    int good = probe.texture.id && probe.glyphCount;
    if (probe.texture.id) UnloadFont(probe);
    if (!good) jd_face_free(f), f = NULL;
    return f;
}

static jd_face *from_family(const char *family, int bold, int mono)
{
    if (!family || !family[0]) return embedded(bold);
    char *path = lookup(family, bold ? FC_WEIGHT_DEMIBOLD : FC_WEIGHT_REGULAR, mono);
    jd_face *f = path ? from_file(path) : NULL;
    free(path);
    return f ? f : embedded(bold);
}

#ifdef __ANDROID__
/* Android's serif is Noto Serif, its files named by style */
static char *lookup_css(const char *family, int bold, int italic, int generic)
{
    if (!generic || strcasecmp(family, "serif")) return NULL;
    static const char *const names[] = {"Regular", "Italic", "Bold", "BoldItalic"};
    char path[256];
    snprintf(path, sizeof path, SYSTEM_FONTS "/NotoSerif-%s.ttf", names[bold * 2 + italic]);
    return access(path, R_OK) == 0 ? strdup(path) : NULL;
}
#else
/* a named family only when installed under that name; an italic only when the match is one */
static char *lookup_css(const char *family, int bold, int italic, int generic)
{
    if (!FcInit()) return NULL;
    FcPattern *pat = FcPatternCreate();
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)family);
    FcPatternAddInteger(pat, FC_WEIGHT, bold ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pat, FC_SLANT, italic ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcPattern *match = FcFontMatch(NULL, pat, &res);
    char *path = NULL;
    FcChar8 *file = NULL, *got = NULL;
    int slant = FC_SLANT_ROMAN;
    if (match && FcPatternGetString(match, FC_FILE, 0, &file) == FcResultMatch &&
        FcPatternGetString(match, FC_FAMILY, 0, &got) == FcResultMatch &&
        (generic || strcasecmp((const char *)got, family) == 0)) {
        FcPatternGetInteger(match, FC_SLANT, 0, &slant);
        const char *ext = strrchr((const char *)file, '.');
        if ((!italic || slant != FC_SLANT_ROMAN) && ext && (!strcasecmp(ext, ".ttf") || !strcasecmp(ext, ".otf")))
            path = strdup((const char *)file);
    }
    if (match) FcPatternDestroy(match);
    FcPatternDestroy(pat);
    return path;
}
#endif

/* faces asked for by mail CSS, kept while the program runs: mail uses the same few families */
static struct {
    char *key;
    jd_face *face;
} *css_faces;
static int ncss_faces;

jd_face *jd_face_css(const char *families, int bold, int italic)
{
    char key[512];
    snprintf(key, sizeof key, "%d%d%s", bold, italic, families ? families : "");
    for (int i = 0; i < ncss_faces; i++)
        if (!strcmp(css_faces[i].key, key)) return css_faces[i].face;
    jd_face *face = NULL;
    int done = 0;
    for (const char *p = families ? families : ""; *p && !face && !done;) {
        while (*p == ' ' || *p == ',' || *p == '"' || *p == '\'') p++;
        const char *end = p;
        while (*end && *end != ',') end++;
        const char *last = end;
        while (last > p && (last[-1] == ' ' || last[-1] == '"' || last[-1] == '\'')) last--;
        char name[128];
        snprintf(name, sizeof name, "%.*s", (int)(last - p), p);
        p = end;
        if (!name[0]) continue;
        /* the reader's own face stands for the sans families: a mail's Arial or Helvetica reads as the rest */
        if (!strcasecmp(name, "sans-serif") || !strcasecmp(name, "system-ui") || !strcasecmp(name, "-apple-system") ||
            !strcasecmp(name, "inter")) {
            done = 1;
            break;
        }
        int generic = !strcasecmp(name, "serif") || !strcasecmp(name, "monospace");
        char *path = lookup_css(name, bold, italic, generic);
        if (path) face = from_file(path);
        free(path);
        if (generic) done = 1;
    }
    if (!face && italic) {
        char *path = lookup_css("sans-serif", bold, 1, 1);
        if (path) face = from_file(path);
        free(path);
    }
    css_faces = realloc(css_faces, sizeof *css_faces * (size_t)(ncss_faces + 1));
    css_faces[ncss_faces].key = strdup(key);
    css_faces[ncss_faces++].face = face;
    return face;
}

void jd_fonts_load(jd_fonts *f)
{
    jd_fonts_load_family(f, NULL);
}

void jd_fonts_load_family(jd_fonts *f, const char *family)
{
    f->regular = from_family(family, 0, 0);
    f->semibold = from_family(family, 1, 0);
}

jd_face *jd_font_mono(const char *family)
{
#ifdef __ANDROID__
    return from_family(family && family[0] ? family : "DroidSansMono", 0, 1);
#else
    return from_family(family && family[0] ? family : "DejaVu Sans Mono", 0, 1);
#endif
}

void jd_fonts_unload(jd_fonts *f)
{
    jd_face_free(f->regular);
    if (f->semibold != f->regular) jd_face_free(f->semibold);
    f->regular = f->semibold = NULL;
}

#ifdef __ANDROID__
/* the families of /system/fonts, by file name; mono ones are the few named so */
char **jd_font_families(int mono, int *n)
{
    *n = 0;
    DIR *d = opendir(SYSTEM_FONTS);
    if (!d) return NULL;
    char **out = NULL;
    for (struct dirent *e; (e = readdir(d));) {
        const char *dot = strrchr(e->d_name, '.');
        if (!dot || (strcasecmp(dot, ".ttf") && strcasecmp(dot, ".otf"))) continue;
        const char *dash = strchr(e->d_name, '-');
        int len = (int)((dash && dash < dot ? dash : dot) - e->d_name);
        char fam[128];
        snprintf(fam, sizeof fam, "%.*s", len, e->d_name);
        if (mono != (strcasestr(fam, "mono") != NULL)) continue;
        int dup = 0;
        for (int k = 0; k < *n && !dup; k++) dup = !strcmp(out[k], fam);
        if (dup) continue;
        out = realloc(out, sizeof *out * (size_t)(*n + 1));
        out[(*n)++] = strdup(fam);
    }
    closedir(d);
    for (int i = 1; i < *n; i++)
        for (int j = i; j > 0 && strcasecmp(out[j - 1], out[j]) > 0; j--) {
            char *t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    return out;
}
#else
char **jd_font_families(int mono, int *n)
{
    *n = 0;
    if (!FcInit()) return NULL;
    FcPattern *pat = mono ? FcNameParse((const FcChar8 *)":spacing=mono") : FcPatternCreate();
    FcObjectSet *os = FcObjectSetBuild(FC_FAMILY, FC_FONTFORMAT, NULL);
    FcFontSet *set = FcFontList(NULL, pat, os);
    char **out = NULL;
    for (int i = 0; set && i < set->nfont; i++) {
        FcChar8 *fam = NULL, *format = NULL;
        if (FcPatternGetString(set->fonts[i], FC_FAMILY, 0, &fam) != FcResultMatch) continue;
        /* raylib reads TrueType and OpenType outlines, not bitmap or Type 1 fonts */
        if (FcPatternGetString(set->fonts[i], FC_FONTFORMAT, 0, &format) == FcResultMatch &&
            strcmp((const char *)format, "TrueType") != 0 && strcmp((const char *)format, "CFF") != 0)
            continue;
        int dup = 0;
        for (int k = 0; k < *n && !dup; k++) dup = !strcmp(out[k], (const char *)fam);
        if (dup) continue;
        out = realloc(out, sizeof *out * (size_t)(*n + 1));
        out[(*n)++] = strdup((const char *)fam);
    }
    if (set) FcFontSetDestroy(set);
    FcObjectSetDestroy(os);
    FcPatternDestroy(pat);
    for (int i = 1; i < *n; i++)
        for (int j = i; j > 0 && strcasecmp(out[j - 1], out[j]) > 0; j--) {
            char *t = out[j];
            out[j] = out[j - 1];
            out[j - 1] = t;
        }
    return out;
}
#endif

/* ---- fallback: a system font for what the reading font lacks (emoji, CJK, other scripts), as browsers do ---- */

/* fonts opened for fallback, mapped and kept; a NULL face is a file that cannot serve (no outlines raylib draws) */
static struct {
    char *path;
    jd_face *face;
} *fallbacks;
static int nfallbacks;

static jd_face *open_fallback(const char *path)
{
    for (int i = 0; i < nfallbacks; i++)
        if (!strcmp(fallbacks[i].path, path)) return fallbacks[i].face;
    jd_face *f = NULL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 12 && st.st_size < INT32_MAX) {
        void *p = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
        if (p != MAP_FAILED) {
            f = calloc(1, sizeof *f);
            f->bytes = p, f->len = (int)st.st_size, f->mapped = (size_t)st.st_size;
            strcpy(f->ext, ".ttf");
            f->color = sfnt_has(f, "CBDT") && sfnt_has(f, "CBLC");
            /* stb_truetype draws TrueType and CFF outlines, not CFF2 */
            if (!f->color && !sfnt_has(f, "glyf") && !sfnt_has(f, "CFF ")) {
                munmap(p, f->mapped);
                free(f);
                f = NULL;
            }
        }
    }
    if (fd >= 0) close(fd);
    fallbacks = realloc(fallbacks, sizeof *fallbacks * (size_t)(nfallbacks + 1));
    fallbacks[nfallbacks].path = strdup(path);
    fallbacks[nfallbacks++].face = f;
    return f;
}

/* the blocks of emoji drawn as pictures by default (Emoji_Presentation), wanted in color */
static int emoji_cp(int cp)
{
    return cp >= 0x1f000 && cp <= 0x1faff;
}

/* an open fallback with cp: color ones only (want 1), outline ones only (0), either (-1) */
static jd_face *open_with(int cp, int want)
{
    for (int i = 0; i < nfallbacks; i++) {
        jd_face *f = fallbacks[i].face;
        if (f && (want < 0 || f->color == want) && sfnt_glyph(f, cp)) return f;
    }
    return NULL;
}

static int font_file(const char *path)
{
    const char *ext = strrchr(path, '.');
    return ext && (!strcasecmp(ext, ".ttf") || !strcasecmp(ext, ".otf") || !strcasecmp(ext, ".ttc"));
}

#ifdef __ANDROID__
/* Every font of /system/fonts opened once, the plain styles first: Android lists no fallback order an app reads. */
static int style_rank(const char *name)
{
    static const char *const styles[] = {"Bold", "Italic", "Light", "Thin", "Medium", "Black", "Condensed", NULL};
    for (int i = 0; styles[i]; i++)
        if (strstr(name, styles[i])) return 1;
    return 0;
}

static int by_rank(const void *a, const void *b)
{
    const char *x = *(char *const *)a, *y = *(char *const *)b;
    int d = style_rank(x) - style_rank(y);
    return d ? d : strcmp(x, y);
}

static jd_face *system_with(int cp, int want)
{
    static int opened;
    if (!opened) {
        opened = 1;
        DIR *d = opendir(SYSTEM_FONTS);
        char **names = NULL;
        int n = 0;
        for (struct dirent *e; d && (e = readdir(d));) {
            if (!font_file(e->d_name)) continue;
            names = realloc(names, sizeof *names * (size_t)(n + 1));
            names[n++] = strdup(e->d_name);
        }
        if (d) closedir(d);
        qsort(names, (size_t)n, sizeof *names, by_rank);
        char path[512];
        for (int i = 0; i < n; i++) {
            snprintf(path, sizeof path, SYSTEM_FONTS "/%s", names[i]);
            open_fallback(path);
            free(names[i]);
        }
        free(names);
    }
    return open_with(cp, want);
}
#else
/* fontconfig's fonts for cp, best first: the generic emoji family for emoji, else sans-serif */
static jd_face *system_with(int cp, int want)
{
    if (!FcInit()) return NULL;
    FcPattern *pat = FcPatternCreate();
    FcCharSet *cs = FcCharSetCreate();
    FcCharSetAddChar(cs, (FcChar32)cp);
    FcPatternAddCharSet(pat, FC_CHARSET, cs);
    FcPatternAddString(pat, FC_FAMILY, (const FcChar8 *)(want == 1 ? "emoji" : "sans-serif"));
    FcPatternAddInteger(pat, FC_WEIGHT, FC_WEIGHT_REGULAR);
    FcConfigSubstitute(NULL, pat, FcMatchPattern);
    FcDefaultSubstitute(pat);
    FcResult res;
    FcFontSet *set = FcFontSort(NULL, pat, FcFalse, NULL, &res);
    jd_face *found = NULL;
    for (int i = 0; set && i < set->nfont && !found; i++) {
        FcCharSet *has = NULL;
        FcChar8 *file = NULL;
        if (FcPatternGetCharSet(set->fonts[i], FC_CHARSET, 0, &has) != FcResultMatch || !FcCharSetHasChar(has, (FcChar32)cp) ||
            FcPatternGetString(set->fonts[i], FC_FILE, 0, &file) != FcResultMatch || !font_file((const char *)file))
            continue;
        jd_face *f = open_fallback((const char *)file);
        if (f && (want < 0 || f->color == want) && sfnt_glyph(f, cp)) found = f;
    }
    if (set) FcFontSetDestroy(set);
    FcCharSetDestroy(cs);
    FcPatternDestroy(pat);
    return found;
}
#endif

static jd_face *find_fallback(int cp)
{
    int want = emoji_cp(cp);
    jd_face *f = open_with(cp, want);
    if (!f) f = system_with(cp, want);
    if (!f && want && system_emoji_at(cp, 16)->tex.id) f = &system_emoji;
    if (!f) f = open_with(cp, -1);
    if (!f) f = system_with(cp, -1);
    return f;
}

/* what was found for each codepoint, NULL when no font has it */
enum { FOUND = 1 << 12 };
static struct {
    int cp;
    jd_face *face;
} found[FOUND];
static int nfound;

static jd_face *fallback_for(int cp)
{
    unsigned i = (unsigned)cp * 2654435761u & (FOUND - 1);
    while (found[i].cp && found[i].cp != cp) i = (i + 1) & (FOUND - 1);
    if (found[i].cp) return found[i].face;
    jd_face *f = find_fallback(cp);
    if (nfound > FOUND * 3 / 4) {
        memset(found, 0, sizeof found);
        nfound = 0;
        i = (unsigned)cp * 2654435761u & (FOUND - 1);
    }
    found[i].cp = cp, found[i].face = f;
    nfound++;
    return f;
}

/* the face drawing cp in text set in f: NULL for f itself (its glyph *g, raylib's '?' when no font has cp) */
static jd_face *glyph_face(Font base, int cp, int *g)
{
    *g = GetGlyphIndex(base, cp);
    if (base.glyphs[*g].value == cp || cp < 0x20) return NULL;
    return fallback_for(cp);
}

/* an emoji's pixels per strike pixel in text of f at px: its em is f's em */
static float emoji_scale(jd_face *f, int px, const bitmap_glyph *b)
{
    face_metrics(f);
    return (float)px * (float)f->upem / (float)(f->asc - f->desc) / (float)b->ppem;
}

/* cp from fb in text of f laid out at px, size logical pixels: its advance */
/* f's em at px, in pixels */
static int em_px(jd_face *f, int px)
{
    face_metrics(f);
    return (int)((float)px * (float)f->upem / (float)(f->asc - f->desc) + 0.5f);
}

static float fallback_advance(jd_face *f, jd_face *fb, int cp, int px, float size)
{
    if (fb == &system_emoji) return (float)system_emoji_at(cp, em_px(f, px))->advance * size / (float)px;
    if (fb->color) {
        bitmap_glyph b;
        return cbdt_glyph(fb, sfnt_glyph(fb, cp), &b) ? (float)b.adv * emoji_scale(f, px, &b) * size / (float)px : 0;
    }
    return atlas_glyph(&fallen, fb, matched_px(f, fb, px), cp)->adv * size / (float)px;
}

/* and drawn with the pen at (x at the pen, y the line's top), rasterised at dpx */
static void fallback_draw(jd_face *f, jd_face *fb, int cp, int dpx, float size, Vector2 pen, Color c)
{
    float zs = size / (float)dpx;
    if (fb == &system_emoji) {
        const struct emoji *e = system_emoji_at(cp, em_px(f, dpx));
        if (!e->tex.id) return;
        Rectangle to = {pen.x, pen.y + (float)(baseline_px(f, dpx) - e->baseline) * zs, (float)e->tex.width * zs,
                        (float)e->tex.height * zs};
        DrawTexturePro(e->tex, (Rectangle){0, 0, (float)e->tex.width, (float)e->tex.height}, to, (Vector2){0}, 0,
                       (Color){255, 255, 255, c.a});
        return;
    }
    if (fb->color) {
        bitmap_glyph b;
        if (!cbdt_glyph(fb, sfnt_glyph(fb, cp), &b)) return;
        float sc = emoji_scale(f, dpx, &b);
        int w = (int)((float)b.w * sc + 0.5f), h = (int)((float)b.h * sc + 0.5f);
        Texture2D tex = emoji_texture(fb, cp, &b, w, h);
        if (!tex.id) return;
        Rectangle to = {pen.x + (float)b.bx * sc * zs, pen.y + ((float)baseline_px(f, dpx) - (float)b.by * sc) * zs,
                        (float)w * zs, (float)h * zs};
        DrawTexturePro(tex, (Rectangle){0, 0, (float)tex.width, (float)tex.height}, to, (Vector2){0}, 0,
                       (Color){255, 255, 255, c.a});
        return;
    }
    int fpx = matched_px(f, fb, dpx);
    glyph_atlas *a = text_magnify == 1 ? &fallen : &zoomed;
    const struct zglyph *z = atlas_glyph(a, fb, fpx, cp);
    if (z->rec.width <= 0) return;
    float top = pen.y + (float)(baseline_px(f, dpx) - baseline_px(fb, fpx)) * zs;
    DrawTexturePro(a->atlas, z->rec, (Rectangle){pen.x + z->ox * zs, top + z->oy * zs, z->rec.width * zs, z->rec.height * zs},
                   (Vector2){0}, 0, c);
}

/* every character of s in base itself: raylib draws the string at once */
static int all_in(Font base, const char *s)
{
    for (int i = 0; s[i];) {
        if ((unsigned char)s[i] < 0x80) {
            i++;
            continue;
        }
        int n = 0, cp = GetCodepointNext(s + i, &n);
        i += n > 0 ? n : 1;
        if (base.glyphs[GetGlyphIndex(base, cp)].value != cp) return 0;
    }
    return 1;
}

float jd_glyph_advance(jd_face *f, float size, int cp)
{
    Font base = jd_font_at(f, size);
    int g;
    jd_face *fb = glyph_face(base, cp, &g);
    if (fb) return fallback_advance(f, fb, cp, base.baseSize, size);
    float scale = size / (float)base.baseSize;
    return (base.glyphs[g].advanceX ? (float)base.glyphs[g].advanceX : base.recs[g].width) * scale;
}

/* as MeasureTextEx: the widest line */
float jd_text_measure(jd_face *f, const char *s, float size)
{
    Font base = jd_font_at(f, size);
    if (all_in(base, s)) return MeasureTextEx(base, s, size, 0).x;
    float w = 0, line = 0;
    for (int i = 0; s[i];) {
        int n = 0, cp = GetCodepointNext(s + i, &n);
        i += n > 0 ? n : 1;
        if (cp == '\n') {
            w = fmaxf(w, line), line = 0;
            continue;
        }
        line += jd_glyph_advance(f, size, cp);
    }
    return fmaxf(w, line);
}

void jd_text_draw(jd_face *f, const char *s, Vector2 at, float size, Color c)
{
    Font base = jd_font_at(f, size);
    if (text_magnify == 1 && all_in(base, s)) {
        DrawTextEx(base, s, at, size, 0, c);
        return;
    }
    int px = base.baseSize, dpx = text_magnify == 1 ? px : (int)(size * jd_text_density() * text_magnify + 0.5f);
    float scale = size / (float)px, zs = size / (float)dpx, x = 0, y = 0;
    for (int i = 0; s[i];) {
        int n = 0, cp = GetCodepointNext(s + i, &n);
        i += n > 0 ? n : 1;
        if (cp == '\n') {
            y += size + 2; /* raylib's default line spacing, as DrawTextEx */
            x = 0;
            continue;
        }
        int g;
        jd_face *fb = glyph_face(base, cp, &g);
        if (fb) {
            fallback_draw(f, fb, cp, dpx, size, (Vector2){at.x + x, at.y + y}, c);
            x += fallback_advance(f, fb, cp, px, size);
            continue;
        }
        /* the base font's glyph, which may be its stand-in for what it lacks or blank for an invisible character */
        if (cp != ' ' && cp != '\t' && base.recs[g].width > 0) {
            if (text_magnify == 1) {
                DrawTextCodepoint(base, base.glyphs[g].value, (Vector2){at.x + x, at.y + y}, size, c);
            } else {
                const struct zglyph *z = atlas_glyph(&zoomed, f, dpx, base.glyphs[g].value);
                if (z->rec.width > 0)
                    DrawTexturePro(zoomed.atlas, z->rec,
                                   (Rectangle){at.x + x + z->ox * zs, at.y + y + z->oy * zs, z->rec.width * zs, z->rec.height * zs},
                                   (Vector2){0}, 0, c);
            }
        }
        x += (base.glyphs[g].advanceX ? (float)base.glyphs[g].advanceX : base.recs[g].width) * scale;
    }
}
