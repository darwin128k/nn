/**
 * @file check_eva_sepsis.c
 * @brief Сверка: правило сепсиса eva против клинической метки Sepsis-2019.
 *
 * Инструмент живёт в проекте nn, а проверяет дерево eva: берёт дневные
 * состояния пациентов (out/sepsis_day_states.csv), кладёт измеренные значения
 * в тело eva и спрашивает у eva балл орган-дисфункции (::eva_body_dysfunction_
 * score) — тот самый код, которым живёт модель. Правило сепсиса работает по
 * этому баллу, поэтому измеряется именно он.
 *
 * Что сравнивается. Клиническая метка Sepsis-2019 — это момент, когда врачи
 * сочли сепсис (Sepsis-3: подозрение на инфекцию плюс рост SOFA не меньше
 * двух баллов). Правило eva проверяет инфекцию и балл SOFA-4, где SOFA-4 —
 * это SOFA без нервной системы и без дыхания: в eva нет ни GCS, ни PaO₂.
 *
 * Считаются две формы правила:
 *
 *   - абсолютная: балл SOFA-4 не меньше 2 в какой-то день пребывания;
 *   - рост: балл вырос не меньше чем на 2 относительно дня поступления.
 *
 * Обе сравниваются с меткой по дням: на сколько дней наше правило срабатывает
 * раньше или позже клинического диагноза. У пациентов без метки считается,
 * сколько раз балл доходил до 2 вообще: это ложные срабатывания той половины
 * правила, которую по данным проверить можно (у них инфекция в модели есть по
 * построению, а метки нет).
 *
 * Использование: check_eva_sepsis <sepsis_day_states.csv> [out.csv]
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <eva/body.h>
#include <eva/body/dysfunction.h>

#define MAX_LINE 1024
#define MAX_COLS 64
#define MAX_DAYS 32
#define THRESHOLD 2

/** @brief Один день пребывания пациента. */
typedef struct day
{
    int    index;   /**< День пребывания, с нуля. */
    int    score;   /**< Балл SOFA-4 тела eva, -1 — балла нет. */
    int    labeled; /**< Часов с меткой за этот день. */
} day_t;

/** @brief Пациент: его дни и день метки. */
typedef struct patient
{
    int   case_id;
    int   day_count;
    day_t days[MAX_DAYS];
    int   label_day; /**< Первый день с меткой, -1 — метки нет. */
} patient_t;

static patient_t g_patients[40000];
static int        g_patient_count;

/** @brief Номера колонок таблицы — по именам, не по номерам. */
typedef struct columns
{
    int case_id;
    int day;
    int platelets;
    int platelet_mask;
    int creatinine;
    int creatinine_mask;
    int map;
    int map_mask;
    int bilirubin;
    int bilirubin_mask;
    int sepsis_hours;
} columns_t;

static columns_t g_columns;

/** @brief Разделить строку на поля по запятым. */
static int
split_csv(char *line, char **fields, int max)
{
    int count = 0;
    char *p    = line;

    while (count < max)
    {
        char *comma = strchr(p, ',');

        fields[count++] = p;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        p      = comma + 1;
    }
    if (count > 0)
    {
        char  *last = fields[count - 1];
        size_t len  = strlen(last);

        while (len > 0 && (last[len - 1] == '\n' || last[len - 1] == '\r'))
        {
            last[--len] = '\0';
        }
    }
    return count;
}

/** @brief Номер колонки по имени, -1 — такой колонки нет. */
static int
column_of(char **fields, int count, const char *name)
{
    for (int i = 0; i < count; ++i)
    {
        if (strcmp(fields[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

/** @brief Балл SOFA-4 тела eva по измеренным значениям дня. */
static int
score_of_day(char **fields, const columns_t *col)
{
    eva_body_t body;
    lh_u8_t    score = 0U;

    eva_body_init(&body, eva_body_sex_male);

    if (col->platelet_mask >= 0 && atoi(fields[col->platelet_mask]) != 0)
    {
        eva_body_blood_set_platelet_count(eva_body_get_blood_mut(&body),
                                          (lh_float_t) atof(fields[col->platelets]));
        eva_body_blood_set_platelet_count_measured(eva_body_get_blood_mut(&body), lh_bool_true);
    }
    if (col->creatinine_mask >= 0 && atoi(fields[col->creatinine_mask]) != 0)
    {
        eva_body_blood_set_creatinine(eva_body_get_blood_mut(&body),
                                      (lh_float_t) atof(fields[col->creatinine]));
        eva_body_blood_set_creatinine_measured(eva_body_get_blood_mut(&body), lh_bool_true);
    }
    if (col->map_mask >= 0 && atoi(fields[col->map_mask]) != 0)
    {
        eva_body_cardiovascular_set_mean_arterial(eva_body_get_cardiovascular_mut(&body),
                                                   (lh_float_t) atof(fields[col->map]));
        eva_body_cardiovascular_set_mean_arterial_measured(eva_body_get_cardiovascular_mut(&body),
                                                           lh_bool_true);
    }
    if (col->bilirubin_mask >= 0 && atoi(fields[col->bilirubin_mask]) != 0)
    {
        eva_body_blood_set_bilirubin(eva_body_get_blood_mut(&body),
                                     (lh_float_t) atof(fields[col->bilirubin]));
        eva_body_blood_set_bilirubin_measured(eva_body_get_blood_mut(&body), lh_bool_true);
    }

    if (!eva_body_dysfunction_try_score(&body, &score))
    {
        return -1;
    }
    return (int) score;
}

/** @brief Прочитать таблицу состояний и собрать пациентов. */
static void
read_states(const char *path)
{
    FILE *file = fopen(path, "rb");
    char  line[MAX_LINE];
    char *fields[MAX_COLS];

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_sepsis: не могу открыть %s\n", path);
        exit(1);
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        exit(1);
    }

    {
        char *header[MAX_COLS];
        int   count = split_csv(line, header, MAX_COLS);

        g_columns.case_id        = column_of(header, count, "caseid");
        g_columns.day           = column_of(header, count, "day");
        g_columns.platelets     = column_of(header, count, "Platelets");
        g_columns.platelet_mask = column_of(header, count, "m_Platelets");
        g_columns.creatinine     = column_of(header, count, "Creatinine");
        g_columns.creatinine_mask = column_of(header, count, "m_Creatinine");
        g_columns.map           = column_of(header, count, "MAP");
        g_columns.map_mask      = column_of(header, count, "m_MAP");
        g_columns.bilirubin     = column_of(header, count, "Bilirubin_total");
        g_columns.bilirubin_mask = column_of(header, count, "m_Bilirubin_total");
        g_columns.sepsis_hours  = column_of(header, count, "sepsis_hours");

        if (g_columns.case_id < 0 || g_columns.day < 0 || g_columns.sepsis_hours < 0)
        {
            fprintf(stderr, "check_eva_sepsis: в таблице нет нужных колонок\n");
            exit(1);
        }
    }

    while (fgets(line, sizeof(line), file) != NULL)
    {
        patient_t *patient;
        day_t     *day;
        int       count = split_csv(line, fields, MAX_COLS);
        int       case_id;

        if (count <= g_columns.sepsis_hours)
        {
            continue;
        }
        case_id = atoi(fields[g_columns.case_id]);

        if (g_patient_count == 0
            || g_patients[g_patient_count - 1].case_id != case_id)
        {
            if (g_patient_count >= (int) (sizeof(g_patients) / sizeof(g_patients[0])))
            {
                break;
            }
            ++g_patient_count;
            memset(&g_patients[g_patient_count - 1], 0, sizeof(patient_t));
            g_patients[g_patient_count - 1].case_id  = case_id;
            g_patients[g_patient_count - 1].label_day = -1;
        }
        patient = &g_patients[g_patient_count - 1];
        if (patient->day_count >= MAX_DAYS)
        {
            continue;
        }
        day          = &patient->days[patient->day_count++];
        day->index   = atoi(fields[g_columns.day]);
        day->score   = score_of_day(fields, &g_columns);
        day->labeled = atoi(fields[g_columns.sepsis_hours]);
        if (day->labeled > 0 && patient->label_day < 0)
        {
            patient->label_day = day->index;
        }
    }
    fclose(file);
}

/** @brief Первый день, где балл не меньше порога. */
static int
first_day_at_least(const patient_t *patient, int threshold, int from)
{
    for (int i = 0; i < patient->day_count; ++i)
    {
        const day_t *day = &patient->days[i];

        if (day->index < from)
        {
            continue;
        }
        if (day->score >= threshold)
        {
            return day->index;
        }
    }
    return -1;
}

/** @brief Балл в первый день пребывания (база для правила роста). */
static int
baseline_score(const patient_t *patient)
{
    for (int i = 0; i < patient->day_count; ++i)
    {
        if (patient->days[i].index == 0)
        {
            return patient->days[i].score;
        }
    }
    return -1;
}

static int
cmp_int(const void *a, const void *b)
{
    const int da = *(const int *) a;
    const int db = *(const int *) b;

    return (da > db) - (da < db);
}

/** @brief Квантиль по отсортированному срезу. */
static double
quantile_of(int *values, int count, double q)
{
    double position;
    int    low;
    int    high;
    double frac;

    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(int), cmp_int);
    position = q * (double) (count - 1);
    low     = (int) floor(position);
    high    = (int) ceil(position);
    if (low < 0)
    {
        low = 0;
    }
    if (high > count - 1)
    {
        high = count - 1;
    }
    frac = position - (double) low;
    return (double) values[low] * (1.0 - frac) + (double) values[high] * frac;
}

/** @brief Рассказать о распределении разницы в днях. */
static void
report(const char *name, int *diffs, int count, int never)
{
    double mean = 0.0;

    if (count > 0)
    {
        for (int i = 0; i < count; ++i)
        {
            mean += (double) diffs[i];
        }
        mean /= (double) count;
    }
    fprintf(stderr, "check_eva_sepsis: %s: сработало у %d из %d, не сработало ни разу у %d\n", name,
            count, count + never, never);
    if (count > 0)
    {
        fprintf(stderr,
                "check_eva_sepsis: %s: разница с меткой (наш день минус день метки), дней: "
                "медиана %+.0f, среднее %+.2f, 10%% %+.0f, 90%% %+.0f\n",
                name, quantile_of(diffs, count, 0.5), mean, quantile_of(diffs, count, 0.1),
                quantile_of(diffs, count, 0.9));
    }
}

int
main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "out/sepsis_day_states.csv";
    const char *csv  = (argc > 2) ? argv[2] : NULL;
    int        diffs_abs[40000];
    int        diffs_rise[40000];
    int        count_abs = 0;
    int        count_rise = 0;
    int        never_abs = 0;
    int        never_rise = 0;
    int        labeled = 0;
    int        controls = 0;
    int        control_fired = 0;
    FILE      *out = NULL;

    read_states(path);

    if (csv != NULL)
    {
        out = fopen(csv, "wb");
        if (out == NULL)
        {
            fprintf(stderr, "check_eva_sepsis: не могу создать %s\n", csv);
            return 1;
        }
        fprintf(out, "caseid,label_day,base_score,score_label,day_abs,diff_abs,");
        fprintf(out, "day_rise,diff_rise\n");
    }

    for (int i = 0; i < g_patient_count; ++i)
    {
        const patient_t *patient = &g_patients[i];
        int              base    = baseline_score(patient);
        int              day_abs;
        int              day_rise;
        int              score_label = -1;

        if (patient->label_day < 0)
        {
            ++controls;
            day_abs = first_day_at_least(patient, THRESHOLD, 0);
            if (day_abs >= 0)
            {
                ++control_fired;
            }
            continue;
        }
        ++labeled;
        for (int d = 0; d < patient->day_count; ++d)
        {
            if (patient->days[d].index == patient->label_day)
            {
                score_label = patient->days[d].score;
            }
        }

        day_abs  = first_day_at_least(patient, THRESHOLD, 0);
        day_rise = (base >= 0) ? first_day_at_least(patient, base + THRESHOLD, 0) : -1;

        if (day_abs >= 0)
        {
            diffs_abs[count_abs++] = day_abs - patient->label_day;
        }
        else
        {
            ++never_abs;
        }
        if (day_rise >= 0)
        {
            diffs_rise[count_rise++] = day_rise - patient->label_day;
        }
        else
        {
            ++never_rise;
        }

        if (out != NULL)
        {
            fprintf(out, "%d,%d,%d,%d,%d,%d,%d,%d\n", patient->case_id, patient->label_day, base,
                    score_label, day_abs, (day_abs >= 0) ? day_abs - patient->label_day : -999,
                    day_rise, (day_rise >= 0) ? day_rise - patient->label_day : -999);
        }
    }

    fprintf(stderr, "check_eva_sepsis: пациентов=%d, с меткой=%d, без метки=%d\n",
            g_patient_count, labeled, controls);
    report("абсолютное правило (SOFA-4 >= 2)", diffs_abs, count_abs, never_abs);
    report("правило роста (рост SOFA-4 >= 2 от базы)", diffs_rise, count_rise, never_rise);
    fprintf(stderr,
            "check_eva_sepsis: контроль: балл SOFA-4 доходил до 2 у %d из %d пациентов без метки "
            "(%.1f %%)\n",
            control_fired, controls,
            (controls > 0) ? 100.0 * (double) control_fired / (double) controls : 0.0);

    if (out != NULL)
    {
        fclose(out);
    }
    return 0;
}
