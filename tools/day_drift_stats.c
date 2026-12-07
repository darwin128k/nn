/**
 * @file day_drift_stats.c
 * @brief Эмпирический дрейф показателей за день: что реально происходило с людьми.
 *
 * Вопрос, на который отвечает инструмент: как менялся показатель за сутки в
 * зависимости от его уровня. Если у здоровых людей гемоглобин стоит на месте,
 * а у послеоперационных падает, — значит «сдвиг за день» зависит от состояния,
 * и модель, которая тянет здорового вниз, врёт.
 *
 * Вход: таблица дневных состояний с шапкой (caseid, day, показатель и
 * m_показатель), которую делают build_day_states и build_sepsis_states.
 *
 * Использование: day_drift_stats <states.csv> [показатель ...]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROWS 400000
#define MAX_COLS 64
#define MAX_NAMES 64
#define N_BUCKETS 8

static char g_header[MAX_COLS][64];
static int  g_col_count;
static int  g_indicator[MAX_NAMES];
static int  g_mask[MAX_NAMES];
static int  g_indicator_count;
static int  g_col_case = -1;
static int  g_col_day  = -1;

typedef struct row
{
    int    case_id;
    int    day;
    double value[MAX_NAMES];
    int    measured[MAX_NAMES];
    int    have[MAX_NAMES];
} row_t;

static row_t *g_rows;
static int    g_row_count;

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

static void split_line(char *line, char **parts, int max)
{
    int   count = 0;
    char *p     = line;

    while (p && *p && count < max)
    {
        parts[count++] = p;
        char *comma = strchr(p, ',');
        if (comma)
        {
            *comma = '\0';
            p      = comma + 1;
        }
        else
        {
            p = NULL;
        }
    }
    while (count < max)
    {
        parts[count++] = NULL;
    }
}

static void read_header(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "day_drift_stats: no file %s\n", path);
        exit(1);
    }
    char line[8192];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }
    fclose(f);

    g_col_count = 0;
    char *p     = line;
    while (p && *p && g_col_count < MAX_COLS)
    {
        char *comma = strchr(p, ',');
        if (comma)
        {
            *comma = '\0';
        }
        snprintf(g_header[g_col_count], sizeof(g_header[0]), "%s", p);
        char *end = g_header[g_col_count] + strlen(g_header[g_col_count]);
        while (end > g_header[g_col_count] &&
               (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' '))
        {
            *--end = '\0';
        }
        g_col_count++;
        p = comma ? comma + 1 : NULL;
    }

    g_col_case = find_column("caseid");
    g_col_day  = find_column("day");

    for (int i = 0; i < g_col_count; ++i)
    {
        if (g_header[i][0] == 'm' && g_header[i][1] == '_')
        {
            char value_name[64];

            snprintf(value_name, sizeof(value_name), "%s", g_header[i] + 2);
            const int value_col = find_column(value_name);
            if (value_col >= 0 && g_indicator_count < MAX_NAMES)
            {
                g_indicator[g_indicator_count] = value_col;
                g_mask[g_indicator_count]      = i;
                g_indicator_count++;
            }
        }
    }
}

static void read_rows(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "day_drift_stats: no file %s\n", path);
        exit(1);
    }
    g_rows = (row_t *) malloc(sizeof(row_t) * MAX_ROWS);
    if (!g_rows)
    {
        exit(1);
    }

    char  *parts[MAX_COLS];
    char   line[8192];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }
    while (fgets(line, sizeof(line), f) && g_row_count < MAX_ROWS)
    {
        row_t *r = &g_rows[g_row_count];
        memset(r, 0, sizeof(*r));
        split_line(line, parts, MAX_COLS);
        r->case_id = (g_col_case >= 0 && parts[g_col_case]) ? atoi(parts[g_col_case]) : 0;
        r->day     = (g_col_day >= 0 && parts[g_col_day]) ? atoi(parts[g_col_day]) : 0;
        for (int i = 0; i < g_indicator_count; ++i)
        {
            const int vc = g_indicator[i];
            const int mc = g_mask[i];

            if (parts[vc] && parts[vc][0] != 'n')
            {
                r->value[i]    = atof(parts[vc]);
                r->have[i]     = 1;
                r->measured[i] = (parts[mc] && parts[mc][0] == '1') ? 1 : 0;
            }
        }
        g_row_count++;
    }
    fclose(f);
}

static int compare_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da < db) ? -1 : ((da > db) ? 1 : 0);
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "H:/Projects/nn/out/day_states.csv";

    read_header(path);
    read_rows(path);

    for (int m = 0; m < g_indicator_count; ++m)
    {
        const char *name = g_header[g_indicator[m]];
        int         wanted = (argc <= 2);

        for (int a = 2; a < argc; ++a)
        {
            if (strcmp(argv[a], name) == 0)
            {
                wanted = 1;
            }
        }
        if (!wanted)
        {
            continue;
        }

        double edges[N_BUCKETS + 1];
        double *values = (double *) malloc(sizeof(double) * (size_t) MAX_ROWS);
        int     n_values = 0;
        for (int i = 0; i < g_row_count; ++i)
        {
            if (g_rows[i].have[m])
            {
                values[n_values++] = g_rows[i].value[m];
            }
        }
        qsort(values, (size_t) n_values, sizeof(double), compare_double);
        for (int b = 0; b <= N_BUCKETS; ++b)
        {
            const int k = (n_values * b) / N_BUCKETS;

            edges[b] = values[k < n_values ? k : n_values - 1];
        }
        free(values);

        double sum[N_BUCKETS]   = {0};
        long   count[N_BUCKETS] = {0};

        int i = 0;
        while (i < g_row_count)
        {
            int j = i;
            while (j < g_row_count && g_rows[j].case_id == g_rows[i].case_id)
            {
                j++;
            }
            for (int k = i; k + 1 < j; ++k)
            {
                const row_t *today = &g_rows[k];
                const row_t *next  = &g_rows[k + 1];

                if (next->day != today->day + 1)
                {
                    continue;
                }
                if (!today->measured[m] || !next->measured[m])
                {
                    continue;
                }
                const double v = today->value[m];
                int          b = N_BUCKETS - 1;
                for (int e = 0; e < N_BUCKETS; ++e)
                {
                    if (v < edges[e + 1])
                    {
                        b = e;
                        break;
                    }
                }
                sum[b] += next->value[m] - v;
                count[b]++;
            }
            i = j;
        }

        printf("\n=== %s: средний сдвиг за день по уровню показателя ===\n", name);
        printf("  %-22s %8s %12s\n", "уровень", "n", "сдвиг/день");
        for (int b = 0; b < N_BUCKETS; ++b)
        {
            if (!count[b])
            {
                continue;
            }
            printf("  %8.2f .. %8.2f %8ld %12.3f\n", edges[b], edges[b + 1], count[b],
                   sum[b] / (double) count[b]);
        }
    }
    return 0;
}
