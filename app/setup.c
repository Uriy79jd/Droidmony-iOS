/* "Skip Setup" (build 33): the way to the home screen without the setup guide, for whoever taps it; nothing here is done unasked, and no
 * terms are accepted by it: the guide is not run, and it can be had again from the same menu.
 * HarmonyOS keeps two settings that say whether the setup is done, as Android does: device_provisioned (global) and user_setup_complete (of
 * the user, secure), both "1" in OpenHarmony's own settings app, which has no guide (applications_settings_data, default_settings.json). They
 * lie in a plain SQLite file, in tables of KEYWORD and VALUE, in two copies; Droidmony on Android changes settings there in the same way
 * before HarmonyOS starts (upstream/droidmony Main.java, hibernate). What stood there before is kept in ROOT/.setup-before, for the way back.
 * The kernel sees ROOT/.setup-skipped too: a start of the guide is then answered as one that cannot be carried out (kernel/pipe.c).
 * Whether HUAWEI's firmware looks at more than these two is not known yet; the report says what was found. */
#include "setup.h"
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static const char *const KEYS[] = { "device_provisioned", "user_setup_complete" };
static const char *const FILES[] = { "settingsdata.db", "settingsdata_slave.db" };
#define FOLDER "data/app/el1/0/database/com.ohos.settingsdata/entry/rdb"
static char said[1200]; static size_t said_n;
static void tell(const char *f, const char *a, const char *b, const char *c) {
    int n = snprintf(said + said_n, sizeof said - said_n, f, a, b, c);
    if (n > 0) said_n = said_n + (size_t)n < sizeof said ? said_n + (size_t)n : sizeof said - 1;
}
static const char *path(const char *root, const char *name) { static char p[2][1400]; static int k; k ^= 1; snprintf(p[k], sizeof p[k], "%s/%s", root, name); return p[k]; }
bool setup_skipped(const char *root) { return !access(path(root, ".setup-skipped"), F_OK); }
bool setup_skip(const char *root, bool on) {
    if (!on) { unlink(path(root, ".setup-done")); return !unlink(path(root, ".setup-skipped")) || !setup_skipped(root); }
    FILE *f = fopen(path(root, ".setup-skipped"), "w");
    return f && fputs("skipped from the menu\n", f) >= 0 && !fclose(f);
}
/* A name of a table or a file goes into a line of .setup-before only as it is. */
static bool plain(const char *s) { if (!*s) return false; for (; *s; s++) if (!((*s | 32) >= 'a' && (*s | 32) <= 'z') && !(*s >= '0' && *s <= '9') && *s != '_' && *s != '.') return false; return true; }
typedef struct { char name[64]; } table;
static int tables(sqlite3 *d, table *t, int room) {
    int n = 0; sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(d, "select m.name from sqlite_master m where m.type='table' and (select count(*) from pragma_table_info(m.name) where upper(name) in ('KEYWORD','VALUE'))=2", -1, &s, NULL) != SQLITE_OK) return -1;
    while (n < room && sqlite3_step(s) == SQLITE_ROW) { const char *c = (const char *)sqlite3_column_text(s, 0); if (c && plain(c) && strlen(c) < sizeof t->name) strcpy(t[n++].name, c); }
    sqlite3_finalize(s);
    return n;
}
/* 1: there, its value in v; 0: not there; -1: it cannot be read */
static int get(sqlite3 *d, const char *t, const char *key, char *v, size_t room) {
    char q[200]; sqlite3_stmt *s = NULL; snprintf(q, sizeof q, "select VALUE from \"%s\" where KEYWORD=?1", t);
    if (sqlite3_prepare_v2(d, q, -1, &s, NULL) != SQLITE_OK) return -1;
    sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
    int r = sqlite3_step(s), is = r == SQLITE_ROW ? 1 : r == SQLITE_DONE ? 0 : -1;
    if (is == 1) { const char *c = (const char *)sqlite3_column_text(s, 0); snprintf(v, room, "%s", c ? c : ""); }
    sqlite3_finalize(s);
    return is;
}
static bool run(sqlite3 *d, const char *q, const char *t, const char *key, const char *v) {
    char b[240]; sqlite3_stmt *s = NULL; snprintf(b, sizeof b, q, t);
    if (sqlite3_prepare_v2(d, b, -1, &s, NULL) != SQLITE_OK) return false;
    sqlite3_bind_text(s, 1, key, -1, SQLITE_STATIC);
    if (v) sqlite3_bind_text(s, 2, v, -1, SQLITE_STATIC);
    bool ok = sqlite3_step(s) == SQLITE_DONE;
    sqlite3_finalize(s);
    return ok;
}
#define SET "update \"%s\" set VALUE=?2 where KEYWORD=?1"
#define ADD "insert into \"%s\" (KEYWORD, VALUE) values (?1, ?2)"
#define DEL "delete from \"%s\" where KEYWORD=?1"
static sqlite3 *open_db(const char *root, int i) {
    char name[200]; snprintf(name, sizeof name, FOLDER "/%s", FILES[i]);
    sqlite3 *d = NULL;
    if (access(path(root, name), F_OK)) { tell("%s is not there yet; %s%s", FILES[i], "", ""); return NULL; }
    if (sqlite3_open_v2(path(root, name), &d, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK) { sqlite3_busy_timeout(d, 2000); if (sqlite3_exec(d, "begin immediate", NULL, NULL, NULL) == SQLITE_OK) return d; }
    tell("%s cannot be changed (%s)%s; ", FILES[i], d ? sqlite3_errmsg(d) : "no memory", "");
    sqlite3_close(d);
    return NULL;
}
static void done(sqlite3 *d, const char *file, bool ok) {
    if (sqlite3_exec(d, ok ? "commit" : "rollback", NULL, NULL, NULL) != SQLITE_OK) ok = false;
    if (!ok) tell("%s: nothing was changed (%s)%s; ", file, sqlite3_errmsg(d), "");
    sqlite3_close(d);
}
static void skip_in(const char *root, int i, FILE *before) {
    sqlite3 *d = open_db(root, i);
    if (!d) return;
    table t[32]; int n = tables(d, t, 32); bool ok = n > 0;
    if (!ok) tell("%s has no table of settings%s%s; ", FILES[i], "", "");
    for (size_t k = 0; k < 2 && ok; k++) {
        int found = 0; char v[64];
        for (int j = 0; j < n && ok; j++) {
            int is = get(d, t[j].name, KEYS[k], v, sizeof v);
            if (is < 0) ok = false;
            if (is <= 0) continue;
            found++;
            tell("%s in %s was %s; ", KEYS[k], t[j].name, v);
            if (!strcmp(v, "1")) continue;
            if (before) fprintf(before, "%s %s %s =%s\n", FILES[i], t[j].name, KEYS[k], plain(v) ? v : "0");
            ok = run(d, SET, t[j].name, KEYS[k], "1");
        }
        /* not there: into the global table, or into each user's secure one */
        for (int j = 0; j < n && ok && !found; j++) {
            if (k ? !strstr(t[j].name, "SECURE") : strcmp(t[j].name, "SETTINGSDATA") != 0) continue;
            tell("%s was not in %s%s; ", KEYS[k], t[j].name, "");
            if (before) fprintf(before, "%s %s %s -\n", FILES[i], t[j].name, KEYS[k]);
            ok = run(d, ADD, t[j].name, KEYS[k], "1");
        }
    }
    done(d, FILES[i], ok);
}
/* What else HarmonyOS keeps about its setup, for the report: HUAWEI's own names for it are not known here. Only read, names with a word of it. */
static void others(const char *root) {
    char name[200]; snprintf(name, sizeof name, FOLDER "/%s", FILES[0]);
    sqlite3 *d = NULL; table t[32];
    if (!access(path(root, name), F_OK) && sqlite3_open_v2(path(root, name), &d, SQLITE_OPEN_READWRITE, NULL) == SQLITE_OK) {
        int n = tables(d, t, 32), shown = 0;
        for (int j = 0; j < n; j++) {
            char q[400]; sqlite3_stmt *s = NULL;
            snprintf(q, sizeof q, "select KEYWORD, VALUE from \"%.63s\" where KEYWORD like '%%setup%%' or KEYWORD like '%%oobe%%' or KEYWORD like '%%provision%%' or KEYWORD like '%%guide%%' or KEYWORD like '%%wizard%%'", t[j].name);
            if (sqlite3_prepare_v2(d, q, -1, &s, NULL) != SQLITE_OK) continue;
            while (shown < 12 && sqlite3_step(s) == SQLITE_ROW) {
                const char *k = (const char *)sqlite3_column_text(s, 0), *v = (const char *)sqlite3_column_text(s, 1);
                char kb[70], vb[14]; snprintf(kb, sizeof kb, "%s", k ? k : ""), snprintf(vb, sizeof vb, "%s", v ? v : "");
                tell(shown++ ? ", %s=%s%s" : "about the setup they hold: %s=%s%s", kb, vb, "");
            }
            sqlite3_finalize(s);
        }
        if (shown) tell("; %s%s%s", "", "", "");
    }
    sqlite3_close(d);
}
const char *setup_settings(const char *root, bool on) {
    said_n = 0, said[0] = 0;
    others(root);
    const char *kept = ".setup-before"; struct stat st;
    bool have = !stat(path(root, kept), &st) && st.st_size > 0;
    if (on) {
        /* what stood there before is written down once, before anything changes; a setting that HarmonyOS took back later is only set again */
        FILE *f = have ? NULL : fopen(path(root, kept), "w");
        if (!have && !f) return "the settings are left alone: what they said cannot be written down";
        for (int i = 0; i < 2; i++) skip_in(root, i, f);
        if (f) fclose(f);
    } else if (have) {
        FILE *f = fopen(path(root, kept), "r"); char line[300]; bool all = true;
        for (int i = 0; f && i < 2; i++) {
            sqlite3 *d = open_db(root, i);
            if (!d) { all = false; continue; }
            bool ok = true; rewind(f);
            while (ok && fgets(line, sizeof line, f)) {
                char file[64], t[64], key[64], v[64];
                if (sscanf(line, "%63s %63s %63s %63s", file, t, key, v) != 4 || strcmp(file, FILES[i]) || !plain(t) || !plain(key)) continue;
                ok = *v == '=' ? run(d, SET, t, key, v + 1) : run(d, DEL, t, key, NULL);
                tell("%s in %s is %s again; ", key, t, *v == '=' ? v + 1 : "not there");
            }
            done(d, FILES[i], ok);
            all &= ok;
        }
        if (f) fclose(f);
        if (all) unlink(path(root, kept));
    }
    if (said_n > 2) said[said_n - 2] = 0;
    return said;
}
