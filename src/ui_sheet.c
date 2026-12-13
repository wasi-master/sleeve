/* Menus over the screen, notes at the bottom, and naming things. Included by ui.c. */
/* ===================================================================== */
/* Sheet, toast, keyboard                                                  */
/* ===================================================================== */

#define SHEET_ROW 108


/* Menus: a picture per action. Lists of like items (playlists, choices) go without. */
enum SetId {
    SET_SRV_ON = 100, SET_SRV_SYNC, SET_SRV_EVERY, SET_SRV_NAME, SET_SRV_ADDR, SET_SRV_LOGIN, SET_SRV_LIB, SET_SRV_RATE,
    SET_SRV_OPTS, SET_SRV_PHONE, SET_SRV_CLEAR, SET_SRV_ALL, SET_SRV_REMOVE, SET_SRV_OPT, SET_SRV_HOURS, SET_SRV_RETRY,   /* one media server's page */
    SET_TAB = 1, SET_START_TAB, SET_START_VIEW, SET_LEVEL, SET_RESUME, SET_UPLOAD_CODE, SET_SERVERS, SET_UPLOAD,
    SET_PAGE, SET_BALANCE, SET_MONO, SET_SOUND_RESET, SET_CROSSFADE, SET_THEME,
    SET_TEXT, SET_TIMEOUT, SET_IDLE_SLEEP, SET_PROGRESS, SET_MINLEN, SET_RETAG, SET_CLEAR_CACHE, SET_CACHE_GB, SET_CLEAR_ART,
    SET_CLEAR_HISTORY, SET_RESET, SET_BAL_RESET, SET_STATUS_BAR,
    SET_POD_AUTODL, SET_POD_DELETE, SET_POD_BACK, SET_POD_FWD, SET_POD_SPEED, SET_CLEAR_PODS, SET_SCROB_PAUSE, SET_SCROB_LB_OFF,
    SET_SCROB_LFM_OFF, SET_SPOTIFY, SET_SPOT_RATE, SET_SPOT_FORGET, SET_PRESET, SET_OWN_SOUND, SET_LOOKUP, SET_LOOKUP_LYRICS, SET_FIND_COVERS,
    SET_EQ_EDIT, SET_EQ_PRE, SET_EQ_LOAD, SET_BACKUP, SET_BACKUP_SIGNINS, SET_RESTORE, SET_UPDATE, SET_BUTTON, SET_AHEAD, SET_AHEAD_CHARGING,
};

static IconFn row_icon_id(int id);
static IconFn tab_icon(int t);
static void ic_heart_full(cairo_t *cr, Icon ic) { ic_heart(cr, ic, 1); }

/* Choices that differ in kind get a picture each; lists of numbers have one,
 * beside the sheet's title. */
static IconFn choice_icon(const SheetItem *it)
{
    if (sheet_.choice == SET_START_TAB) return tab_icon(it->arg);
    if (sheet_.choice == SET_THEME) return it->arg == THEME_DARK ? ic_moon : ic_sun;
    if (sheet_.choice == SET_LEVEL) return it->arg == RG_OFF ? ic_close : it->arg == RG_TRACK ? ic_note : ic_disc;
    if (sheet_.choice >= CH_SORT) {
        const char *l = it->label;
        return !strcmp(l, "Artist") ? ic_person : !strcmp(l, "Album") || !strcmp(l, "Most albums") ? ic_disc
             : !strcmp(l, "Newest") ? ic_star : !strcmp(l, "Recently added") ? ic_plus : !strcmp(l, "Longest") ? ic_clock
             : !strcmp(l, "Most songs") ? ic_note : ic_text_size;
    }
    return NULL;
}

static IconFn sheet_icon(const SheetItem *it)
{
    switch (it->act) {
    case 0: return ic_close;
    case SA_CHOICE: return choice_icon(it);
    case SA_SLEEP: return it->arg == 0 ? ic_close : it->arg == -1 ? ic_note : it->arg == -2 ? ic_list : ic_clock;
    case SA_TO_PLAYLIST: return lib->playlists[it->arg].favourites ? ic_heart_full : ic_list;
    case SA_POD_NEXT: return ic_play_next;
    case SA_POD_QUEUE: return ic_list;
    case SA_POD_GET: return ic_download;
    case SA_POD_SHOW: return ic_list;
    case SA_POD_RMDL: return ic_trash;
    case SA_POD_PLAYED: case SA_POD_ALLPLAYED: return ic_check;
    case SA_POD_UNSUB: case SA_RAD_REMOVE: return ic_minus;
    case SA_PLAY_NEXT: case SA_Q_NEXT: return ic_play_next;
    case SA_ADD_QUEUE: return ic_list;
    case SA_ADD_PLAYLIST: case SA_NEW_PLAYLIST: return ic_plus;
    case SA_GOTO_ALBUM: return ic_disc;
    case SA_GOTO_ARTIST: return ic_person;
    case SA_PL_REMOVE: case SA_Q_REMOVE: return ic_minus;
    case SA_PL_UP: return ic_arrow_up;
    case SA_PL_DOWN: return ic_arrow_down;
    case SA_DELETE_PL: case SA_DELETE_YES: return ic_trash;
    case SA_MORE: return ic_more;
    case SA_OPEN_FOLDER: return ic_folder;
    case SA_FILE_INFO: return ic_info;
    case SA_EDIT_TAGS: return ic_text_size;
    case SA_KEEP_OFFLINE: case SA_KEEP_PL: return ic_download;
    case SA_UNKEEP_PL: return ic_cloud;
    case SA_RADIO: return ic_radio;
    case SA_LYR_FIND: case SA_LYR_FORGET: return ic_doc;
    case SA_ART_FIND: case SA_ART_FORGET: return ic_image;
    case SA_MARK_RENAME: return ic_text_size;
    case SA_MARK_DELETE: return ic_trash;
    case SA_BT_DEV: case SA_BT_NEW: return ic_bluetooth;
    case SA_BT_SCAN: return ic_search;
    case SA_BT_POWER: return ic_power;
    case SA_HOME_LIB: return ic_library;
    case SA_HOME_KINDLE: return ic_close;
    case SA_QUIT_ALL: return ic_power;
    }
    return NULL;
}

static void draw_sheet(cairo_t *cr)
{
    nhits = 0; /* the screen underneath doesn't take taps while a sheet is up */
    hit(0, 0, W, H, A_SHEET_CLOSE, 0, 0);
    int n = sheet_.n;
    double head = sheet_.sub[0] ? 150 : 112;
    double row = MIN(SHEET_ROW, (H - head - 60) / MAX(n, 1));   /* a long list at large text: closer together */
    double h = head + n * row + 40;
    double y0 = H - h;
    /* the page above gets a light screen so the sheet reads as on top */
    cairo_save(cr);
    cairo_rectangle(cr, 0, 0, W, y0);
    cairo_clip(cr);
    gray(cr, 0xff);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
    cairo_paint(cr);
    cairo_restore(cr);
    gray(cr, 0xff);
    cairo_rectangle(cr, 0, y0, W, h);
    cairo_fill(cr);
    gray(cr, 0);
    cairo_rectangle(cr, 0, y0, W, 4);
    cairo_fill(cr);
    hit(0, y0, W, h, A_NONE, 0, 0); /* taps on the sheet's blank parts do nothing */
    double hx = PADX;
    IconFn hic = sheet_.kind != SH_CHOICE ? NULL : sheet_.choice >= CH_SORT ? ic_sliders
               : sheet_.choice == CH_BOOK_SPEED ? ic_speed : sheet_.choice == CH_TAG_COVER ? ic_image
               : sheet_.choice >= CH_TAG_FILL && sheet_.choice <= CH_TAG_LEAVE ? ic_text_size : row_icon_id(sheet_.choice);
    if (hic) { hic(cr, (Icon){ PADX + 26, y0 + (sheet_.sub[0] ? 82 : 58), 52 }); hx += ROW_IN; }
    text(cr, &T_CONTEXT, hx, y0 + 70, LEFT, CW - 80 - (hx - PADX), sheet_.title);
    if (sheet_.sub[0]) { gray(cr, 0x55); text(cr, &T_META, hx, y0 + 116, LEFT, CW - 80 - (hx - PADX), sheet_.sub); }
    gray(cr, 0);
    ic_close(cr, (Icon){ W - PADX - 28, y0 + 58, 44 });
    hit(W - PADX - 84, y0 + 4, 112, 108, A_SHEET_CLOSE, 0, 1);
    for (int i = 0; i < n; i++) {
        SheetItem *it = &sheet_.items[i];
        double y = y0 + head + i * row;
        gray(cr, 0xdd);
        cairo_rectangle(cr, PADX, y, CW, 2);
        cairo_fill(cr);
        gray(cr, 0);
        IconFn icf = sheet_icon(it);
        double lx = PADX;
        if (icf) { icf(cr, (Icon){ PADX + 24, y + row / 2, 46 }); lx += 76; }
        text(cr, it->on ? &T_ROW_ON : &T_ROW, lx, y + row / 2 + 14, LEFT, CW - 80 - (lx - PADX), it->label);
        if (it->on) { gray(cr, 0); cairo_arc(cr, W - PADX - 20, y + row / 2, 12, 0, 2 * M_PI); cairo_fill(cr); }
        hit(0, y + 2, W, row - 2, A_SHEET, i, 1);
    }
}

static void draw_toast(cairo_t *cr)
{
    double tw = MIN(text_w(&T_BTN, toast_), CW - 80);
    double w = tw + 80, h = 88;
    double y = (S.ok && S.path[0] && TOP.v != V_NOW && TOP.v != V_KEYBOARD ? H - MINI_H : H) - h - 36;
    double x = (W - w) / 2;
    gray(cr, 0);
    pill(cr, x, y, w, h, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W / 2.0, y + h / 2 + 11, CENTER, tw, toast_);
}

static double mark_new_pos_;
static const char *const tag_names_[TF_N] = { "Title", "Artist", "Album", "Album artist", "Genre", "Year", "Track", "Disc" };
#include "keyboard.c"

static void draw_keyboard(cairo_t *cr)
{
    draw_back(cr, "Cancel");
    hits[nhits - 1].act = A_KB_CANCEL;
    int kind = TOP.id, tag = kind >= KB_TAG;
    static const char *const titles[] = { "New playlist", "New bookmark", "Rename bookmark", "New preset", "Rename server",
                                         "Centre", "Amount", "Narrowness" };
    static const char *const go[] = { "Create playlist", "Save bookmark", "Rename", "Save preset", "Rename", "Set", "Set", "Set" };
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, tag ? tag_names_[kind - KB_TAG] : titles[kind]);
    const char *done = tag ? "Set" : go[kind];
    char sub[96] = "";
    if (tag) tag_kb_sub(sub, sizeof sub);
    else if (kind == KB_PLAYLIST) snprintf(sub, sizeof sub, "%d song%s will go in", kb_ntracks, kb_ntracks == 1 ? "" : "s");
    else if (kind == KB_MARK) {
        char at[32];
        fmt_duration(at, sizeof at, mark_new_pos_);
        snprintf(sub, sizeof sub, "At %s. The name is optional.", at);
    } else if (kind == KB_PRESET) snprintf(sub, sizeof sub, "Keeps the equalizer as it is now");
    else if (kind == KB_EQ_HZ) snprintf(sub, sizeof sub, "In Hz, from 20 to 20000");
    else if (kind == KB_EQ_GAIN) snprintf(sub, sizeof sub, "In dB, from \xe2\x88\x92" "20 to 20");
    else if (kind == KB_EQ_Q) snprintf(sub, sizeof sub, "The Q, from 0.1 to 10");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 288, LEFT, CW, sub);

    /* the name field */
    double fy = 340;
    gray(cr, 0);
    cairo_rectangle(cr, PADX, fy + 110, CW, 3);
    cairo_fill(cr);
    Style field = { F_DISPLAY_IT, 72, 0, 0 };
    kb_field(cr, &field, PADX, fy + 86, CW, 1, 0, tag ? "" : "Name");
    hit(PADX, fy, CW, 120, A_KB_CARET, 0, 0);
    draw_keys(cr);
    /* create */
    double cw = 40 + text_w(&T_BTN, done) + 40, cy = fy + 160;
    if (cy + 96 > SR_KB_TOP) {   /* bigger text: no room, and the keyboard has the same button */
        if (tag) draw_tag_suggest(cr, fy + 120);
        return;
    }
    gray(cr, kb_ready() ? 0 : 0xaa);
    pill(cr, W - PADX - cw, cy, cw, 96, 1);
    gray(cr, 0xff);
    text(cr, &T_BTN, W - PADX - cw / 2, cy + 59, CENTER, 0, done);
    if (tag) draw_tag_suggest(cr, cy + 110);
    if (kb_ready()) hit(W - PADX - cw, cy, cw, 96, A_KB_DONE, 0, 1);
}
