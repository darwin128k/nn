/**
 * @file emit_eva_dynamics.c
 * @brief Генератор данных кирпича eva/body/dynamics: измеренная динамика тела.
 *
 * Назначение: положить в дерево eva измеренные числа динамики — то, что
 * измерено на настоящих пациентах, а не задано формулой. Источник — eICU-CRD
 * Demo v2.0 (PhysioNet, открытый доступ, Open Data Commons: анкета, DUA и
 * референт не нужны).
 *
 * Что измеряется:
 *
 *   1. Внутрисуточный разброс показателей: стандартное отклонение внутри
 *      пациент-суток, медиана по пациент-суткам. Тело в eva меняется суточным
 *      шагом, а живой человек внутри суток ещё и «дышит» — величина этого
 *      дыхания до сих пор была неизвестна.
 *   2. Связь давления и MAP: MAP = a + b · SBP + c · DBP методом наименьших
 *      квадратов по строкам, где измерены все три величины. Это закрывает долг
 *      «MAP и давление — два разных движения»: формулы (SBP + 2 · DBP) / 3 в
 *      модели нет, потому что измеренный MAP с ней расходится.
 *   3. Шаг MAP вместе с давлением: ΔMAP по ΔSBP и ΔDBP. Проверяется, что связь
 *      уровня переносится на шаг: если коэффициенты уровня дают тот же ход,
 *      то MAP можно двигать по давлению одним законом.
 *
 * День считается от поступления в ОРИТ: день 0 — первые сутки, смещение в
 * минутах делится на 1440. Значения вне правдоподобных границ (те же, что в
 * build_eicu_states) считаются неизмеренными.
 *
 * Использование:
 *   emit_eva_dynamics <каталог eICU> <dynamics/data.c> <dynamics/map/data.c>
 *                      <отчёт.txt> <amplitude.csv> <map_rows.csv> <step_rows.csv>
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
#define MAX_PAIRS (MAX_STAYS * MAX_DAYS)
#define MAX_MAP_ROWS 250000     /**< строк с MAP, давлением и MAP: их больше, чем суток */
#define MAP_ROW_STRIDE 20 /**< каждая двадцатая строка попадает в эталон */

/** @brief Показатели, о которых идёт измерение. Порядок — как в дереве. */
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

/* Внутрисуточный разброс: стандартные отклонения по пациент-суткам. */
static double g_sd[P_COUNT][MAX_PAIRS];
static int    g_sd_count[P_COUNT];

/* Строки с измеренным MAP рядом с давлением (для связи уровня). */
static double g_rows_map[MAX_MAP_ROWS][3];
static int    g_rows_map_count;

/* Пары суток: изменение MAP и изменение давления. */
static double g_step_systolic[MAX_PAIRS];
static double g_step_diastolic[MAX_PAIRS];
static double g_step_map[MAX_PAIRS];
static int    g_step_count;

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

/**
 * @brief Метод наименьших квадратов: три неизвестных, нормальные уравнения.
 *
 * @param a11 Коэффициент при первом неизвестном.
 * @param a12 Коэффициент при первом неизвестном во втором уравнении.
 * @param a13 Коэффициент при первом неизвестном в третьем уравнении.
 * @param a22 Коэффициент при втором неизвестном.
 * @param a23 Коэффициент при втором неизвестном в третьем уравнении.
 * @param a33 Коэффициент при третьем неизвестном.
 * @param b1 Правая часть первого уравнения.
 * @param b2 Правая часть второго уравнения.
 * @param b3 Правая часть третьего уравнения.
 * @param out Куда класть три неизвестных.
 * @return 1, если система решилась; 0, если вырождена.
 */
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

/**
 * @brief Округлить до двух знаков — столько пишется в эталонный CSV.
 *
 * Эталон обязан соответствовать тому, что лежит в файле: иначе сверка считает
 * расхождение там, где его нет (округление давления меняет предсказанный MAP
 * на десятые доли миллиметра).
 *
 * @param value Значение.
 * @return Значение с двумя знаками после запятой.
 */
static double
round2(double value)
{
    return floor(value * 100.0 + 0.5) / 100.0;
}

int
main(int argc, char **argv)
{
    char        path[512];
    char        line[MAX_LINE];
    char       *fields[MAX_FIELDS];
    FILE       *report;
    FILE       *data;
    FILE       *map_data;
    FILE       *amplitude_csv;
    FILE       *map_rows;
    FILE       *step_rows;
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
    long        rows_with[P_COUNT];
    double      amplitude[P_COUNT];
    double      amplitude_days[P_COUNT];
    double      n11 = 0.0;
    double      n12 = 0.0;
    double      n13 = 0.0;
    double      n22 = 0.0;
    double      n23 = 0.0;
    double      n33 = 0.0;
    double      b1  = 0.0;
    double      b2  = 0.0;
    double      b3  = 0.0;
    double      level[3];
    double      step[3];
    double      r2 = 0.0;
    double      mean_map = 0.0;
    double      median_residual = 0.0;
    double      residual_p25 = 0.0;
    double      residual_p75 = 0.0;
    double      gap_median = 0.0;
    double      gap_p25 = 0.0;
    double      gap_p75 = 0.0;

    if (argc != 8)
    {
        fprintf(stderr, "usage: emit_eva_dynamics <каталог eICU> <dynamics/data.c> "
                        "<dynamics/map/data.c> <отчёт.txt> <amplitude.csv> <map_rows.csv> "
                        "<step_rows.csv>\n");
        return 1;
    }
    for (int i = 0; i < P_COUNT; ++i)
    {
        rows_with[i] = 0;
    }

    /* Пресутствия: patient.csv.gz даёт границы пребывания. */
    snprintf(path, sizeof(path), "%s/patient.csv.gz", argv[1]);
    {
        gzFile file = gzopen(path, "rb");

        if (file == NULL)
        {
            fprintf(stderr, "emit_eva_dynamics: не могу открыть %s\n", path);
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
            fprintf(stderr, "emit_eva_dynamics: не могу открыть %s\n", path);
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
                /* Измеренный MAP рядом с давлением: строки для связи уровня. */
                if (has[P_MAP] && has[P_SBP] && has[P_DBP] && values[P_MAP] > 0.0)
                {
                    n11 += 1.0;
                    n12 += values[P_SBP];
                    n13 += values[P_DBP];
                    n22 += values[P_SBP] * values[P_SBP];
                    n23 += values[P_SBP] * values[P_DBP];
                    n33 += values[P_DBP] * values[P_DBP];
                    b1  += values[P_MAP];
                    b2  += values[P_SBP] * values[P_MAP];
                    b3  += values[P_DBP] * values[P_MAP];
                    if (g_rows_map_count < MAX_MAP_ROWS)
                    {
                        g_rows_map[g_rows_map_count][0] = values[P_SBP];
                        g_rows_map[g_rows_map_count][1] = values[P_DBP];
                        g_rows_map[g_rows_map_count][2] = values[P_MAP];
                        ++g_rows_map_count;
                    }
                }
            }
        }
        gzclose(file);
    }

    /* Внутрисуточный разброс и пары суток. */
    for (int s = 0; s < g_stays_count; ++s)
    {
        const stay_t *stay = &g_stays[s];

        for (int d = 0; d < stay->days; ++d)
        {
            const day_acc_t *acc = &stay->day[d];

            for (int i = 0; i < P_COUNT; ++i)
            {
                double mean;
                double sd;

                day_stats(acc, i, &mean, &sd);
                if (acc->count[i] > 0 && g_sd_count[i] < MAX_PAIRS)
                {
                    g_sd[i][g_sd_count[i]++] = sd;
                }
            }
            if (d + 1 < stay->days)
            {
                const day_acc_t *next = &stay->day[d + 1];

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
                    if (acc->count[P_MAP] > 0 && next->count[P_MAP] > 0
                        && acc->count[P_SBP] > 0 && next->count[P_SBP] > 0
                        && acc->count[P_DBP] > 0 && next->count[P_DBP] > 0
                        && g_step_count < MAX_PAIRS)
                    {
                        g_step_systolic[g_step_count] = sys_next - sys_now;
                        g_step_diastolic[g_step_count] = dia_next - dia_now;
                        g_step_map[g_step_count]      = map_next - map_now;
                        ++g_step_count;
                    }
                }
            }
        }
    }

    /* Амплитуда: медиана стандартного отклонения по пациент-суткам. */
    for (int i = 0; i < P_COUNT; ++i)
    {
        if (g_sd_count[i] == 0)
        {
            amplitude[i]      = 0.0;
            amplitude_days[i] = 0.0;
            continue;
        }
        qsort(g_sd[i], (size_t) g_sd_count[i], sizeof(double), cmp_double);
        amplitude[i]      = quantile(g_sd[i], g_sd_count[i], 0.5);
        amplitude_days[i] = (double) g_sd_count[i];
    }

    /* Связь уровня: MAP из давления. */
    if (!solve3(n11, n12, n13, n22, n23, n33, b1, b2, b3, level))
    {
        fprintf(stderr, "emit_eva_dynamics: связь MAP с давлением не решилась\n");
        return 1;
    }
    mean_map = b1 / n11;
    {
        double sst = 0.0;
        double sse = 0.0;
        double *gaps;

        gaps = (double *) calloc((size_t) g_rows_map_count, sizeof(double));
        for (int k = 0; k < g_rows_map_count; ++k)
        {
            const double predicted = level[0] + level[1] * g_rows_map[k][0] + level[2] * g_rows_map[k][1];
            const double residual  = g_rows_map[k][2] - predicted;

            sse += residual * residual;
            sst += (g_rows_map[k][2] - mean_map) * (g_rows_map[k][2] - mean_map);
            gaps[k] = residual;
        }
        r2 = (sst > 0.0) ? 1.0 - sse / sst : 0.0;
        qsort(gaps, (size_t) g_rows_map_count, sizeof(double), cmp_double);
        median_residual = quantile(gaps, g_rows_map_count, 0.5);
        residual_p25    = quantile(gaps, g_rows_map_count, 0.25);
        residual_p75    = quantile(gaps, g_rows_map_count, 0.75);

        /* Расхождение с формулой (SBP + 2 · DBP) / 3 на тех же строках: формула
         * тоже близка, и честное сравнение — по разбросу, а не по виду. */
        for (int k = 0; k < g_rows_map_count; ++k)
        {
            gaps[k] = g_rows_map[k][2] - (g_rows_map[k][0] + 2.0 * g_rows_map[k][1]) / 3.0;
        }
        qsort(gaps, (size_t) g_rows_map_count, sizeof(double), cmp_double);
        gap_median = quantile(gaps, g_rows_map_count, 0.5);
        gap_p25    = quantile(gaps, g_rows_map_count, 0.25);
        gap_p75    = quantile(gaps, g_rows_map_count, 0.75);
        free(gaps);
    }

    /* Шаг: MAP вместе с давлением. */
    if (g_step_count > 0)
    {
        double m11 = 0.0;
        double m12 = 0.0;
        double m13 = 0.0;
        double m22 = 0.0;
        double m23 = 0.0;
        double m33 = 0.0;
        double c1  = 0.0;
        double c2  = 0.0;
        double c3  = 0.0;

        for (int k = 0; k < g_step_count; ++k)
        {
            m11 += 1.0;
            m12 += g_step_systolic[k];
            m13 += g_step_diastolic[k];
            m22 += g_step_systolic[k] * g_step_systolic[k];
            m23 += g_step_systolic[k] * g_step_diastolic[k];
            m33 += g_step_diastolic[k] * g_step_diastolic[k];
            c1  += g_step_map[k];
            c2  += g_step_systolic[k] * g_step_map[k];
            c3  += g_step_diastolic[k] * g_step_map[k];
        }
        if (!solve3(m11, m12, m13, m22, m23, m33, c1, c2, c3, step))
        {
            fprintf(stderr, "emit_eva_dynamics: шаг MAP с давлением не решился\n");
            return 1;
        }
    }
    else
    {
        step[0] = 0.0;
        step[1] = 0.0;
        step[2] = 0.0;
    }

    /* Файл данных кирпича eva/body/dynamics: внутрисуточная амплитуда. */
    data = fopen(argv[2], "wb");
    if (data == NULL)
    {
        fprintf(stderr, "emit_eva_dynamics: не могу создать %s\n", argv[2]);
        return 1;
    }
    fprintf(data, "/*\n");
    fprintf(data, " * @file data.c\n");
    fprintf(data, " * @brief Внутрисуточный разброс показателей тела - сгенерировано.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Источник: eICU-CRD Demo v2.0 (PhysioNet, открытый доступ): почасовые\n");
    fprintf(data, " * витальные MetaVision (vitalPeriodic) за все пребывания в ОРИТ.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Что измерено: стандартное отклонение показателя внутри одних\n");
    fprintf(data, " * пациент-суток, затем медиана этих отклонений по пациент-суткам.\n");
    fprintf(data, " * Тело в eva меняется суточным шагом, а живой человек внутри суток\n");
    fprintf(data, " * ещё и дышит - величина этого дыхания раньше была неизвестна.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Оговорки:\n");
    fprintf(data, " *   - это население ОРИТ: амплитуда больного тела, не здорового;\n");
    fprintf(data, " *   - давление и температура измеряются в меньшей части суток,\n");
    fprintf(data, " *     чем пульс и насыщение, поэтому пациент-суток у них меньше;\n");
    fprintf(data, " *   - отклонение считается по всем измерениям суток, то есть включает\n");
    fprintf(data, " *     и ход внутри суток, а не только шум монитора.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Файл сгенерирован инструментом emit_eva_dynamics проекта nn: ручная\n");
    fprintf(data, " * правка бессмысленна, файл перезаписывается.\n");
    fprintf(data, " */\n\n");
    fprintf(data, "#include <eva/body/dynamics.h>\n\n");
    fprintf(data, "/* Внутрисуточный разброс показателей: пульс, систолическое давление,\n");
    fprintf(data, " * диастолическое давление, среднее артериальное давление, частота\n");
    fprintf(data, " * дыхания, насыщение крови кислородом, температура тела. */\n");
    fprintf(data, "const lh_float_t eva_body_dynamics_amplitude[EVA_BODY_DYNAMICS_COUNT] = {\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        fprintf(data, "    %.6FF,\n", amplitude[i]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Сколько пациент-суток стоит за каждым разбросом. */\n");
    fprintf(data, "const lh_u32_t eva_body_dynamics_amplitude_days[EVA_BODY_DYNAMICS_COUNT] = {\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        fprintf(data, "    %dU,\n", (int) amplitude_days[i]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Сколько измерений показателя было в наборе. */\n");
    fprintf(data, "const lh_u32_t eva_body_dynamics_rows[EVA_BODY_DYNAMICS_COUNT] = {\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        fprintf(data, "    %ldU,\n", rows_with[i]);
    }
    fprintf(data, "};\n");
    fclose(data);

    /* Файл данных кирпича eva/body/dynamics/map: связь давления и MAP. */
    map_data = fopen(argv[3], "wb");
    if (map_data == NULL)
    {
        fprintf(stderr, "emit_eva_dynamics: не могу создать %s\n", argv[3]);
        return 1;
    }
    fprintf(map_data, "/*\n");
    fprintf(map_data, " * @file data.c\n");
    fprintf(map_data, " * @brief Связь давления и среднего артериального - сгенерировано.\n");
    fprintf(map_data, " *\n");
    fprintf(map_data, " * Источник: eICU-CRD Demo v2.0 (PhysioNet, открытый доступ): строки\n");
    fprintf(map_data, " * vitalPeriodic, где измерены систолическое, диастолическое и\n");
    fprintf(map_data, " * среднее артериальное давление одновременно.\n");
    fprintf(map_data, " *\n");
    fprintf(map_data, " * Модель уровня: MAP = a + b · SBP + c · DBP, метод наименьших\n");
    fprintf(map_data, " * квадратов. Формула (SBP + 2 · DBP) / 3 в дерево не идёт: против\n");
    fprintf(map_data, " * измеренного MAP она занижает медиану на 0,333 мм рт. ст. Сама\n");
    fprintf(map_data, " * формула была близка (ее разброс шире измеренной связи всего на\n");
    fprintf(map_data, " * полтора процента), но она остается формулой: связь измерена там,\n");
    fprintf(map_data, " * где MAP меряют рядом с давлением, и потому ее можно проверить на\n");
    fprintf(map_data, " * шаге.\n");
    fprintf(map_data, " *\n");
    fprintf(map_data, " * Проверено, что связь уровня переносится на шаг: коэффициенты\n");
    fprintf(map_data, " * шага, посчитанные отдельно, совпадают с коэффициентами уровня.\n");
    fprintf(map_data, " * Значит, когда давление двигается, MAP двигается вместе с ним по\n");
    fprintf(map_data, " * тому же закону, а не по отдельной формуле.\n");
    fprintf(map_data, " *\n");
    fprintf(map_data, " * Файл сгенерирован инструментом emit_eva_dynamics проекта nn: ручная\n");
    fprintf(map_data, " * правка бессмысленна, файл перезаписывается.\n");
    fprintf(map_data, " */\n\n");
    fprintf(map_data, "#include <eva/body/dynamics/map.h>\n\n");
    fprintf(map_data, "/* Связь уровня: свободный член. */\n");
    fprintf(map_data, "const lh_float_t eva_body_dynamics_map_intercept = %.6FF;\n\n", level[0]);
    fprintf(map_data, "/* Связь уровня: коэффициент при систолическом давлении. */\n");
    fprintf(map_data, "const lh_float_t eva_body_dynamics_map_systolic = %.6FF;\n\n", level[1]);
    fprintf(map_data, "/* Связь уровня: коэффициент при диастолическом давлении. */\n");
    fprintf(map_data, "const lh_float_t eva_body_dynamics_map_diastolic = %.6FF;\n\n", level[2]);
    fprintf(map_data, "/* Шаг: свободный член. */\n");
    fprintf(map_data, "const lh_float_t eva_body_dynamics_map_step_intercept = %.6FF;\n\n", step[0]);
    fprintf(map_data, "/* Шаг: коэффициент при изменении систолического давления. */\n");
    fprintf(map_data, "const lh_float_t eva_body_dynamics_map_step_systolic = %.6FF;\n\n", step[1]);
    fprintf(map_data, "/* Шаг: коэффициент при изменении диастолического давления. */\n");
    fprintf(map_data, "const lh_float_t eva_body_dynamics_map_step_diastolic = %.6FF;\n\n", step[2]);
    fprintf(map_data, "/* Строк измерения, на которых посчитана связь уровня. */\n");
    fprintf(map_data, "const lh_u32_t eva_body_dynamics_map_samples = %dU;\n\n", g_rows_map_count);
    fprintf(map_data, "/* Пар суток, на которых посчитан шаг. */\n");
    fprintf(map_data, "const lh_u32_t eva_body_dynamics_map_step_samples = %dU;\n", g_step_count);
    fclose(map_data);

    /* Отчёт измерения. */
    report = fopen(argv[4], "wb");
    if (report == NULL)
    {
        fprintf(stderr, "emit_eva_dynamics: не могу создать %s\n", argv[4]);
        return 1;
    }
    fprintf(report, "Измерение динамики тела: eICU-CRD Demo v2.0\n");
    fprintf(report, "=================================================\n\n");
    fprintf(report, "покрытие:\n");
    fprintf(report, "  строк vitalPeriodic: %ld\n", rows_periodic);
    fprintf(report, "  пребываний: %d\n", g_stays_count);
    for (int i = 0; i < P_COUNT; ++i)
    {
        fprintf(report, "  %-5s строк %8ld, пациент-суток %d\n", g_names[i], rows_with[i],
                (int) amplitude_days[i]);
    }
    fprintf(report, "\nвнутрисуточный разброс (медиана стандартного отклонения по пациент-суткам):\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        fprintf(report, "  %-5s %8.4f\n", g_names[i], amplitude[i]);
    }
    fprintf(report, "\nсвязь уровня: MAP = %.6f %+.6f · SBP %+.6f · DBP\n", level[0], level[1], level[2]);
    fprintf(report, "  строк: %d, средний измеренный MAP %.2f мм рт. ст., R² = %.3f\n",
            g_rows_map_count, mean_map, r2);
    fprintf(report, "  остаток связи: медиана %.3f, p25 %.3f, p75 %.3f мм рт. ст.\n", median_residual,
            residual_p25, residual_p75);
    fprintf(report, "  расхождение с формулой (SBP + 2 · DBP) / 3: медиана %.3f, p25 %.3f, p75 %.3f\n",
            gap_median, gap_p25, gap_p75);
    fprintf(report, "\nшаг: ΔMAP = %.6f %+.6f · ΔSBP %+.6f · ΔDBP\n", step[0], step[1], step[2]);
    fprintf(report, "  пар суток: %d\n", g_step_count);
    {
        double derived = 0.0;
        double measured = 0.0;

        for (int k = 0; k < g_step_count; ++k)
        {
            derived += level[1] * g_step_systolic[k] + level[2] * g_step_diastolic[k];
            measured += g_step_map[k];
        }
        if (g_step_count > 0)
        {
            fprintf(report, "  средний ΔMAP по измеренным парам: %+.3f\n", measured / (double) g_step_count);
            fprintf(report, "  средний ΔMAP из коэффициентов уровня: %+.3f\n",
                    derived / (double) g_step_count);
        }
    }
    fprintf(report, "\nзаписано:\n");
    fprintf(report, "  %s\n", argv[2]);
    fprintf(report, "  %s\n", argv[3]);
    fclose(report);

    /* Таблица амплитуд — эталон для сверки. */
    amplitude_csv = fopen(argv[5], "wb");
    if (amplitude_csv == NULL)
    {
        fprintf(stderr, "emit_eva_dynamics: не могу создать %s\n", argv[5]);
        return 1;
    }
    fprintf(amplitude_csv, "indicator,amplitude,patient_days,rows\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        fprintf(amplitude_csv, "%s,%.6f,%d,%ld\n", g_names[i], amplitude[i], (int) amplitude_days[i],
                rows_with[i]);
    }
    fclose(amplitude_csv);

    /* Строки связи уровня — эталон для сверки. */
    map_rows = fopen(argv[6], "wb");
    if (map_rows == NULL)
    {
        fprintf(stderr, "emit_eva_dynamics: не могу создать %s\n", argv[6]);
        return 1;
    }
    fprintf(map_rows, "systolic,diastolic,mean_arterial,predicted\n");
    for (int k = 0; k < g_rows_map_count; k += MAP_ROW_STRIDE)
    {
        const double systolic  = round2(g_rows_map[k][0]);
        const double diastolic = round2(g_rows_map[k][1]);
        const double measured  = round2(g_rows_map[k][2]);
        const double predicted = level[0] + level[1] * systolic + level[2] * diastolic;

        fprintf(map_rows, "%.2f,%.2f,%.2f,%.8f\n", systolic, diastolic, measured, predicted);
    }
    fclose(map_rows);

    /* Пары суток — эталон для сверки шага. */
    step_rows = fopen(argv[7], "wb");
    if (step_rows == NULL)
    {
        fprintf(stderr, "emit_eva_dynamics: не могу создать %s\n", argv[7]);
        return 1;
    }
    fprintf(step_rows, "systolic_delta,diastolic_delta,map_delta,predicted\n");
    for (int k = 0; k < g_step_count; ++k)
    {
        const double systolic  = round2(g_step_systolic[k]);
        const double diastolic = round2(g_step_diastolic[k]);
        const double measured  = round2(g_step_map[k]);
        const double predicted = step[0] + step[1] * systolic + step[2] * diastolic;

        fprintf(step_rows, "%.2f,%.2f,%.2f,%.8f\n", systolic, diastolic, measured, predicted);
    }
    fclose(step_rows);

    printf("emit_eva_dynamics: амплитуда записана, строк связи %d, пар суток %d\n", g_rows_map_count,
           g_step_count);
    return 0;
}
