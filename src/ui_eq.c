/* The equalizer screen: the curve, a dot for each band to drag, and the chosen
 * band's shape and numbers. Included by ui.c; eq.c has the maths.
 * TOP.id is the chosen band. */

#define EQ_DIR MUSIC_DIR "/Equalizer"   /* settings to load, dropped here over USB */

enum { EQF_HZ, EQF_GAIN, EQF_WIDTH };   /* a band's numbers */
enum { EQ_PICK, EQ_ADD = 100, EQ_REMOVE, EQ_ONOFF, EQ_FLAT, EQ_SHAPE = 110, EQ_LESS = 120, EQ_MORE = 130, EQ_TYPE = 140 };   /* A_EQ's arg */

static Rect eqg_;             /* where the curve is */
static int eqg_range_ = 12;   /* dB at its top edge */
static int eq_moved_;         /* a drag changed something the player hasn't heard yet */

static void fmt_hz(char *out, size_t cap, int hz, int unit)
{
    if (hz < 1000) snprintf(out, cap, unit ? "%d Hz" : "%d", hz);
    else if (hz % 1000 == 0) snprintf(out, cap, unit ? "%d kHz" : "%dk", hz / 1000);
    else if (hz % 100 == 0 || !unit) snprintf(out, cap, unit ? "%.1f kHz" : "%.1fk", hz / 1000.0);
    else snprintf(out, cap, "%.2f kHz", hz / 1000.0);
}

static void fmt_gain(char *out, size_t cap, int tenths)
{
    if (tenths % 10) snprintf(out, cap, "%+.1f", tenths / 10.0);
    else if (tenths) snprintf(out, cap, "%+d", tenths / 10);
    else snprintf(out, cap, "0");
}

static double eq_x(double hz) { return eqg_.x + log(hz / EQ_HZ_MIN) / log((double)EQ_HZ_MAX / EQ_HZ_MIN) * eqg_.w; }
static double eq_y(double db) { return eqg_.y + eqg_.h / 2.0 * (1 - CLAMP(db / eqg_range_, -1, 1)); }

/* Steps of about 6%, at round numbers. */
static int eq_round_hz(double hz)
{
    static const double near[] = { 10, 10.6, 11.2, 11.8, 12.5, 13.2, 14, 15, 16, 17, 18, 19, 20, 21.2, 22.4, 23.6, 25, 26.5, 28, 30,
                                   31.5, 33.5, 35.5, 37.5, 40, 42.5, 45, 47.5, 50, 53, 56, 60, 63, 67, 71, 75, 80, 85, 90, 95, 100 };
    double scale = pow(10, floor(log10(hz)) - 1), v = hz / scale, best = near[0];
    for (int i = 1; i < (int)ARRAY_LEN(near); i++) if (fabs(near[i] - v) < fabs(best - v)) best = near[i];
    return CLAMP((int)lround(best * scale), EQ_HZ_MIN, EQ_HZ_MAX);
}

static int eq_step_hz(int hz, int dir)
{
    for (double f = 1.04; f < 1.3; f += 0.02) {
        int v = eq_round_hz(dir > 0 ? hz * f : hz / f);
        if (v != hz) return v;
    }
    return hz;
}

static void eq_curve(cairo_t *cr, int band)   /* -1: the whole sound */
{
    for (int i = 0; i <= 160; i++) {
        double hz = EQ_HZ_MIN * pow((double)EQ_HZ_MAX / EQ_HZ_MIN, i / 160.0);
        double db = band < 0 ? eq_response(cfg.band, cfg.nband, cfg.bass, cfg.treble, hz) : eq_response(&cfg.band[band], 1, 0, 0, hz);
        if (i) cairo_line_to(cr, eq_x(hz), eq_y(db)); else cairo_move_to(cr, eq_x(hz), eq_y(db));
    }
}

static void eq_stepper(cairo_t *cr, double y, double h, const char *label, const char *value, int field)
{
    double xr = W - PADX, bw = 84, vw = 250, cy = y + h / 2;
    gray(cr, 0);
    text(cr, &T_ROW, PADX, cy + 12, LEFT, xr - 2 * bw - vw - PADX - 20, label);
    cairo_set_line_width(cr, 2.5);
    for (int k = 0; k < 2; k++) {
        double cx = k ? xr - bw / 2 : xr - bw - vw - bw / 2;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, bw / 2 - 4, 0, 2 * M_PI);
        cairo_stroke(cr);
        if (k) ic_plus(cr, (Icon){ cx, cy, 40 }); else ic_minus(cr, (Icon){ cx, cy, 40 });
        hit(cx - bw / 2 - 10, y, bw + 20, h, A_EQ, (k ? EQ_MORE : EQ_LESS) + field, 1);
    }
    double vx = xr - bw - vw / 2, tw = text(cr, &T_ROW_ON, vx, cy + 12, CENTER, vw - 20, value);
    gray(cr, 0x99);   /* a line under it: tap to type the number */
    cairo_rectangle(cr, vx - tw / 2, cy + 22, tw, 2);
    cairo_fill(cr);
    hit(vx - vw / 2 + 10, y, vw - 20, h, A_EQ, EQ_TYPE + field, 1);
    row_divider(cr, y + h);
}

static void draw_eq(cairo_t *cr)
{
    int sel = TOP.id = CLAMP(TOP.id, 0, MAX(cfg.nband - 1, 0));
    draw_back(cr, "Sound");
    cairo_set_line_width(cr, 2.5);
    double px = draw_small_pill(cr, W - PADX, 44, "Reset", 0, A_EQ, EQ_FLAT);
    cairo_set_line_width(cr, 2.5);
    draw_small_pill(cr, px, 44, "Load\xe2\x80\xa6", 0, A_SET, SET_EQ_LOAD << 8);
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, "Equalizer");

    double row = H > 1400 ? 112 : 100, chips = 124, below = 56 + chips + 4 * row + 130;
    eqg_ = (Rect){ PADX + 56, 280, CW - 56, (int)CLAMP(H - 280 - below, 200, 660) };
    eqg_range_ = 12;
    for (int i = 0; i < cfg.nband; i++) if (abs(cfg.band[i].gain) > 120) eqg_range_ = 20;
    double x0 = eqg_.x, x1 = eqg_.x + eqg_.w, y0 = eqg_.y, y1 = eqg_.y + eqg_.h;

    /* the grid */
    static const int hzs[] = { 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000 };
    char t[64];
    cairo_set_line_width(cr, 2);
    for (int i = 0; i < (int)ARRAY_LEN(hzs); i++) {
        gray(cr, 0xdd);
        cairo_rectangle(cr, eq_x(hzs[i]) - 1, y0, 2, eqg_.h); cairo_fill(cr);
        gray(cr, 0x55);
        fmt_hz(t, sizeof t, hzs[i], 0);
        text(cr, &T_SMALL, MIN(eq_x(hzs[i]), x1 - 12), y1 + 40, CENTER, 0, t);
    }
    for (int k = -2; k <= 2; k++) {
        int db = k * eqg_range_ / 2;
        gray(cr, k ? 0xdd : 0x88);
        cairo_rectangle(cr, x0, eq_y(db) - 1, eqg_.w, 2); cairo_fill(cr);
        gray(cr, 0x55);
        fmt_gain(t, sizeof t, db * 10);
        text(cr, &T_SMALL, x0 - 14, eq_y(db) + 10, RIGHT, 0, t);
    }

    /* the chosen band on its own, then everything together */
    cairo_save(cr);
    cairo_rectangle(cr, x0, y0 - 4, eqg_.w, eqg_.h + 8);
    cairo_clip(cr);
    if (cfg.nband && cfg.band[sel].gain && !cfg.band[sel].off) {
        eq_curve(cr, sel);
        cairo_line_to(cr, x1, eq_y(0)); cairo_line_to(cr, x0, eq_y(0)); cairo_close_path(cr);
        gray(cr, 0xcc); cairo_fill(cr);
    }
    gray(cr, 0);
    cairo_set_line_width(cr, 7);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    eq_curve(cr, -1);
    cairo_stroke(cr);
    cairo_restore(cr);

    /* the dots; the chosen one last, so it's on top and first in line for the finger */
    for (int k = 0; k <= cfg.nband; k++) {
        int i = k == cfg.nband ? sel : k;
        if (i >= cfg.nband || (k < cfg.nband && i == sel)) continue;
        const EqBand *b = &cfg.band[i];
        double x = eq_x(b->hz), y = eq_y(b->gain / 10.0);
        cairo_new_sub_path(cr);
        cairo_arc(cr, x, y, 28, 0, 2 * M_PI);
        gray(cr, i == sel ? 0 : 0xff); cairo_fill_preserve(cr);
        gray(cr, b->off ? 0x88 : 0); cairo_set_line_width(cr, 3); cairo_stroke(cr);
        gray(cr, i == sel ? 0xff : b->off ? 0x88 : 0);
        snprintf(t, sizeof t, "%d", i + 1);
        text(cr, &T_SMALL, x, y + 10, CENTER, 0, t);
        hit(x - 52, y - 52, 104, 104, A_EQ_DOT, i, 0);
    }

    /* a button for each band: dots can sit on top of each other */
    double y = y1 + 56, cell = CW / (double)(EQ_MAX + 1), cy = y + chips / 2;
    for (int i = 0; i < cfg.nband + (cfg.nband < EQ_MAX); i++) {
        double cx = PADX + cell * (i + 0.5), r = MIN(40, cell / 2 - 5);
        int add = i == cfg.nband, on = !add && i == sel;
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
        gray(cr, !add && cfg.band[i].off ? 0x88 : 0);
        cairo_set_line_width(cr, 2.5);
        if (on) cairo_fill(cr); else cairo_stroke(cr);
        if (add) ic_plus(cr, (Icon){ cx, cy, 40 });
        else {
            gray(cr, on ? 0xff : cfg.band[i].off ? 0x88 : 0);
            snprintf(t, sizeof t, "%d", i + 1);
            text(cr, &T_ROW_ON, cx, cy + 13, CENTER, 0, t);
        }
        hit(cx - cell / 2, y, cell, chips, A_EQ, add ? EQ_ADD : EQ_PICK + i, 1);
    }
    y += chips;
    row_divider(cr, y);

    if (cfg.nband) {
        const EqBand *b = &cfg.band[sel];
        static const char *const shapes[EQ_KINDS] = { "Bell", "Low shelf", "High shelf" };
        gray(cr, 0);
        text(cr, &T_ROW, PADX, y + row / 2 + 12, LEFT, 200, "Shape");
        double xr = W - PADX;
        for (int k = EQ_KINDS - 1; k >= 0; k--) {
            cairo_set_line_width(cr, 2.5);
            xr = draw_small_pill(cr, xr, y + (row - 76) / 2, shapes[k], b->kind == k, A_EQ, EQ_SHAPE + k);
        }
        row_divider(cr, y + row);
        y += row;
        fmt_hz(t, sizeof t, b->hz, 1);
        eq_stepper(cr, y, row, b->kind == EQ_PEAK ? "Centre" : "From", t, EQF_HZ);
        y += row;
        fmt_gain(t, sizeof t - 4, b->gain);
        strcat(t, " dB");
        eq_stepper(cr, y, row, "Amount", t, EQF_GAIN);
        y += row;
        snprintf(t, sizeof t, "Q %.2f", b->q / 100.0);
        eq_stepper(cr, y, row, b->kind == EQ_PEAK ? "Narrowness" : "Steepness", t, EQF_WIDTH);
        y += row;
        cairo_set_line_width(cr, 2.5);
        double bx = draw_small_pill(cr, W - PADX, y + 24, "Remove", 0, A_EQ, EQ_REMOVE);
        cairo_set_line_width(cr, 2.5);
        bx = draw_small_pill(cr, bx, y + 24, b->off ? "Turn on" : "Turn off", 0, A_EQ, EQ_ONOFF);
        double pre = cfg.eq_pre == EQ_PRE_AUTO ? -eq_loudest(cfg.band, cfg.nband, cfg.bass, cfg.treble) : cfg.eq_pre / 10.0;
        if (pre < -0.05) {
            snprintf(t, sizeof t, "Preamp %.1f dB", pre);
            gray(cr, 0x55);
            text(cr, &T_META, PADX, y + 73, LEFT, bx - PADX - 10, t);
        }
    } else {
        gray(cr, 0x55);
        text(cr, &T_ROW, PADX, y + 90, LEFT, CW, "Tap + to add a band");
    }
}

/* The finger moves a band: sideways for where, up and down for how much. */
static enum Present eq_dot(int i, int x, int y, int commit)
{
    if (i < 0 || i >= cfg.nband) return -1;
    EqBand *b = &cfg.band[i], was = *b;
    int picked = TOP.id != i;
    TOP.id = i;
    double dx = x - eq_x(b->hz), dy = y - eq_y(b->gain / 10.0);
    if (eq_moved_ || dx * dx + dy * dy > 30 * 30) {   /* not for a plain tap */
        double at = CLAMP((x - eqg_.x) / (double)eqg_.w, 0, 1);
        b->hz = eq_round_hz(EQ_HZ_MIN * pow((double)EQ_HZ_MAX / EQ_HZ_MIN, at));
        double db = CLAMP((eqg_.y + eqg_.h / 2.0 - y) / (eqg_.h / 2.0), -1, 1) * eqg_range_;
        b->gain = (int)lround(db * 2) * 5;
        if (abs(b->gain) <= 5) b->gain = 0;
    }
    int changed = memcmp(&was, b, sizeof was) != 0;
    static double last;
    if (changed) eq_moved_ = 1;
    if (eq_moved_ && (commit || now_ms() - last > 350)) {
        last = now_ms();
        if (sound_changed() && commit) toast("Couldn't save settings");
    }
    if (commit) eq_moved_ = 0;
    return commit ? P_UPDATE : changed || picked ? P_FAST : (enum Present)-1;
}

static int eq_add(void)
{
    if (cfg.nband >= EQ_MAX) { toast("Ten bands is the most"); return -1; }
    /* in the middle of the widest gap */
    int hz[EQ_MAX + 2], n = 0;
    hz[n++] = 30;
    for (int i = 0; i < cfg.nband; i++) hz[n++] = cfg.band[i].hz;
    hz[n++] = 16000;
    double best = 0, at = 1000;
    for (int i = 0; i < n; i++) {
        int up = 0;
        for (int k = 0; k < n; k++) if (hz[k] > hz[i] && (!up || hz[k] < up)) up = hz[k];
        if (up && log((double)up / hz[i]) > best) { best = log((double)up / hz[i]); at = sqrt((double)up * hz[i]); }
    }
    cfg.band[cfg.nband] = (EqBand){ EQ_PEAK, eq_round_hz(at), 0, 110, 0 };
    return cfg.nband++;
}

static enum Present eq_act(int arg)
{
    if (arg < EQ_ADD) { TOP.id = arg; return P_UPDATE; }
    if (arg == EQ_ADD) {
        int i = eq_add();
        if (i < 0) return P_UPDATE;
        TOP.id = i;
    } else if (arg == EQ_FLAT) {
        cfg.bass = cfg.treble = 0;
        cfg.eq_pre = EQ_PRE_AUTO;
        eq_default(cfg.band, &cfg.nband);
        TOP.id = 0;
        toast("The equalizer is flat again");
    } else {
        if (TOP.id >= cfg.nband) return P_UPDATE;
        EqBand *b = &cfg.band[TOP.id];
        if (arg == EQ_REMOVE) {
            memmove(b, b + 1, sizeof *b * (size_t)(cfg.nband - 1 - TOP.id));
            cfg.nband--;
            TOP.id = MAX(0, MIN(TOP.id, cfg.nband - 1));
        } else if (arg == EQ_ONOFF) b->off = !b->off;
        else if (arg >= EQ_TYPE) {
            int f = arg - EQ_TYPE;
            if (f == EQF_HZ) snprintf(kb_text, sizeof kb_text, "%d", b->hz);
            else snprintf(kb_text, sizeof kb_text, f == EQF_GAIN ? "%.1f" : "%.2f", f == EQF_GAIN ? b->gain / 10.0 : b->q / 100.0);
            push(V_KEYBOARD, KB_EQ_HZ + f);
            return P_NAV;
        } else if (arg >= EQ_LESS) {
            int dir = arg >= EQ_MORE ? 1 : -1, f = arg - (dir > 0 ? EQ_MORE : EQ_LESS);
            if (f == EQF_HZ) b->hz = eq_step_hz(b->hz, dir);
            else if (f == EQF_GAIN) b->gain = dir > 0 ? (int)floor(b->gain / 5.0 + 1) * 5 : (int)ceil(b->gain / 5.0 - 1) * 5;
            else {
                static const int qs[] = { 10, 20, 30, 40, 50, 60, 71, 80, 90, 100, 110, 125, 141, 160, 180, 200, 250, 300, 400, 500, 600, 800, 1000 };
                int k = dir > 0 ? 0 : (int)ARRAY_LEN(qs) - 1;
                while (k >= 0 && k < (int)ARRAY_LEN(qs) && (dir > 0 ? qs[k] <= b->q : qs[k] >= b->q)) k += dir;
                if (k >= 0 && k < (int)ARRAY_LEN(qs)) b->q = qs[k];
            }
        } else if (arg >= EQ_SHAPE) b->kind = arg - EQ_SHAPE;
    }
    eq_tidy(cfg.band, &cfg.nband);
    if (sound_changed()) toast("Couldn't save settings");
    return P_UPDATE;
}

/* A number typed for the band under the keyboard. 0 when it isn't one. */
static int eq_typed(int field)
{
    char t[40], *end;
    snprintf(t, sizeof t, "%s", kb_text);
    for (char *c = t; *c; c++) if (*c == ',') *c = '.';
    double v = strtod(t, &end);
    while (*end == ' ') end++;
    if (field == EQF_HZ && (*end == 'k' || *end == 'K')) { v *= 1000; end++; }
    if (end == t || *end) { toast("Type a number"); return 0; }
    static const double lo[] = { EQ_HZ_MIN, -EQ_GAIN_MAX / 10.0, EQ_Q_MIN / 100.0 }, hi[] = { EQ_HZ_MAX, EQ_GAIN_MAX / 10.0, EQ_Q_MAX / 100.0 };
    if (!(v >= lo[field] && v <= hi[field])) { toast("Between %g and %g", lo[field], hi[field]); return 0; }
    int i = depth_ > 1 ? stack_[depth_ - 2].id : 0;
    if (i >= cfg.nband) return 1;
    EqBand *b = &cfg.band[i];
    if (field == EQF_HZ) b->hz = (int)lround(v);
    else if (field == EQF_GAIN) b->gain = (int)lround(v * 10);
    else b->q = (int)lround(v * 100);
    if (sound_changed()) toast("Couldn't save settings");
    return 1;
}

/* ---- loading headphone settings ---- */

static char eq_files_[9][128];

static int eq_file_cmp(const void *a, const void *b) { return strcasecmp(a, b); }

static void open_eq_load(void)
{
    int n = 0;
    DIR *d = opendir(EQ_DIR);
    struct dirent *e;
    while (d && (e = readdir(d)) && n < (int)ARRAY_LEN(eq_files_)) {
        size_t l = strlen(e->d_name);
        if (e->d_name[0] == '.' || l < 5 || l >= sizeof eq_files_[0] || strcasecmp(e->d_name + l - 4, ".txt")) continue;
        snprintf(eq_files_[n++], sizeof eq_files_[0], "%s", e->d_name);
    }
    if (d) closedir(d);
    qsort(eq_files_, (size_t)n, sizeof eq_files_[0], eq_file_cmp);
    sheet_open(SH_CHOICE, "Load headphone settings", n ? "From the Equalizer folder in music" : "AutoEq and Equalizer APO text files work");
    for (int i = 0; i < n; i++) {
        char l[128];
        snprintf(l, sizeof l, "%.*s", (int)strlen(eq_files_[i]) - 4, eq_files_[i]);
        sheet_item(l, SA_CHOICE, i, 0);
    }
    sheet_item("Paste from a phone or computer", SA_CHOICE, 99, 0);
}

static enum Present eq_load_pick(int v)
{
    if (v == 99) { open_upload(); return P_NAV; }
    char p[400], *txt;
    EqBand b[EQ_MAX];
    int n = 0, found;
    snprintf(p, sizeof p, EQ_DIR "/%s", eq_files_[v]);
    if (read_file(p, &txt, NULL)) { toast("Couldn't read it"); return P_UPDATE; }
    found = eq_import(txt, b, &n);
    free(txt);
    if (!found) { toast("No parametric settings in that file"); return P_UPDATE; }
    memcpy(cfg.band, b, sizeof cfg.band);
    cfg.nband = n;
    cfg.bass = cfg.treble = 0;
    cfg.eq_pre = EQ_PRE_AUTO;
    if (sound_changed()) toast("Couldn't save settings");
    else if (found > n) toast("Loaded the first %d of %d bands", n, found);
    else toast("Loaded %d bands", n);
    return P_UPDATE;
}
