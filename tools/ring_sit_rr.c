/* ring_sit_rr.c - дневная частота дыхания в HealthRing по видам активности.
 *
 * usage: ring_sit_rr <ring_labels.csv> <out.csv>
 *
 * ring_labels.csv - окна HealthRing: файл, начало, конец, сценарий, активность,
 *                   ЧСС, ЧДД, SpO2, ещё одно поле.
 * out.csv - по участнику: ЧДД по всем окнам сценария Health, по окнам сидя,
 *           по окнам "Daily" (свободная жизнь дома), а также насыщение.
 *
 * Зачем: у eva дневная норма дыхания посчитана по HealthRing (сценарий Health,
 * все виды активности вместе). Чтобы сравнивать с UPRM (где дыхание снято с
 * акселерометра на груди в известных фазах протокола), обе выборки надо
 * мерить одним и тем же: сидя.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_VALUES 4096
#define MAX_PEOPLE 128

struct person
{
    char   id[16];
    double rr_all[MAX_VALUES];
    int    n_rr_all;
    double rr_sit[MAX_VALUES];
    int    n_rr_sit;
    double rr_daily[MAX_VALUES];
    int    n_rr_daily;
    double spo2_sit[MAX_VALUES];
    int    n_spo2_sit;
};

static struct person g_people[MAX_PEOPLE];
static int             g_people_count;

static int
split_line(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *cursor = line;

    while (count < max_fields)
    {
        char *comma = strchr(cursor, ',');

        fields[count++] = cursor;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        cursor = comma + 1;
    }
    return count;
}

static struct person *
person_by_id(const char *id)
{
    for (int i = 0; i < g_people_count; ++i)
    {
        if (strcmp(g_people[i].id, id) == 0)
        {
            return &g_people[i];
        }
    }
    if (g_people_count >= MAX_PEOPLE)
    {
        return NULL;
    }
    snprintf(g_people[g_people_count].id, sizeof(g_people[g_people_count].id), "%s", id);
    return &g_people[g_people_count++];
}

static double
median(const double *values, int count)
{
    double sorted[MAX_VALUES];

    if (count <= 0)
    {
        return 0.0;
    }
    if (count > MAX_VALUES)
    {
        count = MAX_VALUES;
    }
    memcpy(sorted, values, sizeof(double) * (size_t) count);
    for (int i = 1; i < count; ++i)
    {
        const double value = sorted[i];
        int          at = i;

        while (at > 0 && sorted[at - 1] > value)
        {
            sorted[at] = sorted[at - 1];
            --at;
        }
        sorted[at] = value;
    }
    if ((count % 2) == 1)
    {
        return sorted[count / 2];
    }
    return 0.5 * (sorted[count / 2 - 1] + sorted[count / 2]);
}

int
main(int argc, char **argv)
{
    char  line[512];
    FILE *in;
    FILE *out;

    if (argc < 3)
    {
        fprintf(stderr, "usage: ring_sit_rr <ring_labels.csv> <out.csv>\n");
        return 1;
    }
    in = fopen(argv[1], "rb");
    if (in == NULL)
    {
        fprintf(stderr, "ring_sit_rr: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fgets(line, sizeof(line), in) != NULL)
    {
        /* шапки нет */
    }
    while (fgets(line, sizeof(line), in) != NULL)
    {
        char   *fields[10];
        int     n = split_line(line, fields, 10);
        char    id[16];
        struct person *person;
        double  rr;
        double  spo2;

        if (n < 8)
        {
            continue;
        }
        snprintf(id, sizeof(id), "%.5s", fields[0]);
        person = person_by_id(id);
        if (person == NULL)
        {
            continue;
        }
        rr = atof(fields[6]);
        spo2 = atof(fields[7]);

        if (strcmp(fields[3], "Health") == 0 && rr > 0.0)
        {
            if (person->n_rr_all < MAX_VALUES)
            {
                person->rr_all[person->n_rr_all++] = rr;
            }
            if (strcmp(fields[4], "sitting") == 0)
            {
                if (person->n_rr_sit < MAX_VALUES)
                {
                    person->rr_sit[person->n_rr_sit++] = rr;
                }
                if (person->n_spo2_sit < MAX_VALUES && spo2 > 0.0)
                {
                    person->spo2_sit[person->n_spo2_sit++] = spo2;
                }
            }
        }
        if (strcmp(fields[3], "Daily") == 0 && rr > 0.0)
        {
            if (person->n_rr_daily < MAX_VALUES)
            {
                person->rr_daily[person->n_rr_daily++] = rr;
            }
        }
    }
    fclose(in);

    out = fopen(argv[2], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "ring_sit_rr: не могу создать %s\n", argv[2]);
        return 1;
    }
    fprintf(out, "participant,rr_health_all,rr_sit,rr_daily,spo2_sit,sit_windows\n");
    for (int i = 0; i < g_people_count; ++i)
    {
        fprintf(out, "%s,%.3f,%.3f,%.3f,%.3f,%d\n", g_people[i].id,
                median(g_people[i].rr_all, g_people[i].n_rr_all),
                median(g_people[i].rr_sit, g_people[i].n_rr_sit),
                median(g_people[i].rr_daily, g_people[i].n_rr_daily),
                median(g_people[i].spo2_sit, g_people[i].n_spo2_sit), g_people[i].n_rr_sit);
    }
    fclose(out);
    return 0;
}
