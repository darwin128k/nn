/* openox_spo2.c - daytime-normal SpO2 from the OpenOximetry Repository (PhysioNet).
 *
 * usage:
 *   openox_spo2 <data_dir> <out_csv>
 *
 * data_dir must hold patient.csv, encounter.csv, bloodgas.csv, pulseoximeter.csv
 * (downloaded by fetch_openox.ps1; auth is a bearer token, see physionet.cred).
 *
 * Logic:
 *   - every arterial blood-gas sample with SaO2 >= 95 % counts as "not desaturated";
 *     everything below belongs to a controlled desaturation protocol and is dropped;
 *   - pulse-oximeter readings are paired with a blood-gas sample of the same
 *     sample_number (the same draw), so SpO2 is always compared against the
 *     SaO2 gold standard of that very moment;
 *   - per encounter we take the median SpO2 over its paired samples.
 *
 * The CSV parser is written by hand on purpose: bloodgas.csv repeats column
 * names (dev64_HR twice), so any parser expecting unique headers fails.
 *
 * Output CSV: encounter_id, patient_id, age, sex, site, n_samples, n_pairs,
 *             spo2_median, sao2_median, rr_median.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef struct {
    const char *p;
    size_t len;
} Field;

static size_t csv_split(const char *line, size_t len, Field *out, size_t maxf)
{
    size_t nf = 0;
    size_t i = 0;
    while (nf < maxf) {
        int quoted = 0;
        const char *start;
        size_t flen;

        if (i < len && line[i] == '"') {
            quoted = 1;
            i++;
        }
        start = line + i;
        while (i < len) {
            char c = line[i];
            if (quoted) {
                if (c == '"') {
                    if (i + 1 < len && line[i + 1] == '"') {
                        i += 2;
                        continue;
                    }
                    break;
                }
            } else if (c == ',') {
                break;
            }
            i++;
        }
        flen = (size_t)(line + i - start);
        if (quoted && i < len && line[i] == '"') {
            i++;
        }
        out[nf].p = start;
        out[nf].len = flen;
        nf++;
        if (i < len && line[i] == ',') {
            i++;
            continue;
        }
        break;
    }
    return nf;
}

static int f_is_empty(Field f)
{
    size_t i;
    for (i = 0; i < f.len; i++) {
        if (f.p[i] != ' ' && f.p[i] != '\r' && f.p[i] != '\t') {
            return 0;
        }
    }
    return 1;
}

static double f_double(Field f, int *ok)
{
    char buf[64];
    size_t n = f.len;
    char *end = NULL;
    double v;

    if (n >= sizeof(buf)) {
        n = sizeof(buf) - 1;
    }
    memcpy(buf, f.p, n);
    buf[n] = '\0';
    v = strtod(buf, &end);
    if (ok) {
        *ok = (end != buf);
    }
    return v;
}

static void f_copy(Field f, char *dst, size_t cap)
{
    size_t n = f.len;
    if (n >= cap) {
        n = cap - 1;
    }
    memcpy(dst, f.p, n);
    dst[n] = '\0';
}

static int f_equals(Field f, const char *s)
{
    size_t n = strlen(s);
    return f.len == n && memcmp(f.p, s, n) == 0;
}

static char *slurp(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    char *buf;
    long size;

    if (!fp) {
        fprintf(stderr, "cannot open %s\n", path);
        return NULL;
    }
    fseek(fp, 0, SEEK_END);
    size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (size < 0) {
        fclose(fp);
        return NULL;
    }
    buf = (char *)malloc((size_t)size + 1);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    if (fread(buf, 1, (size_t)size, fp) != (size_t)size) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    buf[size] = '\0';
    fclose(fp);
    *out_len = (size_t)size;
    return buf;
}

/* iterate over lines of a text buffer */
typedef struct {
    char *cur;
    char *end;
} Lines;

static void lines_init(Lines *it, char *buf, size_t len)
{
    it->cur = buf;
    it->end = buf + len;
}

static int lines_next(Lines *it, char **line, size_t *len)
{
    char *p;
    size_t l;

    if (it->cur >= it->end) {
        return 0;
    }
    p = it->cur;
    while (p < it->end && *p != '\n') {
        p++;
    }
    l = (size_t)(p - it->cur);
    *line = it->cur;
    *len = l;
    it->cur = (p < it->end) ? p + 1 : it->end;
    while (l > 0 && ((*line)[l - 1] == '\r' || (*line)[l - 1] == ' ')) {
        l--;
    }
    *len = l;
    return 1;
}

/* ---------- hash map: encounter_id -> index ---------- */

#define MAP_CAP 8192

typedef struct {
    char key[80];
    int val;
    int used;
} Slot;

typedef struct {
    Slot *slot;
    int cap;
} Map;

static unsigned long hash_str(const char *s)
{
    unsigned long h = 2166136261UL;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 16777619UL;
    }
    return h;
}

static void map_init(Map *m, int cap)
{
    m->cap = cap;
    m->slot = (Slot *)calloc((size_t)cap, sizeof(Slot));
}

static void map_put(Map *m, const char *key, int val)
{
    unsigned long h = hash_str(key) % (unsigned long)m->cap;
    int i;
    for (i = 0; i < m->cap; i++) {
        int idx = (int)((h + (unsigned long)i) % (unsigned long)m->cap);
        if (!m->slot[idx].used) {
            snprintf(m->slot[idx].key, sizeof(m->slot[idx].key), "%s", key);
            m->slot[idx].val = val;
            m->slot[idx].used = 1;
            return;
        }
        if (strcmp(m->slot[idx].key, key) == 0) {
            m->slot[idx].val = val;
            return;
        }
    }
}

static int map_get(Map *m, const char *key)
{
    unsigned long h = hash_str(key) % (unsigned long)m->cap;
    int i;
    for (i = 0; i < m->cap; i++) {
        int idx = (int)((h + (unsigned long)i) % (unsigned long)m->cap);
        if (!m->slot[idx].used) {
            return -1;
        }
        if (strcmp(m->slot[idx].key, key) == 0) {
            return m->slot[idx].val;
        }
    }
    return -1;
}

/* ---------- data ---------- */

typedef struct {
    char enc_id[80];
    char pat_id[80];
    char site[64];
    char sex[16];
    double age;
    int has_age;
    int n_samples;
    int n_pairs;
    double spo2_med;
    double sao2_med;
    double rr_med;
    int used;
} Enc;

typedef struct {
    int enc;
    double sample;
    double so2;
    double rr;
    int has_rr;
} BgRow;

typedef struct {
    int enc;
    double sample;
    double spo2;
} PoRow;

static double median_of(double *v, int n)
{
    int i, j;
    if (n <= 0) {
        return NAN;
    }
    for (i = 1; i < n; i++) {
        double key = v[i];
        j = i - 1;
        while (j >= 0 && v[j] > key) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = key;
    }
    if (n % 2) {
        return v[n / 2];
    }
    return 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

static double percentile_of(double *v, int n, double p)
{
    double idx, frac;
    int lo, hi;
    if (n <= 0) {
        return NAN;
    }
    if (n == 1) {
        return v[0];
    }
    idx = p / 100.0 * (double)(n - 1);
    lo = (int)floor(idx);
    hi = (int)ceil(idx);
    frac = idx - (double)lo;
    return v[lo] * (1.0 - frac) + v[hi] * frac;
}

#define MAXFIELDS 64

int main(int argc, char **argv)
{
    const char *dir;
    const char *out_path;
    char path[1024];
    char *buf;
    size_t len;
    char *line;
    size_t llen;
    Lines it;
    Field f[MAXFIELDS];
    size_t nf;
    Enc *encs = NULL;
    int n_enc = 0;
    int cap_enc = 0;
    Map enc_map;
    BgRow *bg = NULL;
    int n_bg = 0;
    int cap_bg = 0;
    PoRow *po = NULL;
    int n_po = 0;
    int cap_po = 0;
    int *bg_off = NULL;
    int *po_off = NULL;
    BgRow *bg_s = NULL;
    PoRow *po_s = NULL;
    double *spo2_all;
    double *bias_all;
    double *rr_all;
    int n_spo2 = 0;
    int n_bias = 0;
    int n_rr = 0;
    int *hist;
    int age_min = 1000;
    int age_max = -1;
    int n_with_age = 0;
    int n_paired_enc = 0;
    int i, j;
    FILE *out;

    if (argc < 3) {
        fprintf(stderr, "usage: %s <data_dir> <out_csv>\n", argv[0]);
        return 1;
    }
    dir = argv[1];
    out_path = argv[2];

    /* ---- encounter.csv ---- */
    snprintf(path, sizeof(path), "%s/encounter.csv", dir);
    buf = slurp(path, &len);
    if (!buf) {
        return 1;
    }
    lines_init(&it, buf, len);
    while (lines_next(&it, &line, &llen)) {
        double age;
        int ok;
        nf = csv_split(line, llen, f, MAXFIELDS);
        if (nf > 0 && f_equals(f[0], "patient_id")) {
            continue;
        }
        if (nf < 4 || f_is_empty(f[0]) || f_is_empty(f[1])) {
            continue;
        }
        if (n_enc == cap_enc) {
            cap_enc = cap_enc ? cap_enc * 2 : 1024;
            encs = (Enc *)realloc(encs, (size_t)cap_enc * sizeof(Enc));
        }
        memset(&encs[n_enc], 0, sizeof(Enc));
        f_copy(f[0], encs[n_enc].pat_id, sizeof(encs[n_enc].pat_id));
        f_copy(f[1], encs[n_enc].enc_id, sizeof(encs[n_enc].enc_id));
        age = f_double(f[3], &ok);
        if (ok && !f_is_empty(f[3])) {
            encs[n_enc].age = age;
            encs[n_enc].has_age = 1;
        }
        n_enc++;
    }
    free(buf);

    map_init(&enc_map, MAP_CAP);
    for (i = 0; i < n_enc; i++) {
        map_put(&enc_map, encs[i].enc_id, i);
    }

    /* ---- patient.csv ---- */
    snprintf(path, sizeof(path), "%s/patient.csv", dir);
    buf = slurp(path, &len);
    if (!buf) {
        return 1;
    }
    lines_init(&it, buf, len);
    while (lines_next(&it, &line, &llen)) {
        char pid[80];
        char site[64];
        char sex[16];
        nf = csv_split(line, llen, f, MAXFIELDS);
        if (nf < 3 || f_is_empty(f[0])) {
            continue;
        }
        if (f_equals(f[0], "patient_id")) {
            continue;
        }
        f_copy(f[0], pid, sizeof(pid));
        f_copy(f[1], site, sizeof(site));
        f_copy(f[2], sex, sizeof(sex));
        for (i = 0; i < n_enc; i++) {
            if (strcmp(encs[i].pat_id, pid) == 0) {
                snprintf(encs[i].site, sizeof(encs[i].site), "%s", site);
                snprintf(encs[i].sex, sizeof(encs[i].sex), "%s", sex);
                break;
            }
        }
    }
    free(buf);

    /* ---- bloodgas.csv ---- */
    snprintf(path, sizeof(path), "%s/bloodgas.csv", dir);
    buf = slurp(path, &len);
    if (!buf) {
        return 1;
    }
    lines_init(&it, buf, len);
    while (lines_next(&it, &line, &llen)) {
        char eid[80];
        double sample, so2, rr;
        int ok1, ok2, ok3;
        int idx;
        nf = csv_split(line, llen, f, MAXFIELDS);
        if (nf < 26 || f_is_empty(f[1])) {
            continue;
        }
        if (f_equals(f[0], "patient_id")) {
            continue;
        }
        f_copy(f[1], eid, sizeof(eid));
        sample = f_double(f[5], &ok1);
        so2 = f_double(f[9], &ok2);
        rr = f_double(f[24], &ok3);
        if (!ok2 || so2 <= 0.0) {
            continue;
        }
        idx = map_get(&enc_map, eid);
        if (idx < 0) {
            continue;
        }
        if (n_bg == cap_bg) {
            cap_bg = cap_bg ? cap_bg * 2 : 4096;
            bg = (BgRow *)realloc(bg, (size_t)cap_bg * sizeof(BgRow));
        }
        bg[n_bg].enc = idx;
        bg[n_bg].sample = ok1 ? sample : -1.0;
        bg[n_bg].so2 = so2;
        bg[n_bg].rr = ok3 ? rr : NAN;
        bg[n_bg].has_rr = ok3;
        n_bg++;
    }
    free(buf);

    /* ---- pulseoximeter.csv ---- */
    snprintf(path, sizeof(path), "%s/pulseoximeter.csv", dir);
    buf = slurp(path, &len);
    if (!buf) {
        return 1;
    }
    lines_init(&it, buf, len);
    while (lines_next(&it, &line, &llen)) {
        char eid[80];
        double sample, sat;
        int ok1, ok2;
        int idx;
        nf = csv_split(line, llen, f, MAXFIELDS);
        if (nf < 5 || f_is_empty(f[0])) {
            continue;
        }
        if (f_equals(f[0], "encounter_id")) {
            continue;
        }
        f_copy(f[0], eid, sizeof(eid));
        sample = f_double(f[3], &ok1);
        sat = f_double(f[4], &ok2);
        if (!ok2 || sat <= 0.0) {
            continue;
        }
        idx = map_get(&enc_map, eid);
        if (idx < 0) {
            continue;
        }
        if (n_po == cap_po) {
            cap_po = cap_po ? cap_po * 2 : 8192;
            po = (PoRow *)realloc(po, (size_t)cap_po * sizeof(PoRow));
        }
        po[n_po].enc = idx;
        po[n_po].sample = ok1 ? sample : -1.0;
        po[n_po].spo2 = sat;
        n_po++;
    }
    free(buf);

    /* ---- group rows per encounter (counting sort) ---- */
    bg_off = (int *)calloc((size_t)n_enc + 1, sizeof(int));
    po_off = (int *)calloc((size_t)n_enc + 1, sizeof(int));
    bg_s = (BgRow *)malloc((size_t)(n_bg > 0 ? n_bg : 1) * sizeof(BgRow));
    po_s = (PoRow *)malloc((size_t)(n_po > 0 ? n_po : 1) * sizeof(PoRow));
    for (j = 0; j < n_bg; j++) {
        bg_off[bg[j].enc + 1]++;
    }
    for (j = 0; j < n_po; j++) {
        po_off[po[j].enc + 1]++;
    }
    for (i = 0; i < n_enc; i++) {
        bg_off[i + 1] += bg_off[i];
        po_off[i + 1] += po_off[i];
    }
    {
        int *fill = (int *)calloc((size_t)n_enc + 1, sizeof(int));
        for (j = 0; j < n_bg; j++) {
            bg_s[bg_off[bg[j].enc] + fill[bg[j].enc]++] = bg[j];
        }
        memset(fill, 0, ((size_t)n_enc + 1) * sizeof(int));
        for (j = 0; j < n_po; j++) {
            po_s[po_off[po[j].enc] + fill[po[j].enc]++] = po[j];
        }
        free(fill);
    }

    /* ---- join ---- */
    spo2_all = (double *)malloc((size_t)(n_enc > 0 ? n_enc : 1) * sizeof(double));
    bias_all = (double *)malloc((size_t)(n_enc > 0 ? n_enc : 1) * sizeof(double));
    rr_all = (double *)malloc((size_t)(n_enc > 0 ? n_enc : 1) * sizeof(double));
    hist = (int *)calloc(120, sizeof(int));

    out = fopen(out_path, "wb");
    if (!out) {
        fprintf(stderr, "cannot write %s\n", out_path);
        return 1;
    }
    fprintf(out,
            "encounter_id,patient_id,age,sex,site,n_samples,n_pairs,spo2_median,sao2_median,rr_median\n");

    for (i = 0; i < n_enc; i++) {
        double *sp = NULL;
        double *sa = NULL;
        double *rr = NULL;
        int nsp = 0;
        int nsa = 0;
        int nrr = 0;
        int b, k;

        for (b = bg_off[i]; b < bg_off[i + 1]; b++) {
            if (bg_s[b].so2 < 95.0) {
                continue; /* desaturated */
            }
            encs[i].n_samples++;
            sa = (double *)realloc(sa, (size_t)(nsa + 1) * sizeof(double));
            sa[nsa++] = bg_s[b].so2;
            if (bg_s[b].has_rr && !isnan(bg_s[b].rr)) {
                rr = (double *)realloc(rr, (size_t)(nrr + 1) * sizeof(double));
                rr[nrr++] = bg_s[b].rr;
            }
            for (k = po_off[i]; k < po_off[i + 1]; k++) {
                if (fabs(po_s[k].sample - bg_s[b].sample) > 0.51) {
                    continue;
                }
                sp = (double *)realloc(sp, (size_t)(nsp + 1) * sizeof(double));
                sp[nsp++] = po_s[k].spo2;
            }
        }

        if (nsp > 0) {
            encs[i].n_pairs = nsp;
            encs[i].spo2_med = median_of(sp, nsp);
            encs[i].sao2_med = median_of(sa, nsa);
            encs[i].used = 1;
            n_paired_enc++;
            spo2_all[n_spo2++] = encs[i].spo2_med;
            bias_all[n_bias++] = encs[i].spo2_med - encs[i].sao2_med;
            if (nrr > 0) {
                encs[i].rr_med = median_of(rr, nrr);
                rr_all[n_rr++] = encs[i].rr_med;
            }
        }
        free(sp);
        free(sa);
        free(rr);

        if (encs[i].has_age) {
            int a = (int)floor(encs[i].age);
            n_with_age++;
            if (a < age_min) {
                age_min = a;
            }
            if (a > age_max) {
                age_max = a;
            }
            if (a >= 0 && a < 120) {
                hist[a]++;
            }
        }

        fprintf(out, "%s,%s,", encs[i].enc_id, encs[i].pat_id);
        if (encs[i].has_age) {
            fprintf(out, "%.0f", encs[i].age);
        }
        fprintf(out, ",%s,%s,%d,%d,", encs[i].sex, encs[i].site, encs[i].n_samples, encs[i].n_pairs);
        if (encs[i].used) {
            fprintf(out, "%.1f,%.1f,", encs[i].spo2_med, encs[i].sao2_med);
            if (!isnan(encs[i].rr_med)) {
                fprintf(out, "%.1f", encs[i].rr_med);
            }
        }
        fprintf(out, "\n");
    }
    fclose(out);

    /* ---- summary ---- */
    printf("encounters: %d (with age: %d, age %d-%d)\n", n_enc, n_with_age, age_min, age_max);
    printf("blood-gas rows: %d, pulse-oximeter rows: %d\n", n_bg, n_po);
    printf("encounters with paired SpO2 (SaO2 >= 95 %%): %d\n", n_paired_enc);
    printf("age histogram:");
    for (i = 0; i < 120; i++) {
        if (hist[i]) {
            printf(" %d:%d", i, hist[i]);
        }
    }
    printf("\n");

    if (n_spo2 > 0) {
        double *v = (double *)malloc((size_t)n_spo2 * sizeof(double));
        int c95 = 0, c96 = 0, c97 = 0, c98 = 0;
        memcpy(v, spo2_all, (size_t)n_spo2 * sizeof(double));
        median_of(v, n_spo2);
        for (j = 0; j < n_spo2; j++) {
            if (spo2_all[j] < 95.0) c95++;
            if (spo2_all[j] < 96.0) c96++;
            if (spo2_all[j] < 97.0) c97++;
            if (spo2_all[j] < 98.0) c98++;
        }
        printf("SpO2 (per-encounter median, SaO2 >= 95 %%): p2.5=%.1f p50=%.1f p97.5=%.1f\n",
               percentile_of(v, n_spo2, 2.5), percentile_of(v, n_spo2, 50.0),
               percentile_of(v, n_spo2, 97.5));
        printf("  below 95 %%: %d, below 96 %%: %d, below 97 %%: %d, below 98 %%: %d (of %d)\n",
               c95, c96, c97, c98, n_spo2);
        free(v);
    }
    if (n_bias > 0) {
        double *v = (double *)malloc((size_t)n_bias * sizeof(double));
        memcpy(v, bias_all, (size_t)n_bias * sizeof(double));
        median_of(v, n_bias);
        printf("SpO2 - SaO2 bias: p2.5=%.2f p50=%.2f p97.5=%.2f\n",
               percentile_of(v, n_bias, 2.5), percentile_of(v, n_bias, 50.0),
               percentile_of(v, n_bias, 97.5));
        free(v);
    }
    if (n_rr > 0) {
        double *v = (double *)malloc((size_t)n_rr * sizeof(double));
        memcpy(v, rr_all, (size_t)n_rr * sizeof(double));
        median_of(v, n_rr);
        printf("RR from blood gas (SaO2 >= 95 %%): p2.5=%.1f p50=%.1f p97.5=%.1f (n=%d)\n",
               percentile_of(v, n_rr, 2.5), percentile_of(v, n_rr, 50.0),
               percentile_of(v, n_rr, 97.5), n_rr);
        free(v);
    }

    {
        int bands[3][2] = {{17, 30}, {31, 40}, {41, 48}};
        int b;
        for (b = 0; b < 3; b++) {
            double *acc = (double *)malloc((size_t)(n_enc > 0 ? n_enc : 1) * sizeof(double));
            int n = 0;
            for (i = 0; i < n_enc; i++) {
                int a;
                if (!encs[i].used || !encs[i].has_age) {
                    continue;
                }
                a = (int)floor(encs[i].age);
                if (a < bands[b][0] || a > bands[b][1]) {
                    continue;
                }
                acc[n++] = encs[i].spo2_med;
            }
            if (n > 0) {
                median_of(acc, n);
                printf("age %d-%d: n=%d p2.5=%.1f p50=%.1f p97.5=%.1f\n", bands[b][0], bands[b][1], n,
                       percentile_of(acc, n, 2.5), percentile_of(acc, n, 50.0),
                       percentile_of(acc, n, 97.5));
            }
            free(acc);
        }
    }

    free(spo2_all);
    free(bias_all);
    free(rr_all);
    free(hist);
    free(bg);
    free(po);
    free(bg_s);
    free(po_s);
    free(bg_off);
    free(po_off);
    free(encs);
    free(enc_map.slot);
    return 0;
}
