/* A folder of the music drive. Included by ui.c. */
/* ===================================================================== */
/* Queue                                                                   */
/* ===================================================================== */

/* ===================================================================== */
/* Folder                                                                  */
/* ===================================================================== */

#define F_TOP 456
#define F_PER ((PAGER_Y - F_TOP) / 112)

static void draw_folder(cairo_t *cr)
{
    Frame *f = &TOP;
    Folder *fd = &folders_[f->id];
    draw_back(cr, fd->parent > 0 ? folders_[fd->parent].name : "Folders");
    gray(cr, 0);
    text(cr, &T_H1, PADX, 232, LEFT, CW, fd->name);
    char meta[96];
    if (fd->nsubs) snprintf(meta, sizeof meta, "%d folder%s \xc2\xb7 %d song%s", fd->nsubs, fd->nsubs == 1 ? "" : "s",
                            fd->total, fd->total == 1 ? "" : "s");
    else snprintf(meta, sizeof meta, "%d song%s", fd->total, fd->total == 1 ? "" : "s");
    gray(cr, 0x55);
    text(cr, &T_META, PADX, 288, LEFT, CW, meta);
    if (fd->total) {
        double by0 = 328;
        gray(cr, 0);
        double pw = 32 + 40 + 14 + text_w(&T_BTN, "Play all") + 40;
        pill(cr, PADX, by0, pw, 96, 1);
        gray(cr, 0xff);
        ic_play(cr, (Icon){ PADX + 32 + 20, by0 + 48, 40 });
        text(cr, &T_BTN, PADX + 32 + 40 + 14, by0 + 59, LEFT, 0, "Play all");
        hit(PADX, by0, pw, 96, A_PLAY_VIEW, 0, 1);
        double sx = PADX + pw + 20, sw = 28 + 40 + 14 + text_w(&T_BTN, "Shuffle") + 36;
        gray(cr, 0);
        pill(cr, sx, by0, sw, 96, 0);
        ic_shuffle(cr, (Icon){ sx + 28 + 20, by0 + 48, 40 });
        text(cr, &T_BTN, sx + 28 + 40 + 14, by0 + 59, LEFT, 0, "Shuffle");
        hit(sx, by0, sw, 96, A_SHUFFLE_VIEW, 0, 1);
    }
    int pages = pages_for(folder_entries(f->id), F_PER);
    f->page = CLAMP(f->page, 0, pages - 1);
    draw_folder_rows(cr, f->id, F_TOP, F_PER, f->page);
    draw_pager(cr, f->page, pages);
    draw_mini(cr);
}
