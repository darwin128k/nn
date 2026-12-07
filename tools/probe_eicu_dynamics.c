/**
 * @file probe_eicu_dynamics.c
 * @brief Разведка по динамике тела на eICU-CRD Demo v2.0 (PhysioNet, открытый).
 *
 * Назначение: решить, что кирпич eva/body/dynamics может нести из этого набора,
 * и честно сказать, чего набор не даёт. Ничего не пишет в дерево eva: это
 * измерение, не данные кирпича.
 *
 * Что измеряется:
 *
 *   1. Покрытие: сколько строк витальных, сколько из них с измеренным MAP
 *      (systemicmean), сколько — с давлением. MAP в наборе измерен рядом с
 *      давлением у одного и того же пациента — этого не хватало, чтобы свести
 *      движение MAP и движение давления в одно.
 *   2. Измеренный MAP против формулы (SBP + 2 · DBP) / 3: медиана расхождения и
 *      метод наименьших квадратов MAP по SBP и DBP.
 *   3. Внутрисуточный разброс: стандартное отклонение показателя внутри
 *      пациент-суток. Тело в eva меняется суточным шагом, а живой человек внутри
 *      суток ещё и «дышит» — величина этого дыхания измеряется здесь.
 *   4. Суточный шаг: изменение показателя от суток к суткам внутри пребывания,
 *      медиана, разброс и зависимость шага от уровня в начале суток.
 *   5. Совместное движение: идут ли шаги MAP и давления вместе.
 *
 * День считается от поступления в ОРИТ: день 0 — первые сутки, смещение в
 * минутах делится на 1440. Значения вне правдоподобных границ (те же, что в
 * build_eicu_states) считаются неизмеренными.
 *
 * Использование: probe_eicu_dynamics <каталог eICU> <отчёт.txt>
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#define MAX_LINE 65536
#define MAX_FIELDS 64
#define MAX_STAYS 4000
#define MAX_DAYS 30
#define HASH_SIZE 8192
#define MINUTES_PER_DAY (24 * 60)

/** @brief Показатели, о которых идёт разведка. */
enum
{
    P_HR = 0,
    P_SBP,
    P_DBP,
    P_MAP,
    P_RESP,
    P_SAO2,
    P_TEMP,
    P_COUNT
};

static const char *const g_names[P_COUNT] = {
    "HR", "SBP", "DBP", "MAP", "Resp", "O2Sat", "Temp"
};

/* Единицы набора: насыщение в процентах, остальное как есть. */
static const double g_scale[P_COUNT] = { 1.0, 1.0, 1.0, 1.0, 1.0, 0.01, 1.0 };

/* Границы правдоподобности — те же, что в build_eicu_states. */
static const double g_lo[P_COUNT] = { 15.0, 20.0, 10.0, 10.0, 0.5, 0.20, 25.0 };
static const double g_hi[P_COUNT] = { 300.0, 300.0, 150.0, 150.0, 60.0, 1.0, 45.0 };

/** @brief Счётчики и суммы показателя за одни сутки. */
typedef struct
{
    int    count[P_COUNT];
    double sum[P_COUNT];
    double sumsq[P_COUNT];
} day_acc_t;

/** @brief Одно пребывание в ОРИТ. */
typedef struct
{
    int      id;
    int      days;
    day_acc_t day[MAX_DAYS];
} stay_t;

static stay_t g_stays[MAX_STAYS];
static int    g_stays_count;
static int    g_hash[HASH_SIZE];

/** @brief Пары «уровень в начале суток — изменение за сутки». */
typedef struct
{
    double level;
    double delta;
} step_pair_t;

static step_pair_t g_steps[P_COUNT][MAX_STAYS * MAX_DAYS];
static int         g_steps_count[P_COUNT];

/** @brief Расхождение измеренного MAP с формулой — накапливается для квантилей. */
static double g_map_gap[200000];
static int    g_map_gap_count;

/** @brief Тройки «SBP, DBP, MAP» — для оценки качества аппроксимации. */
static double g_triples[120000][3];
static int    g_map_triples;

/** @brief Пары «изменение MAP — изменение давления» для совместного движения. */
static double g_map_delta[100000];
static double g_sys_delta[100000];
static double g_dia_delta[100000];
static int    g_pair_count;

/** @brief Хеш-таблица пребываний: идентификатор -> номер. */
static int
hash_slot(int id)
{
    unsigned int h = (unsigned int) id;

    h ^= h >> 16;
    h *= 2246822519u;
    h ^= h >> 13;
    return (int) (h % HASH_SIZE);
}

/** @brief Найти пребывание по идентификатору; -1, если такого нет. */
static int
stay_index(int id)
{
    const int slot = hash_slot(id);

    if (g_hash[slot] == 0)
    {
        return -1;
    }
    return g_hash[slot] - 1;
}

/** @brief Добавить пребывание в таблицу соответствия. */
static void
stay_insert(int id)
{
    const int slot = hash_slot(id);

    g_hash[slot] = ++g_stays_count;
    g_stays[g_stays_count - 1].id = id;
}

/** @brief Разбор строки CSV с кавычками. */
static int
split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *p     = line;

    while (*p != '\0' && count < max_fields)
    {
        if (*p == '"')
        {
            char *dst = ++p;
            char *src = p;

            while (*src != '\0')
            {
                if (*src == '"')
                {
                    if (src[1] == '"')
                    {
                        *dst++ = '"';
                        src += 2;
                        continue;
                    }
                    ++src;
                    break;
                }
                *dst++ = *src++;
            }
            *dst = '\0';
            fields[count++] = p;
            while (*p != '\0' && *p != ',')
            {
                ++p;
            }
            if (*p == ',')
            {
                *p++ = '\0';
            }
            continue;
        }
        fields[count++] = p;
        while (*p != '\0' && *p != ',')
        {
            ++p;
        }
        if (*p == ',')
        {
            *p++ = '\0';
        }
    }
    return count;
}

/** @brief Номер колонки по имени; -1, если такой колонки нет. */
static int
col_index(char **fields, int count, const char *name)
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

/** @brief Сравнение для сортировки по значению. */
static int
cmp_double(const void *a, const void *b)
{
    const double x = *(const double *) a;
    const double y = *(const double *) b;

    if (x < y)
    {
        return -1;
    }
    if (x > y)
    {
        return 1;
    }
    return 0;
}

/**
 * @brief Квантиль отсортированного массива.
 *
 * @param values Отсортированные значения.
 * @param count Число значений.
 * @param q Квантиль: 0,25 / 0,5 / 0,75.
 * @return Значение квантиля или 0, если значений нет.
 */
static double
quantile(const double *values, int count, double q)
{
    double pos;
    int    lo;
    int    hi;

    if (count <= 0)
    {
        return 0.0;
    }
    pos = q * (double) (count - 1);
    lo  = (int) floor(pos);
    hi  = lo + 1;
    if (hi >= count)
    {
        hi = count - 1;
    }
    return values[lo] + (values[hi] - values[lo]) * (pos - (double) lo);
}

/** @brief Среднее и стандартное отклонение по счётчикам суток. */
static void
day_stats(const day_acc_t *acc, int index, double *mean, double *sd)
{
    const double n = (double) acc->count[index];

    if (acc->count[index] == 0)
    {
        *mean = 0.0;
        *sd   = 0.0;
        return;
    }
    *mean = acc->sum[index] / n;
    *sd   = sqrt((acc->sumsq[index] - acc->sum[index] * acc->sum[index] / n) / n);
}

/** @brief Метод наименьших квадратов: три неизвестных, нормальные уравнения. */
static int
solve3(double a11, double a12, double a13, double a22, double a23, double a33, double b1, double b2,
       double b3, double *out)
{
    const double det = a11 * (a22 * a33 - a23 * a23) - a12 * (a12 * a33 - a23 * a13)
                       + a13 * (a12 * a23 - a22 * a13);

    if (fabs(det) < 1e-12)
    {
        return 0;
    }
    out[0] = (b1 * (a22 * a33 - a23 * a23) - a12 * (b2 * a33 - a23 * b3) + a13 * (b2 * a23 - a22 * b3))
             / det;
    out[1] = (a11 * (b2 * a33 - a23 * b3) - b1 * (a12 * a33 - a23 * a13) + a13 * (a12 * b3 - b2 * a13))
             / det;
    out[2] = (a11 * (a22 * b3 - b2 * a23) - a12 * (a12 * b3 - b2 * a13) + b1 * (a12 * a23 - a22 * a13))
             / det;
    return 1;
}

int
main(int argc, char **argv)
{
    char        path[512];
    char        line[MAX_LINE];
    char       *fields[MAX_FIELDS];
    FILE       *report;
    int         i_id;
    int         i_offset;
    int         i_temp;
    int         i_sao2;
    int         i_hr;
    int         i_resp;
    int         i_sys;
    int         i_dia;
    int         i_mean;
    long        rows_periodic = 0;
    long        rows_aperiodic = 0;
    long        rows_with[P_COUNT];
    long        map_measured = 0;
    long        bp_measured = 0;
    long        all_three = 0;
    double      n11 = 0.0;
    double      n12 = 0.0;
    double      n13 = 0.0;
    double      n22 = 0.0;
    double      n23 = 0.0;
    double      n33 = 0.0;
    double      b1  = 0.0;
    double      b2  = 0.0;
    double      b3  = 0.0;
    double     *sds[P_COUNT];
    int         sd_count[P_COUNT];
    double     *days_of_stay;
    int         stays_with_days = 0;

    if (argc != 3)
    {
        fprintf(stderr, "usage: probe_eicu_dynamics <каталог eICU> <отчёт.txt>\n");
        return 1;
    }
    for (int i = 0; i < P_COUNT; ++i)
    {
        sds[i]           = (double *) calloc((size_t) (MAX_STAYS * MAX_DAYS), sizeof(double));
        sd_count[i]     = 0;
        g_steps_count[i] = 0;
        rows_with[i]    = 0;
    }
    days_of_stay = (double *) calloc((size_t) MAX_STAYS, sizeof(double));

    /* Пресутствия: patient.csv.gz даёт границы пребывания. */
    snprintf(path, sizeof(path), "%s/patient.csv.gz", argv[1]);
    {
        gzFile file = gzopen(path, "rb");

        if (file == NULL)
        {
            fprintf(stderr, "probe_eicu_dynamics: не могу открыть %s\n", path);
            return 1;
        }
        if (gzgets(file, line, MAX_LINE) != NULL)
        {
            const int count = split_csv(line, fields, MAX_FIELDS);

            i_id      = col_index(fields, count, "patientunitstayid");
            i_offset = col_index(fields, count, "unitdischargeoffset");
            while (gzgets(file, line, MAX_LINE) != NULL)
            {
                int index;
                int days;

                if (split_csv(line, fields, MAX_FIELDS) <= i_id)
                {
                    continue;
                }
                index = stay_index(atoi(fields[i_id]));
                if (index < 0)
                {
                    stay_insert(atoi(fields[i_id]));
                    index = g_stays_count - 1;
                }
                days = atoi(fields[i_offset]) / MINUTES_PER_DAY + 1;
                if (days > MAX_DAYS)
                {
                    days = MAX_DAYS;
                }
                g_stays[index].days = days;
            }
        }
        gzclose(file);
    }

    /* Витальные MetaVision: vitalPeriodic.csv.gz. */
    snprintf(path, sizeof(path), "%s/vitalPeriodic.csv.gz", argv[1]);
    {
        gzFile file = gzopen(path, "rb");

        if (file == NULL)
        {
            fprintf(stderr, "probe_eicu_dynamics: не могу открыть %s\n", path);
            return 1;
        }
        if (gzgets(file, line, MAX_LINE) != NULL)
        {
            const int count = split_csv(line, fields, MAX_FIELDS);

            i_id     = col_index(fields, count, "patientunitstayid");
            i_offset = col_index(fields, count, "observationoffset");
            i_temp   = col_index(fields, count, "temperature");
            i_sao2   = col_index(fields, count, "sao2");
            i_hr     = col_index(fields, count, "heartrate");
            i_resp   = col_index(fields, count, "respiration");
            i_sys    = col_index(fields, count, "systemicsystolic");
            i_dia    = col_index(fields, count, "systemicdiastolic");
            i_mean   = col_index(fields, count, "systemicmean");
            while (gzgets(file, line, MAX_LINE) != NULL)
            {
                const int count2 = split_csv(line, fields, MAX_FIELDS);
                int       index;
                int       offset;
                int       day;
                double    values[P_COUNT];
                int       has[P_COUNT];
                day_acc_t *acc;
                int       i;

                if (count2 <= i_id)
                {
                    continue;
                }
                index = stay_index(atoi(fields[i_id]));
                if (index < 0)
                {
                    continue;
                }
                offset = atoi(fields[i_offset]);
                if (offset < 0)
                {
                    continue;
                }
                day = offset / MINUTES_PER_DAY;
                if (day >= MAX_DAYS)
                {
                    continue;
                }
                ++rows_periodic;
                for (i = 0; i < P_COUNT; ++i)
                {
                    values[i] = 0.0;
                    has[i]    = 0;
                }
                if (i_hr >= 0 && i_hr < count2 && fields[i_hr][0] != '\0')
                {
                    values[P_HR] = atof(fields[i_hr]) * g_scale[P_HR];
                    has[P_HR]    = 1;
                }
                if (i_sys >= 0 && i_sys < count2 && fields[i_sys][0] != '\0')
                {
                    values[P_SBP] = atof(fields[i_sys]) * g_scale[P_SBP];
                    has[P_SBP]    = 1;
                }
                if (i_dia >= 0 && i_dia < count2 && fields[i_dia][0] != '\0')
                {
                    values[P_DBP] = atof(fields[i_dia]) * g_scale[P_DBP];
                    has[P_DBP]    = 1;
                }
                if (i_mean >= 0 && i_mean < count2 && fields[i_mean][0] != '\0')
                {
                    values[P_MAP] = atof(fields[i_mean]) * g_scale[P_MAP];
                    has[P_MAP]    = 1;
                }
                if (i_resp >= 0 && i_resp < count2 && fields[i_resp][0] != '\0')
                {
                    values[P_RESP] = atof(fields[i_resp]) * g_scale[P_RESP];
                    has[P_RESP]    = 1;
                }
                if (i_sao2 >= 0 && i_sao2 < count2 && fields[i_sao2][0] != '\0')
                {
                    values[P_SAO2] = atof(fields[i_sao2]) * g_scale[P_SAO2];
                    has[P_SAO2]    = 1;
                }
                if (i_temp >= 0 && i_temp < count2 && fields[i_temp][0] != '\0')
                {
                    values[P_TEMP] = atof(fields[i_temp]) * g_scale[P_TEMP];
                    has[P_TEMP]    = 1;
                }
                acc = &g_stays[index].day[day];
                for (i = 0; i < P_COUNT; ++i)
                {
                    if (!has[i] || values[i] < g_lo[i] || values[i] > g_hi[i])
                    {
                        continue;
                    }
                    ++rows_with[i];
                    ++acc->count[i];
                    acc->sum[i] += values[i];
                    acc->sumsq[i] += values[i] * values[i];
                }
                /* Измеренный MAP рядом с давлением: считаем расхождение с формулой. */
                if (has[P_MAP] && has[P_SBP] && has[P_DBP] && values[P_MAP] > 0.0)
                {
                    const double formula = (values[P_SBP] + 2.0 * values[P_DBP]) / 3.0;

                    ++all_three;
                    ++map_measured;
                    ++bp_measured;
                    n11 += 1.0;
                    n12 += values[P_SBP];
                    n13 += values[P_DBP];
                    n22 += values[P_SBP] * values[P_SBP];
                    n23 += values[P_SBP] * values[P_DBP];
                    n33 += values[P_DBP] * values[P_DBP];
                    b1  += values[P_MAP];
                    b2  += values[P_SBP] * values[P_MAP];
                    b3  += values[P_DBP] * values[P_MAP];
                    /* Квантили считаются по каждой второй строке: иначе массив
                     * переполняется первыми пребываниями подряд и выборка
                     * смещается к началу файла. */
                    if ((all_three % 2) == 0
                        && g_map_gap_count < (int) (sizeof(g_map_gap) / sizeof(g_map_gap[0])))
                    {
                        g_map_gap[g_map_gap_count++] = values[P_MAP] - formula;
                        if (g_map_triples < (int) (sizeof(g_triples) / sizeof(g_triples[0])))
                        {
                            g_triples[g_map_triples][0] = values[P_SBP];
                            g_triples[g_map_triples][1] = values[P_DBP];
                            g_triples[g_map_triples][2] = values[P_MAP];
                            ++g_map_triples;
                        }
                    }
                }
            }
        }
        gzclose(file);
    }

    /* Витальные CareVue: vitalAperiodic.csv.gz — только для счёта строк. */
    snprintf(path, sizeof(path), "%s/vitalAperiodic.csv.gz", argv[1]);
    {
        gzFile file = gzopen(path, "rb");

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    ++rows_aperiodic;
                }
            }
            gzclose(file);
        }
    }

    /* Сутки пребывания, внутрисуточный разброс и суточный шаг. */
    for (int s = 0; s < g_stays_count; ++s)
    {
        const stay_t *stay = &g_stays[s];
        int           measured_days = 0;

        for (int d = 0; d < stay->days; ++d)
        {
            const day_acc_t *acc = &stay->day[d];
            double           mean[P_COUNT];
            double           sd[P_COUNT];

            for (int i = 0; i < P_COUNT; ++i)
            {
                day_stats(acc, i, &mean[i], &sd[i]);
                if (acc->count[i] > 0)
                {
                    ++measured_days;
                    if (sd_count[i] < MAX_STAYS * MAX_DAYS)
                    {
                        sds[i][sd_count[i]++] = sd[i];
                    }
                }
            }
            /* Шаг от суток к суткам: текущие сутки к следующим. */
            if (d + 1 < stay->days)
            {
                const day_acc_t *next = &stay->day[d + 1];

                for (int i = 0; i < P_COUNT; ++i)
                {
                    double mean_next;
                    double sd_next;

                    day_stats(next, i, &mean_next, &sd_next);
                    if (acc->count[i] > 0 && next->count[i] > 0
                        && g_steps_count[i] < MAX_STAYS * MAX_DAYS)
                    {
                        g_steps[i][g_steps_count[i]].level = mean[i];
                        g_steps[i][g_steps_count[i]].delta = mean_next - mean[i];
                        ++g_steps_count[i];
                    }
                }
                /* Совместное движение MAP и давления. */
                {
                    double map_now;
                    double map_next;
                    double sys_now;
                    double sys_next;
                    double dia_now;
                    double dia_next;
                    double sd_map;
                    double sd_map_next;
                    double sd_sys;
                    double sd_sys_next;
                    double sd_dia;
                    double sd_dia_next;

                    day_stats(acc, P_MAP, &map_now, &sd_map);
                    day_stats(next, P_MAP, &map_next, &sd_map_next);
                    day_stats(acc, P_SBP, &sys_now, &sd_sys);
                    day_stats(next, P_SBP, &sys_next, &sd_sys_next);
                    day_stats(acc, P_DBP, &dia_now, &sd_dia);
                    day_stats(next, P_DBP, &dia_next, &sd_dia_next);
                    if (acc->count[P_MAP] > 0 && next->count[P_MAP] > 0 && acc->count[P_SBP] > 0
                        && next->count[P_SBP] > 0 && g_pair_count < (int) (sizeof(g_map_delta)
                                                                              / sizeof(double)))
                    {
                        g_map_delta[g_pair_count] = map_next - map_now;
                        g_sys_delta[g_pair_count] = sys_next - sys_now;
                        g_dia_delta[g_pair_count] = dia_next - dia_now;
                        ++g_pair_count;
                    }
                }
            }
        }
        if (measured_days > 0)
        {
            days_of_stay[stays_with_days++] = (double) measured_days;
        }
    }

    /* Отчёт. */
    report = fopen(argv[2], "wb");
    if (report == NULL)
    {
        fprintf(stderr, "probe_eicu_dynamics: не могу создать %s\n", argv[2]);
        return 1;
    }
    fprintf(report, "Разведка по динамике тела: eICU-CRD Demo v2.0\n");
    fprintf(report, "=================================================\n\n");
    fprintf(report, "покрытие:\n");
    fprintf(report, "  строк vitalPeriodic (MetaVision): %ld\n", rows_periodic);
    fprintf(report, "  строк vitalAperiodic (CareVue):  %ld\n", rows_aperiodic);
    fprintf(report, "  пребываний: %d\n", g_stays_count);
    fprintf(report, "  строк с измеренным MAP рядом с давлением: %ld\n", all_three);
    fprintf(report, "  строк с правдоподобным значением показателя:\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        fprintf(report, "    %-5s %8ld\n", g_names[i], rows_with[i]);
    }

    if (g_map_gap_count > 0)
    {
        qsort(g_map_gap, (size_t) g_map_gap_count, sizeof(double), cmp_double);
        fprintf(report, "\nизмеренный MAP против формулы (SBP + 2 · DBP) / 3:\n");
        fprintf(report, "  строк: %d\n", g_map_gap_count);
        fprintf(report, "  расхождение: медиана %.3f мм рт. ст., p25 %.3f, p75 %.3f\n",
                quantile(g_map_gap, g_map_gap_count, 0.5), quantile(g_map_gap, g_map_gap_count, 0.25),
                quantile(g_map_gap, g_map_gap_count, 0.75));
    }
    {
        double sol[3];

        if (all_three > 0 && solve3(n11, n12, n13, n22, n23, n33, b1, b2, b3, sol))
        {
            double mean_map = b1 / n11;
            double sst      = 0.0;
            double sse      = 0.0;

            for (int k = 0; k < g_map_triples; ++k)
            {
                const double predicted = sol[0] + sol[1] * g_triples[k][0] + sol[2] * g_triples[k][1];
                const double residual  = g_triples[k][2] - predicted;

                sse += residual * residual;
                sst += (g_triples[k][2] - mean_map) * (g_triples[k][2] - mean_map);
            }
            fprintf(report, "  МНК: MAP = %.4f %+.6f · SBP %+.6f · DBP\n", sol[0], sol[1], sol[2]);
            fprintf(report, "  средний измеренный MAP: %.2f мм рт. ст., R² = %.3f (строк %d)\n", mean_map,
                    (sst > 0.0) ? 1.0 - sse / sst : 0.0, g_map_triples);
        }
    }

    fprintf(report, "\nвнутрисуточный разброс (стандартное отклонение внутри пациент-суток):\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        if (sd_count[i] == 0)
        {
            fprintf(report, "  %-5s нет данных\n", g_names[i]);
            continue;
        }
        qsort(sds[i], (size_t) sd_count[i], sizeof(double), cmp_double);
        fprintf(report, "  %-5s пациент-суток %6d, медиана %.3f, p25 %.3f, p75 %.3f\n", g_names[i],
                sd_count[i], quantile(sds[i], sd_count[i], 0.5), quantile(sds[i], sd_count[i], 0.25),
                quantile(sds[i], sd_count[i], 0.75));
    }

    fprintf(report, "\nсуточный шаг (от суток к суткам внутри пребывания):\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        double *deltas;
        int     n = g_steps_count[i];

        if (n == 0)
        {
            fprintf(report, "  %-5s нет пар суток\n", g_names[i]);
            continue;
        }
        deltas = (double *) calloc((size_t) n, sizeof(double));
        for (int k = 0; k < n; ++k)
        {
            deltas[k] = g_steps[i][k].delta;
        }
        qsort(deltas, (size_t) n, sizeof(double), cmp_double);
        fprintf(report, "  %-5s пар %6d, медиана %+.3f, p25 %+.3f, p75 %+.3f\n", g_names[i], n,
                quantile(deltas, n, 0.5), quantile(deltas, n, 0.25), quantile(deltas, n, 0.75));
        free(deltas);
    }

    fprintf(report, "\nзависимость шага от уровня в начале суток (нижняя / верхняя половина пар):\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        int    n = g_steps_count[i];
        double lower_sum = 0.0;
        double upper_sum = 0.0;
        int    lower_n   = 0;
        int    upper_n   = 0;
        double mid       = 0.0;

        if (n == 0)
        {
            continue;
        }
        for (int k = 0; k < n; ++k)
        {
            mid += g_steps[i][k].level;
        }
        mid /= (double) n;
        for (int k = 0; k < n; ++k)
        {
            if (g_steps[i][k].level <= mid)
            {
                lower_sum += g_steps[i][k].delta;
                ++lower_n;
            }
            else
            {
                upper_sum += g_steps[i][k].delta;
                ++upper_n;
            }
        }
        fprintf(report, "  %-5s нижняя половина %+.3f (пар %d), верхняя %+.3f (пар %d)\n", g_names[i],
                (lower_n > 0) ? lower_sum / (double) lower_n : 0.0, lower_n,
                (upper_n > 0) ? upper_sum / (double) upper_n : 0.0, upper_n);
    }

    if (g_pair_count > 0)
    {
        double n11 = 0.0;
        double n12 = 0.0;
        double n13 = 0.0;
        double n22 = 0.0;
        double n23 = 0.0;
        double n33 = 0.0;
        double b1  = 0.0;
        double b2  = 0.0;
        double b3  = 0.0;
        double same_sign = 0.0;

        for (int k = 0; k < g_pair_count; ++k)
        {
            n11 += 1.0;
            n12 += g_sys_delta[k];
            n13 += g_dia_delta[k];
            n22 += g_sys_delta[k] * g_sys_delta[k];
            n23 += g_sys_delta[k] * g_dia_delta[k];
            n33 += g_dia_delta[k] * g_dia_delta[k];
            b1  += g_map_delta[k];
            b2  += g_sys_delta[k] * g_map_delta[k];
            b3  += g_dia_delta[k] * g_map_delta[k];
            if ((g_map_delta[k] >= 0.0) == (g_sys_delta[k] >= 0.0))
            {
                same_sign += 1.0;
            }
        }
        fprintf(report, "\nсовместное движение MAP и давления:\n");
        fprintf(report, "  пар суток: %d\n", g_pair_count);
        fprintf(report, "  знак шага совпадает в %.1f %% пар\n", 100.0 * same_sign / (double) g_pair_count);
        {
            double sol[3];

            if (solve3(n11, n12, n13, n22, n23, n33, b1, b2, b3, sol))
            {
                fprintf(report, "  МНК: ΔMAP = %+.4f %+.4f · ΔSBP %+.4f · ΔDBP\n", sol[0], sol[1],
                        sol[2]);
            }
        }
        if (fabs(n11 * n22 - n12 * n12) > 1e-9)
        {
            fprintf(report, "  МНК (только ΔSBP): ΔMAP = %+.4f %+.4f · ΔSBP\n",
                    (b1 * n22 - n12 * b2) / (n11 * n22 - n12 * n12),
                    (n11 * b2 - n12 * b1) / (n11 * n22 - n12 * n12));
        }
    }

    if (stays_with_days > 0)
    {
        qsort(days_of_stay, (size_t) stays_with_days, sizeof(double), cmp_double);
        fprintf(report, "\nсуток с измеренными витальными в пребывании: медиана %.0f, p25 %.0f, p75 %.0f\n",
                quantile(days_of_stay, stays_with_days, 0.5), quantile(days_of_stay, stays_with_days, 0.25),
                quantile(days_of_stay, stays_with_days, 0.75));
    }
    fclose(report);

    printf("probe_eicu_dynamics: отчёт %s\n", argv[2]);
    for (int i = 0; i < P_COUNT; ++i)
    {
        free(sds[i]);
    }
    free(days_of_stay);
    return 0;
}
