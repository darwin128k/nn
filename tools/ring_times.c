/* ring_times.c - время суток по меткам HealthRing (диагностика).
 *
 * usage: ring_times <labels.csv> [сдвиг_часов_от_UTC]
 *
 * Печатает по каждой метке: число окон, самое раннее и самое позднее местное
 * время, и распределение по часам местного времени. Нужно, чтобы понять:
 * безымянные окна - это сон или просто промежутки между активностями.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_GROUPS 64

typedef struct
{
    char      label[64];
    long long n;
    long long min_minute; /* минута суток */
    long long max_minute;
    long long per_hour[24];
    long long dur_min;  /* сумма длительностей, минут */
    long long dur_max;  /* максимальная длительность окна, секунд */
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
group_index(const char *label)
{
    int i;

    for (i = 0; i < g_ngroups; ++i)
    {
        if (strcmp(g_groups[i].label, label) == 0)
        {
            return i;
        }
    }
    if (g_ngroups >= MAX_GROUPS)
    {
        return -1;
    }
    memset(&g_groups[g_ngroups], 0, sizeof g_groups[g_ngroups]);
    snprintf(g_groups[g_ngroups].label, sizeof g_groups[g_ngroups].label, "%s", label);
    g_groups[g_ngroups].min_minute = 24L * 60L;
    g_groups[g_ngroups].max_minute = -1L;
    return g_ngroups++;
}

int
main(int argc, char **argv)
{
    FILE *f;
    char  line[1024];
    const int shift = (argc > 2) ? atoi(argv[2]) : 8;

    if (argc < 2)
    {
        fprintf(stderr, "usage: ring_times <labels.csv> [shift_hours]\n");
        return 1;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "ring_times: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fgets(line, sizeof line, f) != NULL)
    {
        /* заголовок */
    }
    while (fgets(line, sizeof line, f) != NULL)
    {
        char *fields[10];
        long long start;
        long long minute;
        long long dur;
        time_t    t;
        int       g;

        if (line[0] == 0 || line[0] == '\n')
        {
            continue;
        }
        split_fields(line, fields, 10);
        if (fields[1] == NULL || fields[2] == NULL || fields[4] == NULL)
        {
            continue;
        }
        start = atoll(fields[1]);
        dur   = atoll(fields[2]) - start;
        t     = (time_t) start;
        {
            struct tm tm_local;

            gmtime_s(&tm_local, &t);
            tm_local.tm_hour += shift;
            if (tm_local.tm_hour >= 24)
            {
                tm_local.tm_hour -= 24;
            }
            minute = (long long) tm_local.tm_hour * 60L + (long long) tm_local.tm_min;
        }
        g = group_index(fields[4]);
        if (g < 0)
        {
            continue;
        }
        g_groups[g].n++;
        if (minute < g_groups[g].min_minute)
        {
            g_groups[g].min_minute = minute;
        }
        if (minute > g_groups[g].max_minute)
        {
            g_groups[g].max_minute = minute;
        }
        g_groups[g].per_hour[minute / 60]++;
        g_groups[g].dur_min += dur / 60;
        if (dur > g_groups[g].dur_max)
        {
            g_groups[g].dur_max = dur;
        }
    }
    fclose(f);

    printf("сдвиг часов от UTC: %d\n\n", shift);
    for (int i = 0; i < g_ngroups; ++i)
    {
        Group *g = &g_groups[i];

        printf("%-14s окон %5lld  раньше %02lld:%02lld  позже %02lld:%02lld  минут %6lld  "
               "окно макс %lld с\n",
               g->label[0] ? g->label : "(пусто)", g->n, g->min_minute / 60, g->min_minute % 60,
               g->max_minute / 60, g->max_minute % 60, g->dur_min, g->dur_max);
        printf("    ");
        for (int h = 0; h < 24; ++h)
        {
            if (g->per_hour[h] > 0)
            {
                printf("%02d:%-6lld ", h, g->per_hour[h]);
            }
        }
        printf("\n");
    }
    return 0;
}
