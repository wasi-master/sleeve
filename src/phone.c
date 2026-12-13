/* Phone page calls for podcasts, radio and scrobbling. Handled calls return
 * JSON: {"ok":true,...} or {"ok":false,"error":"..."} with a 4xx status.
 * Unknown targets return 0, which the caller answers with a plain-text 404.
 * These block while the Kindle talks to the internet; the page shows a
 * spinner. */
#include "common.h"
#include "phone.h"
#include "podcast.h"
#include "radio.h"
#include "scrobble.h"
#include "sound.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static pthread_mutex_t mu_ = PTHREAD_MUTEX_INITIALIZER;
static int changed_;

int phone_take_changed(void)
{
    pthread_mutex_lock(&mu_);
    int c = changed_;
    changed_ = 0;
    pthread_mutex_unlock(&mu_);
    return c;
}
static void mark_changed(void) { pthread_mutex_lock(&mu_); changed_ = 1; pthread_mutex_unlock(&mu_); }

static int fail(char **out, int status, const char *err)
{
    cJSON *j = cJSON_CreateObject();
    cJSON_AddFalseToObject(j, "ok");
    cJSON_AddStringToObject(j, "error", err);
    *out = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    return status;
}

static int done(char **out, cJSON *j)
{
    if (!j) j = cJSON_CreateObject();
    cJSON_AddTrueToObject(j, "ok");
    *out = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    return 200;
}

static cJSON *listing(void)
{
    cJSON *j = cJSON_CreateObject();
    cJSON *pa = cJSON_AddArrayToObject(j, "podcasts");
    PodFeed *f;
    int n = pod_feeds(&f);
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "key", f[i].key);
        cJSON_AddStringToObject(o, "title", f[i].title);
        cJSON_AddStringToObject(o, "author", f[i].author);
        cJSON_AddStringToObject(o, "url", f[i].url);
        cJSON_AddNumberToObject(o, "episodes", f[i].nep);
        cJSON_AddItemToArray(pa, o);
    }
    free(f);
    cJSON *sa = cJSON_AddArrayToObject(j, "stations");
    Station *s;
    n = radio_saved(&s);
    for (int i = 0; i < n; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", s[i].name);
        cJSON_AddStringToObject(o, "url", s[i].url);
        cJSON_AddItemToArray(sa, o);
    }
    free(s);
    ScrobbleCfg c;
    scrobble_cfg_load(&c);
    ScrobbleStatus st;
    scrobble_status(&st);
    cJSON *sc = cJSON_AddObjectToObject(j, "scrobble");
    cJSON_AddStringToObject(sc, "lb", c.lb_token[0] ? c.lb_user : "");
    cJSON_AddStringToObject(sc, "lastfm", c.lfm_sk[0] ? c.lfm_user : "");
    cJSON_AddBoolToObject(sc, "lastfm_key", scrobble_lfm_has_key(&c));
    cJSON_AddNumberToObject(sc, "waiting", MAX(st.queued_lb, st.queued_lfm));
    cJSON_AddNumberToObject(sc, "sent", st.sent);
    cJSON_AddStringToObject(sc, "error", st.err_lfm[0] ? st.err_lfm : st.err_lb);
    return j;
}

int phone_api(const char *method, const char *target, const char *body, size_t len, char **out)
{
    char err[200] = "";
    int get = !strcmp(method, "GET"), post = !strcmp(method, "POST"), del = !strcmp(method, "DELETE");
    if (get && !strcmp(target, "listen")) return done(out, listing());

    if (post && !strcmp(target, "podcast")) {
        char url[512], key[12];
        snprintf(url, sizeof url, "%.*s", (int)MIN(len, sizeof url - 1), body);
        str_trim(url);
        if (!url[0]) return fail(out, 400, "Paste a podcast's feed address");
        if (pod_subscribe(url, key, err, sizeof err)) return fail(out, 422, err);
        mark_changed();
        PodFeed f;
        cJSON *j = cJSON_CreateObject();
        if (!pod_feed(key, &f)) cJSON_AddStringToObject(j, "title", f.title);
        return done(out, j);
    }
    if (del && !strncmp(target, "podcast/", 8)) {
        pod_unsubscribe(target + 8);
        mark_changed();
        return done(out, NULL);
    }
    if (post && !strcmp(target, "opml")) {
        char *xml = xmalloc(len + 1);
        memcpy(xml, body, len);
        xml[len] = 0;
        char (*urls)[512];
        int n = pod_opml(xml, &urls), added = 0, failed = 0;
        free(xml);
        if (!n) return fail(out, 422, "No podcasts in that file. Export an OPML file from your podcast app.");
        for (int i = 0; i < n; i++) {
            char key[12];
            if (pod_subscribe(urls[i], key, err, sizeof err)) failed++; else added++;
        }
        free(urls);
        mark_changed();
        cJSON *j = cJSON_CreateObject();
        cJSON_AddNumberToObject(j, "added", added);
        cJSON_AddNumberToObject(j, "failed", failed);
        return done(out, j);
    }
    if (post && !strcmp(target, "station")) {
        cJSON *in = cJSON_ParseWithLength(body, len);
        const cJSON *u = cJSON_GetObjectItemCaseSensitive(in, "url"), *nm = cJSON_GetObjectItemCaseSensitive(in, "name");
        Station s = { 0 };
        if (cJSON_IsString(u)) snprintf(s.url, sizeof s.url, "%s", u->valuestring);
        if (cJSON_IsString(nm)) snprintf(s.name, sizeof s.name, "%s", nm->valuestring);
        cJSON_Delete(in);
        str_trim(s.url);
        str_trim(s.name);
        if (strncasecmp(s.url, "http://", 7) && strncasecmp(s.url, "https://", 8))
            return fail(out, 400, "A station's address starts with http:// or https://");
        if (radio_save(&s)) return fail(out, 500, "Couldn't save it on the Kindle");
        mark_changed();
        return done(out, NULL);
    }
    if (post && !strcmp(target, "station/remove")) {
        char url[600];
        snprintf(url, sizeof url, "%.*s", (int)MIN(len, sizeof url - 1), body);
        radio_remove(url);
        mark_changed();
        return done(out, NULL);
    }
    if (post && !strcmp(target, "eq")) {   /* kept as a preset: the player and the screen pick it from there */
        cJSON *in = cJSON_ParseWithLength(body, len);
        const cJSON *tx = cJSON_GetObjectItemCaseSensitive(in, "text"), *nm = cJSON_GetObjectItemCaseSensitive(in, "name");
        char name[48] = "", names[MAX_PRESETS][48];
        Sound s, have[MAX_PRESETS];
        sound_simple(&s, 0, (int[5]){ 0 }, 0);
        if (cJSON_IsString(nm)) snprintf(name, sizeof name, "%s", nm->valuestring);
        str_trim(name);
        int found = cJSON_IsString(tx) ? eq_import(tx->valuestring, s.band, &s.nband) : 0;
        cJSON_Delete(in);
        if (!found) return fail(out, 422, "No parametric settings in that text. It should have lines like \"Filter 1: ON PK Fc 105 Hz Gain -2.2 dB Q 0.7\".");
        if (!name[0]) return fail(out, 400, "Give it a name, such as the headphones'");
        if (sound_preset_save(name, &s))
            return fail(out, 409, sound_presets(names, have, MAX_PRESETS) >= MAX_PRESETS ? "The Kindle keeps six presets. Delete one there first."
                                                                                          : "Couldn't save it on the Kindle");
        cJSON *j = cJSON_CreateObject();
        cJSON_AddNumberToObject(j, "bands", s.nband);
        cJSON_AddNumberToObject(j, "found", found);
        return done(out, j);
    }
    if (post && !strcmp(target, "lb")) {
        char token[80], user[96];
        snprintf(token, sizeof token, "%.*s", (int)MIN(len, sizeof token - 1), body);
        if (scrobble_lb_connect(token, user, sizeof user, err, sizeof err)) return fail(out, 422, err);
        mark_changed();
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "user", user);
        return done(out, j);
    }
    if (post && !strcmp(target, "lastfm/start")) {
        cJSON *in = cJSON_ParseWithLength(body, len);
        const cJSON *k = cJSON_GetObjectItemCaseSensitive(in, "key"), *s = cJSON_GetObjectItemCaseSensitive(in, "secret");
        char url[300];
        int rc = scrobble_lfm_start(cJSON_IsString(k) ? k->valuestring : "", cJSON_IsString(s) ? s->valuestring : "", url,
                                    sizeof url, err, sizeof err);
        cJSON_Delete(in);
        if (rc) return fail(out, 422, err);
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "url", url);
        return done(out, j);
    }
    if (post && !strcmp(target, "lastfm/finish")) {
        char user[96];
        if (scrobble_lfm_finish(user, sizeof user, err, sizeof err)) return fail(out, 422, err);
        mark_changed();
        cJSON *j = cJSON_CreateObject();
        cJSON_AddStringToObject(j, "user", user);
        return done(out, j);
    }
    if (post && (!strcmp(target, "lb/off") || !strcmp(target, "lastfm/off"))) {
        scrobble_disconnect(target[0] == 'l' && target[1] == 'a');
        mark_changed();
        return done(out, NULL);
    }
    return 0;
}
