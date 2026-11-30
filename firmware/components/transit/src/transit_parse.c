#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "transit_parse.h"
#include "vienna_time.h"

// ---------------------------------------------------------------------------
// Wiener Linien
// ---------------------------------------------------------------------------

static const cJSON *path(const cJSON *node, const char *const *keys, size_t n)
{
    for (size_t i = 0; i < n && node; i++) {
        node = cJSON_GetObjectItemCaseSensitive(node, keys[i]);
    }
    return node;
}

#define PATH(node, ...) \
    path((node), (const char *const[]){ __VA_ARGS__ }, sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(char *))

// Disruptions ("trafficInfos") of a WL monitor response, once per related line.
static void wl_traffic_infos(const cJSON *infos, wl_info_cb_t cb, void *ctx)
{
    const cJSON *info;
    cJSON_ArrayForEach(info, infos) {
        const cJSON *status = cJSON_GetObjectItemCaseSensitive(info, "status");
        if (cJSON_IsString(status) && strcmp(status->valuestring, "active") != 0) {
            continue;
        }
        const cJSON *cat = cJSON_GetObjectItemCaseSensitive(info, "refTrafficInfoCategoryId");
        if (cJSON_IsNumber(cat) && cat->valueint == 3) {
            continue;  // elevator out of service ("aufzugsinfo"), not a line disruption
        }
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(info, "title");
        // German text: languages[].de.descriptionPlain, else the plain description.
        const cJSON *text = NULL;
        const cJSON *lang;
        cJSON_ArrayForEach(lang, cJSON_GetObjectItemCaseSensitive(info, "languages")) {
            const cJSON *de = PATH(lang, "de", "descriptionPlain");
            if (cJSON_IsString(de) && de->valuestring[0]) {
                text = de;
                break;
            }
        }
        if (text == NULL) {
            text = cJSON_GetObjectItemCaseSensitive(info, "description");
        }
        const char *t = cJSON_IsString(text) && text->valuestring[0] ? text->valuestring
                        : cJSON_IsString(title)                     ? title->valuestring
                                                                    : NULL;
        if (t == NULL) {
            continue;
        }
        const cJSON *line;
        cJSON_ArrayForEach(line, cJSON_GetObjectItemCaseSensitive(info, "relatedLines")) {
            if (cJSON_IsString(line)) {
                cb(ctx, line->valuestring, cJSON_IsString(title) ? title->valuestring : "", t);
            }
        }
    }
}

int wl_parse_monitor(const char *json, size_t len, wl_dep_cb_t cb, wl_info_cb_t info_cb, void *ctx)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        return -1;
    }
    const cJSON *monitors = PATH(root, "data", "monitors");
    if (!cJSON_IsArray(monitors)) {
        cJSON_Delete(root);
        return -1;
    }

    int count = 0;
    const cJSON *monitor;
    cJSON_ArrayForEach(monitor, monitors) {
        const cJSON *rbl = PATH(monitor, "locationStop", "properties", "attributes", "rbl");
        if (!cJSON_IsNumber(rbl)) {
            continue;
        }
        const cJSON *lines = cJSON_GetObjectItemCaseSensitive(monitor, "lines");
        const cJSON *line;
        cJSON_ArrayForEach(line, lines) {
            const cJSON *name = cJSON_GetObjectItemCaseSensitive(line, "name");
            const cJSON *line_towards = cJSON_GetObjectItemCaseSensitive(line, "towards");
            const cJSON *line_bf = cJSON_GetObjectItemCaseSensitive(line, "barrierFree");
            const cJSON *deps = PATH(line, "departures", "departure");
            if (!cJSON_IsString(name) || !cJSON_IsArray(deps)) {
                continue;
            }
            const cJSON *dep;
            cJSON_ArrayForEach(dep, deps) {
                const cJSON *t = cJSON_GetObjectItemCaseSensitive(dep, "departureTime");
                const cJSON *real = cJSON_GetObjectItemCaseSensitive(t, "timeReal");
                const cJSON *planned = cJSON_GetObjectItemCaseSensitive(t, "timePlanned");
                int64_t when;
                bool realtime = false;
                if (cJSON_IsString(real) && vt_parse_iso8601(real->valuestring, &when)) {
                    realtime = true;
                } else if (!(cJSON_IsString(planned) && vt_parse_iso8601(planned->valuestring, &when))) {
                    continue;
                }
                // Per-departure destination (short-turns differ), else the line's.
                const cJSON *vt = PATH(dep, "vehicle", "towards");
                const char *towards = cJSON_IsString(vt)             ? vt->valuestring
                                      : cJSON_IsString(line_towards) ? line_towards->valuestring
                                                                     : "";
                // Accessible vehicle, as WienMobil shows it (line = yes, dot = no):
                // - U-Bahn: "barrierFree" is true for every train; "foldingRamp" tells the
                //   modern trains (true) from the old ones (false) -> use it when present.
                // - Trams/buses: no "foldingRamp"; "barrierFree" is the low-floor flag.
                // Fallback: the line's barrierFree flag.
                const cJSON *vfr = PATH(dep, "vehicle", "foldingRamp");
                const cJSON *vbf = PATH(dep, "vehicle", "barrierFree");
                const int barrier_free = cJSON_IsBool(vfr)       ? cJSON_IsTrue(vfr)
                                         : cJSON_IsBool(vbf)     ? cJSON_IsTrue(vbf)
                                         : cJSON_IsBool(line_bf) ? cJSON_IsTrue(line_bf)
                                                                 : -1;
                cb(ctx, rbl->valueint, name->valuestring, towards, when, realtime, barrier_free);
                count++;
            }
        }
    }
    if (info_cb) {
        wl_traffic_infos(PATH(root, "data", "trafficInfos"), info_cb, ctx);
    }
    cJSON_Delete(root);
    return count;
}

// ---------------------------------------------------------------------------
// Wiener Linien timetable (EFA departure monitor)
// ---------------------------------------------------------------------------

static int efa_int(const cJSON *obj, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) ? atoi(v->valuestring) : cJSON_IsNumber(v) ? v->valueint : -1;
}

static bool efa_time(const cJSON *dt, int64_t *out)
{
    const int y = efa_int(dt, "year"), mo = efa_int(dt, "month"), d = efa_int(dt, "day");
    const int h = efa_int(dt, "hour"), mi = efa_int(dt, "minute");
    if (y < 2000 || mo < 1 || d < 1 || h < 0 || mi < 0) {
        return false;
    }
    *out = vt_vienna_to_utc(y, mo, d, h, mi);
    return true;
}

static void efa_dep(const cJSON *dep, wl_efa_dep_cb_t cb, void *ctx, int *count)
{
    const cJSON *line = cJSON_GetObjectItemCaseSensitive(dep, "servingLine");
    const cJSON *number = cJSON_GetObjectItemCaseSensitive(line, "number");
    const cJSON *dir = PATH(line, "liErgRiProj", "direction");
    const cJSON *dest = cJSON_GetObjectItemCaseSensitive(line, "direction");
    if (!cJSON_IsString(number) || !cJSON_IsString(dir) || dir->valuestring[0] == '\0') {
        return;
    }
    int64_t when;
    bool realtime = false;
    if (efa_time(cJSON_GetObjectItemCaseSensitive(dep, "realDateTime"), &when)) {
        realtime = true;
    } else if (!efa_time(cJSON_GetObjectItemCaseSensitive(dep, "dateTime"), &when)) {
        return;
    }
    const char *d = cJSON_IsString(dest) ? dest->valuestring : "";
    if (strncmp(d, "Wien ", 5) == 0) {
        d += 5;  // "Wien Aspernstraße" -> "Aspernstraße", as in the realtime monitor
    }
    cb(ctx, number->valuestring, dir->valuestring[0], d, when, realtime);
    (*count)++;
}

int wl_parse_efa_dm(const char *json, size_t len, wl_efa_dep_cb_t cb, void *ctx)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL || cJSON_GetObjectItemCaseSensitive(root, "dm") == NULL) {
        cJSON_Delete(root);
        return -1;
    }
    int count = 0;
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(root, "departureList");
    if (cJSON_IsArray(list)) {
        const cJSON *dep;
        cJSON_ArrayForEach(dep, list) {
            efa_dep(dep, cb, ctx, &count);
        }
    } else if (cJSON_IsObject(list)) {
        efa_dep(list, cb, ctx, &count);  // EFA sends a single departure as an object
    }
    cJSON_Delete(root);
    return count;
}

// ---------------------------------------------------------------------------
// ÖBB
// ---------------------------------------------------------------------------

static size_t put_utf8(char *out, size_t pos, size_t size, unsigned cp)
{
    char tmp[4];
    size_t n;
    if (cp < 0x80) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (pos + n >= size) {
        return pos;  // no room: drop the character
    }
    memcpy(out + pos, tmp, n);
    return pos + n;
}

void oebb_clean_text(const char *in, size_t in_len, char *out, size_t out_size)
{
    size_t o = 0;
    if (out_size == 0) {
        return;
    }
    for (size_t i = 0; i < in_len && in[i]; i++) {
        const unsigned char c = (unsigned char)in[i];
        if (c == '<') {  // strip tags
            while (i < in_len && in[i] && in[i] != '>') {
                i++;
            }
            continue;
        }
        if (c == '&') {
            const char *semi = memchr(in + i, ';', in_len - i < 10 ? in_len - i : 10);
            if (semi) {
                const char *ent = in + i + 1;
                const size_t elen = (size_t)(semi - ent);
                unsigned cp = 0;
                bool ok = true;
                if (elen > 1 && ent[0] == '#') {
                    cp = (ent[1] == 'x' || ent[1] == 'X') ? (unsigned)strtoul(ent + 2, NULL, 16)
                                                         : (unsigned)strtoul(ent + 1, NULL, 10);
                } else if (elen == 3 && !strncmp(ent, "amp", 3)) {
                    cp = '&';
                } else if (elen == 4 && !strncmp(ent, "quot", 4)) {
                    cp = '"';
                } else if (elen == 2 && !strncmp(ent, "lt", 2)) {
                    cp = '<';
                } else if (elen == 2 && !strncmp(ent, "gt", 2)) {
                    cp = '>';
                } else {
                    ok = false;
                }
                if (ok && cp) {
                    o = put_utf8(out, o, out_size, cp);
                    i = (size_t)(semi - in);
                    continue;
                }
            }
        }
        if (o + 1 >= out_size) {
            break;
        }
        out[o++] = (char)c;  // input is already UTF-8: copy bytes verbatim
    }
    out[o] = '\0';
}

static bool parse_local(const char *date, const char *time, int64_t *out)
{
    int d, mo, y, h, mi;
    if (date == NULL || time == NULL ||
        sscanf(date, "%d.%d.%d", &d, &mo, &y) != 3 || sscanf(time, "%d:%d", &h, &mi) != 2) {
        return false;
    }
    if (y < 100) {
        y += 2000;
    }
    *out = vt_vienna_to_utc(y, mo, d, h, mi);
    return true;
}

static const char *str_item(const cJSON *obj, const char *key)
{
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(it) ? it->valuestring : NULL;
}

int oebb_parse_stboard(const char *body, size_t len, oebb_dep_cb_t cb, void *ctx)
{
    // Strip the "journeysObj = " JavaScript wrapper.
    const char *start = memchr(body, '{', len);
    const char *end = NULL;
    for (const char *p = body + len; p > body; p--) {
        if (p[-1] == '}') {
            end = p;
            break;
        }
    }
    if (start == NULL || end == NULL || end <= start) {
        return -1;
    }

    // Latin-1 -> UTF-8 (JSON structure is ASCII, so this is safe on the whole body).
    const size_t raw_len = (size_t)(end - start);
    const size_t buf_size = raw_len * 2 + 1;
    char *buf = malloc(buf_size);
    if (buf == NULL) {
        return -1;
    }
    size_t o = 0;
    for (size_t i = 0; i < raw_len; i++) {
        o = put_utf8(buf, o, buf_size, (unsigned char)start[i]);
    }
    buf[o] = '\0';

    cJSON *root = cJSON_ParseWithLength(buf, o);
    free(buf);
    if (root == NULL) {
        return -1;
    }
    const cJSON *journeys = cJSON_GetObjectItemCaseSensitive(root, "journey");
    if (!cJSON_IsArray(journeys)) {
        cJSON_Delete(root);
        return -1;
    }

    int count = 0;
    const cJSON *j;
    cJSON_ArrayForEach(j, journeys) {
        const char *product = str_item(j, "pr");
        const char *dest = str_item(j, "st");
        int64_t when;
        if (product == NULL || !parse_local(str_item(j, "da"), str_item(j, "ti"), &when)) {
            continue;
        }
        const int64_t planned = when;

        bool realtime = false;
        bool cancelled = false;
        const cJSON *rt = cJSON_GetObjectItemCaseSensitive(j, "rt");
        if (cJSON_IsObject(rt)) {
            const char *status = str_item(rt, "status");
            cancelled = status && strstr(status, "Ausfall");
            int64_t real;
            if (parse_local(str_item(rt, "dld"), str_item(rt, "dlt"), &real)) {
                when = real;
                realtime = true;
            }
        }

        char dest_clean[96];
        oebb_clean_text(dest ? dest : "", dest ? strlen(dest) : 0, dest_clean, sizeof(dest_clean));
        if (cancelled) {
            when = planned;
            realtime = false;
        }
        cb(ctx, product, dest_clean, when, realtime, (int)((when - planned) / 60), cancelled,
           OEBB_VEHICLE_UNKNOWN);  // no remarks here
        count++;
    }
    cJSON_Delete(root);
    return count;
}

// ---------------------------------------------------------------------------
// ÖBB HAFAS mgate (JSON)
// ---------------------------------------------------------------------------

// HAFAS time "HHMMSS", or "DDHHMMSS" with a day offset (after midnight), on date "YYYYMMDD".
// tz_offset_min: the stop's UTC offset in minutes (dTZOffset); if absent, Vienna rules apply.
static bool mgate_time(const char *date, const char *time, const cJSON *tz_offset, int64_t *out)
{
    int y, mo, d, days = 0, h, mi, se;
    if (date == NULL || time == NULL || sscanf(date, "%4d%2d%2d", &y, &mo, &d) != 3) {
        return false;
    }
    const size_t tlen = strlen(time);
    if (tlen == 8) {
        if (sscanf(time, "%2d%2d%2d%2d", &days, &h, &mi, &se) != 4) {
            return false;
        }
    } else if (tlen == 6) {
        if (sscanf(time, "%2d%2d%2d", &h, &mi, &se) != 3) {
            return false;
        }
    } else {
        return false;
    }
    const int64_t local = vt_utc_from_civil(y, mo, d, h, mi, se) + (int64_t)days * 86400;
    if (cJSON_IsNumber(tz_offset)) {
        *out = local - (int64_t)tz_offset->valueint * 60;
    } else {
        *out = vt_vienna_to_utc(y, mo, d, h, mi) + se + (int64_t)days * 86400;
    }
    return true;
}

int oebb_parse_mgate(const char *json, size_t len, oebb_dep_cb_t cb, void *ctx)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        return -1;
    }
    const cJSON *svc = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(root, "svcResL"), 0);
    const char *err = str_item(svc, "err");
    const cJSON *res = cJSON_GetObjectItemCaseSensitive(svc, "res");
    if (err == NULL || strcmp(err, "OK") != 0 || res == NULL) {
        cJSON_Delete(root);
        return -1;
    }
    const cJSON *prods = PATH(res, "common", "prodL");
    const cJSON *remarks = PATH(res, "common", "remL");
    const cJSON *journeys = cJSON_GetObjectItemCaseSensitive(res, "jnyL");
    if (!cJSON_IsArray(journeys)) {
        cJSON_Delete(root);
        return 0;  // valid answer, no departures
    }

    int count = 0;
    const cJSON *j;
    cJSON_ArrayForEach(j, journeys) {
        const cJSON *stop = cJSON_GetObjectItemCaseSensitive(j, "stbStop");
        const bool cancelled = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(stop, "dCncl"));
        const cJSON *prod_x = cJSON_GetObjectItemCaseSensitive(j, "prodX");
        const cJSON *prod = cJSON_IsNumber(prod_x) ? cJSON_GetArrayItem(prods, prod_x->valueint) : NULL;
        const char *product = str_item(prod, "nameS");
        if (product == NULL || product[0] == '\0') {
            product = str_item(prod, "name");
        }
        if (product == NULL) {
            continue;
        }

        const char *date = str_item(j, "date");
        const cJSON *tz = cJSON_GetObjectItemCaseSensitive(stop, "dTZOffset");
        int64_t when, planned;
        bool realtime = false;
        if (!mgate_time(date, str_item(stop, "dTimeS"), tz, &planned)) {
            continue;
        }
        // Live data = a real-time departure time is present (dTimeR), even when on time.
        if (!cancelled && mgate_time(date, str_item(stop, "dTimeR"), tz, &when)) {
            realtime = true;
        } else {
            when = planned;
        }

        const char *dest = str_item(j, "dirTxt");
        char dest_clean[96];
        oebb_clean_text(dest ? dest : "", dest ? strlen(dest) : 0, dest_clean, sizeof(dest_clean));
        // Train type from the remarks: "HD" (Ruhezone, quiet zone) only exists in the
        // double-deck Cityjet; every other S-Bahn/REX here is a Cityjet Desiro ML.
        bool quiet_zone = false;
        const cJSON *msg;
        cJSON_ArrayForEach(msg, cJSON_GetObjectItemCaseSensitive(j, "msgL")) {
            const char *type = str_item(msg, "type");
            const cJSON *rem_x = cJSON_GetObjectItemCaseSensitive(msg, "remX");
            if (type == NULL || strcmp(type, "REM") != 0 || !cJSON_IsNumber(rem_x)) {
                continue;
            }
            const char *code = str_item(cJSON_GetArrayItem(remarks, rem_x->valueint), "code");
            quiet_zone |= code != NULL && strcmp(code, "HD") == 0;
        }
        cb(ctx, product, dest_clean, when, realtime, (int)((when - planned) / 60), cancelled,
           quiet_zone ? OEBB_VEHICLE_CITYJET_DOPPELSTOCK : OEBB_VEHICLE_CITYJET_DESIRO);
        count++;
    }
    cJSON_Delete(root);
    return count;
}
