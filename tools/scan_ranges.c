/* scan_ranges.c — проверка физиологической правдоподобности значений.
 *
 * usage: scan_ranges <states.csv> <indicator> [indicator ...]
 * Печатает по каждому показателю: число значений вне правдоподобного
 * диапазона, их минимум/максимум и несколько случаев (caseid), где встретились.
 *
 * Диапазоны — из клинической физиологии, не из набора данных: значения вне
 * них в источнике означают либо испорченную строку, либо ошибку разбора.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define MAX_COLS 64
#define MAX_NAMES 32
#define MAX_ROWS 200000
#define LINE_MAX 8192

typedef struct
{
    char  name[64];
    double lo;
    double hi;
    int    col;
    long   bad;
    double bad_min;
    double bad_max;
    double all_min;
    double all_max;
    long   n;
} stat_t;

static char  g_header[MAX_COLS][64];
static int   g_col_count = 0;
static stat_t g_stat[MAX_NAMES];
static int    g_stat_count = 0;

static void trim_eol(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
    {
        s[--n] = 0;
    }
}

static void split_line(char *line, char **parts, int max_parts)
{
    int count = 0;
    char *p = line;

    while (count < max_parts)
    {
        parts[count++] = p;
        char *sep = strchr(p, ',');
        if (!sep)
        {
            break;
        }
        *sep = 0;
        p = sep + 1;
    }
    while (count < max_parts)
    {
        parts[count++] = "";
    }
}

static int find_column(const char *name)
{
    for (int i = 0; i < g_col_count; ++i)
    {
        if (strcmp(g_header[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

static int find_stat(const char *name)
{
    for (int i = 0; i < g_stat_count; ++i)
    {
        if (strcmp(g_stat[i].name, name) == 0)
        {
            return i;
        }
    }
    return -1;
}

/* Правдоподобные диапазоны. */
static void default_range(stat_t *s, const char *name)
{
    snprintf(s->name, sizeof(s->name), "%s", name);
    s->lo = -1e30;
    s->hi = 1e30;

    if (strcmp(name, "HR") == 0)
    {
        s->lo = 20.0;
        s->hi = 250.0;
    }
    else if (strcmp(name, "SBP") == 0)
    {
        s->lo = 50.0;
        s->hi = 260.0;
    }
    else if (strcmp(name, "DBP") == 0)
    {
        s->lo = 20.0;
        s->hi = 150.0;
    }
    else if (strcmp(name, "MAP") == 0)
    {
        s->lo = 30.0;
        s->hi = 160.0;
    }
    else if (strcmp(name, "Resp") == 0)
    {
        s->lo = 4.0;
        s->hi = 60.0;
    }
    else if (strcmp(name, "O2Sat") == 0)
    {
        s->lo = 0.5;
        s->hi = 1.0001;
    }
    else if (strcmp(name, "Temp") == 0)
    {
        s->lo = 30.0;
        s->hi = 43.0;
    }
    else if (strcmp(name, "EtCO2") == 0)
    {
        s->lo = 10.0;
        s->hi = 80.0;
    }
    else if (strcmp(name, "Hgb") == 0)
    {
        s->lo = 30.0;
        s->hi = 220.0;
    }
    else if (strcmp(name, "WBC") == 0)
    {
        s->lo = 0.5;
        s->hi = 100.0;
    }
    else if (strcmp(name, "Platelets") == 0)
    {
        s->lo = 10.0;
        s->hi = 1200.0;
    }
    else if (strcmp(name, "Glucose") == 0)
    {
        s->lo = 1.0;
        s->hi = 40.0;
    }
    else if (strcmp(name, "Creatinine") == 0)
    {
        s->lo = 10.0;
        s->hi = 1500.0;
    }
    else if (strcmp(name, "hb") == 0)
    {
        s->lo = 30.0;
        s->hi = 220.0;
    }
    else if (strcmp(name, "wbc") == 0)
    {
        s->lo = 0.5;
        s->hi = 100.0;
    }
    else if (strcmp(name, "plt") == 0)
    {
        s->lo = 10.0;
        s->hi = 1200.0;
    }
    else if (strcmp(name, "gluc") == 0)
    {
        s->lo = 1.0;
        s->hi = 40.0;
    }
    else if (strcmp(name, "cr") == 0)
    {
        s->lo = 10.0;
        s->hi = 1500.0;
    }
}

static void report_bad_cases(const char *path, const char *indicator)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        return;
    }
    char  line[LINE_MAX];
    char *parts[MAX_COLS];
    if (!fgets(line, sizeof(line), f))
    {
        fclose(f);
        return;
    }
    trim_eol(line);
    split_line(line, parts, MAX_COLS);

    const int col = find_column(indicator);
    const int ccol = find_column("caseid");
    if (col < 0 || ccol < 0)
    {
        fclose(f);
        return;
    }
    stat_t s;
    default_range(&s, indicator);

    int shown = 0;
    long line_no = 1;
    while (fgets(line, sizeof(line), f))
    {
        line_no++;
        trim_eol(line);
        split_line(line, parts, MAX_COLS);
        const char *v = parts[col];
        if (!v[0] || v[0] == 'n' || v[0] == 'N')
        {
            continue;
        }
        const double d = atof(v);
        if (d < s.lo || d > s.hi)
        {
            if (shown < 10)
            {
                printf("    %s строка %ld caseid=%s значение=%s\n", indicator, line_no, parts[ccol], v);
                shown++;
            }
        }
    }
    fclose(f);
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: scan_ranges <states.csv> <indicator> [...]\n");
        return 1;
    }
    const char *path = argv[1];

    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "scan_ranges: no file %s\n", path);
        return 1;
    }
    char  line[LINE_MAX];
    char *parts[MAX_COLS];
    if (!fgets(line, sizeof(line), f))
    {
        fclose(f);
        return 1;
    }
    trim_eol(line);
    split_line(line, parts, MAX_COLS);
    for (int i = 0; i < MAX_COLS && parts[i][0]; ++i)
    {
        snprintf(g_header[g_col_count], sizeof(g_header[0]), "%s", parts[i]);
        g_col_count++;
    }

    for (int a = 2; a < argc; ++a)
    {
        const int si = find_stat(argv[a]);
        if (si < 0)
        {
            g_stat[g_stat_count].col = find_column(argv[a]);
            default_range(&g_stat[g_stat_count], argv[a]);
            g_stat[g_stat_count].bad = 0;
            g_stat[g_stat_count].n = 0;
            g_stat[g_stat_count].bad_min = 1e30;
            g_stat[g_stat_count].bad_max = -1e30;
            g_stat[g_stat_count].all_min = 1e30;
            g_stat[g_stat_count].all_max = -1e30;
            g_stat_count++;
        }
    }

    long line_no = 1;
    while (fgets(line, sizeof(line), f))
    {
        line_no++;
        trim_eol(line);
        split_line(line, parts, MAX_COLS);
        for (int s = 0; s < g_stat_count; ++s)
        {
            stat_t *st = &g_stat[s];
            if (st->col < 0)
            {
                continue;
            }
            const char *v = parts[st->col];
            if (!v[0] || v[0] == 'n' || v[0] == 'N')
            {
                continue;
            }
            const double d = atof(v);
            st->n++;
            if (d < st->all_min)
            {
                st->all_min = d;
            }
            if (d > st->all_max)
            {
                st->all_max = d;
            }
            if (d < st->lo || d > st->hi)
            {
                st->bad++;
                if (d < st->bad_min)
                {
                    st->bad_min = d;
                }
                if (d > st->bad_max)
                {
                    st->bad_max = d;
                }
            }
        }
    }
    fclose(f);

    printf("=== правдоподобность значений в %s ===\n", path);
    for (int s = 0; s < g_stat_count; ++s)
    {
        stat_t *st = &g_stat[s];
        if (st->col < 0)
        {
            printf("%-12s колонки нет\n", st->name);
            continue;
        }
        printf("%-12s измерено=%ld  диапазон=[%.4g..%.4g]  все: min=%.4g max=%.4g  неправдоподобных=%ld",
               st->name, st->n, st->lo, st->hi, st->all_min, st->all_max, st->bad);
        if (st->bad > 0)
        {
            printf("  (вне диапазона: min=%.4g max=%.4g)\n", st->bad_min, st->bad_max);
            report_bad_cases(path, st->name);
        }
        else
        {
            printf("\n");
        }
    }
    return 0;
}
