/* emit_eva_awake_pool.c - пул бодрствующих: дневные значения здоровых людей.
 *
 * usage: emit_eva_awake_pool <labels.csv> <out.c> <out.csv> [age_min] [age_max]
 *
 * На входе - выгрузка меток HealthRing (out/ring_labels.csv): окна по 30 секунд,
 * у каждого эксперимент, активность, пульс, частота дыхания и SpO2 в процентах.
 *
 * Что делаем: по каждому участнику - медиана частоты дыхания и насыщения по его
 * дневным окнам. Медиана, а не среднее: движение дает артефакты пульсоксиметра
 * до 84 %, и они тянут среднее вниз.
 *
 * Сценарий гипоксии (метка "spo2") и синхронизация ("sync") исключены: это не
 * здоровый человек в обычной жизни.
 *
 * Генерируемый файл едет в дерево eva как данные
 * (src/eva/body/person/awake/data.c), ручная правка бессмысленна.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARTICIPANTS 64
#define MAX_VALUES 16384

/** @brief Метки, которые не belongят к здоровому человеку в обычной жизни. */
static const char *g_skip_labels[] = {"spo2", "sync"};

/** @brief Число меток в g_skip_labels. */
#define SKIP_LABEL_COUNT (sizeof g_skip_labels / sizeof g_skip_labels[0])

/*
 * Биты маски "что измерено". Значения обязаны совпадать с
 * EVA_BODY_PERSON_AWAKE_HAS_RESPIRATORY и EVA_BODY_PERSON_AWAKE_HAS_SPO2
 * из eva/body/person/awake.h.
 */
#define HAS_RESPIRATORY 0x0001U
#define HAS_SPO2 0x0002U

/** @brief Один участник: его окна и его медианы. */
typedef struct
{
    char   id[16];
    double rr[MAX_VALUES];
    int    n_rr;
    double spo2[MAX_VALUES];
    int    n_spo2;
    long long windows;
    double rr_median;
    double spo2_median;
} Person;

static Person g_people[MAX_PARTICIPANTS];
static int    g_count = 0;

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/* Медиана: сортирует срез на месте. */
static double
median_of(double *values, int count)
{
    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), cmp_double);
    if ((count % 2) == 1)
    {
        return values[count / 2];
    }
    return 0.5 * (values[count / 2 - 1] + values[count / 2]);
}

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
parse_num(const char *s, double *out)
{
    char  *end = NULL;
    double v;

    if (s == NULL || s[0] == 0 || strcmp(s, "-") == 0)
    {
        return 0;
    }
    v = strtod(s, &end);
    if (end == s || isnan(v) || isinf(v))
    {
        return 0;
    }
    *out = v;
    return 1;
}

static int
is_skipped(const char *label)
{
    for (size_t i = 0; i < SKIP_LABEL_COUNT; ++i)
    {
        if (strcmp(label, g_skip_labels[i]) == 0)
        {
            return 1;
        }
    }
    return 0;
}

static Person *
person_by_id(const char *id)
{
    for (int i = 0; i < g_count; ++i)
    {
        if (strcmp(g_people[i].id, id) == 0)
        {
            return &g_people[i];
        }
    }
    if (g_count >= MAX_PARTICIPANTS)
    {
        return NULL;
    }
    memset(&g_people[g_count], 0, sizeof g_people[g_count]);
    snprintf(g_people[g_count].id, sizeof g_people[g_count].id, "%s", id);
    return &g_people[g_count++];
}

int
main(int argc, char **argv)
{
    const char *path_csv_in;
    const char *path_c;
    const char *path_csv_out;
    int         age_min = 18;
    int         age_max = 30;
    FILE       *in;
    FILE       *file_c;
    FILE       *file_csv;
    char        line[1024];
    long long   skipped = 0;
    long long   kept = 0;

    if (argc < 4)
    {
        fprintf(stderr,
                "usage: emit_eva_awake_pool <labels.csv> <out.c> <out.csv> [age_min] [age_max]\n");
        return 1;
    }
    path_csv_in  = argv[1];
    path_c       = argv[2];
    path_csv_out = argv[3];
    if (argc > 4)
    {
        age_min = atoi(argv[4]);
    }
    if (argc > 5)
    {
        age_max = atoi(argv[5]);
    }

    in = fopen(path_csv_in, "rb");
    if (in == NULL)
    {
        fprintf(stderr, "emit_eva_awake_pool: не могу открыть %s\n", path_csv_in);
        return 1;
    }
    if (fgets(line, sizeof line, in) != NULL)
    {
        /* заголовок */
    }
    while (fgets(line, sizeof line, in) != NULL)
    {
        char   *fields[10];
        char    id[16];
        double  v;
        Person *person;

        if (line[0] == 0 || line[0] == '\n')
        {
            continue;
        }
        split_fields(line, fields, 10);
        if (fields[0] == NULL || fields[4] == NULL)
        {
            continue;
        }
        if (is_skipped(fields[4]))
        {
            ++skipped;
            continue;
        }
        snprintf(id, sizeof id, "%.5s", fields[0]);
        person = person_by_id(id);
        if (person == NULL)
        {
            continue;
        }
        person->windows++;
        ++kept;

        if (parse_num(fields[6], &v) && v > 0.0 && person->n_rr < MAX_VALUES)
        {
            person->rr[person->n_rr++] = v;
        }
        if (parse_num(fields[7], &v) && v > 0.0 && person->n_spo2 < MAX_VALUES)
        {
            person->spo2[person->n_spo2++] = v;
        }
    }
    fclose(in);

    for (int i = 0; i < g_count; ++i)
    {
        g_people[i].rr_median   = median_of(g_people[i].rr, g_people[i].n_rr);
        g_people[i].spo2_median = median_of(g_people[i].spo2, g_people[i].n_spo2);
    }

    file_c   = fopen(path_c, "wb");
    file_csv = fopen(path_csv_out, "wb");
    if (file_c == NULL || file_csv == NULL)
    {
        fprintf(stderr, "emit_eva_awake_pool: не могу создать файлы\n");
        return 1;
    }

    fprintf(file_csv, "participant,windows,rr_median,spo2_median\n");
    for (int i = 0; i < g_count; ++i)
    {
        fprintf(file_csv, "%s,%lld,%.4f,%.4f\n", g_people[i].id, g_people[i].windows,
                g_people[i].rr_median, g_people[i].spo2_median);
    }
    fclose(file_csv);

    fprintf(file_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Здоровые бодрствующие люди: их дневные витальные показатели.\n"
            " *\n"
            " * Данные: HealthRing (Zenodo, record 18426864), CC BY 4.0; описание\n"
            " * набора в статье Scientific Data 13:1547 (2026). Кольцо на пальце,\n"
            " * справочные приборы клинического класса: частота дыхания - с\n"
            " * нагрудного ремня, насыщение - с пальцевого оксиметра.\n"
            " *\n"
            " * Значения - медианы по дневным окнам участника (окна по 30 секунд,\n"
            " * запись только днём: 09:20-23:08 по местному времени). Сценарий\n"
            " * гипоксии и синхронизация исключены: это не здоровый человек в\n"
            " * обычной жизни.\n"
            " *\n"
            " * Пол и возраст по участникам в данных не записаны, поэтому границы\n"
            " * пула общие для обоих полов, а домен возраста - весь набор.\n"
            " *\n"
            " * Частота дыхания хранится с шагом 0.01 в минуту: границы дневной\n"
            " * нормы посчитаны по тем же значениям и хранятся точнее, чем на\n"
            " * шаг 0.1, - иначе округление переносит людей через границу нормы.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_awake_pool проекта nn.\n"
            " */\n\n"
            "#include <eva/body/person/awake.h>\n\n");
    fprintf(file_c, "const lh_usize_t eva_body_person_awake_count = %dU;\n\n", g_count);

    fprintf(file_c, "const lh_u16_t eva_body_person_awake_has[] = {\n");
    for (int i = 0; i < g_count; ++i)
    {
        unsigned mask = 0U;

        if (g_people[i].n_rr > 0)
        {
            mask |= HAS_RESPIRATORY;
        }
        if (g_people[i].n_spo2 > 0)
        {
            mask |= HAS_SPO2;
        }
        fprintf(file_c, "    0x%04XU,\n", mask);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_awake_rate_x100[] = {\n");
    for (int i = 0; i < g_count; ++i)
    {
        if (g_people[i].n_rr > 0)
        {
            fprintf(file_c, "    %dU,\n", (int) lround(g_people[i].rr_median * 100.0));
        }
        else
        {
            fprintf(file_c, "    0U,\n");
        }
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_awake_spo2_x100[] = {\n");
    for (int i = 0; i < g_count; ++i)
    {
        if (g_people[i].n_spo2 > 0)
        {
            fprintf(file_c, "    %dU,\n", (int) lround(g_people[i].spo2_median * 100.0));
        }
        else
        {
            fprintf(file_c, "    0U,\n");
        }
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_awake_age_min = %dU;\n\n", age_min);
    fprintf(file_c, "const lh_u16_t eva_body_person_awake_age_max = %dU;\n\n", age_max);
    fclose(file_c);

    fprintf(stderr, "emit_eva_awake_pool: бодрствующих %d, окон учтено %lld, исключено %lld\n",
            g_count, kept, skipped);
    for (int i = 0; i < g_count; ++i)
    {
        fprintf(stderr, "emit_eva_awake_pool: %s окон %lld, дыхание %.2f, SpO2 %.2f\n",
                g_people[i].id, g_people[i].windows, g_people[i].rr_median, g_people[i].spo2_median);
    }
    return 0;
}
