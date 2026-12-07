/* ring_stats.c - статистика по меткам HealthRing: группы (эксперимент, активность).
 *
 * usage: ring_stats <labels.csv> [исключить_метку]
 *
 * Формат входа: file,start,end,experiment,label,hr,rr,spo2,fs
 *
 * Печатает по группам: число окон, среднее и стандартное отклонение SpO2 и RR,
 * а также минимум и максимум. Группы с числом окон меньше порога пропускаются.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define MAX_GROUPS 64

typedef struct
{
    char           experiment[64];
    char           label[64];
    long long      n;
    long long      n_spo2;
    long long      n_rr;
    long long      n_hr;
    double         sum_spo2;
    double         sum_spo2_sq;
    double         sum_rr;
    double         sum_rr_sq;
    double         sum_hr;
    double         sum_hr_sq;
    double         min_spo2;
    double         max_spo2;
    double         min_rr;
    double         max_rr;
} Group;

static Group g_groups[MAX_GROUPS];
static int   g_ngroups;

static void
split_fields(char *line, char **fields, int max_fields)
{
    int n = 0;

    fields[n++] = line;
    while (*line != 0 && n < max_fields)
    {
        if (*line == ',')
        {
            *line = 0;
            fields[n++] = line + 1;
        }
        ++line;
    }
    while (n < max_fields)
    {
        fields[n++] = NULL;
    }
}

static int
group_index(const char *experiment, const char *label)
{
    int i;

    for (i = 0; i < g_ngroups; ++i)
    {
        if (strcmp(g_groups[i].experiment, experiment) == 0
            && strcmp(g_groups[i].label, label) == 0)
        {
            return i;
        }
    }
    if (g_ngroups >= MAX_GROUPS)
    {
        return -1;
    }
    memset(&g_groups[g_ngroups], 0, sizeof g_groups[g_ngroups]);
    snprintf(g_groups[g_ngroups].experiment, sizeof g_groups[g_ngroups].experiment, "%s",
             experiment);
    snprintf(g_groups[g_ngroups].label, sizeof g_groups[g_ngroups].label, "%s", label);
    g_groups[g_ngroups].min_spo2 = 1e30;
    g_groups[g_ngroups].max_spo2 = -1e30;
    g_groups[g_ngroups].min_rr   = 1e30;
    g_groups[g_ngroups].max_rr   = -1e30;
    return g_ngroups++;
}

static int
parse_num(const char *s, double *out)
{
    char *end = NULL;
    double v;

    if (s == NULL || s[0] == 0)
    {
        return 0;
    }
    if (strcmp(s, "-") == 0)
    {
        return 0;
    }
    v = strtod(s, &end);
    if (end == s)
    {
        return 0;
    }
    if (isnan(v) || isinf(v))
    {
        return 0;
    }
    *out = v;
    return 1;
}

int
main(int argc, char **argv)
{
    FILE *f;
    char  line[1024];
    const char *skip = (argc > 2) ? argv[2] : "";
    int         pool = (argc > 3 && strcmp(argv[3], "pool") == 0);
    long long total = 0;
    long long skipped = 0;
    int    i;

    if (argc < 2)
    {
        fprintf(stderr, "usage: ring_stats <labels.csv> [исключить_метку]\n");
        return 1;
    }

    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "ring_stats: не могу открыть %s\n", argv[1]);
        return 1;
    }

    while (fgets(line, sizeof line, f) != NULL)
    {
        char *fields[10];
        double v;
        int    g;

        if (line[0] == 0 || line[0] == '\n')
        {
            continue;
        }
        split_fields(line, fields, 10);
        if (fields[3] == NULL || fields[4] == NULL)
        {
            continue;
        }
        if (skip[0] != 0 && strstr(skip, fields[4]) != NULL && fields[4][0] != 0)
        {
            ++skipped;
            continue;
        }
        g = pool ? group_index("pool", "all") : group_index(fields[3], fields[4]);
        if (g < 0)
        {
            continue;
        }
        ++g_groups[g].n;
        ++total;

        if (parse_num(fields[7], &v)) /* spo2 */
        {
            g_groups[g].n_spo2++;
            g_groups[g].sum_spo2 += v;
            g_groups[g].sum_spo2_sq += v * v;
            if (v < g_groups[g].min_spo2)
            {
                g_groups[g].min_spo2 = v;
            }
            if (v > g_groups[g].max_spo2)
            {
                g_groups[g].max_spo2 = v;
            }
        }
        if (parse_num(fields[6], &v)) /* rr */
        {
            g_groups[g].n_rr++;
            g_groups[g].sum_rr += v;
            g_groups[g].sum_rr_sq += v * v;
            if (v < g_groups[g].min_rr)
            {
                g_groups[g].min_rr = v;
            }
            if (v > g_groups[g].max_rr)
            {
                g_groups[g].max_rr = v;
            }
        }
        if (parse_num(fields[5], &v)) /* hr */
        {
            g_groups[g].n_hr++;
            g_groups[g].sum_hr += v;
            g_groups[g].sum_hr_sq += v * v;
        }
    }
    fclose(f);

    printf("групп: %d, окон учтено: %lld, исключено по метке '%s': %lld\n", g_ngroups, total, skip,
           skipped);
    printf("%-10s %-14s %6s %6s %6s %6s %16s %16s %16s %7s %7s\n", "experiment",
           "label", "n", "nSpO2", "nRR", "nHR", "SpO2 %+-sd", "RR %+-sd", "HR %+-sd", "minSpO2", "maxRR");

    for (i = 0; i < g_ngroups; ++i)
    {
        Group *g = &g_groups[i];
        double m_s = 0, s_s = 0, m_r = 0, s_r = 0, m_h = 0, s_h = 0;

        if (g->n_spo2 > 1)
        {
            m_s = g->sum_spo2 / (double) g->n_spo2;
            s_s = sqrt((g->sum_spo2_sq - (double) g->n_spo2 * m_s * m_s) / (double) (g->n_spo2 - 1));
        }
        if (g->n_rr > 1)
        {
            m_r = g->sum_rr / (double) g->n_rr;
            s_r = sqrt((g->sum_rr_sq - (double) g->n_rr * m_r * m_r) / (double) (g->n_rr - 1));
        }
        if (g->n_hr > 1)
        {
            m_h = g->sum_hr / (double) g->n_hr;
            s_h = sqrt((g->sum_hr_sq - (double) g->n_hr * m_h * m_h) / (double) (g->n_hr - 1));
        }
        printf("%-10s %-14s %6lld %6lld %6lld %6lld %7.3f+-%-6.3f %7.3f+-%-6.3f %7.3f+-%-6.3f %7.2f %7.2f\n",
               g->experiment, g->label[0] ? g->label : "(пусто)", g->n, g->n_spo2, g->n_rr, g->n_hr,
               m_s, s_s, m_r, s_r, m_h, s_h, (g->n_spo2 > 0) ? g->min_spo2 : 0.0,
               (g->n_rr > 0) ? g->max_rr : 0.0);
    }
    return 0;
}
