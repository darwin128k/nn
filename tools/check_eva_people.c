/**
 * @file check_eva_people.c
 * @brief Сверка: что генерирует eva, против настоящих людей.
 *
 * Инструмент живёт в проекте nn, а проверяет дерево eva: берёт отложенных
 * людей (каждый пятый по номеру участника), просит у eva сгенерировать человека
 * с их параметрами и сравнивает показатели с настоящими.
 *
 * Показатель сравнивается, только если он есть и у настоящего человека, и у
 * сгенерированного: у ребёнка глюкозы нет (NHANES меряет её с двенадцати лет),
 * и сравнивать нечего. Отдельно считается, сколько показателей настоящего
 * человека генератор потерял.
 *
 * Важно: пул доноров в eva содержит всех, поэтому среди соседей может
 * оказаться сам человек — тогда генерация вернёт его же значения и сравнение
 * станет бессмысленным. Такие случаи считаются отдельно и в статистику не
 * идут.
 *
 * Использование: check_eva_people <table.csv>
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <eva/body.h>
#include <eva/body/norm.h>
#include <eva/body/person.h>
#include <lh/core/random.h>

#define MAX_PEOPLE 40000
#define IND_COUNT 18
#define CORE_COUNT 9

/** @brief Показатели в порядке таблицы: sbp, dbp, hgb, rbc, wbc, plt, glu, chol, crea, hr,
 *         tbil, map, hba1c, insulin, vitd, tfr, albumin, alk_phos. */
static const char *IND_NAMES[IND_COUNT] = {"sbp",  "dbp",  "hgb", "rbc", "wbc", "plt",
                                           "glu",  "chol", "crea", "hr", "tbil", "map",
                                           "hba1c", "insulin", "vitd", "tfr", "albumin",
                                           "alk_phos"};

/** @brief Номер колонки в table.csv для каждого показателя. Печёночные лежат в конце
 *         таблицы (24 и 25), а не сразу за tfr: exmon стоит между ними, и пока
 *         колонки не подряд, номер колонки берётся из таблицы, а не считается. */
static const int COLUMN[IND_COUNT] = {7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18,
                                      19, 20, 21, 22, 24, 25};

/** @brief Допуск равенства с учётом квантования данных в eva. */
static const double TOLERANCE[IND_COUNT] = {0.5,  0.5,  0.5, 0.005, 0.05, 0.5,
                                             0.005, 0.005, 0.05, 0.5, 0.05, 0.5,
                                             0.005, 0.5, 0.5, 0.005, 0.05, 0.5};

typedef struct
{
    int    seqn;
    int    age;
    int    sex;
    double height;
    double weight;
    double v[IND_COUNT];
    int    has[IND_COUNT];
} person_t;

static person_t g_people[MAX_PEOPLE];
static int      g_count;

/** @brief Собранные значения одной возрастной группы. */
typedef struct
{
    double *gen[IND_COUNT];
    double *real[IND_COUNT];
    int    *age[IND_COUNT];
    int    *sex[IND_COUNT];
    int     count[IND_COUNT];
    int     missing[IND_COUNT];
    int     people;
    int     self_picks;
} group_t;

static int
split_csv(char *line, char **fields, int max)
{
    int   count = 0;
    char *p = line;

    while (count < max)
    {
        char *comma = strchr(p, ',');

        fields[count++] = p;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        p = comma + 1;
    }
    if (count > 0)
    {
        char  *last = fields[count - 1];
        size_t len = strlen(last);

        while (len > 0 && (last[len - 1] == '\n' || last[len - 1] == '\r'))
        {
            last[--len] = '\0';
        }
    }
    return count;
}

static int
read_table(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[512];

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_people: не могу открыть %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL && g_count < MAX_PEOPLE)
    {
        char     *fields[32];
        int       count;
        person_t *p = &g_people[g_count];

        count = split_csv(line, fields, 32);
        if (count < 19)
        {
            continue;
        }
        memset(p, 0, sizeof(*p));
        p->seqn = atoi(fields[0]);
        p->age = atoi(fields[2]);
        p->sex = atoi(fields[3]);
        if (fields[4][0] != '\0')
        {
            p->height = atof(fields[4]);
        }
        if (fields[5][0] != '\0')
        {
            p->weight = atof(fields[5]);
        }
        for (int i = 0; i < IND_COUNT; ++i)
        {
            if (COLUMN[i] < count && fields[COLUMN[i]][0] != '\0')
            {
                p->v[i] = atof(fields[COLUMN[i]]);
                p->has[i] = 1;
            }
        }
        ++g_count;
    }
    fclose(file);
    return 1;
}

/** @brief Годится ли человек в сравнение: то же правило, что и у экспортёра пула. */
static int
is_donor(const person_t *p)
{
    if (p->age < 1 || p->sex < 1 || p->sex > 2)
    {
        return 0;
    }
    if (p->height <= 0.0 || p->weight <= 0.0)
    {
        return 0;
    }
    if (!p->has[2] || !p->has[3] || !p->has[4] || !p->has[5])
    {
        return 0;
    }
    if (p->age >= 12)
    {
        /* Полный набор — девять показателей крови и давления. Пульс в него не
         * входит: NHANES меряет его не всем. */
        for (int i = 0; i < CORE_COUNT; ++i)
        {
            if (!p->has[i])
            {
                return 0;
            }
        }
    }
    return 1;
}

static double
mean_of(const double *values, int count)
{
    double sum = 0.0;

    for (int i = 0; i < count; ++i)
    {
        sum += values[i];
    }
    return (count > 0) ? sum / (double) count : 0.0;
}

static double
sd_of(const double *values, int count, double mean)
{
    double sum = 0.0;

    for (int i = 0; i < count; ++i)
    {
        const double d = values[i] - mean;

        sum += d * d;
    }
    return (count > 0) ? sqrt(sum / (double) count) : 0.0;
}

static double
correlation(const double *a, const double *b, int count)
{
    const double ma = mean_of(a, count);
    const double mb = mean_of(b, count);
    double       num = 0.0;
    double       da = 0.0;
    double       db = 0.0;

    for (int i = 0; i < count; ++i)
    {
        num += (a[i] - ma) * (b[i] - mb);
        da += (a[i] - ma) * (a[i] - ma);
        db += (b[i] - mb) * (b[i] - mb);
    }
    if (da <= 0.0 || db <= 0.0)
    {
        return 0.0;
    }
    return num / sqrt(da * db);
}

/** @brief Значения сгенерированного тела и отметки «измерено». */
static void
read_generated(const eva_body_t *body, double *values, int *measured)
{
    values[0] = (double) eva_body_cardiovascular_get_systolic(eva_body_get_cardiovascular(body));
    values[1] = (double) eva_body_cardiovascular_get_diastolic(eva_body_get_cardiovascular(body));
    values[2] = (double) eva_body_blood_get_hemoglobin(eva_body_get_blood(body));
    values[3] = (double) eva_body_blood_get_rbc_count(eva_body_get_blood(body));
    values[4] = (double) eva_body_immune_get_wbc_count(eva_body_get_immune(body));
    values[5] = (double) eva_body_blood_get_platelet_count(eva_body_get_blood(body));
    values[6] = (double) eva_body_blood_get_glucose(eva_body_get_blood(body));
    values[7] = (double) eva_body_blood_get_cholesterol(eva_body_get_blood(body));
    values[8] = (double) eva_body_blood_get_creatinine(eva_body_get_blood(body));
    values[9] = (double) eva_body_cardiovascular_get_heart_rate(eva_body_get_cardiovascular(body));
    values[10] = (double) eva_body_blood_get_bilirubin(eva_body_get_blood(body));
    values[11] = (double) eva_body_cardiovascular_get_mean_arterial(
        eva_body_get_cardiovascular(body));
    values[12] = (double) eva_body_blood_get_hba1c(eva_body_get_blood(body));
    values[13] = (double) eva_body_blood_get_insulin(eva_body_get_blood(body));
    values[14] = (double) eva_body_blood_get_vitamin_d(eva_body_get_blood(body));
    values[15] = (double) eva_body_blood_get_transferrin(eva_body_get_blood(body));
    values[16] = (double) eva_body_blood_get_albumin(eva_body_get_blood(body));
    values[17] = (double) eva_body_blood_get_alkaline_phosphatase(eva_body_get_blood(body));

    measured[0] = (eva_body_cardiovascular_get_systolic_measured(eva_body_get_cardiovascular(body))
                   == lh_bool_true);
    measured[1] = (eva_body_cardiovascular_get_diastolic_measured(
                       eva_body_get_cardiovascular(body))
                   == lh_bool_true);
    measured[2] = (eva_body_blood_get_hemoglobin_measured(eva_body_get_blood(body))
                   == lh_bool_true);
    measured[3] = (eva_body_blood_get_rbc_count_measured(eva_body_get_blood(body)) == lh_bool_true);
    measured[4] = (eva_body_immune_get_wbc_count_measured(eva_body_get_immune(body)) == lh_bool_true);
    measured[5] = (eva_body_blood_get_platelet_count_measured(eva_body_get_blood(body))
                   == lh_bool_true);
    measured[6] = (eva_body_blood_get_glucose_measured(eva_body_get_blood(body)) == lh_bool_true);
    measured[7] = (eva_body_blood_get_cholesterol_measured(eva_body_get_blood(body))
                   == lh_bool_true);
    measured[8] = (eva_body_blood_get_creatinine_measured(eva_body_get_blood(body))
                   == lh_bool_true);
    measured[9] = (eva_body_cardiovascular_get_heart_rate_measured(
                       eva_body_get_cardiovascular(body))
                   == lh_bool_true);
    measured[10] = (eva_body_blood_get_bilirubin_measured(eva_body_get_blood(body))
                    == lh_bool_true);
    measured[11] = (eva_body_cardiovascular_get_mean_arterial_measured(
                        eva_body_get_cardiovascular(body))
                    == lh_bool_true);
    measured[12] = (eva_body_blood_get_hba1c_measured(eva_body_get_blood(body)) == lh_bool_true);
    measured[13] = (eva_body_blood_get_insulin_measured(eva_body_get_blood(body)) == lh_bool_true);
    measured[14] = (eva_body_blood_get_vitamin_d_measured(eva_body_get_blood(body)) == lh_bool_true);
    measured[15] = (eva_body_blood_get_transferrin_measured(eva_body_get_blood(body))
                    == lh_bool_true);
    measured[16] = (eva_body_blood_get_albumin_measured(eva_body_get_blood(body)) == lh_bool_true);
    measured[17] = (eva_body_blood_get_alkaline_phosphatase_measured(eva_body_get_blood(body))
                    == lh_bool_true);
}

static void
collect(const char *path, int age_min, int age_max, group_t *group, lh_random_t *random)
{
    FILE *file = fopen(path, "r");
    char  line[512];

    if (file == NULL)
    {
        return;
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        fclose(file);
        return;
    }
    while (fgets(line, sizeof(line), file) != NULL)
    {
        char        *fields[32];
        int          count;
        person_t     person;
        eva_body_t   body;
        double       values[IND_COUNT];
        int          measured[IND_COUNT];
        int          same = 1;

        count = split_csv(line, fields, 32);
        if (count < 19)
        {
            continue;
        }
        memset(&person, 0, sizeof(person));
        person.seqn = atoi(fields[0]);
        person.age = atoi(fields[2]);
        person.sex = atoi(fields[3]);
        person.height = atof(fields[4]);
        person.weight = atof(fields[5]);
        for (int i = 0; i < IND_COUNT; ++i)
        {
            if (COLUMN[i] < count)
            {
                person.v[i] = atof(fields[COLUMN[i]]);
                person.has[i] = (fields[COLUMN[i]][0] != '\0') ? 1 : 0;
            }
        }
        if (!is_donor(&person) || (person.seqn % 5) != 0)
        {
            continue;
        }
        if (person.age < age_min || person.age > age_max)
        {
            continue;
        }

        eva_body_init(&body, (person.sex == 1) ? eva_body_sex_male : eva_body_sex_female);
        eva_body_person_generate(&body, random, (person.sex == 1) ? eva_body_sex_male
                                                                 : eva_body_sex_female,
                                 (lh_u16_t) person.age, (lh_float_t) person.height,
                                 (lh_float_t) person.weight);
        read_generated(&body, values, measured);

        for (int i = 0; i < CORE_COUNT; ++i)
        {
            if (!person.has[i] || !measured[i])
            {
                continue;
            }
            if (fabs(values[i] - person.v[i]) > TOLERANCE[i])
            {
                same = 0;
            }
        }
        if (same)
        {
            /* Донор оказался самим человеком — такое сравнение ничего не значит. */
            ++group->self_picks;
            continue;
        }
        for (int i = 0; i < IND_COUNT; ++i)
        {
            if (person.has[i] && !measured[i])
            {
                ++group->missing[i];
            }
            if (!person.has[i] || !measured[i])
            {
                continue;
            }
            group->gen[i][group->count[i]] = values[i];
            group->real[i][group->count[i]] = person.v[i];
            group->age[i][group->count[i]] = person.age;
            group->sex[i][group->count[i]] = (person.sex == 1) ? (int) eva_body_sex_male
                                                               : (int) eva_body_sex_female;
            ++group->count[i];
        }
        ++group->people;
    }
    fclose(file);
}

static void
report(const char *title, const group_t *group)
{
    fprintf(stderr, "\n=== %s ===\n", title);
    fprintf(stderr, "людей: %d, совпали с самим собой (исключены): %d\n", group->people,
            group->self_picks);
    fprintf(stderr, "\n%-8s %6s %18s %18s %10s %8s %8s\n", "показатель", "сравн.", "среднее (реал/генера)",
            "разброс (реал/генера)", "ошибка", "sd-отн.", "потеряно");
    for (int k = 0; k < IND_COUNT; ++k)
    {
        const int    n = group->count[k];
        const double mr = mean_of(group->real[k], n);
        const double mg = mean_of(group->gen[k], n);
        const double sr = sd_of(group->real[k], n, mr);
        const double sg = sd_of(group->gen[k], n, mg);

        fprintf(stderr, "%-8s %6d %8.3f/%-8.3f %8.3f/%-8.3f %8.3f %10.3f %8d\n", IND_NAMES[k], n, mr, mg, sr,
                sg, fabs(mr - mg), (sr > 0.0) ? sg / sr : 0.0, group->missing[k]);
    }
}

/** @brief Показатель eva по номеру в таблице. */
static eva_body_indicator_t
indicator_of(int k)
{
    switch (k)
    {
    case 0:
        return eva_body_indicator_systolic;
    case 1:
        return eva_body_indicator_diastolic;
    case 2:
        return eva_body_indicator_hemoglobin;
    case 3:
        return eva_body_indicator_rbc;
    case 4:
        return eva_body_indicator_wbc;
    case 5:
        return eva_body_indicator_platelets;
    case 6:
        return eva_body_indicator_glucose;
    case 7:
        return eva_body_indicator_cholesterol;
    case 8:
        return eva_body_indicator_creatinine;
    case 9:
        return eva_body_indicator_heart_rate;
    case 10:
        return eva_body_indicator_bilirubin;
    case 11:
        return eva_body_indicator_mean_arterial;
    case 12:
        return eva_body_indicator_hba1c;
    case 13:
        return eva_body_indicator_insulin;
    case 14:
        return eva_body_indicator_vitamin_d;
    case 15:
        return eva_body_indicator_transferrin;
    case 16:
        return eva_body_indicator_albumin;
    case 17:
        return eva_body_indicator_alkaline_phosphatase;
    default:
        return eva_body_indicator_heart_rate;
    }
}

/** @brief Покрытие нормой eva: сколько значений внутри границ. */
static void
report_norm_coverage(const char *title, const group_t *group)
{
    fprintf(stderr, "\nпокрытие нормой eva (%s):\n", title);
    for (int k = 0; k < IND_COUNT; ++k)
    {
        int inside_gen = 0;
        int inside_real = 0;

        for (int i = 0; i < group->count[k]; ++i)
        {
            eva_body_norm_range_t range;

            /* Пол здесь уже в конвенции eva: он переведён при сборе группы
             * (person.sex — конвенция NHANES). */
            eva_body_norm_get_range(&range, indicator_of(k), (eva_body_sex_t) group->sex[k][i],
                                    (lh_u16_t) group->age[k][i]);
            if (group->gen[k][i] >= (double) eva_body_norm_range_get_first(&range)
                && group->gen[k][i] <= (double) eva_body_norm_range_get_second(&range))
            {
                ++inside_gen;
            }
            if (group->real[k][i] >= (double) eva_body_norm_range_get_first(&range)
                && group->real[k][i] <= (double) eva_body_norm_range_get_second(&range))
            {
                ++inside_real;
            }
        }
        if (group->count[k] > 0)
        {
            fprintf(stderr, "  %-8s реал %.1f%%, генерация %.1f%% (сравнено %d)\n", IND_NAMES[k],
                    100.0 * (double) inside_real / (double) group->count[k],
                    100.0 * (double) inside_gen / (double) group->count[k], group->count[k]);
        }
    }
}

int
main(int argc, char **argv)
{
    const char *path_table = (argc > 1) ? argv[1] : "out/table.csv";
    group_t    adults;
    group_t    kids;
    lh_random_t random;

    if (!read_table(path_table))
    {
        return 1;
    }
    memset(&adults, 0, sizeof(adults));
    memset(&kids, 0, sizeof(kids));
    for (int k = 0; k < IND_COUNT; ++k)
    {
        adults.gen[k] = (double *) malloc((size_t) MAX_PEOPLE * sizeof(double));
        adults.real[k] = (double *) malloc((size_t) MAX_PEOPLE * sizeof(double));
        adults.age[k] = (int *) malloc((size_t) MAX_PEOPLE * sizeof(int));
        adults.sex[k] = (int *) malloc((size_t) MAX_PEOPLE * sizeof(int));
        kids.gen[k] = (double *) malloc((size_t) MAX_PEOPLE * sizeof(double));
        kids.real[k] = (double *) malloc((size_t) MAX_PEOPLE * sizeof(double));
        kids.age[k] = (int *) malloc((size_t) MAX_PEOPLE * sizeof(int));
        kids.sex[k] = (int *) malloc((size_t) MAX_PEOPLE * sizeof(int));
        if (adults.gen[k] == NULL || adults.real[k] == NULL || kids.gen[k] == NULL
            || kids.real[k] == NULL)
        {
            fprintf(stderr, "check_eva_people: нет памяти\n");
            return 1;
        }
    }

    lh_random_init(&random, 20261123U);
    collect(path_table, 12, 200, &adults, &random);
    lh_random_init(&random, 20261123U);
    collect(path_table, 2, 11, &kids, &random);

    report("взрослые (12+)", &adults);
    report("дети (2-11)", &kids);
    report_norm_coverage("взрослые", &adults);
    report_norm_coverage("дети", &kids);

    {
        double worst = 0.0;
        char   worst_name[64] = "";

        for (int a = 0; a < IND_COUNT; ++a)
        {
            for (int b = a + 1; b < IND_COUNT; ++b)
            {
                const int    n = adults.count[a] < adults.count[b] ? adults.count[a] : adults.count[b];
                const double cr = correlation(adults.real[a], adults.real[b], n);
                const double cg = correlation(adults.gen[a], adults.gen[b], n);
                const double err = fabs(cr - cg);

                if (err > worst)
                {
                    worst = err;
                    snprintf(worst_name, sizeof(worst_name), "%s-%s", IND_NAMES[a], IND_NAMES[b]);
                }
            }
        }
        fprintf(stderr, "\nкорреляции (взрослые): худшая пара %s, ошибка %.4f\n", worst_name, worst);
    }

    for (int k = 0; k < IND_COUNT; ++k)
    {
        free(adults.gen[k]);
        free(adults.real[k]);
        free(kids.gen[k]);
        free(kids.real[k]);
    }
    return 0;
}
