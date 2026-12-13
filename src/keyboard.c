/* The on-screen keyboard and the line of text it edits. Included by ui.c.
 *
 * One buffer is being typed into at a time, whichever screen is up. It has a
 * caret that a tap in the field moves. Keys: a number row, letters where a
 * phone has them, shift (twice for capitals), a symbols layer, Enter, and
 * : / @ on address fields. Holding a letter offers its accents; holding
 * delete keeps deleting. */

#define SR_KB_TOP (H - 40 - 5 * (KB_KH + KB_GAP) + KB_GAP)
#define KB_KH  100
#define KB_GAP 12

enum { KC_SHIFT = 1, KC_SYM = 3, KC_DEL = 8, KC_ENTER = 13 };   /* A_KEY's arg; the rest are characters */

static double kb_shift_at_;   /* when shift was last tapped: twice locks capitals (kb_shift 2) */
static int kb_drawn_;         /* this frame has a keyboard */
static Rect kb_alt_key_;      /* the key they belong to */
static int kb_alt_up_;
static int kb_show_pw_;

static char srch_text[80], find_text_[80], add_text_[3][160];   /* address, username, password */
static int add_field_, srch_kb, find_kb_;
static char edit_key_[12];    /* V_SRV_ADD changes this server; empty: adds one */
static int add_last_ = 2;     /* the last field shown: Plex only has an address to change */

static enum Present act(Hit *h, int x);
static void find_run(void);
static void search_run(void);

/* ---- the text ---- */

static const char *kb_buf_;   /* the buffer the caret belongs to */
static size_t kb_cur_, kb_len_;

static char *kb_target(size_t *cap)
{
    switch (TOP.v) {
    case V_SEARCH: *cap = sizeof srch_text; return srch_text;
    case V_POD_FIND: case V_RAD_FIND: *cap = sizeof find_text_; return find_text_;
    case V_SRV_ADD: *cap = sizeof add_text_[0]; return add_text_[add_field_];
    default: *cap = sizeof kb_text; return kb_text;
    }
}

/* A buffer that changed hands or was changed elsewhere: the caret goes to its end. */
static char *kb_sync(size_t *cap)
{
    char *t = kb_target(cap);
    size_t len = strlen(t);
    if (t != kb_buf_ || len != kb_len_ || kb_cur_ > len) { kb_buf_ = t; kb_len_ = kb_cur_ = len; }
    return t;
}

static int kb_insert(const char *s)
{
    size_t cap, n = strlen(s);
    char *t = kb_sync(&cap);
    if (kb_len_ + n >= cap) return 0;
    if (*s == ' ' && TOP.v != V_SRV_ADD &&   /* names and searches: no space first, nor two together */
        (!kb_cur_ || t[kb_cur_ - 1] == ' ' || t[kb_cur_] == ' ')) return 0;
    memmove(t + kb_cur_ + n, t + kb_cur_, kb_len_ - kb_cur_ + 1);
    memcpy(t + kb_cur_, s, n);
    kb_cur_ += n;
    kb_len_ += n;
    return 1;
}

/* Deletes the character before the caret, or the word. */
static int kb_delete(int word)
{
    size_t cap;
    char *t = kb_sync(&cap);
    if (!kb_cur_) return 0;
    size_t to = utf8_prev(t, kb_cur_);
    if (word) {
        while (to && t[to] == ' ') to = utf8_prev(t, to);
        while (to && t[to - 1] != ' ') to = utf8_prev(t, to);
    }
    memmove(t + to, t + kb_cur_, kb_len_ - kb_cur_ + 1);
    kb_len_ -= kb_cur_ - to;
    kb_cur_ = to;
    return 1;
}

/* ---- the field ---- */

static struct { Style st; double x, scroll; int dots; } kbf_;

/* The first n bytes of the text as the field shows it: dots for a password. */
static double kb_prefix_w(const char *t, size_t n)
{
    char b[600];
    size_t o = 0;
    for (size_t i = 0; i < n && o + 4 < sizeof b; i++) {
        if (!kbf_.dots) b[o++] = t[i];
        else if (((unsigned char)t[i] & 0xc0) != 0x80) { memcpy(b + o, "\xe2\x80\xa2", 3); o += 3; }
    }
    b[o] = 0;
    return o ? text_w(&kbf_.st, b) : 0;
}

/* The text being typed, with its caret. Text wider than the field slides so
 * the caret stays in sight. */
static void kb_field(cairo_t *cr, const Style *st, double x, double base, double w, int caret, int dots, const char *hint)
{
    size_t cap;
    const char *t = kb_sync(&cap);
    kbf_.st = *st;
    kbf_.x = x;
    kbf_.dots = dots;
    double total = kb_prefix_w(t, kb_len_), cx = kb_prefix_w(t, kb_cur_), room = w - 16;
    kbf_.scroll = total <= room ? 0 : CLAMP(cx - room * (kb_cur_ == kb_len_ ? 1 : 0.6), 0, total - room);
    if (!t[0]) {
        gray(cr, 0xaa);
        text(cr, st, x, base, LEFT, w, hint);
    } else {
        char b[600];
        size_t o = 0;
        for (size_t i = 0; i < kb_len_ && o + 4 < sizeof b; i++) {
            if (!dots) b[o++] = t[i];
            else if (((unsigned char)t[i] & 0xc0) != 0x80) { memcpy(b + o, "\xe2\x80\xa2", 3); o += 3; }
        }
        b[o] = 0;
        cairo_save(cr);
        cairo_rectangle(cr, x - (kbf_.scroll > 0 ? 0 : 12), base - st->size * 1.3, w + 12, st->size * 2);
        cairo_clip(cr);
        gray(cr, 0);
        text(cr, st, x - kbf_.scroll, base, LEFT, 0, b);
        cairo_restore(cr);
    }
    gray(cr, 0);
    if (caret) { cairo_rectangle(cr, x + cx - kbf_.scroll + 2, base - st->size * 1.02, 4, st->size * 1.28); cairo_fill(cr); }
}

/* A tap in the field: the caret goes to the nearest gap between characters. */
static void kb_caret_to(double px)
{
    size_t cap, best = 0;
    const char *t = kb_sync(&cap);
    double want = px - kbf_.x + kbf_.scroll, bd = 1e9;
    for (size_t i = 0; i <= kb_len_; i++) {
        if (((unsigned char)t[i] & 0xc0) == 0x80) continue;
        double d = fabs(kb_prefix_w(t, i) - want);
        if (d < bd) { bd = d; best = i; }
    }
    kb_cur_ = best;
}

/* ---- the keys ---- */

static const char *const kb_letters[3] = { "qwertyuiop", "asdfghjkl", "zxcvbnm" };
static const char *const kb_symbols[3] = { "@#$%&*-+=/", "()[]{}<>|", "!?\":;_~\\^" };

static const char *kb_alts(int c)
{
    switch (c) {
    case 'a': return "àáâäãåæ";
    case 'c': return "çćč";
    case 'd': return "ðď";
    case 'e': return "èéêëę";
    case 'g': return "ğ";
    case 'i': return "ìíîï";
    case 'l': return "ł";
    case 'n': return "ñńň";
    case 'o': return "òóôöõøœ";
    case 'r': return "ř";
    case 's': return "ßśšş";
    case 't': return "þť";
    case 'u': return "ùúûüů";
    case 'y': return "ýÿ";
    case 'z': return "źżž";
    case '.': return ",?!:;-…";
    case '\'': return "\"’“”,&";
    case '@': return "-_+";
    case '/': return "-_?";
    case '$': return "€£¥";
    case '?': return "¿";
    case '!': return "¡";
    case '-': return "–—";
    }
    return NULL;
}

/* One character as typed with shift on. Covers the letters offered above. */
static void kb_upper(char *s)
{
    unsigned char *u = (unsigned char *)s;
    if (u[0] >= 'a' && u[0] <= 'z') u[0] -= 32;
    else if (u[0] == 0xc3 && u[1] >= 0xa0 && u[1] != 0xbf) u[1] -= 32;
    else if (u[0] == 0xc3 && u[1] == 0xbf) { u[0] = 0xc5; u[1] = 0xb8; }   /* ÿ */
    else if (u[0] == 0xc4 || u[0] == 0xc5) {
        /* these come in pairs: capital first, even in most of the block, odd from Ĺ to ň and from Ź on */
        unsigned cp = (u[0] & 0x1f) << 6 | (u[1] & 0x3f);
        int odd_cap = (cp >= 0x139 && cp <= 0x148) || (cp >= 0x179 && cp <= 0x17e);
        if (odd_cap ? !(cp & 1) : cp & 1) cp--;
        u[0] = 0xc0 | cp >> 6;
        u[1] = 0x80 | (cp & 0x3f);
    }
}

static size_t kb_char(const char *s, char *out)   /* copies one UTF-8 character */
{
    size_t n = 1;
    while (((unsigned char)s[n] & 0xc0) == 0x80) n++;
    memcpy(out, s, n);
    out[n] = 0;
    return n;
}

/* A bookmark may go without a name; the rest need one. */
static int kb_ready(void) { return kb_text[0] || TOP.id == KB_MARK || TOP.id == KB_MARK_RENAME || TOP.id >= KB_TAG; }

static const char *kb_enter_label(void)
{
    switch (TOP.v) {
    case V_SEARCH: return "Done";
    case V_POD_FIND: case V_RAD_FIND: return "Search";
    case V_SRV_ADD: return hlp_step_ == 1 || add_field_ < add_last_ ? "Next" : edit_key_[0] ? "Save" : "Sign in";
    default: return TOP.id == KB_PLAYLIST ? "Create" : TOP.id == KB_MARK_RENAME || TOP.id == KB_SERVER ? "Rename"
                  : TOP.id >= KB_EQ_HZ ? "Set" : "Save";
    }
}

static void kb_key(cairo_t *cr, double x, double y, double w, int filled)
{
    gray(cr, 0);
    cairo_set_line_width(cr, 2);
    rrect(cr, x + 5, y, w - 10, KB_KH, 14);
    if (filled) cairo_fill(cr); else cairo_stroke(cr);
    gray(cr, filled ? 0xff : 0);
}

/* Keys at the ends of a row take taps out to the edge of the screen. */
static void kb_hit(double x, double y, double w, int code)
{
    double x1 = x + w;
    if (x < PADX + CW / 10.0) x = 0;
    if (x1 > W - PADX - CW / 20.0 - 2) x1 = W;
    hit(x, y - KB_GAP / 2.0, x1 - x, KB_KH + KB_GAP, A_KEY, code, 1);
}

static void kb_chars(cairo_t *cr, const char *row, double x, double y, double kw)
{
    static const Style st = { F_INTER, 46, 0, 0 };
    for (int c = 0; row[c]; c++, x += kw) {
        char s[4] = { row[c], 0 };
        if (kb_shift) kb_upper(s);
        kb_key(cr, x, y, kw, 0);
        text(cr, &st, x + kw / 2, y + KB_KH / 2.0 + 16, CENTER, 0, s);
        kb_hit(x, y, kw, (unsigned char)row[c]);
    }
}

static void kb_alt_draw(cairo_t *cr)
{
    static const Style st = { F_INTER, 50, 0, 0 };
    int n = 0;
    for (const char *p = kb_alt_; *p; p++) n += ((unsigned char)*p & 0xc0) != 0x80;
    double ow = 112, w = n * ow, h = KB_KH + 12;
    double x = CLAMP(kb_alt_key_.x + kb_alt_key_.w / 2.0 - ow / 2, PADX, W - PADX - w), y = kb_alt_key_.y - h + 2;
    gray(cr, 0xff);
    rrect(cr, x - 6, y - 6, w + 12, h + 12, 20); cairo_fill(cr);
    gray(cr, 0);
    rrect(cr, x, y, w, h, 16); cairo_fill(cr);
    gray(cr, 0xff);
    int at = 0;
    for (const char *p = kb_alt_; *p; at += 1) {
        char s[8];
        int off = (int)(p - kb_alt_);
        p += kb_char(p, s);
        text(cr, &st, x + (at + 0.5) * ow, y + h / 2 + 17, CENTER, 0, s);
        hit(x + at * ow, y - 20, ow, h + 20, A_KB_ALT, off, 1);
    }
}

static void draw_keys(cairo_t *cr)
{
    double kw = CW / 10.0, y = SR_KB_TOP, dy = KB_KH + KB_GAP;
    kb_drawn_ = 1;
    kb_chars(cr, "1234567890", PADX, y, kw);
    y += dy;
    const char *const *rows = kb_sym ? kb_symbols : kb_letters;
    kb_chars(cr, rows[0], PADX, y, kw);
    y += dy;
    kb_chars(cr, rows[1], PADX + kw / 2, y, kw);
    y += dy;
    if (kb_sym) kb_chars(cr, rows[2], PADX, y, kw * 8.5 / 9);
    else {
        kb_key(cr, PADX, y, kw * 1.5, kb_shift != 0);
        ic_shift(cr, (Icon){ PADX + kw * 0.75, y + KB_KH / 2.0, 52 }, kb_shift == 2);
        kb_hit(PADX, y, kw * 1.5, KC_SHIFT);
        kb_chars(cr, rows[2], PADX + kw * 1.5, y, kw);
    }
    kb_key(cr, PADX + kw * 8.5, y, kw * 1.5, 0);
    ic_backspace(cr, (Icon){ PADX + kw * 9.25, y + KB_KH / 2.0, 54 });
    kb_hit(PADX + kw * 8.5, y, kw * 1.5, KC_DEL);
    y += dy;

    /* the bottom row: what the field needs most sits beside the space bar */
    int addr = TOP.v == V_SRV_ADD && add_field_ == 0;
    const char *left = kb_sym ? "'`" : addr ? ":/" : TOP.v == V_SRV_ADD ? "@" : "'", *right = kb_sym ? ",." : ".";
    double x = PADX, nl = (double)strlen(left), nr = (double)strlen(right);
    kb_key(cr, x, y, kw * 1.5, 0);
    text(cr, &T_BTN, x + kw * 0.75, y + KB_KH / 2.0 + 11, CENTER, 0, kb_sym ? "abc" : "#+=");
    kb_hit(x, y, kw * 1.5, KC_SYM);
    x += kw * 1.5;
    kb_chars(cr, left, x, y, kw);
    x += kw * nl;
    double sw = kw * (6 - nl - nr);
    kb_key(cr, x, y, sw, 0);
    text(cr, &T_BTN, x + sw / 2, y + KB_KH / 2.0 + 11, CENTER, 0, "space");
    kb_hit(x, y, sw, ' ');
    x += sw;
    kb_chars(cr, right, x, y, kw);
    x += kw * nr;
    kb_key(cr, x, y, kw * 2.5, 1);
    text(cr, &T_BTN, x + kw * 1.25, y + KB_KH / 2.0 + 11, CENTER, 0, kb_enter_label());
    kb_hit(x, y, kw * 2.5, KC_ENTER);
    if (kb_alt_[0]) kb_alt_draw(cr);
}

/* ---- typing ---- */

static int kb_signing(void)
{
    Browse *b;
    browse_lock(&b);
    int busy = b->busy;
    browse_unlock();
    return busy;
}

static enum Present kb_enter(int x)
{
    Hit q = { .act = A_NONE };
    switch (TOP.v) {
    case V_SEARCH: srch_kb = 0; return P_NAV;
    case V_POD_FIND: case V_RAD_FIND: find_kb_ = 0; find_run(); return P_NAV;
    case V_SRV_ADD:
        if (hlp_step_ == 1) { if (add_text_[0][0]) q.act = A_HLP_NEXT; }
        else if (add_field_ < add_last_) { add_field_++; kb_shift = kb_sym = 0; return P_UPDATE; }
        else if (add_text_[0][0] && (!add_last_ || add_text_[1][0]) && !kb_signing()) q.act = A_SRV_SIGNIN;
        break;
    default: if (kb_ready()) q.act = A_KB_DONE;
    }
    return q.act == A_NONE ? P_FAST : act(&q, x);
}

static void kb_changed(void)
{
    if (TOP.v == V_SEARCH) { search_run(); TOP.page = 0; }
    if (TOP.v == V_KEYBOARD && !kb_text[0] && !kb_shift) kb_shift = 1;
    size_t l = strlen(kb_text);   /* a second artist or genre starts with a capital too */
    if (TOP.v == V_KEYBOARD && TOP.id >= KB_TAG && l > 1 && !strcmp(kb_text + l - 2, "; ") && !kb_shift) kb_shift = 1;
}

static void kb_type(const char *s)
{
    if (!kb_insert(s)) return;
    if (kb_shift == 1) kb_shift = 0;
    kb_changed();
}

static enum Present kb_press(int code, int x)
{
    kb_alt_[0] = 0;
    switch (code) {
    case KC_SHIFT:
        kb_shift = kb_shift == 1 && now_ms() - kb_shift_at_ < 700 ? 2 : !kb_shift;
        kb_shift_at_ = now_ms();
        return P_FAST;
    case KC_SYM: kb_sym = !kb_sym; return P_FAST;
    case KC_DEL: if (kb_delete(0)) kb_changed(); return P_FAST;
    case KC_ENTER: return kb_enter(x);
    }
    char s[4] = { (char)code, 0 };
    if (kb_shift) kb_upper(s);
    kb_type(s);
    return P_FAST;
}

/* A key held down. 1 when it opened its accents. */
static int kb_hold(const Hit *h)
{
    const char *a = h->act == A_KEY ? kb_alts(h->arg) : NULL;
    if (!a) return 0;
    size_t o = 0;
    while (*a && o + 5 < sizeof kb_alt_) {
        char s[8];
        a += kb_char(a, s);
        if (kb_shift && strcmp(s, "ß")) kb_upper(s);
        memcpy(kb_alt_ + o, s, strlen(s));
        o += strlen(s);
    }
    kb_alt_[o] = 0;
    kb_alt_key_ = h->r;
    return 1;
}

static enum Present kb_alt_pick(int off)
{
    char s[8];
    if (off >= (int)strlen(kb_alt_)) return P_FAST;
    kb_char(kb_alt_ + off, s);
    kb_alt_[0] = 0;
    kb_type(s);
    return P_FAST;
}
