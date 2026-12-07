/**
 * @file emit_eva_infection_curve.c
 * @brief Измеренная кривая течения инфекции: от болезни к телу.
 *
 * Источник: открытый набор Sepsis-2019 (PhysioNet/CinC Challenge 2019, CC BY
 * 4.0) - дневные состояния, собранные инструментом build_sepsis_states:
 * out/sepsis_day_states.csv. В строке таблицы - один день пребывания в ОРИТ
 * одного пациента: значение показателя за день (последнее измеренное, перенесённое
 * вперёд), маска "измерено именно в этот день", день начала сепсис-метки и
 * число часов с меткой за день.
 *
 * Что измеряется:
 *   1. длина сепсис-эпизода: от первого дня с меткой до последнего, в днях;
 *   2. лихорадка и лейкоцитоз по дням болезни. Своя база пациента - день перед
 *      началом метки; разница со значением дня болезни - то, что добавила
 *      болезнь сверх того, что уже было. Своя база вместо базы популяции:
 *      иначе в разницу попадает и то, что человек болен давно, и то, как он
 *      лечится;
 *   3. дрейф контроля: пациенты без метки, своя база - день 0 пребывания.
 *      Дрейф - не болезнь, а свойства ОРИТ (лечение, разбавление, суточная
 *      волна монитора). Он показывает, сколько из измеренного приходится на
 *      среду, а не на болезнь;
 *   4. ось тяжести: сколько баллов орган-дисфункции (SOFA) набирает пациент
 *      и сколько при этом градусов лихорадки. Шкала тяжести eva (0…10) должна
 *      быть привязана к измеренной шкале, иначе её не с чем сравнивать. SOFA
 *      считается урезанным (SOFA-4: свёртывание, печень, MAP, почки), потому
 *      что в наборе нет GCS и PaO2.
 *
 * Два отбора, оба считаются:
 *   - fresh: значение дня и значение базы измерены именно в эти дни. Отбор
 *     честный, но сужает выборку: у части пациентов термодатчик снимают раз в
 *     сутки, и в такие дни маска пуста;
 *   - known: значение известно в эти дни (в том числе перенесено с прошлого
 *     измерения). Выборка шире, но перенесённое значение может оказаться
 *     давним, и тогда разница меньше настоящей - это тянет среднее к нулю.
 *
 * Чего инструмент НЕ делает: не достраивает дни, которых нет в измерениях.
 * Покрытие печатается рядом с числами, пустые дни остаются пустыми.
 *
 * Вывод: отчёт out/infection_curve.csv и данные для тела eva
 * (src/eva/body/infection/curve/data.c).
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

#define METRIC_COUNT 8
#define METRIC_TEMP 0
#define METRIC_WBC 1
#define METRIC_HR 2
#define METRIC_RESP 3
#define METRIC_PLATELETS 4
#define METRIC_BILIRUBIN 5
#define METRIC_MAP 6
#define METRIC_CREATININE 7

/* SOFA-4: свёртывание, печень, сердечно-сосудистая система, почки. Дыхания нет
 * (PaO₂ в наборе отсутствует, есть только SpO₂ и FiO₂), ЦНС нет (GCS в наборе
 * нет). Поэтому шкала 0..16, а не 0..24, и сравнивать её с официальной SOFA
 * можно только по направлению, а не по величине. Пороги — в src/sofa.h. */

/* Линия модели eva - только для сравнения с измерением в отчёте:
 * температура дня = 37.085 + 0.226 * тяжесть, лейкоциты = 6.0 + 0.832 *
 * тяжесть (значения взяты из данных тела eva). */
#define MODEL_TEMPERATURE_BASE 37.085
#define MODEL_TEMPERATURE_STEP 0.226
#define MODEL_WBC_BASE 6.0
#define MODEL_WBC_STEP 0.832

#define VARIANT_COUNT 2
#define VARIANT_FRESH 0
#define VARIANT_KNOWN 1

typedef struct row
{
    int    case_id;
    int    day;
    double value[METRIC_COUNT];
    int    measured[METRIC_COUNT];
    int    known[METRIC_COUNT];
    int    sepsis_hour;
    int    sepsis_hours;
} row_t;

typedef struct sample
{
    int    r;
    double value;
} sample_t;

typedef struct stats
{
    int    count;
    double mean;
    double p25;
    double median;
    double p75;
} stats_t;

static row_t g_rows[MAX_ROWS];
static int   g_row_count;

/* Накопители: [вариант][показатель]. */
static sample_t *g_samples[VARIANT_COUNT][METRIC_COUNT];
static int      g_sample_count[VARIANT_COUNT][METRIC_COUNT];
static int      g_sample_cap[VARIANT_COUNT][METRIC_COUNT];
static sample_t *g_control_samples[VARIANT_COUNT][METRIC_COUNT];
static int      g_control_count[VARIANT_COUNT][METRIC_COUNT];
static int      g_control_cap[VARIANT_COUNT][METRIC_COUNT];

static int *g_episode_days;
static int  g_episode_count;
static int  g_episode_cap;

static int g_patients_sepsis;
static int g_patients_control;
static int g_patients_sepsis_without_base;

/* Номера колонок таблицы: значения и маски «измерено в этот день». */
static int g_value_index[METRIC_COUNT];
static int g_mask_index[METRIC_COUNT];
static int g_index_caseid;
static int g_index_day;
static int g_index_sepsis_hour;
static int g_index_sepsis_hours;
static int g_max_index;

/* Сколько пациентов имеют строку на такой-то день: структурное покрытие,
 * независимо от того, измерено ли значение. */
static int g_sepsis_rows[MAX_DAY];
static int g_control_rows[MAX_DAY];

/* Кладёт значение в накопитель показателя. */
static void push_sample(int variant, int metric, int r, double value)
{
    if (g_sample_count[variant][metric] >= g_sample_cap[variant][metric])
    {
        g_sample_cap[variant][metric] =
            (g_sample_cap[variant][metric] == 0) ? 1024 : g_sample_cap[variant][metric] * 2;
        g_samples[variant][metric] =
            (sample_t *) realloc(g_samples[variant][metric],
                                 sizeof(sample_t) * (size_t) g_sample_cap[variant][metric]);
        if (!g_samples[variant][metric])
        {
            fprintf(stderr, "emit_eva_infection_curve: out of memory\n");
            exit(1);
        }
    }
    g_samples[variant][metric][g_sample_count[variant][metric]].r     = r;
    g_samples[variant][metric][g_sample_count[variant][metric]].value = value;
    g_sample_count[variant][metric]++;
}

/* Кладёт значение в накопитель контроля (дрейф без болезни). */
static void push_control_sample(int variant, int metric, int r, double value)
{
    if (g_control_count[variant][metric] >= g_control_cap[variant][metric])
    {
        g_control_cap[variant][metric] =
            (g_control_cap[variant][metric] == 0) ? 1024 : g_control_cap[variant][metric] * 2;
        g_control_samples[variant][metric] =
            (sample_t *) realloc(g_control_samples[variant][metric],
                                 sizeof(sample_t) * (size_t) g_control_cap[variant][metric]);
        if (!g_control_samples[variant][metric])
        {
            fprintf(stderr, "emit_eva_infection_curve: out of memory\n");
            exit(1);
        }
    }
    g_control_samples[variant][metric][g_control_count[variant][metric]].r     = r;
    g_control_samples[variant][metric][g_control_count[variant][metric]].value = value;
    g_control_count[variant][metric]++;
}

/* Кладёт длину эпизода в накопитель. */
static void push_episode(int days)
{
    if (g_episode_count >= g_episode_cap)
    {
        g_episode_cap = (g_episode_cap == 0) ? 1024 : g_episode_cap * 2;
        g_episode_days = (int *) realloc(g_episode_days, sizeof(int) * (size_t) g_episode_cap);
        if (!g_episode_days)
        {
            fprintf(stderr, "emit_eva_infection_curve: out of memory\n");
            exit(1);
        }
    }
    g_episode_days[g_episode_count++] = days;
}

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
    char *end         = NULL;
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
 * измерен. Считать его нулём нельзя: нули вместо пропусков тянут измеренное
 * движение болезни вниз. */
static int parse_double(const char *text, double *out)
{
    char *end         = NULL;
    const double value = strtod(text, &end);

    if (end == text || isnan(value))
    {
        return 0;
    }
    *out = value;
    return 1;
}

/* SOFA за день. Считается, только если известны свёртывание, сердечно-сосудистая
 * система и почки: частичный балл занижает шкалу, поэтому он не балл, а
 * отсутствие балла. Печени без билирубина (его меряют в 29 % дней) засчитывается
 * 0: печень у пациентов ОРИТ почти всегда нормальна, поэтому шкала снизу. */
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

/* Сравнение для сортировки: сначала день, потом значение. */
static int compare_samples(const void *a, const void *b)
{
    const sample_t *x = (const sample_t *) a;
    const sample_t *y = (const sample_t *) b;

    if (x->r != y->r)
    {
        return (x->r < y->r) ? -1 : 1;
    }
    if (x->value < y->value)
    {
        return -1;
    }
    if (x->value > y->value)
    {
        return 1;
    }
    return 0;
}

/* Сравнение для сортировки длин эпизодов. */
static int compare_ints(const void *a, const void *b)
{
    const int x = *(const int *) a;
    const int y = *(const int *) b;

    return (x < y) ? -1 : ((x > y) ? 1 : 0);
}

/* Процентиль по отсортированному ряду (линейная интерполяция). */
static double percentile(const double *values, int count, double q)
{
    if (count <= 0)
    {
        return 0.0;
    }
    const double pos  = q * (double) (count - 1);
    const int    lo   = (int) pos;
    const double frac = pos - (double) lo;

    if (lo + 1 >= count)
    {
        return values[count - 1];
    }
    return values[lo] + frac * (values[lo + 1] - values[lo]);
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

        r->measured[m] = parse_int(fields[g_mask_index[m]]);
        r->known[m]    = parse_double(fields[g_value_index[m]], &value);
        r->value[m]    = value;
    }

    r->sepsis_hour  = parse_int(fields[g_index_sepsis_hour]);
    r->sepsis_hours = parse_int(fields[g_index_sepsis_hours]);
    g_row_count++;
    return 1;
}

/* Ось тяжести: связь шкалы модели (0…10) с измеренной шкалой орган-дисфункции.
 *
 * Измеряется три связи:
 *   1) в день метки: рост SOFA относительно дня перед меткой и превышение
 *      лихорадки в тот же день;
 *   2) до метки: по дням до метки (своя база - день 0 пребывания) - рост SOFA
 *      и превышение лихорадки. Это дни нелеченой болезни: антибиотики по
 *      метке только назначают, а до неё их не было;
 *   3) у контроля: то же относительно дня 0 пребывания - сколько баллов SOFA
 *      и сколько градусов набирает пациент без болезни.
 *
 * Рост SOFA - целое число, поэтому корзины по величине роста, а не по
 * показателю: в корзине с ростом на 3 балла лежат пациенты с одинаковым
 * изменением орган-дисфункции и разной лихорадкой.
 */
#define RISE_OFFSET 16
#define RISE_BUCKETS 33

typedef struct bucket
{
    int    count;      /* пациентов в корзине */
    int    temp_count; /* из них с известной лихорадкой */
    int    wbc_count;  /* из них с известными лейкоцитами */
    double sum_temp;
    double sum_wbc;
    double sum_rise;
    double sum_sofa;
    double sum_sofa_abs;
} bucket_t;

/* Счётчик связи двух величин: нужны наклон, свободный член и корреляция. */
typedef struct pair_stats
{
    int    count;
    double sum_x;
    double sum_y;
    double sum_xy;
    double sum_xx;
    double sum_yy;
} pair_stats_t;

/* Уровень SOFA и соответствующие ему температура и лейкоциты: это и есть
 * калибровка шкалы тяжести модели (по абсолютному уровню, а не по росту). */
typedef struct level_stats
{
    int    count;
    int    temp_count;
    int    wbc_count;
    double sum_temp_abs;
    double sum_wbc_abs;
    double sum_temp_exc;
    double sum_wbc_exc;
} level_stats_t;

static bucket_t     g_rise_label[RISE_BUCKETS];
static bucket_t     g_rise_episode[RISE_BUCKETS];
static bucket_t     g_rise_control[RISE_BUCKETS];
static bucket_t     g_pre[MAX_DAY];
static level_stats_t g_level_label[SOFA_MAX + 1];
static level_stats_t g_level_control[SOFA_MAX + 1];
static pair_stats_t g_pair_label;
static pair_stats_t g_pair_pre;
static pair_stats_t g_pair_control;

/* Дрейф SOFA у контроля за день пребывания. */
static sample_t *g_soft_samples;
static int      g_soft_count;
static int      g_soft_cap;

/* Гистограммы роста SOFA: сколько пациентов с ростом на столько баллов. */
static int g_rise_hist[9];
static int g_control_rise_hist[9];
static int g_sofa_days_labeled;
static int g_sofa_days_control;

/* SOFA в день поступления (день 0 пребывания): с чем сравнивать. */
static int    g_sofa_admission_label_count;
static double g_sofa_admission_label_sum;
static int    g_sofa_admission_control_count;
static double g_sofa_admission_control_sum;

/* Абсолютный балл SOFA по дням болезни (день 0 - день клинического диагноза). */
static int    g_sofa_day_count[MAX_DAY];
static double g_sofa_day_sum[MAX_DAY];

/* Кладёт значение в накопитель выборки. */
static void push_indexed(sample_t **samples, int *count, int *cap, int index, double value)
{
    if (*count >= *cap)
    {
        *cap = (*cap == 0) ? 1024 : *cap * 2;
        *samples = (sample_t *) realloc(*samples, sizeof(sample_t) * (size_t) *cap);
        if (!*samples)
        {
            fprintf(stderr, "emit_eva_infection_curve: out of memory\n");
            exit(1);
        }
    }
    (*samples)[*count].r     = index;
    (*samples)[*count].value = value;
    (*count)++;
}

/* Номер корзины по величине роста SOFA. */
static int rise_bucket(int rise)
{
    if (rise < -RISE_OFFSET)
    {
        return 0;
    }
    if (rise > RISE_OFFSET)
    {
        return RISE_BUCKETS - 1;
    }
    return rise + RISE_OFFSET;
}

/* Добавляет пару (рост SOFA, лихорадка) в счётчик связи. */
static void push_pair(pair_stats_t *st, double x, double y)
{
    st->count++;
    st->sum_x += x;
    st->sum_y += y;
    st->sum_xy += x * y;
    st->sum_xx += x * x;
    st->sum_yy += y * y;
}

/* Наклон, свободный член и корреляция связи. */
static void pair_fit(const pair_stats_t *st, double *slope, double *intercept, double *corr)
{
    const double n     = (double) st->count;
    const double denom = n * st->sum_xx - st->sum_x * st->sum_x;

    *slope     = 0.0;
    *intercept = 0.0;
    *corr      = 0.0;

    if (st->count < 3 || fabs(denom) < 1e-12)
    {
        return;
    }

    *slope     = (n * st->sum_xy - st->sum_x * st->sum_y) / denom;
    *intercept = (st->sum_y - (*slope * st->sum_x)) / n;

    {
        const double num = n * st->sum_xy - st->sum_x * st->sum_y;
        const double dx  = denom;
        const double dy  = n * st->sum_yy - st->sum_y * st->sum_y;
        const double d   = dx * dy;

        *corr = (d > 0.0) ? (num / sqrt(d)) : 0.0;
    }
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
        g_patients_control++;
        {
            const row_t *base = NULL;

            for (int i = 0; i < n; ++i)
            {
                if (rows[i].day == 0)
                {
                    base = &rows[i];
                    break;
                }
            }
            if (base)
            {
                int base_sofa = 0;

                sofa_of(base, &base_sofa);
                g_sofa_admission_control_count++;
                g_sofa_admission_control_sum += (double) base_sofa;
                for (int i = 0; i < n; ++i)
                {
                    const int r = rows[i].day;

                    if (r <= 0 || r >= MAX_DAY)
                    {
                        continue;
                    }
                    g_control_rows[r]++;
                    for (int m = 0; m < METRIC_COUNT; ++m)
                    {
                        if (!base->known[m] || !rows[i].known[m])
                        {
                            continue;
                        }
                        push_control_sample(VARIANT_KNOWN, m, r, rows[i].value[m] - base->value[m]);
                        if (base->measured[m] && rows[i].measured[m])
                        {
                            push_control_sample(VARIANT_FRESH, m, r,
                                               rows[i].value[m] - base->value[m]);
                        }
                    }

                    /* Дрейф SOFA у контроля: столько баллов набирает здоровый
                     * пациент за день пребывания. */
                    {
                        int sofa = 0;

                        if (sofa_of(&rows[i], &sofa))
                        {
                            const int rise = sofa - base_sofa;
                            const int bin  = rise_bucket(rise);

                            g_sofa_days_control++;
                            g_control_rise_hist[(rise < 0) ? 0 : ((rise > 5) ? 6 : (rise + 1))]++;
                            g_rise_control[bin].count++;
                            g_rise_control[bin].sum_rise += (double) rise;
                            g_rise_control[bin].sum_sofa += (double) sofa;

                            /* Уровень SOFA и соответствующие ему показатели. */
                            {
                                const int      level = (sofa > SOFA_MAX) ? SOFA_MAX : sofa;
                                level_stats_t *lv    = &g_level_control[level];

                                lv->count++;
                                if (rows[i].known[METRIC_TEMP])
                                {
                                    lv->temp_count++;
                                    lv->sum_temp_abs += rows[i].value[METRIC_TEMP];
                                    if (base->known[METRIC_TEMP])
                                    {
                                        lv->sum_temp_exc +=
                                            rows[i].value[METRIC_TEMP] - base->value[METRIC_TEMP];
                                    }
                                }
                                if (rows[i].known[METRIC_WBC])
                                {
                                    lv->wbc_count++;
                                    lv->sum_wbc_abs += rows[i].value[METRIC_WBC];
                                    if (base->known[METRIC_WBC])
                                    {
                                        lv->sum_wbc_exc +=
                                            rows[i].value[METRIC_WBC] - base->value[METRIC_WBC];
                                    }
                                }
                            }
                            push_indexed(&g_soft_samples, &g_soft_count, &g_soft_cap, r,
                                         (double) rise);

                            if (base->known[METRIC_TEMP] && rows[i].known[METRIC_TEMP])
                            {
                                const double excess =
                                    rows[i].value[METRIC_TEMP] - base->value[METRIC_TEMP];

                                g_rise_control[bin].temp_count++;
                                g_rise_control[bin].sum_temp += excess;
                                push_pair(&g_pair_control, (double) rise, excess);
                            }
                            if (base->known[METRIC_WBC] && rows[i].known[METRIC_WBC])
                            {
                                g_rise_control[bin].wbc_count++;
                                g_rise_control[bin].sum_wbc +=
                                    rows[i].value[METRIC_WBC] - base->value[METRIC_WBC];
                            }
                        }
                    }
                }
            }
        }
        return;
    }

    g_patients_sepsis++;

    /* Длина эпизода: последний день с меткой. */
    int last_sepsis_day = onset_day;
    for (int i = 0; i < n; ++i)
    {
        if (rows[i].sepsis_hours > 0 && rows[i].day > last_sepsis_day)
        {
            last_sepsis_day = rows[i].day;
        }
    }
    push_episode(last_sepsis_day - onset_day + 1);

    /* Своя база - день перед началом болезни. */
    const row_t *base = NULL;
    for (int i = 0; i < n; ++i)
    {
        if (rows[i].day == onset_day - 1)
        {
            base = &rows[i];
            break;
        }
    }
    if (!base)
    {
        g_patients_sepsis_without_base++;
        return;
    }

    for (int i = 0; i < n; ++i)
    {
        const int r = rows[i].day - onset_day;

        if (r < 0 || r >= MAX_DAY)
        {
            continue;
        }
        g_sepsis_rows[r]++;
        for (int m = 0; m < METRIC_COUNT; ++m)
        {
            if (!base->known[m] || !rows[i].known[m])
            {
                continue;
            }
            push_sample(VARIANT_KNOWN, m, r, rows[i].value[m] - base->value[m]);
            if (base->measured[m] && rows[i].measured[m])
            {
                push_sample(VARIANT_FRESH, m, r, rows[i].value[m] - base->value[m]);
            }
        }
    }

    /* Ось тяжести: SOFA за день (своя база - день перед началом болезни).
     *
     * 1) До метки: своя база - день 0 пребывания. Это дни нелеченой болезни:
     *    антибиотики по метке только назначают, а до неё их не было. Индекс -
     *    сколько дней до метки.
     * 2) В день метки: рост SOFA и превышение лихорадки в один и тот же день.
     * 3) Все дни метки: то же, но по всей длине метки. */
    {
        const row_t *admission = row_of_day(rows, n, 0);
        int          base_sofa  = 0; /* SOFA дня перед началом болезни */
        int          adm_sofa   = 0; /* SOFA дня 0 пребывания */
        int          day_sofa   = 0; /* SOFA текущего дня */
        const int    have_base  = sofa_of(base, &base_sofa);
        const int    have_adm   = admission ? sofa_of(admission, &adm_sofa) : 0;

        for (int i = 0; i < n; ++i)
        {
            const int day = rows[i].day;

            if (!sofa_of(&rows[i], &day_sofa))
            {
                continue;
            }
            g_sofa_days_labeled++;

            /* Абсолютный балл SOFA по дням болезни: день 0 - день метки. */
            {
                const int r = day - onset_day;

                if (r >= 0 && r < MAX_DAY)
                {
                    g_sofa_day_count[r]++;
                    g_sofa_day_sum[r] += (double) day_sofa;
                }
            }

            if (day == 0)
            {
                g_sofa_admission_label_count++;
                g_sofa_admission_label_sum += (double) day_sofa;
            }

            /* Уровень SOFA и соответствующие ему показатели: калибровка
             * шкалы тяжести модели по абсолютному уровню. */
            {
                const int         level = (day_sofa > SOFA_MAX) ? SOFA_MAX : day_sofa;
                level_stats_t    *lv    = &g_level_label[level];

                lv->count++;
                if (rows[i].known[METRIC_TEMP])
                {
                    lv->temp_count++;
                    lv->sum_temp_abs += rows[i].value[METRIC_TEMP];
                    if (have_base && base->known[METRIC_TEMP])
                    {
                        lv->sum_temp_exc += rows[i].value[METRIC_TEMP] - base->value[METRIC_TEMP];
                    }
                }
                if (rows[i].known[METRIC_WBC])
                {
                    lv->wbc_count++;
                    lv->sum_wbc_abs += rows[i].value[METRIC_WBC];
                    if (have_base && base->known[METRIC_WBC])
                    {
                        lv->sum_wbc_exc += rows[i].value[METRIC_WBC] - base->value[METRIC_WBC];
                    }
                }
            }

            /* 1) До метки: дни нелеченой болезни. */
            if (day < onset_day && have_adm)
            {
                const int k = onset_day - day;

                if (k >= 1 && k < MAX_DAY)
                {
                    const int rise = day_sofa - adm_sofa;

                    g_pre[k].count++;
                    g_pre[k].sum_rise += (double) rise;
                    g_pre[k].sum_sofa_abs += (double) day_sofa;

                    if (admission->known[METRIC_TEMP] && rows[i].known[METRIC_TEMP])
                    {
                        const double excess =
                            rows[i].value[METRIC_TEMP] - admission->value[METRIC_TEMP];

                        g_pre[k].temp_count++;
                        g_pre[k].sum_temp += excess;
                        push_pair(&g_pair_pre, (double) rise, excess);
                    }
                    if (admission->known[METRIC_WBC] && rows[i].known[METRIC_WBC])
                    {
                        g_pre[k].wbc_count++;
                        g_pre[k].sum_wbc +=
                            rows[i].value[METRIC_WBC] - admission->value[METRIC_WBC];
                    }
                }
            }

            /* 2) В день метки: рост орган-дисфункции и лихорадка в один день. */
            if (day == onset_day && have_base)
            {
                const int rise = day_sofa - base_sofa;
                const int bin  = rise_bucket(rise);

                g_rise_hist[(rise < 0) ? 0 : ((rise > 5) ? 6 : (rise + 1))]++;
                g_rise_label[bin].count++;
                g_rise_label[bin].sum_rise += (double) rise;
                g_rise_label[bin].sum_sofa += (double) day_sofa;

                if (base->known[METRIC_TEMP] && rows[i].known[METRIC_TEMP])
                {
                    const double excess = rows[i].value[METRIC_TEMP] - base->value[METRIC_TEMP];

                    g_rise_label[bin].temp_count++;
                    g_rise_label[bin].sum_temp += excess;
                    push_pair(&g_pair_label, (double) rise, excess);
                }
                if (base->known[METRIC_WBC] && rows[i].known[METRIC_WBC])
                {
                    g_rise_label[bin].wbc_count++;
                    g_rise_label[bin].sum_wbc +=
                        rows[i].value[METRIC_WBC] - base->value[METRIC_WBC];
                }
            }

            /* 3) Все дни метки. */
            if (day >= onset_day && have_base)
            {
                const int rise = day_sofa - base_sofa;
                const int bin  = rise_bucket(rise);

                g_rise_episode[bin].count++;
                g_rise_episode[bin].sum_rise += (double) rise;
                g_rise_episode[bin].sum_sofa += (double) day_sofa;

                if (base->known[METRIC_TEMP] && rows[i].known[METRIC_TEMP])
                {
                    g_rise_episode[bin].temp_count++;
                    g_rise_episode[bin].sum_temp +=
                        rows[i].value[METRIC_TEMP] - base->value[METRIC_TEMP];
                }
                if (base->known[METRIC_WBC] && rows[i].known[METRIC_WBC])
                {
                    g_rise_episode[bin].wbc_count++;
                    g_rise_episode[bin].sum_wbc +=
                        rows[i].value[METRIC_WBC] - base->value[METRIC_WBC];
                }
            }
        }
    }
}

/* Значения показателя по дням: сколько, среднее, медиана, разброс. */
static stats_t stats_for(const sample_t *samples, int count, int r)
{
    stats_t st;
    double  sum = 0.0;
    int     n = 0;
    int     i = 0;

    memset(&st, 0, sizeof(st));
    /* Массив отсортирован по дню: сначала первая строка нужного дня. */
    while (i < count && samples[i].r < r)
    {
        i++;
    }
    while (i < count && samples[i].r == r)
    {
        sum += samples[i].value;
        n++;
        i++;
    }
    if (n == 0)
    {
        return st;
    }

    double *values = (double *) malloc(sizeof(double) * (size_t) n);
    if (!values)
    {
        fprintf(stderr, "emit_eva_infection_curve: out of memory\n");
        exit(1);
    }
    for (int k = 0; k < n; ++k)
    {
        values[k] = samples[k].value;
    }

    st.count  = n;
    st.mean   = sum / (double) n;
    st.p25    = percentile(values, n, 0.25);
    st.median = percentile(values, n, 0.50);
    st.p75    = percentile(values, n, 0.75);
    free(values);
    return st;
}

/* Печатает сводку по дню. */
static void print_day(const char *group, int r, const stats_t *temp, const stats_t *wbc,
                      const stats_t *hr, const stats_t *resp)
{
    printf("%-7s %-5s day=%2d | temp n=%5d mean=%+7.3f med=%+6.3f p25=%+6.3f p75=%+6.3f | "
           "wbc n=%5d mean=%+6.3f med=%+6.3f p25=%+6.3f p75=%+6.3f | hr n=%5d mean=%+6.1f | "
           "resp n=%5d mean=%+5.2f\n",
           group, "", r, temp->count, temp->mean, temp->median, temp->p25, temp->p75, wbc->count,
           wbc->mean, wbc->median, wbc->p25, wbc->p75, hr->count, hr->mean, resp->count,
           resp->mean);
}

/* Пишет строку отчёта. */
static void write_row(FILE *csv, const char *group, const char *variant, int r,
                      const stats_t *temp, const stats_t *wbc, const stats_t *hr,
                      const stats_t *resp)
{
    fprintf(csv, "%s,%s,%d,%d,%.4f,%.4f,%.4f,%.4f,%d,%.4f,%.4f,%.4f,%.4f,%d,%.4f,%d,%.4f\n", group,
            variant, r, temp->count, temp->mean, temp->p25, temp->median, temp->p75, wbc->count,
            wbc->mean, wbc->p25, wbc->median, wbc->p75, hr->count, hr->mean, resp->count,
            resp->mean);
}

/* Печатает и пишет ось тяжести: связь лихорадки с орган-дисфункцией. */
static void report_axis(FILE *axis)
{
    double slope     = 0.0;
    double intercept = 0.0;
    double corr      = 0.0;

    if (axis)
    {
        fprintf(axis,
                "kind,key,n,n_temp,n_wbc,mean_temp,mean_wbc,mean_rise,mean_sofa,slope,intercept,"
                "corr\n");
    }

    printf("emit_eva_infection_curve: ось тяжести. SOFA-4 (свёртывание, печень, MAP, почки), "
           "шкала 0…16: в наборе нет GCS и PaO2.\n");
    printf("emit_eva_infection_curve: дней, где SOFA посчитан: с меткой %d, контроль %d\n",
           g_sofa_days_labeled, g_sofa_days_control);
    printf("emit_eva_infection_curve: SOFA в день поступления: с меткой %.2f (n=%d), контроль "
           "%.2f (n=%d)\n",
           (g_sofa_admission_label_count > 0)
               ? g_sofa_admission_label_sum / (double) g_sofa_admission_label_count
               : 0.0,
           g_sofa_admission_label_count,
           (g_sofa_admission_control_count > 0)
               ? g_sofa_admission_control_sum / (double) g_sofa_admission_control_count
               : 0.0,
           g_sofa_admission_control_count);

    /* В день метки: рост орган-дисфункции и лихорадка в один и тот же день. */
    printf("emit_eva_infection_curve: в день метки: рост SOFA (своя база - день перед меткой) "
           "и превышение лихорадки в тот же день:\n");
    for (int b = 0; b < RISE_BUCKETS; ++b)
    {
        const bucket_t *bk = &g_rise_label[b];

        if (bk->count == 0)
        {
            continue;
        }
        printf("  rise=%+3d n=%5d | temp n=%5d mean=%+7.3f | wbc n=%5d mean=%+6.3f | "
               "sofa abs mean=%5.2f\n",
               b - RISE_OFFSET, bk->count, bk->temp_count,
               (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
               bk->wbc_count,
               (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
               bk->sum_sofa / (double) bk->count);
        if (axis)
        {
            fprintf(axis, "rise_label,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,,\n", b - RISE_OFFSET,
                    bk->count, bk->temp_count, bk->wbc_count,
                    (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
                    (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
                    bk->sum_rise / (double) bk->count, bk->sum_sofa / (double) bk->count);
        }
    }

    pair_fit(&g_pair_label, &slope, &intercept, &corr);
    printf("emit_eva_infection_curve: день метки: лихорадка = %+.4f * рост SOFA %+.4f, r=%+.3f, "
           "пар=%d\n",
           slope, intercept, corr, g_pair_label.count);
    if (axis)
    {
        fprintf(axis, "fit_label,day_of_label,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f\n",
                g_pair_label.count, g_pair_label.count, g_pair_label.count, 0.0, 0.0, 0.0, 0.0,
                slope, intercept, corr);
    }

    /* Все дни метки. */
    printf("emit_eva_infection_curve: все дни метки: рост SOFA и превышение лихорадки:\n");
    for (int b = 0; b < RISE_BUCKETS; ++b)
    {
        const bucket_t *bk = &g_rise_episode[b];

        if (bk->count == 0)
        {
            continue;
        }
        printf("  rise=%+3d n=%5d | temp n=%5d mean=%+7.3f | wbc n=%5d mean=%+6.3f | "
               "sofa abs mean=%5.2f\n",
               b - RISE_OFFSET, bk->count, bk->temp_count,
               (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
               bk->wbc_count,
               (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
               bk->sum_sofa / (double) bk->count);
        if (axis)
        {
            fprintf(axis, "rise_episode,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,,\n", b - RISE_OFFSET,
                    bk->count, bk->temp_count, bk->wbc_count,
                    (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
                    (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
                    bk->sum_rise / (double) bk->count, bk->sum_sofa / (double) bk->count);
        }
    }

    /* До метки: дни нелеченой болезни. */
    printf("emit_eva_infection_curve: до метки (своя база - день 0 пребывания), k = дней до "
           "метки:\n");
    for (int k = 1; k < MAX_DAY; ++k)
    {
        const bucket_t *bk = &g_pre[k];

        if (bk->count == 0)
        {
            continue;
        }
        printf("  k=%2d n=%5d | temp n=%5d mean=%+7.3f | wbc n=%5d mean=%+6.3f | "
               "sofa rise mean=%+5.2f | sofa abs mean=%5.2f\n",
               k, bk->count, bk->temp_count,
               (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
               bk->wbc_count,
               (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
               bk->sum_rise / (double) bk->count, bk->sum_sofa_abs / (double) bk->count);
        if (axis)
        {
            fprintf(axis, "pre_label,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,,\n", k, bk->count,
                    bk->temp_count, bk->wbc_count,
                    (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
                    (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
                    bk->sum_rise / (double) bk->count, 0.0);
        }
    }

    pair_fit(&g_pair_pre, &slope, &intercept, &corr);
    printf("emit_eva_infection_curve: до метки: лихорадка = %+.4f * рост SOFA %+.4f, r=%+.3f, "
           "пар=%d\n",
           slope, intercept, corr, g_pair_pre.count);
    if (axis)
    {
        fprintf(axis, "fit_pre,days_before_label,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f\n",
                g_pair_pre.count, g_pair_pre.count, g_pair_pre.count, 0.0, 0.0, 0.0, 0.0, slope,
                intercept, corr);
    }

    /* Контроль: столько набирает пациент без болезни. */
    printf("emit_eva_infection_curve: контроль (своя база - день 0 пребывания): рост SOFA и "
           "дрейф лихорадки:\n");
    for (int b = 0; b < RISE_BUCKETS; ++b)
    {
        const bucket_t *bk = &g_rise_control[b];

        if (bk->count == 0)
        {
            continue;
        }
        printf("  rise=%+3d n=%6d | temp n=%6d mean=%+7.3f | wbc n=%6d mean=%+6.3f | "
               "sofa abs mean=%5.2f\n",
               b - RISE_OFFSET, bk->count, bk->temp_count,
               (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
               bk->wbc_count,
               (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
               bk->sum_sofa / (double) bk->count);
        if (axis)
        {
            fprintf(axis, "rise_control,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,,\n", b - RISE_OFFSET,
                    bk->count, bk->temp_count, bk->wbc_count,
                    (bk->temp_count > 0) ? bk->sum_temp / (double) bk->temp_count : 0.0,
                    (bk->wbc_count > 0) ? bk->sum_wbc / (double) bk->wbc_count : 0.0,
                    bk->sum_rise / (double) bk->count, bk->sum_sofa / (double) bk->count);
        }
    }

    pair_fit(&g_pair_control, &slope, &intercept, &corr);
    printf("emit_eva_infection_curve: контроль: лихорадка = %+.4f * рост SOFA %+.4f, r=%+.3f, "
           "пар=%d\n",
           slope, intercept, corr, g_pair_control.count);
    if (axis)
    {
        fprintf(axis, "fit_control,control_days,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f\n",
                g_pair_control.count, g_pair_control.count, g_pair_control.count, 0.0, 0.0, 0.0,
                0.0, slope, intercept, corr);
    }

    /* Абсолютный балл SOFA по дням болезни: день 0 - день клинического диагноза. */
    printf("emit_eva_infection_curve: абсолютный балл SOFA-4 по дням болезни (день 0 - день "
           "метки):\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        if (g_sofa_day_count[r] == 0)
        {
            continue;
        }
        printf("  day=%2d n=%5d | sofa abs mean=%5.2f\n", r, g_sofa_day_count[r],
               g_sofa_day_sum[r] / (double) g_sofa_day_count[r]);
        if (axis)
        {
            fprintf(axis, "sofa_day,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,,\n", r,
                    g_sofa_day_count[r], g_sofa_day_count[r], g_sofa_day_count[r], 0.0, 0.0, 0.0,
                    g_sofa_day_sum[r] / (double) g_sofa_day_count[r]);
        }
    }

    /* Уровень SOFA и показатели: калибровка шкалы тяжести модели. */
    printf("emit_eva_infection_curve: уровень SOFA и показатели. Модель: T = 37.085 + 0.226*s, "
           "WBC = 6.0 + 0.832*s (s - тяжесть).\n");
    printf("  level | модель T | метка: n, T abs, T exc, WBC abs | контроль: n, T abs, T exc, "
           "WBC abs\n");
    for (int level = 0; level <= SOFA_MAX; ++level)
    {
        const level_stats_t *lv = &g_level_label[level];
        const level_stats_t *lc = &g_level_control[level];

        if (lv->count == 0 && lc->count == 0)
        {
            continue;
        }
        printf("  %5d | %8.3f | метка n=%6d T=%6.3f dT=%+6.3f WBC=%6.2f | контроль n=%6d "
               "T=%6.3f dT=%+6.3f WBC=%6.2f\n",
               level, MODEL_TEMPERATURE_BASE + MODEL_TEMPERATURE_STEP * (double) level,
               lv->count,
               (lv->temp_count > 0) ? lv->sum_temp_abs / (double) lv->temp_count : 0.0,
               (lv->temp_count > 0) ? lv->sum_temp_exc / (double) lv->temp_count : 0.0,
               (lv->wbc_count > 0) ? lv->sum_wbc_abs / (double) lv->wbc_count : 0.0,
               lc->count,
               (lc->temp_count > 0) ? lc->sum_temp_abs / (double) lc->temp_count : 0.0,
               (lc->temp_count > 0) ? lc->sum_temp_exc / (double) lc->temp_count : 0.0,
               (lc->wbc_count > 0) ? lc->sum_wbc_abs / (double) lc->wbc_count : 0.0);
        if (axis)
        {
            fprintf(axis, "level,%d,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,,\n", level, lv->count,
                    lv->temp_count, lv->wbc_count,
                    (lv->temp_count > 0) ? lv->sum_temp_abs / (double) lv->temp_count : 0.0,
                    (lv->temp_count > 0) ? lv->sum_temp_exc / (double) lv->temp_count : 0.0,
                    (lv->wbc_count > 0) ? lv->sum_wbc_abs / (double) lv->wbc_count : 0.0,
                    (lc->count > 0) ? lc->sum_temp_abs / (double) lc->temp_count : 0.0);
        }
    }
}

int main(int argc, char **argv)
{
    const char *in_path = (argc > 1) ? argv[1] : "H:/Projects/nn/out/sepsis_day_states.csv";
    const char *csv_path = (argc > 2) ? argv[2] : "H:/Projects/nn/out/infection_curve.csv";
    const char *eva_path = (argc > 3) ? argv[3]
                                       : "H:/Projects/eva/src/eva/body/infection/curve/data.c";
    const char *variant_name = (argc > 4) ? argv[4] : "fresh";
    const char *axis_path    = (argc > 5) ? argv[5] : "H:/Projects/nn/out/sofa_axis.csv";

    const int variant = (strcmp(variant_name, "known") == 0) ? VARIANT_KNOWN : VARIANT_FRESH;

    FILE *f = fopen(in_path, "rb");
    if (!f)
    {
        fprintf(stderr, "emit_eva_infection_curve: cannot open %s\n", in_path);
        return 1;
    }

    char line[MAX_LINE];
    if (!fgets(line, sizeof(line), f))
    {
        fprintf(stderr, "emit_eva_infection_curve: empty file %s\n", in_path);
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
    g_value_index[METRIC_TEMP]       = column_index(fields, count, "Temp");
    g_value_index[METRIC_WBC]        = column_index(fields, count, "WBC");
    g_value_index[METRIC_HR]         = column_index(fields, count, "HR");
    g_value_index[METRIC_RESP]       = column_index(fields, count, "Resp");
    g_value_index[METRIC_PLATELETS]  = column_index(fields, count, "Platelets");
    g_value_index[METRIC_BILIRUBIN]  = column_index(fields, count, "Bilirubin_total");
    g_value_index[METRIC_MAP]        = column_index(fields, count, "MAP");
    g_value_index[METRIC_CREATININE] = column_index(fields, count, "Creatinine");
    g_mask_index[METRIC_TEMP]        = column_index(fields, count, "m_Temp");
    g_mask_index[METRIC_WBC]         = column_index(fields, count, "m_WBC");
    g_mask_index[METRIC_HR]          = column_index(fields, count, "m_HR");
    g_mask_index[METRIC_RESP]        = column_index(fields, count, "m_Resp");
    g_mask_index[METRIC_PLATELETS]   = column_index(fields, count, "m_Platelets");
    g_mask_index[METRIC_BILIRUBIN]   = column_index(fields, count, "m_Bilirubin_total");
    g_mask_index[METRIC_MAP]         = column_index(fields, count, "m_MAP");
    g_mask_index[METRIC_CREATININE]  = column_index(fields, count, "m_Creatinine");

    /* Самая правая нужная колонка: по ней решается, что строка разобрана
     * целиком. */
    g_max_index = g_index_sepsis_hours;

    for (int m = 0; m < METRIC_COUNT; ++m)
    {
        if (g_value_index[m] > g_max_index)
        {
            g_max_index = g_value_index[m];
        }
        if (g_mask_index[m] > g_max_index)
        {
            g_max_index = g_mask_index[m];
        }
    }

    if (g_index_caseid < 0 || g_index_day < 0 || g_index_sepsis_hour < 0 ||
        g_index_sepsis_hours < 0)
    {
        fprintf(stderr, "emit_eva_infection_curve: unexpected header\n");
        fclose(f);
        return 1;
    }

    for (int m = 0; m < METRIC_COUNT; ++m)
    {
        if (g_value_index[m] < 0 || g_mask_index[m] < 0)
        {
            fprintf(stderr, "emit_eva_infection_curve: в таблице нет колонки показателя %d\n", m);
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

    for (int v = 0; v < VARIANT_COUNT; ++v)
    {
        for (int m = 0; m < METRIC_COUNT; ++m)
        {
            if (g_samples[v][m])
            {
                qsort(g_samples[v][m], (size_t) g_sample_count[v][m], sizeof(sample_t),
                      compare_samples);
            }
            if (g_control_samples[v][m])
            {
                qsort(g_control_samples[v][m], (size_t) g_control_count[v][m], sizeof(sample_t),
                      compare_samples);
            }
        }
    }
    if (g_episode_days)
    {
        qsort(g_episode_days, (size_t) g_episode_count, sizeof(int), compare_ints);
    }

    /* Отчёт. */
    FILE *csv = fopen(csv_path, "wb");
    if (!csv)
    {
        fprintf(stderr, "emit_eva_infection_curve: cannot write %s\n", csv_path);
        return 1;
    }
    fprintf(csv, "group,variant,day,n_temp,mean_temp,p25_temp,median_temp,p75_temp,n_wbc,mean_wbc,"
                 "p25_wbc,median_wbc,p75_wbc,n_hr,mean_hr,n_resp,mean_resp\n");

    printf("emit_eva_infection_curve: пациентов с меткой=%d, без метки=%d, с меткой без своей "
           "базы=%d\n",
           g_patients_sepsis, g_patients_control, g_patients_sepsis_without_base);

    printf("emit_eva_infection_curve: строк по дням болезни (пациентов): ");
    for (int r = 0; r < 8; ++r)
    {
        printf("%d:%d ", r, g_sepsis_rows[r]);
    }
    printf("\nemit_eva_infection_curve: строк по дням пребывания у контроля (пациентов): ");
    for (int r = 1; r < 8; ++r)
    {
        printf("%d:%d ", r, g_control_rows[r]);
    }
    printf("\n");

    for (int v = 0; v < VARIANT_COUNT; ++v)
    {
        const char *name = (v == VARIANT_FRESH) ? "fresh" : "known";

        printf("emit_eva_infection_curve: измерение по дням болезни, отбор %s (своя база - день "
               "перед началом метки):\n",
               name);
        for (int r = 0; r < MAX_DAY; ++r)
        {
            const stats_t temp =
                stats_for(g_samples[v][METRIC_TEMP], g_sample_count[v][METRIC_TEMP], r);
            const stats_t wbc =
                stats_for(g_samples[v][METRIC_WBC], g_sample_count[v][METRIC_WBC], r);
            const stats_t hr  = stats_for(g_samples[v][METRIC_HR], g_sample_count[v][METRIC_HR], r);
            const stats_t resp =
                stats_for(g_samples[v][METRIC_RESP], g_sample_count[v][METRIC_RESP], r);

            if (temp.count == 0 && wbc.count == 0)
            {
                continue;
            }
            print_day("sepsis", r, &temp, &wbc, &hr, &resp);
            write_row(csv, "sepsis", name, r, &temp, &wbc, &hr, &resp);
        }

        printf("emit_eva_infection_curve: дрейф контроля, отбор %s (своя база - день 0 "
               "пребывания):\n",
               name);
        for (int r = 1; r < MAX_DAY; ++r)
        {
            const stats_t temp = stats_for(g_control_samples[v][METRIC_TEMP],
                                           g_control_count[v][METRIC_TEMP], r);
            const stats_t wbc =
                stats_for(g_control_samples[v][METRIC_WBC], g_control_count[v][METRIC_WBC], r);
            const stats_t hr =
                stats_for(g_control_samples[v][METRIC_HR], g_control_count[v][METRIC_HR], r);
            const stats_t resp =
                stats_for(g_control_samples[v][METRIC_RESP], g_control_count[v][METRIC_RESP], r);

            if (temp.count == 0 && wbc.count == 0)
            {
                continue;
            }
            print_day("control", r, &temp, &wbc, &hr, &resp);
            write_row(csv, "control", name, r, &temp, &wbc, &hr, &resp);
        }
    }
    fclose(csv);

    /* Длина эпизода: гистограмма, а не список. */
    if (g_episode_count > 0)
    {
        const int max_len = g_episode_days[g_episode_count - 1];

        printf("emit_eva_infection_curve: длина сепсис-эпизода (дней): ");
        for (int len = 1; len <= max_len; ++len)
        {
            int how_many = 0;

            for (int i = 0; i < g_episode_count; ++i)
            {
                if (g_episode_days[i] == len)
                {
                    how_many++;
                }
            }
            printf("%d:%d ", len, how_many);
        }
        printf("\n");
        printf("emit_eva_infection_curve: эпизодов=%d, медиана=%d, p25=%d, p75=%d\n",
               g_episode_count, g_episode_days[g_episode_count / 2],
               g_episode_days[g_episode_count / 4], g_episode_days[(g_episode_count * 3) / 4]);
    }

    /* Ось тяжести: связь шкалы модели с измеренной шкалой орган-дисфункции. */
    {
        FILE *axis = fopen(axis_path, "wb");

        if (!axis)
        {
            fprintf(stderr, "emit_eva_infection_curve: cannot write %s\n", axis_path);
            return 1;
        }
        report_axis(axis);
        fclose(axis);
    }

    /* Данные для тела eva. */
    FILE *eva = fopen(eva_path, "wb");
    if (!eva)
    {
        fprintf(stderr, "emit_eva_infection_curve: cannot write %s\n", eva_path);
        return 1;
    }

    fprintf(eva,
            "/*\n"
            " * @file data.c\n"
            " * @brief Измеренная кривая течения инфекции: лихорадка и лейкоцитоз по дням "
            "болезни.\n"
            " *\n"
            " * Источник: Sepsis-2019 (PhysioNet/CinC Challenge 2019, CC BY 4.0) - открытый "
            "набор\n"
            " * 20 336 пациентов ОРИТ. Значение - разница со своей базой пациента: день перед\n"
            " * началом сепсис-метки. Отбор: %s.\n"
            " *\n"
            " * Дрейф среды - те же пациенты без метки: за день пребывания в ОРИТ без болезни\n"
            " * показатели ползут сами (лечение, разбавление, суточная волна монитора). Этот\n"
            " * дрейф вычитается из измеренного превышения: шаг болезни = превышение минус "
            "дрейф.\n"
            " *\n"
            " * Чего в кривой нет: дней после второго. Пребывание в ОРИТ короткое, позднее\n"
            " * начало болезни оставляет для измерения один-два дня, и длинного хода болезни\n"
            " * в этом наборе просто нет.\n"
            " *\n"
            " * Идентификаторы: файл сгенерирован инструментом emit_eva_infection_curve\n"
            " * проекта nn.\n"
            " */\n"
            "\n"
            "#include <eva/body/infection/curve.h>\n"
            "\n",
            (variant == VARIANT_FRESH) ? "значения измерены именно в эти дни"
                                       : "значения известны в эти дни");

    int measured_days = 0;
    for (int r = 0; r < MAX_DAY; ++r)
    {
        const stats_t temp =
            stats_for(g_samples[variant][METRIC_TEMP], g_sample_count[variant][METRIC_TEMP], r);
        const stats_t wbc =
            stats_for(g_samples[variant][METRIC_WBC], g_sample_count[variant][METRIC_WBC], r);

        if (temp.count > 0 || wbc.count > 0)
        {
            measured_days++;
        }
    }

    fprintf(eva, "/* Сколько дней болезни измерено: %d. */\n", measured_days);
    fprintf(eva, "const lh_u8_t eva_body_infection_curve_day_count = %dU;\n", measured_days);

    fprintf(eva, "\n/* Дни болезни, для которых есть измерение. */\n");
    fprintf(eva, "const lh_u8_t eva_body_infection_curve_days[] = {\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        const stats_t temp =
            stats_for(g_samples[variant][METRIC_TEMP], g_sample_count[variant][METRIC_TEMP], r);
        const stats_t wbc =
            stats_for(g_samples[variant][METRIC_WBC], g_sample_count[variant][METRIC_WBC], r);

        if (temp.count > 0 || wbc.count > 0)
        {
            fprintf(eva, "    %dU,\n", r);
        }
    }
    fprintf(eva, "};\n");

    fprintf(eva, "\n/* Лихорадка сверх своей базы, °C. */\n");
    fprintf(eva, "const lh_float_t eva_body_infection_curve_temperature_excess_by_day[] = {\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        const stats_t temp =
            stats_for(g_samples[variant][METRIC_TEMP], g_sample_count[variant][METRIC_TEMP], r);
        const stats_t wbc =
            stats_for(g_samples[variant][METRIC_WBC], g_sample_count[variant][METRIC_WBC], r);

        if (temp.count > 0 || wbc.count > 0)
        {
            fprintf(eva, "    %.4fF,\n", (temp.count > 0) ? temp.mean : 0.0);
        }
    }
    fprintf(eva, "};\n");

    fprintf(eva, "\n/* Лейкоцитоз сверх своей базы, x10^9/л. */\n");
    fprintf(eva, "const lh_float_t eva_body_infection_curve_wbc_excess_by_day[] = {\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        const stats_t temp =
            stats_for(g_samples[variant][METRIC_TEMP], g_sample_count[variant][METRIC_TEMP], r);
        const stats_t wbc =
            stats_for(g_samples[variant][METRIC_WBC], g_sample_count[variant][METRIC_WBC], r);

        if (temp.count > 0 || wbc.count > 0)
        {
            fprintf(eva, "    %.4fF,\n", (wbc.count > 0) ? wbc.mean : 0.0);
        }
    }
    fprintf(eva, "};\n");

    fprintf(eva, "\n/* Сколько пациентов в измерении дня по температуре. */\n");
    fprintf(eva, "const lh_u32_t eva_body_infection_curve_temperature_samples_by_day[] = {\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        const stats_t temp =
            stats_for(g_samples[variant][METRIC_TEMP], g_sample_count[variant][METRIC_TEMP], r);
        const stats_t wbc =
            stats_for(g_samples[variant][METRIC_WBC], g_sample_count[variant][METRIC_WBC], r);

        if (temp.count > 0 || wbc.count > 0)
        {
            fprintf(eva, "    %dU,\n", temp.count);
        }
    }
    fprintf(eva, "};\n");

    fprintf(eva, "\n/* Сколько пациентов в измерении дня по лейкоцитам. */\n");
    fprintf(eva, "const lh_u32_t eva_body_infection_curve_wbc_samples_by_day[] = {\n");
    for (int r = 0; r < MAX_DAY; ++r)
    {
        const stats_t temp =
            stats_for(g_samples[variant][METRIC_TEMP], g_sample_count[variant][METRIC_TEMP], r);
        const stats_t wbc =
            stats_for(g_samples[variant][METRIC_WBC], g_sample_count[variant][METRIC_WBC], r);

        if (temp.count > 0 || wbc.count > 0)
        {
            fprintf(eva, "    %dU,\n", wbc.count);
        }
    }
    fprintf(eva, "};\n");

    /* Дрейф среды: контроль без болезни, свой день 0 пребывания. */
    {
        const stats_t temp = stats_for(g_control_samples[variant][METRIC_TEMP],
                                       g_control_count[variant][METRIC_TEMP], 1);
        const stats_t wbc = stats_for(g_control_samples[variant][METRIC_WBC],
                                      g_control_count[variant][METRIC_WBC], 1);

        fprintf(eva, "\n/* Дрейф среды без болезни за день, °C: %.4f. */\n", temp.mean);
        fprintf(eva,
                "const lh_float_t eva_body_infection_curve_control_temperature_drift = %.4fF;\n",
                temp.mean);
        fprintf(eva, "\n/* Дрейф среды без болезни за день, x10^9/л: %.4f. */\n", wbc.mean);
        fprintf(eva,
                "const lh_float_t eva_body_infection_curve_control_wbc_drift = %.4fF;\n", wbc.mean);
        fprintf(eva, "\n/* Сколько пациентов в контроле по температуре: %d. */\n", temp.count);
        fprintf(eva,
                "const lh_u32_t eva_body_infection_curve_control_temperature_samples = %dU;\n",
                temp.count);
        fprintf(eva, "\n/* Сколько пациентов в контроле по лейкоцитам: %d. */\n", wbc.count);
        fprintf(eva, "const lh_u32_t eva_body_infection_curve_control_wbc_samples = %dU;\n",
                wbc.count);
    }

    fclose(eva);

    printf("emit_eva_infection_curve: написаны %s и %s (отбор для eva: %s)\n", csv_path, eva_path,
           variant_name);
    return 0;
}