/* Sound presets and each pair of headphones' own sound, on the Sound page.
 * Included by ui.c; sound.c keeps them. */

static const struct { const char *name; int bass, eq[5], treble; } sound_builtin_[] = {
    { "Flat", 0, { 0, 0, 0, 0, 0 }, 0 },
    { "More bass", 5, { 3, 1, 0, 0, 0 }, 0 },
    { "Voice", -4, { -3, -1, 3, 3, 0 }, -1 },
    { "More treble", 0, { 0, 0, 0, 2, 4 }, 3 },
};
static Sound builtin_sound(int i)
{
    Sound s;
    sound_simple(&s, sound_builtin_[i].bass, sound_builtin_[i].eq, sound_builtin_[i].treble);
    return s;
}
enum { PRESET_SAVED = 20, PRESET_SAVE = 90, PRESET_DELETE };   /* choices on the preset menu; below 20 the built-in ones */

static int snd_seen_ = -1;

/* The player put another sound on: take it into this process's settings,
 * leaving the rest of them as they are here. */
static void sound_follow(void)
{
    if (!S.ok || S.snd == snd_seen_) return;
    snd_seen_ = S.snd;
    Settings keep = cfg;
    settings_load();
    Sound s;
    sound_now(&s);
    cfg = keep;
    sound_use(&s);
}

/* The sound was changed here: save it, and keep it for the headphones it's
 * for (or as the shared one, once some pair has its own). */
static int sound_changed(void)
{
    Sound s, was;
    sound_now(&s);
    if (S.sdev[0]) sound_device_set(S.sdev, &s);
    else if (sound_shared(&was)) sound_shared_set(&s);
    int bad = settings_save();
    ipcf("SETTINGS");
    return bad;
}

/* Which preset is on: its place on the menu, or -1. */
static int preset_now(char *name, size_t cap)
{
    char names[MAX_PRESETS][48];
    Sound v[MAX_PRESETS], s;
    sound_now(&s);
    int n = sound_presets(names, v, MAX_PRESETS);
    for (int i = 0; i < n; i++)
        if (sound_same_tone(&v[i], &s)) { snprintf(name, cap, "%s", names[i]); return PRESET_SAVED + i; }
    for (int i = 0; i < (int)ARRAY_LEN(sound_builtin_); i++)
        if (v[0] = builtin_sound(i), sound_same_tone(&v[0], &s)) { snprintf(name, cap, "%s", sound_builtin_[i].name); return i; }
    snprintf(name, cap, "Your own");
    return -1;
}

static void open_preset_choice(void)
{
    char names[MAX_PRESETS][48], now[64];
    Sound v[MAX_PRESETS];
    int n = sound_presets(names, v, MAX_PRESETS), on = preset_now(now, sizeof now);
    sheet_open(SH_CHOICE, "Preset", "Sets the equalizer");
    for (int i = 0; i < (int)ARRAY_LEN(sound_builtin_); i++) sheet_item(sound_builtin_[i].name, SA_CHOICE, i, i == on);
    for (int i = 0; i < n; i++) sheet_item(names[i], SA_CHOICE, PRESET_SAVED + i, PRESET_SAVED + i == on);
    if (on < 0 && n < MAX_PRESETS) sheet_item("Save this sound as a preset\xe2\x80\xa6", SA_CHOICE, PRESET_SAVE, 0);
    if (on >= PRESET_SAVED) {
        char l[96];
        snprintf(l, sizeof l, "Delete \xe2\x80\x9c%s\xe2\x80\x9d", now);
        sheet_item(l, SA_CHOICE, PRESET_DELETE, 0);
    }
}

static enum Present preset_pick(int v)
{
    char names[MAX_PRESETS][48], now[64];
    Sound p[MAX_PRESETS], s;
    int n = sound_presets(names, p, MAX_PRESETS);
    if (v == PRESET_SAVE) {
        kb_text[0] = 0;
        push(V_KEYBOARD, KB_PRESET);
        return P_NAV;
    }
    if (v == PRESET_DELETE) {
        if (preset_now(now, sizeof now) >= PRESET_SAVED) toast(sound_preset_delete(now) ? "Couldn't delete it" : "Deleted %s", now);
        return P_UPDATE;   /* the sound itself stays as it is */
    }
    Sound built;
    if (v < (int)ARRAY_LEN(sound_builtin_)) built = builtin_sound(v);
    const Sound *pick = v >= PRESET_SAVED ? (v - PRESET_SAVED < n ? &p[v - PRESET_SAVED] : NULL)
                                         : v < (int)ARRAY_LEN(sound_builtin_) ? &built : NULL;
    if (!pick) return P_UPDATE;
    sound_now(&s);
    Sound to = *pick;
    to.balance = s.balance;
    to.mono = s.mono;
    sound_use(&to);
    if (sound_changed()) toast("Couldn't save settings");
    return P_UPDATE;
}

static void preset_named(void)
{
    char name[sizeof kb_text], names[MAX_PRESETS][48];
    Sound s, v[MAX_PRESETS];
    snprintf(name, sizeof name, "%s", kb_text);
    str_trim(name);
    for (int i = 0; i < (int)ARRAY_LEN(sound_builtin_); i++)
        if (!strcasecmp(name, sound_builtin_[i].name)) { toast("%s is taken. Try another name.", sound_builtin_[i].name); return; }
    sound_now(&s);
    if (sound_preset_save(name, &s)) toast(sound_presets(names, v, MAX_PRESETS) >= MAX_PRESETS ? "Delete a preset first" : "Couldn't save it");
    else toast("Saved %s", name);
}

/* The switch: these headphones get a sound of their own, or go back to the shared one. */
static void sound_own_toggle(void)
{
    Sound s, was;
    status_refresh();
    sound_follow();
    if (S.sdev[0]) {
        sound_device_set(S.sdev, NULL);
        toast("Back to the sound the others use");
    } else {
        if (!S.bt[0]) { toast("Connect the headphones first"); return; }
        sound_now(&s);
        if (!sound_shared(&was)) sound_shared_set(&s);   /* what every other pair goes back to */
        sound_device_set(S.bt, &s);
        toast("Changes here now stay with %s", S.bt);
    }
    ipcf("SOUND");
    status_refresh();
    sound_follow();
}
