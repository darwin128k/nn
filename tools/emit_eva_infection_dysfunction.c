/**
 * @file emit_eva_infection_dysfunction.c
 * @brief Измеренная динамика орган-дисфункции при инфекции: от данных к телу eva.
 *
 * Источник: открытый набор Sepsis-2019 (PhysioNet/CinC Challenge 2019, CC BY
 * 4.0) - дневные состояния, собранные инструментом build_sepsis_states:
 * out/sepsis_day_states.csv. В строке таблицы - один день пребывания в ОРИТ
 * одного пациента: значение показателя за день (последнее измеренное,
 * перенесённое вперёд), маска "измерено именно в этот день", день начала
 * сепсис-метки и число часов с меткой за день.
 *
 * Что измеряется:
 *   1. балл орган-дисфункции (SOFA-4) по дням болезни: день 0 - день
 *      клинического диагноза (метка сепсиса);
 *   2. суточное движение показателей, из которых балл считается: тромбоциты,
 *      билирубин, MAP, креатинин. Движение болезни - разница со своей базой
 *      пациента (день перед меткой); дрейф среды - те же пациенты без метки,
 *      своя база - день 0 пребывания;
 *   3. шаг орган-дисфункции: движение болезни минус дрейф среды. Это то, что
 *      инфекция добавляет к орган-дисфункции за день, и по той же договорённости,
 *      что и шаг лихорадки в emit_eva_infection_curve: одна единица тяжести
 *      инфекции - это один измеренный шаг.
 *
 * Шкала SOFA-4 (Singer et al., JAMA 2016): свёртывание (тромбоциты), печень
 * (билирубин), сердечно-сосудистая система (MAP), почки (креатинин). Не полная
 * SOFA: в наборе нет GCS и PaO2, поэтому 0..16, а не 0..24. Вазопрессоров нет,
 * поэтому сердечно-сосудистый компонент выше одного балла не набирает. Печени
 * без билирубина (его меряют в 29 % дней) засчитывается 0.
 *
 * Чего инструмент НЕ делает: не достраивает дни, которых нет в измерениях, и не
 * приписывает показателю изменение, которого не было измерено.
 *
 * Вывод: отчёт out/dysfunction.csv и данные для тела eva
 * (src/eva/body/infection/dysfunction/data.c).
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/sofa.h"

#define MAX_ROWS 60000
#define MAX_LINE 4096
#define MAX_FIELDS 64
#define MAX_DAY 64

#define METRIC_COUNT 6
#define METRIC_PLATELETS 0
#define METRIC_BILIRUBIN 1
#define METRIC_MAP 2
#define METRIC_CREATININE 3
#define METRIC_SBP 4
#define METRIC_DBP 5

/* Пороги SOFA (Singer et al., JAMA 2016) — в src/sofa.h. */

/* Связь давления и MAP, измеренная на eICU-CRD Demo (инструмент
 * emit_eva_dynamics проекта nn; в дереве eva — src/eva/body/dynamics/map/data.c):
 *
 *   уровень: MAP = 2,418754 + 0,260497 · SBP + 0,769836 · DBP
 *   шаг:    ΔMAP = -0,142137 + 0,277610 · ΔSBP + 0,724278 · ΔDBP
 *
 * Этими коэффициентами проверяется, переносится ли измеренная связь на другой
 * набор — на Sepsis-2019. Для шага свободный член есть, для уровня при пересчёте
 * разности он сокращается. */
#define MAP_LEVEL_SYSTOLIC 0.260497
#define MAP_LEVEL_DIASTOLIC 0.769836
#define MAP_STEP_INTERCEPT (-0.142137)
#define MAP_STEP_SYSTOLIC 0.277610
#define MAP_STEP_DIASTOLIC 0.724278

typedef struct row
{
    int    case_id;
    int    day;
    double value[METRIC_COUNT];
    int    known[METRIC_COUNT];
    int    sepsis_hour;
    int    sepsis_hours;
} row_t;

/* Накопитель средних по одной величине. */
typedef struct acc
{
    int    count;
    double sum;
} acc_t;

/* Значения по одной величине: нужны для медианы. Среднее по дрейфу среды
 * тянет выбросы (разбавление, трансфузии), а медиана показывает, кто из них
 * определяет шаг. */
#define MAX_VALUES 60000
#define MAX_LABEL_VALUES 20000

/* Накопитель по дням болезни. */
typedef struct day_acc
{
    acc_t score;
    acc_t platelet_delta;
    acc_t bilirubin_delta;
    acc_t map_delta;
    acc_t creatinine_delta;
    acc_t sbp_delta;
    acc_t dbp_delta;
    acc_t platelet_step;
    acc_t bilirubin_step;
    acc_t map_step;
    acc_t creatinine_step;
    acc_t sbp_step;
    acc_t dbp_step;
} day_acc_t;

/* Сверка связи давления и MAP: по парам суток, где измерены все три
 * показателя, измеренный шаг MAP против шага, предсказанного связью. */
typedef struct map_check
{
    int    count;
    double sum_dmap;
    double sum_dmap_sq;
    double sum_residual_step;
    double sum_residual_step_sq;
    double sum_residual_level;
    double sum_residual_level_sq;
    double sum_predicted_step;
    double sum_dsbp;
    double sum_ddbp;
} map_check_t;

static row_t g_rows[MAX_ROWS];
static int   g_row_count;

static day_acc_t g_sepsis[MAX_DAY];  /* по дням болезни, день 0 - день метки */
static day_acc_t g_control[MAX_DAY]; /* по дням пребывания, день 0 - поступление */

static acc_t g_control_drift[METRIC_COUNT]; /* дрейф среды за день пребывания */
static acc_t g_sepsis_day0_delta[METRIC_COUNT];

static double g_drift_values[METRIC_COUNT][MAX_VALUES];      /* значения дрейфа */
static double g_label_values[METRIC_COUNT][MAX_LABEL_VALUES]; /* значения движения болезни */

static int g_drift_count[METRIC_COUNT];
static int g_label_count[METRIC_COUNT];

static map_check_t g_map_check_sepsis; /* пары суток у больных сепсисом */
static map_check_t g_map_check_control; /* пары суток у пациентов без метки */

static int g_patients_sepsis;
static int g_patients_control;
static int g_patients_sepsis_without_base;
static int g_patients_control_without_base;

/* Номера колонок таблицы. */
static int g_value_index[METRIC_COUNT];
static int g_index_caseid;
static int g_index_day;
static int g_index_sepsis_hour;
static int g_index_sepsis_hours;
static int g_max_index;

/* Снимает перевод строки с конца поля: последняя колонка шапки идёт до конца
 * строки, и без этого её имя никогда не находилось. */
static void trim_eol(char *text)
{
    size_t len = strlen(text);

    while (len > 0U && (text[len - 1U] == '\n' || text[len - 1U] == '\r'))
    {
        text[--len] = '\0';
    }
}

/* Номер колонки в шапке по имени. */
static int column_index(char **fields, int count, const char *name)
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

/* Разбирает целое поле; отсутствие значения - 0. */
static int parse_int(const char *text)
{
    char *end    = NULL;
    const long value = strtol(text, &end, 10);

    if (end == text)
    {
        return 0;
    }
    return (int) value;
}

/* Разбирает поле-вещественное; пустое поле и "nan" - значения нет.
 *
 * "nan" в таблице пишет build_sepsis_states для дня, где показатель не
 * измерен. Считать его нулём нельзя: у билирубина таких дней 29 269 из
 * 41 540, и нули вместо пропусков тянут измеренное движение Organ-Dysfunction
 * вниз. */
static int parse_double(const char *text, double *out)
{
    char *end    = NULL;
    const double value = strtod(text, &end);

    if (end == text || isnan(value))
    {
        return 0;
    }
    *out = value;
    return 1;
}

/* Кладёт значение в накопитель. */
static void push_acc(acc_t *a, double value)
{
    a->count++;
    a->sum += value;
}

/* Кладёт значение в ряд для медианы. */
static void push_value(double *values, int *count, int capacity, double value)
{
    if (*count >= capacity)
    {
        return;
    }
    values[*count] = value;
    (*count)++;
}

/* Сравнение для сортировки значений. */
static int compare_double(const void *left, const void *right)
{
    const double a = *(const double *) left;
    const double b = *(const double *) right;

    if (a < b)
    {
        return -1;
    }
    if (a > b)
    {
        return 1;
    }
    return 0;
}

/* Медиана ряда; ряд сортируется на месте. */
static double median_of(double *values, int count)
{
    if (count <= 0)
    {
        return 0.0;
    }

    qsort(values, (size_t) count, sizeof(double), compare_double);
    if ((count % 2) == 1)
    {
        return values[count / 2];
    }
    return 0.5 * (values[(count / 2) - 1] + values[count / 2]);
}

/* Доля нулевых изменений: значение дня переносится вперёд, поэтому у части
 * пациентов оно сутки не меняется вовсе. */
static double zero_share(const double *values, int count)
{
    int zeros = 0;

    for (int i = 0; i < count; ++i)
    {
        if (values[i] == 0.0)
        {
            zeros++;
        }
    }
    return (count > 0) ? (double) zeros / (double) count : 0.0;
}

/* Среднее по накопителю. */
static double mean_of(const acc_t *a)
{
    return (a->count > 0) ? a->sum / (double) a->count : 0.0;
}

/* Кладёт пару суток в накопитель сверки: измеренный шаг MAP против шага,
 * предсказанного измеренной связью давления и MAP. */
static void check_map_pair(const row_t *prev, const row_t *row, map_check_t *check)
{
    if (!prev->known[METRIC_MAP] || !prev->known[METRIC_SBP] || !prev->known[METRIC_DBP] ||
        !row->known[METRIC_MAP] || !row->known[METRIC_SBP] || !row->known[METRIC_DBP])
    {
        return;
    }

    const double dsbp = row->value[METRIC_SBP] - prev->value[METRIC_SBP];
    const double ddbp = row->value[METRIC_DBP] - prev->value[METRIC_DBP];
    const double dmap = row->value[METRIC_MAP] - prev->value[METRIC_MAP];
    const double predicted_step =
        MAP_STEP_INTERCEPT + MAP_STEP_SYSTOLIC * dsbp + MAP_STEP_DIASTOLIC * ddbp;
    const double predicted_level = MAP_LEVEL_SYSTOLIC * dsbp + MAP_LEVEL_DIASTOLIC * ddbp;
    const double residual_step  = dmap - predicted_step;
    const double residual_level = dmap - predicted_level;

    check->count++;
    check->sum_dmap += dmap;
    check->sum_dmap_sq += dmap * dmap;
    check->sum_residual_step += residual_step;
    check->sum_residual_step_sq += residual_step * residual_step;
    check->sum_residual_level += residual_level;
    check->sum_residual_level_sq += residual_level * residual_level;
    check->sum_predicted_step += predicted_step;
    check->sum_dsbp += dsbp;
    check->sum_ddbp += ddbp;
}

/* Балл SOFA-4 за день. Считается, только если известны свёртывание,
 * сердечно-сосудистая система и почки: частичный балл занижает шкалу, поэтому он
 * не балл, а отсутствие балла. Печени без билирубина засчитывается 0. */
static int sofa_of(const row_t *row, int *out)
{
    if (!row->known[METRIC_PLATELETS] || !row->known[METRIC_MAP] ||
        !row->known[METRIC_CREATININE])
    {
        return 0;
    }
    const int liver =
        row->known[METRIC_BILIRUBIN] ? sofa_grade_liver(row->value[METRIC_BILIRUBIN]) : 0;

    *out = sofa_grade_coagulation(row->value[METRIC_PLATELETS]) + liver +
           sofa_grade_cardiovascular(row->value[METRIC_MAP]) +
           sofa_grade_renal(row->value[METRIC_CREATININE]);
    return 1;
}

/* Разбор одной строки таблицы. */
static int read_row(char *line)
{
    char *fields[MAX_FIELDS];
    int   count = 0;
    char *p     = line;

    while (count < MAX_FIELDS)
    {
        char *comma = strchr(p, ',');

        if (comma)
        {
            *comma = '\0';
        }
        trim_eol(p);
        fields[count++] = p;
        if (!comma)
        {
            break;
        }
        p = comma + 1;
    }

    if (count <= g_max_index)
    {
        return 0;
    }

    row_t *r = &g_rows[g_row_count];

    r->case_id = parse_int(fields[g_index_caseid]);
    r->day     = parse_int(fields[g_index_day]);

    for (int m = 0; m < METRIC_COUNT; ++m)
    {
        double value = 0.0;

        r->known[m] = parse_double(fields[g_value_index[m]], &value);
        r->value[m] = value;
    }

    r->sepsis_hour  = parse_int(fields[g_index_sepsis_hour]);
    r->sepsis_hours = parse_int(fields[g_index_sepsis_hours]);
    g_row_count++;
    return 1;
}

/* Строка пациента за день; NULL, если такого дня нет. */
static const row_t *row_of_day(const row_t *rows, int n, int day)
{
    for (int i = 0; i < n; ++i)
    {
        if (rows[i].day == day)
        {
            return &rows[i];
        }
    }
    return NULL;
}

/* Обрабатывает одного пациента: строки [first, last). */
static void handle_patient(int first, int last)
{
    const row_t *rows = &g_rows[first];
    const int    n    = last - first;

    /* День начала болезни - день первой строки с меткой: в ней sepsis_hour
     * уже записан, а в строках до неё он ещё -1. */
    int onset_day = -1;
    for (int i = 0; i < n; ++i)
    {
        if (rows[i].sepsis_hour >= 1)
        {
            onset_day = rows[i].day;
            break;
        }
    }

    if (onset_day < 0)
    {
        /* Контроль: своей базой служит день 0 пребывания. */
        const row_t *base = row_of_day(rows, n, 0);

        g_patients_control++;
        if (!base)
        {
            g_patients_control_without_base++;
            return;
        }

        for (int i = 0; i < n; ++i)
        {
            const int r = rows[i].day;

            if (r <= 0 || r >= MAX_DAY)
            {
                continue;
            }

            /* Дрейф среды: изменение показателя за день пребывания. */
            for (int m = 0; m < METRIC_COUNT; ++m)
            {
                const row_t *prev = row_of_day(rows, n, r - 1);

                if (!prev || !base->known[m] || !rows[i].known[m])
                {
                    continue;
                }
                const double change = rows[i].value[m] - prev->value[m];

                push_acc(&g_control_drift[m], change);
                push_value(g_drift_values[m], &g_drift_count[m], MAX_VALUES, change);
            }

            /* Сверка связи давления и MAP: пара суток у пациента без метки. */
            {
                const row_t *prev = row_of_day(rows, n, r - 1);

                if (prev)
                {
                    check_map_pair(prev, &rows[i], &g_map_check_control);
                }
            }

            /* Изменение относительно дня поступления. */
            for (int m = 0; m < METRIC_COUNT; ++m)
            {
                if (!base->known[m] || !rows[i].known[m])
                {
                    continue;
                }
                switch (m)
                {
                case METRIC_PLATELETS:
                    push_acc(&g_control[r].platelet_delta, rows[i].value[m] - base->value[m]);
                    break;
                case METRIC_BILIRUBIN:
                    push_acc(&g_control[r].bilirubin_delta, rows[i].value[m] - base->value[m]);
                    break;
                case METRIC_MAP:
                    push_acc(&g_control[r].map_delta, rows[i].value[m] - base->value[m]);
                    break;
                case METRIC_CREATININE:
                    push_acc(&g_control[r].creatinine_delta, rows[i].value[m] - base->value[m]);
                    break;
                case METRIC_SBP:
                    push_acc(&g_control[r].sbp_delta, rows[i].value[m] - base->value[m]);
                    break;
                default:
                    push_acc(&g_control[r].dbp_delta, rows[i].value[m] - base->value[m]);
                    break;
                }
            }
        }
        return;
    }

    g_patients_sepsis++;

    /* Своя база - день перед началом болезни. */
    const row_t *base = row_of_day(rows, n, onset_day - 1);
    if (!base)
    {
        g_patients_sepsis_without_base++;
        return;
    }

    for (int r = 0; r < MAX_DAY; ++r)
    {
        const row_t *row = row_of_day(rows, n, onset_day + r);

        if (!row)
        {
            continue;
        }

        /* Балл орган-дисфункции за день болезни. */
        {
            int score = 0;

            if (sofa_of(row, &score))
            {
                push_acc(&g_sepsis[r].score, (double) score);
            }
        }

        /* Изменение относительно своей базы пациента. */
        for (int m = 0; m < METRIC_COUNT; ++m)
        {
            if (!base->known[m] || !row->known[m])
            {
                continue;
            }
            switch (m)
            {
            case METRIC_PLATELETS:
                push_acc(&g_sepsis[r].platelet_delta, row->value[m] - base->value[m]);
                break;
            case METRIC_BILIRUBIN:
                push_acc(&g_sepsis[r].bilirubin_delta, row->value[m] - base->value[m]);
                break;
            case METRIC_MAP:
                push_acc(&g_sepsis[r].map_delta, row->value[m] - base->value[m]);
                break;
            case METRIC_CREATININE:
                push_acc(&g_sepsis[r].creatinine_delta, row->value[m] - base->value[m]);
                break;
            case METRIC_SBP:
                push_acc(&g_sepsis[r].sbp_delta, row->value[m] - base->value[m]);
                break;
            default:
                push_acc(&g_sepsis[r].dbp_delta, row->value[m] - base->value[m]);
                break;
            }
        }

        /* Изменение за один день: день болезни минус предыдущий день. */
        if (r > 0)
        {
            const row_t *prev = row_of_day(rows, n, onset_day + r - 1);

            if (prev)
            {
                for (int m = 0; m < METRIC_COUNT; ++m)
                {
                    if (!prev->known[m] || !row->known[m])
                    {
                        continue;
                    }
                    switch (m)
                    {
                    case METRIC_PLATELETS:
                        push_acc(&g_sepsis[r].platelet_step, row->value[m] - prev->value[m]);
                        break;
                    case METRIC_BILIRUBIN:
                        push_acc(&g_sepsis[r].bilirubin_step, row->value[m] - prev->value[m]);
                        break;
                    case METRIC_MAP:
                        push_acc(&g_sepsis[r].map_step, row->value[m] - prev->value[m]);
                        break;
                    case METRIC_CREATININE:
                        push_acc(&g_sepsis[r].creatinine_step, row->value[m] - prev->value[m]);
                        break;
                    case METRIC_SBP:
                        push_acc(&g_sepsis[r].sbp_step, row->value[m] - prev->value[m]);
                        break;
                    default:
                        push_acc(&g_sepsis[r].dbp_step, row->value[m] - prev->value[m]);
                        break;
                    }
                }

                /* Сверка связи давления и MAP: пара суток у больного сепсисом. */
                check_map_pair(prev, row, &g_map_check_sepsis);
            }
        }
    }

    /* Движение болезни в день метки: своя база пациента. */
    {
        const row_t *row = row_of_day(rows, n, onset_day);

        if (row)
        {
            for (int m = 0; m < METRIC_COUNT; ++m)
            {
                if (!base->known[m] || !row->known[m])
                {
                    continue;
                }
                const double change = row->value[m] - base->value[m];

                push_acc(&g_sepsis_day0_delta[m], change);
                push_value(g_label_values[m], &g_label_count[m], MAX_LABEL_VALUES, change);
            }
        }
    }
}

/* Печатает результат сверки связи давления и MAP по парам суток. */
static void print_map_check(const char *title, const map_check_t *check)
{
    if (check->count == 0)
    {
        printf("  %s: пар нет\n", title);
        return;
    }

    const double n          = (double) check->count;
    const double mean_dmap  = check->sum_dmap / n;
    const double sst        = check->sum_dmap_sq - check->sum_dmap * check->sum_dmap / n;
    const double sd_step    = sqrt(check->sum_residual_step_sq / n);
    const double sd_level   = sqrt(check->sum_residual_level_sq / n);
    const double r2_step    = (sst > 0.0) ? 1.0 - check->sum_residual_step_sq / sst : 0.0;
    const double r2_level   = (sst > 0.0) ? 1.0 - check->sum_residual_level_sq / sst : 0.0;

    printf("  %s: пар=%5d | ΔMAP mean=%+7.4f | предсказан (связь шага) mean=%+7.4f | "
           "остаток mean=%+7.4f sd=%6.4f R²=%.3f | остаток (связь уровня) mean=%+7.4f sd=%6.4f "
           "R²=%.3f\n",
           title, check->count, mean_dmap, check->sum_predicted_step / n,
           check->sum_residual_step / n, sd_step, r2_step, check->sum_residual_level / n, sd_level,
           r2_level);
    printf("        ΔSBP mean=%+7.4f | ΔDBP mean=%+7.4f\n", check->sum_dsbp / n,
           check->sum_ddbp / n);
}

int main(int argc, char **argv)
{
    const char *in_path  = (argc > 1) ? argv[1] : "H:/Projects/nn/out/sepsis_day_states.csv";
    const char *csv_path = (argc > 2) ? argv[2] : "H:/Projects/nn/out/dysfunction.csv";
    const char *eva_path = (argc > 3) ? argv[3]
                                       : "H:/Projects/eva/src/eva/body/infection/dysfunction/data.c";

    FILE *f = fopen(in_path, "rb");
    if (!f)
    {
        fprintf(stderr, "emit_eva_infection_dysfunction: cannot open %s\n", in_path);
        return 1;
    }

    char line[MAX_LINE];
    if (!fgets(line, sizeof(line), f))
    {
        fprintf(stderr, "emit_eva_infection_dysfunction: empty file %s\n", in_path);
        fclose(f);
        return 1;
    }

    char *fields[MAX_FIELDS];
    int   count = 0;
    char *p     = line;
    while (count < MAX_FIELDS)
    {
        char *comma = strchr(p, ',');

        if (comma)
        {
            *comma = '\0';
        }
        trim_eol(p);
        fields[count++] = p;
        if (!comma)
        {
            break;
        }
        p = comma + 1;
    }

    g_index_caseid       = column_index(fields, count, "caseid");
    g_index_day          = column_index(fields, count, "day");
    g_index_sepsis_hour  = column_index(fields, count, "sepsis_hour");
    g_index_sepsis_hours = column_index(fields, count, "sepsis_hours");
    g_value_index[METRIC_PLATELETS]  = column_index(fields, count, "Platelets");
    g_value_index[METRIC_BILIRUBIN]  = column_index(fields, count, "Bilirubin_total");
    g_value_index[METRIC_MAP]        = column_index(fields, count, "MAP");
    g_value_index[METRIC_CREATININE] = column_index(fields, count, "Creatinine");
    g_value_index[METRIC_SBP]        = column_index(fields, count, "SBP");
    g_value_index[METRIC_DBP]        = column_index(fields, count, "DBP");

    g_max_index = g_index_sepsis_hours;
    for (int m = 0; m < METRIC_COUNT; ++m)
    {
        if (g_value_index[m] > g_max_index)
        {
            g_max_index = g_value_index[m];
        }
    }

    if (g_index_caseid < 0 || g_index_day < 0 || g_index_sepsis_hour < 0 ||
        g_index_sepsis_hours < 0)
    {
        fprintf(stderr, "emit_eva_infection_dysfunction: unexpected header\n");
        fclose(f);
        return 1;
    }
    for (int m = 0; m < METRIC_COUNT; ++m)
    {
        if (g_value_index[m] < 0)
        {
            fprintf(stderr, "emit_eva_infection_dysfunction: в таблице нет показателя %d\n", m);
            fclose(f);
            return 1;
        }
    }

    while (fgets(line, sizeof(line), f))
    {
        if (g_row_count >= MAX_ROWS)
        {
            break;
        }
        read_row(line);
    }
    fclose(f);

    /* Пациенты идут подряд: тот же caseid - те же строки. */
    int first = 0;
    for (int i = 1; i <= g_row_count; ++i)
    {
        if (i == g_row_count || g_rows[i].case_id != g_rows[first].case_id)
        {
            handle_patient(first, i);
            first = i;
        }
    }

    /* Отчёт. */
    FILE *csv = fopen(csv_path, "wb");
    if (!csv)
    {
        fprintf(stderr, "emit_eva_infection_dysfunction: cannot write %s\n", csv_path);
        return 1;
    }
    fprintf(csv, "kind,key,metric,n,mean\n");

    printf("emit_eva_infection_dysfunction: пациентов с меткой=%d, без метки=%d, с меткой без "
           "своей базы=%d, контроль без базы=%d\n",
           g_patients_sepsis, g_patients_control, g_patients_sepsis_without_base,
           g_patients_control_without_base);

    printf("emit_eva_infection_dysfunction: балл SOFA-4 по дням болезни (день 0 - день "
           "метки):\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        if (g_sepsis[r].score.count == 0)
        {
            continue;
        }
        printf("  day=%2d n=%5d | score mean=%5.2f\n", r, g_sepsis[r].score.count,
               mean_of(&g_sepsis[r].score));
        fprintf(csv, "score_sepsis,%d,score,%d,%.4f\n", r, g_sepsis[r].score.count,
                mean_of(&g_sepsis[r].score));
    }

    printf("emit_eva_infection_dysfunction: движение болезни (своя база - день перед меткой) и "
           "дрейф среды (контроль, за день пребывания):\n");
    {
        static const char *const names[METRIC_COUNT] = {"тромбоциты, x10^9/л",
                                                         "билирубин, мкмоль/л",
                                                         "MAP, мм рт. ст.",
                                                         "креатинин, мкмоль/л",
                                                         "SBP, мм рт. ст.",
                                                         "DBP, мм рт. ст."};
        const acc_t *delta0 = g_sepsis_day0_delta;
        double      median_label[METRIC_COUNT];
        double      median_drift[METRIC_COUNT];

        for (int m = 0; m < METRIC_COUNT; ++m)
        {
            median_label[m] = median_of(g_label_values[m], g_label_count[m]);
            median_drift[m] = median_of(g_drift_values[m], g_drift_count[m]);
        }

        for (int m = 0; m < METRIC_COUNT; ++m)
        {
            static const char *const keys[METRIC_COUNT] = {"platelets", "bilirubin", "map",
                                                            "creatinine", "sbp", "dbp"};

            printf("  %-22s болезнь (день метки) mean=%+8.4f n=%6d | дрейф среды mean=%+8.4f "
                   "n=%6d | шаг=%+8.4f\n",
                   names[m], mean_of(&delta0[m]), delta0[m].count, mean_of(&g_control_drift[m]),
                   g_control_drift[m].count,
                   mean_of(&delta0[m]) - mean_of(&g_control_drift[m]));
            printf("  %-22s по медиане: болезнь=%+8.4f | дрейф=%+8.4f | шаг=%+8.4f | нулевых "
                   "изменений: дрейф %.0f%%, болезнь %.0f%%\n",
                   "", median_label[m], median_drift[m], median_label[m] - median_drift[m],
                   100.0 * zero_share(g_drift_values[m], g_drift_count[m]),
                   100.0 * zero_share(g_label_values[m], g_label_count[m]));
            fprintf(csv, "sepsis_day0,label_day,%s,%d,%.4f\n", keys[m], delta0[m].count,
                    mean_of(&delta0[m]));
            fprintf(csv, "control_drift,day,%s,%d,%.4f\n", keys[m], g_control_drift[m].count,
                    mean_of(&g_control_drift[m]));
            fprintf(csv, "step,day,%s,%d,%.4f\n", keys[m], delta0[m].count,
                    mean_of(&delta0[m]) - mean_of(&g_control_drift[m]));
            fprintf(csv, "step_median,day,%s,%d,%.4f\n", keys[m], delta0[m].count,
                    median_label[m] - median_drift[m]);
        }
    }

    printf("emit_eva_infection_dysfunction: сверка: переносится ли измеренная связь давления и "
           "MAP (eICU-CRD Demo) на этот набор\n");
    {
        const double step_map =
            mean_of(&g_sepsis_day0_delta[METRIC_MAP]) - mean_of(&g_control_drift[METRIC_MAP]);
        const double step_sbp =
            mean_of(&g_sepsis_day0_delta[METRIC_SBP]) - mean_of(&g_control_drift[METRIC_SBP]);
        const double step_dbp =
            mean_of(&g_sepsis_day0_delta[METRIC_DBP]) - mean_of(&g_control_drift[METRIC_DBP]);
        const double predicted_level =
            MAP_LEVEL_SYSTOLIC * step_sbp + MAP_LEVEL_DIASTOLIC * step_dbp;
        const double predicted_step =
            MAP_STEP_INTERCEPT + MAP_STEP_SYSTOLIC * step_sbp + MAP_STEP_DIASTOLIC * step_dbp;

        printf("  шаги (движение болезни минус дрейф среды): SBP=%+7.4f DBP=%+7.4f MAP=%+7.4f\n",
               step_sbp, step_dbp, step_map);
        printf("  MAP по связи уровня (0,260497·SBP + 0,769836·DBP) = %+7.4f | по связи шага "
               "(-0,142137 + 0,277610·SBP + 0,724278·DBP) = %+7.4f | измеренный шаг MAP = %+7.4f\n",
               predicted_level, predicted_step, step_map);
        fprintf(csv, "map_check,level,sbp_dbp,%d,%.4f\n", g_sepsis_day0_delta[METRIC_SBP].count,
                predicted_level);
        fprintf(csv, "map_check,step,sbp_dbp,%d,%.4f\n", g_sepsis_day0_delta[METRIC_SBP].count,
                predicted_step);
        fprintf(csv, "map_check,measured,map,%d,%.4f\n", g_sepsis_day0_delta[METRIC_MAP].count,
                step_map);
    }
    print_map_check("сепсис", &g_map_check_sepsis);
    print_map_check("контроль", &g_map_check_control);

    printf("emit_eva_infection_dysfunction: по дням болезни (изменение к своей базе):\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        const day_acc_t *d = &g_sepsis[r];

        if (d->platelet_delta.count == 0 && d->bilirubin_delta.count == 0 &&
            d->map_delta.count == 0 && d->creatinine_delta.count == 0)
        {
            continue;
        }
        printf("  day=%2d | тромбоциты n=%5d %+8.4f | билирубин n=%5d %+8.4f | MAP n=%5d %+8.4f "
               "| креатинин n=%5d %+8.4f | SBP n=%5d %+8.4f | DBP n=%5d %+8.4f\n",
               r, d->platelet_delta.count, mean_of(&d->platelet_delta),
               d->bilirubin_delta.count, mean_of(&d->bilirubin_delta), d->map_delta.count,
               mean_of(&d->map_delta), d->creatinine_delta.count,
               mean_of(&d->creatinine_delta), d->sbp_delta.count, mean_of(&d->sbp_delta),
               d->dbp_delta.count, mean_of(&d->dbp_delta));
        fprintf(csv, "delta_sepsis,%d,platelets,%d,%.4f\n", r, d->platelet_delta.count,
                mean_of(&d->platelet_delta));
        fprintf(csv, "delta_sepsis,%d,bilirubin,%d,%.4f\n", r, d->bilirubin_delta.count,
                mean_of(&d->bilirubin_delta));
        fprintf(csv, "delta_sepsis,%d,map,%d,%.4f\n", r, d->map_delta.count,
                mean_of(&d->map_delta));
        fprintf(csv, "delta_sepsis,%d,creatinine,%d,%.4f\n", r, d->creatinine_delta.count,
                mean_of(&d->creatinine_delta));
        fprintf(csv, "delta_sepsis,%d,sbp,%d,%.4f\n", r, d->sbp_delta.count,
                mean_of(&d->sbp_delta));
        fprintf(csv, "delta_sepsis,%d,dbp,%d,%.4f\n", r, d->dbp_delta.count,
                mean_of(&d->dbp_delta));
    }

    /* Данные для тела eva. */
    FILE *eva = fopen(eva_path, "wb");
    if (!eva)
    {
        fprintf(stderr, "emit_eva_infection_dysfunction: cannot write %s\n", eva_path);
        fclose(csv);
        return 1;
    }

    fprintf(eva,
            "/*\n"
            " * @file data.c\n"
            " * @brief Измеренная динамика орган-дисфункции при инфекции.\n"
            " *\n"
            " * Источник: Sepsis-2019 (PhysioNet/CinC Challenge 2019, CC BY 4.0) - открытый "
            "набор\n"
            " * 20 336 пациентов ОРИТ. День 0 - день клинического диагноза (метка сепсиса).\n"
            " *\n"
            " * Шкала SOFA-4 (Singer et al., JAMA 2016): свёртывание, печень, MAP, почки.\n"
            " * Не полная SOFA: в наборе нет GCS и PaO2, поэтому 0...16, а не 0...24.\n"
            " * Печени без билирубина (его меряют в 29 %% дней) засчитывается ноль.\n"
            " *\n"
            " * Шаги - это движение болезни минус дрейф среды без болезни: по той же\n"
            " * договорённости, что и шаг лихорадки, одна единица тяжести инфекции - это\n"
            " * один измеренный шаг.\n"
            " *\n"
            " * Шага MAP и дрейфа MAP здесь нет: MAP следует за давлением по измеренной\n"
            " * связи (eva/body/dynamics/map), а давление двигает выученный витальный\n"
            " * день. Измеренный шаг MAP остаётся в отчёте инструмента как свидетельство\n"
            " * замены.\n"
            " *\n"
            " * Идентификаторы: файл сгенерирован инструментом emit_eva_infection_dysfunction\n"
            " * проекта nn.\n"
            " */\n"
            "\n"
            "#include <eva/body/infection/dysfunction.h>\n"
            "\n");

    fprintf(eva, "/* Сколько дней болезни измерено: %d. */\n", 2);
    fprintf(eva, "const lh_u8_t eva_body_infection_dysfunction_day_count = %dU;\n", 2);

    fprintf(eva, "\n/* Дни болезни, для которых есть измерение. */\n");
    fprintf(eva, "const lh_u8_t eva_body_infection_dysfunction_days[] = {\n");
    fprintf(eva, "    0U,\n    1U,\n};\n");

    fprintf(eva, "\n/* Балл орган-дисфункции по дням болезни, SOFA-4 (0...16). */\n");
    fprintf(eva, "const lh_float_t eva_body_infection_dysfunction_score_by_day[] = {\n");
    for (int r = 0; r < 2; ++r)
    {
        fprintf(eva, "    %.4fF,\n", mean_of(&g_sepsis[r].score));
    }
    fprintf(eva, "};\n");

    fprintf(eva, "\n/* Сколько пациентов в измерении дня по баллу. */\n");
    fprintf(eva, "const lh_u32_t eva_body_infection_dysfunction_score_samples_by_day[] = {\n");
    for (int r = 0; r < 2; ++r)
    {
        fprintf(eva, "    %dU,\n", g_sepsis[r].score.count);
    }
    fprintf(eva, "};\n");

    {
        const acc_t *platelet = &g_sepsis_day0_delta[METRIC_PLATELETS];
        const acc_t *bilirubin = &g_sepsis_day0_delta[METRIC_BILIRUBIN];
        const acc_t *creatinine = &g_sepsis_day0_delta[METRIC_CREATININE];

        fprintf(eva, "\n/* Шаг тромбоцитов за день болезни, x10^9/л: %.4f. */\n",
                mean_of(platelet) - mean_of(&g_control_drift[METRIC_PLATELETS]));
        fprintf(eva,
                "const lh_float_t eva_body_infection_dysfunction_platelet_step = %.4fF;\n",
                mean_of(platelet) - mean_of(&g_control_drift[METRIC_PLATELETS]));
        fprintf(eva, "\n/* Шаг билирубина за день болезни, мкмоль/л: %.4f. */\n",
                mean_of(bilirubin) - mean_of(&g_control_drift[METRIC_BILIRUBIN]));
        fprintf(eva,
                "const lh_float_t eva_body_infection_dysfunction_bilirubin_step = %.4fF;\n",
                mean_of(bilirubin) - mean_of(&g_control_drift[METRIC_BILIRUBIN]));
        fprintf(eva, "\n/* Шаг креатинина за день болезни, мкмоль/л: %.4f. */\n",
                mean_of(creatinine) - mean_of(&g_control_drift[METRIC_CREATININE]));
        fprintf(eva,
                "const lh_float_t eva_body_infection_dysfunction_creatinine_step = %.4fF;\n",
                mean_of(creatinine) - mean_of(&g_control_drift[METRIC_CREATININE]));
    }

    fprintf(eva, "\n/* Дрейф среды без болезни за день, x10^9/л: %.4f. */\n",
            mean_of(&g_control_drift[METRIC_PLATELETS]));
    fprintf(eva, "const lh_float_t eva_body_infection_dysfunction_control_platelet_drift = %.4fF;\n",
            mean_of(&g_control_drift[METRIC_PLATELETS]));
    fprintf(eva, "\n/* Дрейф среды без болезни за день, мкмоль/л (билирубин): %.4f. */\n",
            mean_of(&g_control_drift[METRIC_BILIRUBIN]));
    fprintf(eva,
            "const lh_float_t eva_body_infection_dysfunction_control_bilirubin_drift = %.4fF;\n",
            mean_of(&g_control_drift[METRIC_BILIRUBIN]));
    fprintf(eva, "\n/* Дрейф среды без болезни за день, мкмоль/л (креатинин): %.4f. */\n",
            mean_of(&g_control_drift[METRIC_CREATININE]));
    fprintf(eva,
            "const lh_float_t eva_body_infection_dysfunction_control_creatinine_drift = %.4fF;\n",
            mean_of(&g_control_drift[METRIC_CREATININE]));

    fclose(eva);
    fclose(csv);

    printf("emit_eva_infection_dysfunction: написаны %s и %s\n", csv_path, eva_path);
    return 0;
}
