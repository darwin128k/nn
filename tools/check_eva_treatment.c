/**
 * @file check_eva_treatment.c
 * @brief Измерение: что лечение делает с телом.
 *
 * Читает CSV дневных состояний тела (build_mimic_states) и отвечает на
 * четыре вопроса числами:
 *
 *   1. Правило eva против клинического критерия: где правило срабатывает,
 *      где не срабатывает и на сколько дней оно сдвинуто.
 *   2. Группы по времени антибиотика относительно дня начала: сколько
 *      пациентов, сколько умерло, как сдвинулись органы за сутки.
 *   3. Траектория по относительным дням от дня начала (rel 0 = день начала):
 *      медиана балла SOFA-4 и полной SOFA в каждой группе.
 *   4. Разрешение: первый день после начала, когда балл снова ниже двух, и
 *      сколько это заняло дней; с разбивкой по полосам тяжести в день начала.
 *
 * Метод и его оговорки (те же, что в отчёте):
 *   - день пребывания отсчитывается от поступления в ОРИТ, значение дня -
 *     последнее измеренное за день;
 *   - день без единого измеренного компонента не считается измеренным: он не
 *     идёт ни в траекторию, ни в определение разрешения, иначе день без
 *     измерений выглядел бы как выздоровление;
 *   - антибиотик назначается не случайно: чем тяжелее больной, тем раньше
 *     лечат. Разница групп не есть эффект лечения сама по себе; измеряется
 *     сдвиг внутри пациента, а группы сравниваются как они есть, внутри
 *     полос тяжести.
 *
 * Запуск: check_eva_treatment <состояния.csv> [пациенты.csv] [сводка.csv]
 */

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/sofa.h"

#define MAX_LINE 65536
#define MAX_FIELDS 256

#define IND_PLATELETS 0
#define IND_BILIRUBIN 1
#define IND_CREATININE 2
#define IND_MAP 3
#define N_ORGAN 4

/* Что меряем в каждой ячейке (полоса тяжести x группа лечения). Кирпич eva
 * берёт из этих чисел распределения, поэтому меряются не только медианы. */
#define M_ABX_AFTER_ONSET 0
#define M_ABX_AFTER_CULTURE 1
#define M_RULE_DAYS 2
#define M_FULL_DAYS 3
#define M_SHIFT_RULE_PLT 4
#define M_SHIFT_RULE_BIL 5
#define M_SHIFT_RULE_CRE 6
#define M_SHIFT_RULE_MAP 7
#define M_SHIFT_CLIN_PLT 8
#define M_SHIFT_CLIN_BIL 9
#define M_SHIFT_CLIN_CRE 10
#define M_SHIFT_CLIN_MAP 11
/* Движение тела за сутки по всем парам дней пребывания: не только сутки после
 * дня начала, а весь ход пребывания. Пар сравниваются внутри пациента. */
#define M_PAIR_PLT 12
#define M_PAIR_BIL 13
#define M_PAIR_CRE 14
#define M_PAIR_MAP 15
/* Те же пары, разделённые по отношению к первому антибиотику: пары дней до
 * него и пары дней после него. Сравнение внутри одного пациента: разница
 * между пациентами (тяжесть, возраст) в него не входит. */
#define M_PRE_PLT 16
#define M_PRE_BIL 17
#define M_PRE_CRE 18
#define M_PRE_MAP 19
#define M_POST_PLT 20
#define M_POST_BIL 21
#define M_POST_CRE 22
#define M_POST_MAP 23
#define N_METRIC 24

static const char *const g_metric_names[N_METRIC] = {
    "abx_after_onset_h", "abx_after_culture_h", "rule_days_to_resolve",
    "full_days_to_resolve", "shift_rule_platelets", "shift_rule_bilirubin",
    "shift_rule_creatinine", "shift_rule_map", "shift_clin_platelets",
    "shift_clin_bilirubin", "shift_clin_creatinine", "shift_clin_map",
    "pair_platelets", "pair_bilirubin", "pair_creatinine", "pair_map",
    "pre_platelets", "pre_bilirubin", "pre_creatinine", "pre_map",
    "post_platelets", "post_bilirubin", "post_creatinine", "post_map",
};

#define REL_MIN (-3)
#define REL_MAX 14
#define REL_COUNT (REL_MAX - REL_MIN + 1)

#define N_GROUPS 3
#define GROUP_ONSET 0
#define GROUP_LATER 1
#define GROUP_NONE 2

#define N_BANDS 3
#define BAND_ALL 3
#define BAND_SLOTS (N_BANDS + 1)

#define SMALL_SAMPLE 1000

static const char *const g_organ_names[N_ORGAN] = {
    "тромбоциты", "билирубин", "креатинин", "MAP",
};

static const char *const g_group_names[N_GROUPS] = {
    "в день начала", "позже", "нет антибиотика",
};

static const char *const g_band_names[N_BANDS] = {
    "2-3 балла", "4-6 баллов", "7 и больше",
};

typedef struct patient
{
    long long caseid;
    int       age;
    int       male;
    double    icu_hours;
    double    abx_hours;   /* -1, если антибиотика не было */
    double    micro_hours; /* -1, если посева нет */
    int       died_hosp;
    int       died_icu;
    int       n_days;
    int       cap_days;

    int    *day_sofa;      /* балл SOFA-4 */
    int    *day_sofa_n;    /* сколько компонентов измерено в день */
    int    *day_full_sofa; /* полный балл SOFA */
    int    *day_full_n;    /* сколько компонентов измерено в день */
    double (*day_organ)[N_ORGAN];
    int    (*day_organ_measured)[N_ORGAN];
    double *day_gcs;
    int    *day_gcs_measured;
    double *day_pao2;
    int    *day_pao2_measured;
    double *day_fio2;
    int    *day_fio2_measured;
    double *day_urine;
    int    *day_urine_measured;
    int    *day_vaso;
    /* Дозы вазопрессоров за день: балл ССС зависит от дозы (nn/src/sofa.h). */
    double *day_norepi;
    double *day_dopamine;
    double *day_epinephrine;
    int    *day_dobutamine;
    int    *day_other_vaso;
    int    *day_vent;

    int onset_day;       /* первый день с SOFA-4 не ниже 2 (правило eva) */
    int onset_full_day;  /* первый день с полным баллом не ниже 2 (клиника) */
    int max_sofa;
    int max_full_sofa;
    int resolve_day;      /* первый измеренный день после onset_day с SOFA-4 < 2 */
    int resolve_full_day; /* первый измеренный день после onset_full_day с полным < 2 */
    int band;             /* полоса тяжести в день начала; -1 если дня начала нет */
    int group;            /* группа лечения; -1 если не в клинической когорте */
} patient_t;

static patient_t *g_patients;
static int        g_patient_count;
static int        g_patient_cap;

static int   *g_hash;
static size_t g_hash_cap;
static size_t g_hash_count;

/* ------------------------------------------------------------------ */
/* Хеш-индекс пациентов: на полном MIMIC-IV пребываний десятки тысяч,  */
/* линейный поиск по каждой строке состояний недопустим.              */
/* ------------------------------------------------------------------ */

static size_t
hash_key(long long caseid)
{
    uint64_t x = (uint64_t) caseid * 0x9e3779b97f4a7c15ULL;

    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return (size_t) x;
}

static void
hash_init(size_t cap)
{
    g_hash_cap = cap;
    g_hash     = malloc(sizeof(int) * cap);
    for (size_t i = 0; i < cap; ++i)
    {
        g_hash[i] = -1;
    }
    g_hash_count = 0;
}

static void
hash_grow(void)
{
    const size_t old_cap = g_hash_cap;
    int         *old     = g_hash;

    g_hash_cap = old_cap * 2;
    g_hash     = malloc(sizeof(int) * g_hash_cap);
    for (size_t i = 0; i < g_hash_cap; ++i)
    {
        g_hash[i] = -1;
    }
    g_hash_count = 0;
    for (size_t i = 0; i < old_cap; ++i)
    {
        if (old[i] < 0)
        {
            continue;
        }
        size_t pos = hash_key(g_patients[old[i]].caseid) & (g_hash_cap - 1);
        while (g_hash[pos] >= 0)
        {
            pos = (pos + 1) & (g_hash_cap - 1);
        }
        g_hash[pos] = old[i];
        ++g_hash_count;
    }
    free(old);
}

static int
patient_get_index(long long caseid)
{
    if (g_hash == NULL)
    {
        hash_init(1024);
    }

    size_t pos = hash_key(caseid) & (g_hash_cap - 1);
    while (g_hash[pos] >= 0)
    {
        const int idx = g_hash[pos];
        if (g_patients[idx].caseid == caseid)
        {
            return idx;
        }
        pos = (pos + 1) & (g_hash_cap - 1);
    }

    if (g_patient_count >= g_patient_cap)
    {
        g_patient_cap = (g_patient_cap == 0) ? 256 : g_patient_cap * 2;
        g_patients    = realloc(g_patients, sizeof(patient_t) * (size_t) g_patient_cap);
    }

    patient_t *p = &g_patients[g_patient_count];
    memset(p, 0, sizeof(*p));
    p->caseid          = caseid;
    p->abx_hours       = -1.0;
    p->micro_hours     = -1.0;
    p->onset_day       = -1;
    p->onset_full_day  = -1;
    p->resolve_day     = -1;
    p->resolve_full_day = -1;
    p->band            = -1;
    p->group           = -1;

    const int idx = g_patient_count++;
    g_hash[pos]   = idx;
    ++g_hash_count;
    if (g_hash_count * 2 > g_hash_cap)
    {
        hash_grow();
    }
    return idx;
}

/**
 * @brief Есть ли у пребывания инфекция.
 *
 * Инфекция — это лечение антибиотиком или положительный посев. Только посев
 * брать нельзя: в eICU-CRD Demo посевов 341 строка на 2 520 коек (30 пребываний
 * с положительным посевом), и когорта из 26 человек не меряет ничего. Правило
 * то же, что и в определении сепсиса: подозрение на инфекцию плюс балл SOFA.
 */
static int
has_infection(const patient_t *p)
{
    return (p->abx_hours >= 0.0 || p->micro_hours >= 0.0) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* Память пациента: дневные ряды растут по мере надобности.            */
/* ------------------------------------------------------------------ */

static void
patient_ensure_days(patient_t *p, int need)
{
    if (need <= p->cap_days)
    {
        return;
    }

    const int old = p->cap_days;
    int       cap = (old == 0) ? 16 : old * 2;
    while (cap < need)
    {
        cap *= 2;
    }

    p->day_sofa           = realloc(p->day_sofa, sizeof(int) * (size_t) cap);
    p->day_sofa_n         = realloc(p->day_sofa_n, sizeof(int) * (size_t) cap);
    p->day_full_sofa      = realloc(p->day_full_sofa, sizeof(int) * (size_t) cap);
    p->day_full_n         = realloc(p->day_full_n, sizeof(int) * (size_t) cap);
    p->day_organ = realloc(p->day_organ, sizeof(*p->day_organ) * (size_t) cap);
    p->day_organ_measured =
        realloc(p->day_organ_measured, sizeof(*p->day_organ_measured) * (size_t) cap);
    p->day_gcs            = realloc(p->day_gcs, sizeof(double) * (size_t) cap);
    p->day_gcs_measured   = realloc(p->day_gcs_measured, sizeof(int) * (size_t) cap);
    p->day_pao2           = realloc(p->day_pao2, sizeof(double) * (size_t) cap);
    p->day_pao2_measured  = realloc(p->day_pao2_measured, sizeof(int) * (size_t) cap);
    p->day_fio2           = realloc(p->day_fio2, sizeof(double) * (size_t) cap);
    p->day_fio2_measured  = realloc(p->day_fio2_measured, sizeof(int) * (size_t) cap);
    p->day_urine          = realloc(p->day_urine, sizeof(double) * (size_t) cap);
    p->day_urine_measured = realloc(p->day_urine_measured, sizeof(int) * (size_t) cap);
    p->day_vaso           = realloc(p->day_vaso, sizeof(int) * (size_t) cap);
    p->day_norepi         = realloc(p->day_norepi, sizeof(double) * (size_t) cap);
    p->day_dopamine       = realloc(p->day_dopamine, sizeof(double) * (size_t) cap);
    p->day_epinephrine    = realloc(p->day_epinephrine, sizeof(double) * (size_t) cap);
    p->day_dobutamine     = realloc(p->day_dobutamine, sizeof(int) * (size_t) cap);
    p->day_other_vaso     = realloc(p->day_other_vaso, sizeof(int) * (size_t) cap);
    p->day_vent           = realloc(p->day_vent, sizeof(int) * (size_t) cap);

    memset(p->day_sofa + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_sofa_n + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_full_sofa + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_full_n + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_organ + old, 0, sizeof(*p->day_organ) * (size_t) (cap - old));
    memset(p->day_organ_measured + old, 0,
           sizeof(*p->day_organ_measured) * (size_t) (cap - old));
    memset(p->day_gcs + old, 0, sizeof(double) * (size_t) (cap - old));
    memset(p->day_gcs_measured + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_pao2 + old, 0, sizeof(double) * (size_t) (cap - old));
    memset(p->day_pao2_measured + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_fio2 + old, 0, sizeof(double) * (size_t) (cap - old));
    memset(p->day_fio2_measured + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_urine + old, 0, sizeof(double) * (size_t) (cap - old));
    memset(p->day_urine_measured + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_vaso + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_norepi + old, 0, sizeof(double) * (size_t) (cap - old));
    memset(p->day_dopamine + old, 0, sizeof(double) * (size_t) (cap - old));
    memset(p->day_epinephrine + old, 0, sizeof(double) * (size_t) (cap - old));
    memset(p->day_dobutamine + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_other_vaso + old, 0, sizeof(int) * (size_t) (cap - old));
    memset(p->day_vent + old, 0, sizeof(int) * (size_t) (cap - old));

    p->cap_days = cap;
}

/* ------------------------------------------------------------------ */
/* Разбор CSV.                                                         */
/* ------------------------------------------------------------------ */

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
            while (*src != '\0' && *src != ',')
            {
                ++src;
            }
            if (*src == ',')
            {
                ++src;
            }
            p = src;
            continue;
        }

        fields[count++] = p;
        while (*p != '\0' && *p != ',')
        {
            ++p;
        }
        if (*p == ',')
        {
            *p = '\0';
            ++p;
        }
    }
    return count;
}

static int
column_index(char **fields, int count, const char *name)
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

/**
 * @brief Индекс столбца по первому из имён, которое есть.
 *
 * Один и тот же расчёт идёт по двум наборам, и называются они по-разному:
 * MIMIC-IV даёт «Platelets», «Creatinine», «died_hosp», eICU — «platelets»,
 * «creatinine_umol», «in_hospital_death». Значения в обеих схемах приведены к
 * единицам nn (креатинин в мкмоль/л, билирубин в мкмоль/л), поэтому пересчёта
 * значений не требуется — только имена столбцов.
 */
static int
column_index_any(char **fields, int count, ...)
{
    va_list args;
    const char *name;
    int found;

    va_start(args, count);
    found = -1;
    while ((name = va_arg(args, const char *)) != 0)
    {
        found = column_index(fields, count, name);
        if (found >= 0)
        {
            break;
        }
    }
    va_end(args);
    return found;
}

static double
field_double(char **fields, int count, int index)
{
    if (index < 0 || index >= count || fields[index][0] == '\0')
    {
        return 0.0;
    }
    return atof(fields[index]);
}

static int
field_int(char **fields, int count, int index)
{
    if (index < 0 || index >= count || fields[index][0] == '\0')
    {
        return 0;
    }
    return atoi(fields[index]);
}

/* ------------------------------------------------------------------ */
/* Баллы дня.                                                         */
/* ------------------------------------------------------------------ */

/* Балл SOFA-4 дня: как в eva (nn/src/sofa.h). Неизмеренный компонент в балл
 * не идёт, но считается измеренным или нет - отдельно: день без измерений
 * не должен выглядеть как день с нулевым баллом. */
static int
sofa_of_day(const patient_t *p, int day, int *measured)
{
    int n = 0;

    for (int o = 0; o < N_ORGAN; ++o)
    {
        if (p->day_organ_measured[day][o] != 0)
        {
            ++n;
        }
    }
    *measured = n;
    if (n == 0)
    {
        return 0;
    }

    int score = 0;
    if (p->day_organ_measured[day][IND_PLATELETS] != 0)
    {
        score += sofa_grade_coagulation(p->day_organ[day][IND_PLATELETS]);
    }
    if (p->day_organ_measured[day][IND_BILIRUBIN] != 0)
    {
        score += sofa_grade_liver(p->day_organ[day][IND_BILIRUBIN]);
    }
    if (p->day_organ_measured[day][IND_CREATININE] != 0)
    {
        score += sofa_grade_renal(p->day_organ[day][IND_CREATININE]);
    }
    if (p->day_organ_measured[day][IND_MAP] != 0)
    {
        score += sofa_grade_cardiovascular(p->day_organ[day][IND_MAP]);
    }
    return score;
}

/* Полный балл SOFA (шесть компонентов): дыхание, коагуляция, печень,
 * сердечно-сосудистая, нервная система, почки. Пороги - в nn/src/sofa.h, одно
 * место на все инструменты (Vincent et al., Intensive Care Med 1996). Компонент,
 * который не измерен, в балл не идёт. Вазопрессор: доза восстанавливается из
 * скорости введения (мкг/кг/мин), балл ССС считается по опубликованной
 * таблице; для вазопресина и фенилэфрина доз в таблице нет - они считаются
 * как 2 балла. */
static int
full_sofa_of_day(const patient_t *p, int day, int *measured)
{
    int n     = 0;
    int score = 0;

    /* Дыхание: PaO₂/FiO₂, с учётом респираторной поддержки. */
    if (p->day_pao2_measured[day] != 0 && p->day_fio2_measured[day] != 0 &&
        p->day_fio2[day] > 0.0)
    {
        ++n;
        score += sofa_grade_respiratory(p->day_pao2[day], p->day_fio2[day], p->day_vent[day]);
    }
    /* Свёртывание. */
    if (p->day_organ_measured[day][IND_PLATELETS] != 0)
    {
        ++n;
        score += sofa_grade_coagulation(p->day_organ[day][IND_PLATELETS]);
    }
    /* Печень. */
    if (p->day_organ_measured[day][IND_BILIRUBIN] != 0)
    {
        ++n;
        score += sofa_grade_liver(p->day_organ[day][IND_BILIRUBIN]);
    }
    /* Сердечно-сосудистая: MAP и дозы вазопрессоров. */
    {
        const int has_vaso = (p->day_norepi[day] > 0.0) || (p->day_dopamine[day] > 0.0) ||
                             (p->day_epinephrine[day] > 0.0) || (p->day_dobutamine[day] != 0) ||
                             (p->day_other_vaso[day] != 0);
        if (p->day_organ_measured[day][IND_MAP] != 0 || has_vaso)
        {
            ++n;
            const double map = (p->day_organ_measured[day][IND_MAP] != 0)
                                   ? p->day_organ[day][IND_MAP]
                                   : 70.0;
            score += sofa_grade_cardiovascular_full(map, p->day_norepi[day], p->day_dopamine[day],
                                                    p->day_epinephrine[day],
                                                    p->day_dobutamine[day], p->day_other_vaso[day]);
        }
    }
    /* Нервная система. */
    if (p->day_gcs_measured[day] != 0)
    {
        ++n;
        score += sofa_grade_cns(p->day_gcs[day]);
    }
    /* Почки: худший из креатинина и диуреза. */
    {
        const int has_cre = (p->day_organ_measured[day][IND_CREATININE] != 0);
        const int has_urine = (p->day_urine_measured[day] != 0);
        if (has_cre || has_urine)
        {
            ++n;
            if (has_cre && has_urine)
            {
                score += sofa_grade_renal_full(p->day_organ[day][IND_CREATININE],
                                               p->day_urine[day]);
            }
            else if (has_cre)
            {
                score += sofa_grade_renal(p->day_organ[day][IND_CREATININE]);
            }
            else
            {
                score += sofa_grade_renal_full(0.0, p->day_urine[day]);
            }
        }
    }

    *measured = n;
    return score;
}

/* ------------------------------------------------------------------ */
/* Медиана и накопление.                                               */
/* ------------------------------------------------------------------ */

static int
compare_double(const void *a, const void *b)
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

static double
median(double *values, int count)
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
    return 0.5 * (values[count / 2 - 1] + values[count / 2]);
}

/* Перцентиль: линейная интерполяция по отсортированному ряду (q в 0…1). */
static double
percentile(double *values, int count, double q)
{
    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), compare_double);
    if (count == 1)
    {
        return values[0];
    }
    const double pos = q * (double) (count - 1);
    const int    lo  = (int) pos;
    const int    hi  = (lo + 1 < count) ? lo + 1 : lo;
    const double frac = pos - (double) lo;
    return values[lo] + frac * (values[hi] - values[lo]);
}

/* 95 % интервал Уилсона для доли. На малых выборках, где deaths = 1…3,
 * обычный нормальный интервал выходит за границы, а Уилсон не выходит. */
static void
wilson95(int successes, long trials, double *low, double *high)
{
    if (trials <= 0)
    {
        *low  = 0.0;
        *high = 0.0;
        return;
    }
    const double z = 1.959963984540054;
    const double n = (double) trials;
    const double p = (double) successes / n;
    const double d = 1.0 + z * z / n;
    const double c = p + z * z / (2.0 * n);
    const double h = z * sqrt((p * (1.0 - p) + z * z / (4.0 * n)) / n);

    *low  = (c - h) / d;
    *high = (c + h) / d;
}

typedef struct series
{
    double *v[N_GROUPS][REL_COUNT];
    int     n[N_GROUPS][REL_COUNT];
    int     cap[N_GROUPS][REL_COUNT];
} series_t;

static void
series_add(series_t *s, int g, int rel, double value)
{
    const int idx = rel - REL_MIN;

    if (idx < 0 || idx >= REL_COUNT)
    {
        return;
    }
    if (s->n[g][idx] >= s->cap[g][idx])
    {
        s->cap[g][idx] = (s->cap[g][idx] == 0) ? 16 : s->cap[g][idx] * 2;
        s->v[g][idx] =
            realloc(s->v[g][idx], sizeof(double) * (size_t) s->cap[g][idx]);
    }
    s->v[g][idx][s->n[g][idx]++] = value;
}

static int
series_count(const series_t *s, int g, int rel)
{
    const int idx = rel - REL_MIN;

    if (idx < 0 || idx >= REL_COUNT)
    {
        return 0;
    }
    return s->n[g][idx];
}

static double
series_median(series_t *s, int g, int rel)
{
    const int idx = rel - REL_MIN;

    if (idx < 0 || idx >= REL_COUNT || s->n[g][idx] == 0)
    {
        return 0.0;
    }
    return median(s->v[g][idx], s->n[g][idx]);
}

/* Ячейка: одна полоса тяжести в одной группе. */
typedef struct cell
{
    int     n;
    int     died;
    long    icu_days; /* суток в ОРИТ под риском: сумма по пребываниям ячейки */
    int     died_icu; /* умерли в ОРИТ */
    int     rule_denom;  /* сколько пациентов с началом по правилу */
    int     rule_resolved;
    int     full_denom;
    int     full_resolved;
    double *components;  /* сколько компонентов измерено в день начала */
    int     components_n;
    int     components_cap;
    double *v[N_METRIC];
    int     n_metric[N_METRIC];
    int     cap_metric[N_METRIC];
} cell_t;

static void
cell_add_double(double **values, int *n, int *cap, double value)
{
    if (*n >= *cap)
    {
        *cap = (*cap == 0) ? 32 : *cap * 2;
        *values = realloc(*values, sizeof(double) * (size_t) *cap);
    }
    (*values)[(*n)++] = value;
}

static void
cell_add_metric(cell_t *c, int metric, double value)
{
    if (c->n_metric[metric] >= c->cap_metric[metric])
    {
        c->cap_metric[metric] = (c->cap_metric[metric] == 0) ? 32 : c->cap_metric[metric] * 2;
        c->v[metric] =
            realloc(c->v[metric], sizeof(double) * (size_t) c->cap_metric[metric]);
    }
    c->v[metric][c->n_metric[metric]++] = value;
}

/* Ячейка: пациент в когорте - счётчики и разрешение. */
static void
cell_take(cell_t *c, const patient_t *p)
{
    c->n++;
    c->died += p->died_hosp;
    c->icu_days += (long) p->n_days;
    c->died_icu += p->died_icu;

    if (p->onset_day >= 0)
    {
        c->rule_denom++;
        if (p->resolve_day >= 0)
        {
            c->rule_resolved++;
        }
    }
    if (p->onset_full_day >= 0)
    {
        c->full_denom++;
        if (p->resolve_full_day >= 0)
        {
            c->full_resolved++;
        }
    }
    if (p->onset_full_day >= 0 && p->onset_full_day < p->n_days)
    {
        cell_add_double(&c->components, &c->components_n, &c->components_cap,
                        (double) p->day_full_n[p->onset_full_day]);
    }
}

/* Ячейка: движение тела за сутки по всем парам дней пребывания.
 *
 * Пара - два соседних дня, в которых показатель измерен в обоих. Пары внутри
 * одного пациента: разница между пациентами (тяжесть, возраст) в них не
 * входит, поэтому их можно сравнивать между группами лечения.
 *
 * Отдельно пары до первого антибиотика и пары после него. Пара, в которую
 * попал день начала антибиотика, не идёт ни туда, ни сюда: она смешивает день
 * без лечения с днём с лечением. */
static void
cell_take_pairs(cell_t *c, const patient_t *p)
{
    const int abx_day = (p->abx_hours >= 0.0) ? (int) (p->abx_hours / 24.0) : -1;

    for (int d = 0; d + 1 < p->n_days; ++d)
    {
        for (int o = 0; o < N_ORGAN; ++o)
        {
            if (p->day_organ_measured[d][o] == 0 || p->day_organ_measured[d + 1][o] == 0)
            {
                continue;
            }
            const double delta = p->day_organ[d + 1][o] - p->day_organ[d][o];

            cell_add_metric(c, M_PAIR_PLT + o, delta);
            if (abx_day < 0)
            {
                continue;
            }
            if (d + 1 < abx_day)
            {
                cell_add_metric(c, M_PRE_PLT + o, delta);
            }
            else if (d >= abx_day)
            {
                cell_add_metric(c, M_POST_PLT + o, delta);
            }
        }
    }
}

/* Ячейка: измеренные величины пациента - то, из чего кирпич eva берёт
 * распределения (сдвиги органов, латентность антибиотика, дни до разрешения). */
static void
cell_take_metrics(cell_t *c, const patient_t *p)
{
    cell_take_pairs(c, p);
    if (p->resolve_day >= 0 && p->onset_day >= 0)
    {
        cell_add_metric(c, M_RULE_DAYS, (double) (p->resolve_day - p->onset_day));
    }
    if (p->resolve_full_day >= 0 && p->onset_full_day >= 0)
    {
        cell_add_metric(c, M_FULL_DAYS, (double) (p->resolve_full_day - p->onset_full_day));
    }
    if (p->abx_hours >= 0.0 && p->onset_day >= 0)
    {
        /* Часы от конца дня начала по правилу eva до антибиотика: отрицательное
         * значение - антибиотик начался внутри дня начала. */
        const double onset_end = (double) (p->onset_day + 1) * 24.0;
        cell_add_metric(c, M_ABX_AFTER_ONSET, p->abx_hours - onset_end);
        if (p->micro_hours >= 0.0)
        {
            cell_add_metric(c, M_ABX_AFTER_CULTURE, p->abx_hours - p->micro_hours);
        }
    }
    if (p->onset_day >= 0 && (p->onset_day + 1) < p->n_days)
    {
        for (int o = 0; o < N_ORGAN; ++o)
        {
            if (p->day_organ_measured[p->onset_day][o] == 0 ||
                p->day_organ_measured[p->onset_day + 1][o] == 0)
            {
                continue;
            }
            cell_add_metric(c, M_SHIFT_RULE_PLT + o,
                            p->day_organ[p->onset_day + 1][o] - p->day_organ[p->onset_day][o]);
        }
    }
    if ((p->onset_full_day + 1) < p->n_days)
    {
        for (int o = 0; o < N_ORGAN; ++o)
        {
            if (p->day_organ_measured[p->onset_full_day][o] == 0 ||
                p->day_organ_measured[p->onset_full_day + 1][o] == 0)
            {
                continue;
            }
            cell_add_metric(c, M_SHIFT_CLIN_PLT + o,
                            p->day_organ[p->onset_full_day + 1][o] -
                                p->day_organ[p->onset_full_day][o]);
        }
    }
}

/* ------------------------------------------------------------------ */

static void
print_percent(int part, int total)
{
    if (total > 0)
    {
        printf("%d из %d (%.1f %%)", part, total, 100.0 * (double) part / (double) total);
    }
    else
    {
        printf("%d из %d", part, total);
    }
}

static void
print_cell_line(const cell_t *c, const char *indent)
{
    printf("%sумерли в больнице: ", indent);
    print_percent(c->died, c->n);
    printf("\n");
    printf("%sразрешение по правилу (первый измеренный день с SOFA-4 < 2 после начала): ",
           indent);
    print_percent(c->rule_resolved, c->rule_denom);
    if (c->n_metric[M_RULE_DAYS] > 0)
    {
        printf(", медиана дней %.1f", median(c->v[M_RULE_DAYS], c->n_metric[M_RULE_DAYS]));
    }
    printf("\n");
    printf("%sразрешение по полной SOFA (первый измеренный день с полным баллом < 2): ",
           indent);
    print_percent(c->full_resolved, c->full_denom);
    if (c->n_metric[M_FULL_DAYS] > 0)
    {
        printf(", медиана дней %.1f", median(c->v[M_FULL_DAYS], c->n_metric[M_FULL_DAYS]));
    }
    printf("\n");
    if (c->components_n > 0)
    {
        printf("%sизмеренных компонентов в день начала (медиана): %.1f\n", indent,
               median(c->components, c->components_n));
    }
}

int
main(int argc, char **argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "usage: check_eva_treatment <состояния.csv> [пациенты.csv]"
                        " [сводка.csv]\n");
        return 1;
    }

    FILE *f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "check_eva_treatment: не могу открыть %s\n", argv[1]);
        return 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);

    char  line[MAX_LINE];
    char *fields[MAX_FIELDS];
    int   count = 0;

    if (fgets(line, sizeof(line), f) == NULL)
    {
        fprintf(stderr, "check_eva_treatment: пустой файл\n");
        return 1;
    }
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
    {
        line[--len] = '\0';
    }
    count = split_csv(line, fields, MAX_FIELDS);

    const int col_case  = column_index_any(fields, count, "caseid", "record_id", 0);
    const int col_day   = column_index(fields, count, "day");
    const int col_plt   = column_index_any(fields, count, "Platelets", "platelets", 0);
    const int col_bil   = column_index_any(fields, count, "Bilirubin_total", "bilirubin_umol", 0);
    const int col_cre   = column_index_any(fields, count, "Creatinine", "creatinine_umol", 0);
    const int col_map   = column_index_any(fields, count, "MAP", "map", 0);
    const int col_m_plt = column_index_any(fields, count, "m_Platelets", "m_platelets", 0);
    const int col_m_bil = column_index_any(fields, count, "m_Bilirubin_total", "m_bilirubin_umol", 0);
    const int col_m_cre = column_index_any(fields, count, "m_Creatinine", "m_creatinine_umol", 0);
    const int col_m_map = column_index_any(fields, count, "m_MAP", "m_map", 0);
    const int col_age   = column_index(fields, count, "age");
    const int col_male  = column_index_any(fields, count, "male", "gender", 0);
    const int col_icu   = column_index(fields, count, "icu_hours");
    const int col_abx   = column_index(fields, count, "abx_hours");
    const int col_micro = column_index(fields, count, "micro_hours");
    const int col_died  = column_index_any(fields, count, "died_hosp", "in_hospital_death", 0);
    const int col_diedi = column_index(fields, count, "died_icu");
    const int col_gcs   = column_index(fields, count, "gcs");
    const int col_m_gcs = column_index(fields, count, "m_gcs");
    const int col_pao2  = column_index(fields, count, "pao2");
    const int col_m_pao2 = column_index(fields, count, "m_pao2");
    const int col_fio2  = column_index(fields, count, "fio2");
    const int col_m_fio2 = column_index(fields, count, "m_fio2");
    const int col_urine = column_index(fields, count, "urine_ml");
    const int col_m_urine = column_index(fields, count, "m_urine");
    const int col_vaso  = column_index(fields, count, "vaso_events");
    const int col_norepi = column_index(fields, count, "vaso_norepi");
    const int col_dopamine = column_index(fields, count, "vaso_dopamine");
    const int col_epi = column_index(fields, count, "vaso_epinephrine");
    const int col_dobuta = column_index(fields, count, "vaso_dobutamine");
    const int col_vother = column_index(fields, count, "vaso_other");
    const int col_vent = column_index_any(fields, count, "vent_day", "mechvent", 0);

    long resp_days = 0;
    long vaso_days = 0;
    long total_days = 0;

    while (fgets(line, sizeof(line), f) != NULL)
    {
        len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
        {
            line[--len] = '\0';
        }
        const int n = split_csv(line, fields, MAX_FIELDS);
        const long long caseid = (long long) field_double(fields, n, col_case);
        const int day = field_int(fields, n, col_day);
        if (day < 0)
        {
            continue;
        }

        const int idx = patient_get_index(caseid);
        patient_t *p = &g_patients[idx];

        patient_ensure_days(p, day + 1);

        p->age         = field_int(fields, n, col_age);
        p->male        = field_int(fields, n, col_male);
        p->icu_hours   = field_double(fields, n, col_icu);
        p->abx_hours   = field_double(fields, n, col_abx);
        p->micro_hours = field_double(fields, n, col_micro);
        p->died_hosp   = field_int(fields, n, col_died);
        p->died_icu    = field_int(fields, n, col_diedi);

        p->day_organ[day][IND_PLATELETS] = field_double(fields, n, col_plt);
        p->day_organ[day][IND_BILIRUBIN]  = field_double(fields, n, col_bil);
        p->day_organ[day][IND_CREATININE] = field_double(fields, n, col_cre);
        p->day_organ[day][IND_MAP]        = field_double(fields, n, col_map);
        p->day_organ_measured[day][IND_PLATELETS] = field_int(fields, n, col_m_plt);
        p->day_organ_measured[day][IND_BILIRUBIN]  = field_int(fields, n, col_m_bil);
        p->day_organ_measured[day][IND_CREATININE] = field_int(fields, n, col_m_cre);
        p->day_organ_measured[day][IND_MAP]        = field_int(fields, n, col_m_map);
        p->day_gcs[day]           = field_double(fields, n, col_gcs);
        p->day_gcs_measured[day]  = field_int(fields, n, col_m_gcs);
        p->day_pao2[day]          = field_double(fields, n, col_pao2);
        p->day_pao2_measured[day] = field_int(fields, n, col_m_pao2);
        p->day_fio2[day]          = field_double(fields, n, col_fio2);
        p->day_fio2_measured[day] = field_int(fields, n, col_m_fio2);
        p->day_urine[day]         = field_double(fields, n, col_urine);
        p->day_urine_measured[day] = field_int(fields, n, col_m_urine);
        p->day_vaso[day]          = field_int(fields, n, col_vaso);
        p->day_norepi[day]        = field_double(fields, n, col_norepi);
        p->day_dopamine[day]      = field_double(fields, n, col_dopamine);
        p->day_epinephrine[day]   = field_double(fields, n, col_epi);
        p->day_dobutamine[day]    = field_int(fields, n, col_dobuta);
        p->day_other_vaso[day]    = field_int(fields, n, col_vother);
        p->day_vent[day]          = field_int(fields, n, col_vent);

        if (day + 1 > p->n_days)
        {
            p->n_days = day + 1;
        }
        ++total_days;
        if (p->day_pao2_measured[day] != 0 && p->day_fio2_measured[day] != 0)
        {
            ++resp_days;
        }
        if (p->day_vaso[day] != 0)
        {
            ++vaso_days;
        }
    }
    fclose(f);

    /* Баллы по дням, моменты начала, разрешение. */
    int with_infection = 0;
    int with_sepsis = 0;
    int with_sepsis_full = 0;
    int rule_fired_with_label = 0;
    int rule_missed_label = 0;
    int rule_fired_without_label = 0;

    double *day_diff = malloc(sizeof(double) * (size_t) (g_patient_count + 1));
    int     day_diff_count = 0;

    for (int i = 0; i < g_patient_count; ++i)
    {
        patient_t *p = &g_patients[i];
        for (int d = 0; d < p->n_days; ++d)
        {
            int measured = 0;
            p->day_sofa[d]   = sofa_of_day(p, d, &measured);
            p->day_sofa_n[d] = measured;
            p->day_full_sofa[d] = full_sofa_of_day(p, d, &measured);
            p->day_full_n[d]    = measured;

            if (p->day_sofa[d] > p->max_sofa)
            {
                p->max_sofa = p->day_sofa[d];
            }
            if (p->day_full_sofa[d] > p->max_full_sofa)
            {
                p->max_full_sofa = p->day_full_sofa[d];
            }
            if (p->onset_day < 0 && p->day_sofa[d] >= 2)
            {
                p->onset_day = d;
            }
            if (p->onset_full_day < 0 && p->day_full_sofa[d] >= 2)
            {
                p->onset_full_day = d;
            }
        }

        /* Разрешение: первый измеренный день после начала с баллом ниже двух.
         * Дни без измерений пропускаются: иначе день без измерений был бы
         * выглядением выздоровления. */
        if (p->onset_day >= 0)
        {
            for (int d = p->onset_day + 1; d < p->n_days; ++d)
            {
                if (p->day_sofa_n[d] > 0 && p->day_sofa[d] < 2)
                {
                    p->resolve_day = d;
                    break;
                }
            }
        }
        if (p->onset_full_day >= 0)
        {
            for (int d = p->onset_full_day + 1; d < p->n_days; ++d)
            {
                if (p->day_full_n[d] > 0 && p->day_full_sofa[d] < 2)
                {
                    p->resolve_full_day = d;
                    break;
                }
            }
        }

        if (has_infection(p))
        {
            ++with_infection;
        }
        if (has_infection(p) && p->max_sofa >= 2)
        {
            ++with_sepsis;
        }
        if (has_infection(p) && p->max_full_sofa >= 2)
        {
            ++with_sepsis_full;
            if (p->max_sofa >= 2)
            {
                ++rule_fired_with_label;
                if (p->onset_day >= 0)
                {
                    day_diff[day_diff_count++] = (double) (p->onset_day - p->onset_full_day);
                }
            }
            else
            {
                ++rule_missed_label;
            }
        }
        else if (has_infection(p) && p->max_sofa >= 2)
        {
            ++rule_fired_without_label;
        }
    }

    printf("=== 1. Правило eva против клинического критерия ===\n");
    printf("пребываний %d, с инфекцией %d\n", g_patient_count, with_infection);
    printf("критерий клиники (полная SOFA >= 2 при инфекции): %d; правило eva (SOFA-4 >= 2): %d\n",
           with_sepsis_full, with_sepsis);
    printf("правило eva сработало у %d из %d с клиническим критерием, не сработало у %d;\n",
           rule_fired_with_label, with_sepsis_full, rule_missed_label);
    printf("без клинического критерия правило eva сработало у %d\n", rule_fired_without_label);
    if (day_diff_count > 0)
    {
        printf("разница дней начала (правило eva минус полная SOFA): медиана %+.1f (n=%d)\n",
               median(day_diff, day_diff_count), day_diff_count);
    }
    printf("\n");

    /* Клиническая когорта: инфекция и полный балл не ниже двух. */
    series_t  s_sofa;
    series_t  s_full;
    memset(&s_sofa, 0, sizeof(s_sofa));
    memset(&s_full, 0, sizeof(s_full));

    cell_t   cells[BAND_SLOTS][N_GROUPS];
    cell_t   cells_treated; /* все леченные пациенты когорты вместе */
    memset(cells, 0, sizeof(cells));
    memset(&cells_treated, 0, sizeof(cells_treated));

    for (int i = 0; i < g_patient_count; ++i)
    {
        patient_t *p = &g_patients[i];
        /* Когорта для измерения лечения - своя: инфекция есть и у тела появилась
         * органная дисфункция по правилу eva (SOFA-4 не меньше двух). Точка
         * отсчёта - день начала по правилу, а не клинический: иначе кирпич eva
         * не смог бы ни определить полосу, ни отнести антибиотик к дню начала. */
        if (!has_infection(p) || p->onset_day < 0)
        {
            continue;
        }

        int g = GROUP_NONE;
        if (p->abx_hours >= 0.0)
        {
            const double onset_end = (double) (p->onset_day + 1) * 24.0;
            g = (p->abx_hours <= onset_end) ? GROUP_ONSET : GROUP_LATER;
        }
        p->group = g;

        const int score = p->day_sofa[p->onset_day];
        int       band = 0;
        if (score >= 7)
        {
            band = 2;
        }
        else if (score >= 4)
        {
            band = 1;
        }
        p->band = band;

        cell_take(&cells[band][g], p);
        cell_take(&cells[BAND_ALL][g], p);
        cell_take_metrics(&cells[band][g], p);
        cell_take_metrics(&cells[BAND_ALL][g], p);
        if (p->abx_hours >= 0.0)
        {
            /* Все леченные пациенты вместе: пары дней до первого антибиотика
             * и пары после него, сравнение внутри пациента. */
            cell_take_pairs(&cells_treated, p);
        }

        for (int d = p->onset_day + REL_MIN; d <= p->onset_day + REL_MAX; ++d)
        {
            if (d < 0 || d >= p->n_days)
            {
                continue;
            }
            const int rel = d - p->onset_day;
            if (p->day_sofa_n[d] > 0)
            {
                series_add(&s_sofa, g, rel, (double) p->day_sofa[d]);
            }
            if (p->day_full_n[d] > 0)
            {
                series_add(&s_full, g, rel, (double) p->day_full_sofa[d]);
            }
        }

    }

    printf("=== 2. Группы по времени антибиотика относительно дня начала ===\n");
    for (int g = 0; g < N_GROUPS; ++g)
    {
        const cell_t *c = &cells[BAND_ALL][g];
        printf("группа «%s»: пациентов %d\n", g_group_names[g], c->n);
        if (c->n == 0)
        {
            printf("\n");
            continue;
        }
        print_cell_line(c, "  ");
        printf("  сдвиг за сутки после дня начала по правилу (медиана по пациентам):");
        for (int o = 0; o < N_ORGAN; ++o)
        {
            const int m = M_SHIFT_RULE_PLT + o;
            if (c->n_metric[m] == 0)
            {
                printf(" %s=нет данных", g_organ_names[o]);
                continue;
            }
            printf(" %s=%+.4f (n=%d)", g_organ_names[o], median(c->v[m], c->n_metric[m]),
                   c->n_metric[m]);
        }
        printf("\n");
        printf("  сдвиг за сутки после дня начала по клинике (медиана по пациентам):");
        for (int o = 0; o < N_ORGAN; ++o)
        {
            const int m = M_SHIFT_CLIN_PLT + o;
            if (c->n_metric[m] == 0)
            {
                printf(" %s=нет данных", g_organ_names[o]);
                continue;
            }
            printf(" %s=%+.4f (n=%d)", g_organ_names[o], median(c->v[m], c->n_metric[m]),
                   c->n_metric[m]);
        }
        printf("\n");
        if (c->n_metric[M_ABX_AFTER_ONSET] > 0)
        {
            printf("  антибиотик относительно конца дня начала: медиана %+.1f ч (n=%d)\n",
                   median(c->v[M_ABX_AFTER_ONSET], c->n_metric[M_ABX_AFTER_ONSET]),
                   c->n_metric[M_ABX_AFTER_ONSET]);
        }
        if (c->n_metric[M_ABX_AFTER_CULTURE] > 0)
        {
            printf("  антибиотик относительно положительного посева: медиана %+.1f ч (n=%d)\n",
                   median(c->v[M_ABX_AFTER_CULTURE], c->n_metric[M_ABX_AFTER_CULTURE]),
                   c->n_metric[M_ABX_AFTER_CULTURE]);
        }
        printf("\n");
    }

    printf("=== 3. Траектория по относительным дням (rel 0 = день начала по клинике) ===\n");
    for (int g = 0; g < N_GROUPS; ++g)
    {
        if (cells[BAND_ALL][g].n == 0)
        {
            continue;
        }
        printf("группа «%s»: медиана балла по дням относительно начала\n", g_group_names[g]);
        printf("  rel    n   SOFA-4   полная\n");
        for (int rel = REL_MIN; rel <= REL_MAX; ++rel)
        {
            const int n4 = series_count(&s_sofa, g, rel);
            const int nf = series_count(&s_full, g, rel);
            if (n4 == 0 && nf == 0)
            {
                continue;
            }
            printf("  %+3d  %4d   ", rel, (n4 > nf) ? n4 : nf);
            if (n4 > 0)
            {
                printf("%5.2f", series_median(&s_sofa, g, rel));
            }
            else
            {
                printf("    -");
            }
            printf("   ");
            if (nf > 0)
            {
                printf("%5.2f", series_median(&s_full, g, rel));
            }
            else
            {
                printf("    -");
            }
            printf("\n");
        }
        printf("\n");
    }

    printf("=== 4. Полосы тяжести в день начала ===\n");
    for (int b = 0; b < N_BANDS; ++b)
    {
        printf("полоса «%s» (полный балл SOFA в день начала):\n", g_band_names[b]);
        for (int g = 0; g < N_GROUPS; ++g)
        {
            const cell_t *c = &cells[b][g];
            printf("  группа «%s»: пациентов %d\n", g_group_names[g], c->n);
            if (c->n == 0)
            {
                continue;
            }
            print_cell_line(c, "    ");
        }
        printf("\n");
    }

    printf("=== 5. Суточный риск смерти в когорте (смерть в ОРИТ за сутки под риском) ===\n");
    for (int b = 0; b < BAND_SLOTS; ++b)
    {
        printf("полоса «%s»:\n", (b == BAND_ALL) ? "все полосы" : g_band_names[b]);
        for (int g = 0; g < N_GROUPS; ++g)
        {
            const cell_t *c = &cells[b][g];
            if (c->n == 0)
            {
                printf("  группа «%s»: пусто\n", g_group_names[g]);
                continue;
            }
            double lo = 0.0;
            double hi = 0.0;
            wilson95(c->died_icu, c->icu_days, &lo, &hi);
            const double hazard =
                (c->icu_days > 0) ? (double) c->died_icu / (double) c->icu_days : 0.0;
            printf("  группа «%s»: суток под риском %ld, умерли в ОРИТ %d, риск %.4f за сутки "
                   "[%.4f; %.4f]; умерли в больнице %d из %d\n",
                   g_group_names[g], c->icu_days, c->died_icu, hazard, lo, hi, c->died, c->n);
        }
        printf("\n");
    }

    printf("=== 6. Движение тела за сутки: все пары дней пребывания ===\n");
    for (int b = 0; b < BAND_SLOTS; ++b)
    {
        printf("полоса «%s»:\n", (b == BAND_ALL) ? "все полосы" : g_band_names[b]);
        for (int g = 0; g < N_GROUPS; ++g)
        {
            const cell_t *c = &cells[b][g];
            if (c->n == 0)
            {
                printf("  группа «%s»: пусто\n", g_group_names[g]);
                continue;
            }
            printf("  группа «%s»:", g_group_names[g]);
            for (int o = 0; o < N_ORGAN; ++o)
            {
                const int m = M_PAIR_PLT + o;
                if (c->n_metric[m] == 0)
                {
                    printf(" %s=нет данных", g_organ_names[o]);
                    continue;
                }
                printf(" %s=%+.4f (пар %d)", g_organ_names[o],
                       median(c->v[m], c->n_metric[m]), c->n_metric[m]);
            }
            printf("\n");
        }
        printf("\n");
    }

    printf("=== 7. Внутри пациента: пары дней до первого антибиотика и после него ===\n");
    printf("леченные пациенты когорты вместе:\n");
    for (int o = 0; o < N_ORGAN; ++o)
    {
        const int mpre  = M_PRE_PLT + o;
        const int mpost = M_POST_PLT + o;
        const double pre =
            (cells_treated.n_metric[mpre] > 0)
                ? median(cells_treated.v[mpre], cells_treated.n_metric[mpre])
                : 0.0;
        const double post =
            (cells_treated.n_metric[mpost] > 0)
                ? median(cells_treated.v[mpost], cells_treated.n_metric[mpost])
                : 0.0;
        printf("  %s: до антибиотика %+.4f (пар %d), после %+.4f (пар %d), разница %+.4f\n",
               g_organ_names[o], pre, cells_treated.n_metric[mpre], post,
               cells_treated.n_metric[mpost], post - pre);
    }
    printf("\n");

    printf("=== 8. Оговорки ===\n");
    printf("назначение антибиотика не случайно: чем тяжелее больной, тем раньше лечат,\n");
    printf("поэтому разница групп не есть эффект лечения сама по себе.\n");
    printf("дни без измерений не считаются ни нулевым баллом, ни разрешением.\n");
    printf("траектория по относительным дням условна: умершие и выписанные из\n");
    printf("измерения выпадают, поэтому поздние дни описывают только выживших.\n");
    printf("разрешение, которое не наступило (умерли, выписаны, конец наблюдения),\n");
    printf("считается как отсутствие разрешения: доля разрешения занижена.\n");
    if (resp_days == 0)
    {
        printf("в наборе нет ни одного измеренного FiO2: компонент дыхания не посчитан\n");
        printf("ни разу, полный балл SOFA занижен, а разрешение по полной SOFA\n");
        printf("наступает чаще, чем на самом деле.\n");
    }
    else
    {
        printf("измеренных дней с PaO2 и FiO2: %ld из %ld.\n", resp_days, total_days);
    }
    if (vaso_days > 0)
    {
        printf("дозы вазопрессоров взяты из скорости введения (мкг/кг/мин) и входят\n");
        printf("в балл ССС по опубликованной таблице; для вазопресина и фенилэфрина\n");
        printf("доз в таблице нет, они считаются как 2 балла.\n");
    }
    if (g_patient_count < SMALL_SAMPLE)
    {
        printf("выборка мала (%d пребываний): числа - иллюстрация, в дерево eva как\n",
               g_patient_count);
        printf("данные не идут.\n");
    }

    if (argc >= 3)
    {
        FILE *out = fopen(argv[2], "wb");
        if (out != NULL)
        {
            fprintf(out, "caseid,age,male,icu_hours,micro_hours,abx_hours,max_sofa");
            fprintf(out, ",max_full_sofa,onset_day,onset_full_day,clinical,group,band");
            fprintf(out, ",died_hosp,died_icu,rule_resolve_day,rule_days_to_resolve");
            fprintf(out, ",full_resolve_day,full_days_to_resolve");
            fprintf(out, ",d_rule_platelets,d_rule_bilirubin,d_rule_creatinine,d_rule_map");
            fprintf(out, ",d_clin_platelets,d_clin_bilirubin,d_clin_creatinine,d_clin_map\n");
            for (int i = 0; i < g_patient_count; ++i)
            {
                patient_t *p = &g_patients[i];
                fprintf(out, "%lld,%d,%d,%.6g,%.6g,%.6g,%d,%d,%d,%d,%d,",
                        p->caseid, p->age, p->male, p->icu_hours, p->micro_hours,
                        p->abx_hours, p->max_sofa, p->max_full_sofa, p->onset_day,
                        p->onset_full_day, p->group >= 0 ? 1 : 0);
                if (p->group >= 0)
                {
                    fprintf(out, "%s,%d,", g_group_names[p->group], p->band);
                }
                else
                {
                    fprintf(out, ",,");
                }
                fprintf(out, "%d,%d,", p->died_hosp, p->died_icu);
                if (p->resolve_day >= 0)
                {
                    fprintf(out, "%d,%d,", p->resolve_day, p->resolve_day - p->onset_day);
                }
                else
                {
                    fprintf(out, ",,");
                }
                if (p->resolve_full_day >= 0)
                {
                    fprintf(out, "%d,%d,", p->resolve_full_day,
                            p->resolve_full_day - p->onset_full_day);
                }
                else
                {
                    fprintf(out, ",,");
                }
                for (int origin = 0; origin < 2; ++origin)
                {
                    const int d0 = (origin == 0) ? p->onset_day : p->onset_full_day;
                    const int d1 = d0 + 1;
                    for (int o = 0; o < N_ORGAN; ++o)
                    {
                        if (d0 < 0 || d1 >= p->n_days ||
                            p->day_organ_measured[d0][o] == 0 ||
                            p->day_organ_measured[d1][o] == 0)
                        {
                            fprintf(out, ",");
                        }
                        else
                        {
                            fprintf(out, ",%.6g",
                                    p->day_organ[d1][o] - p->day_organ[d0][o]);
                        }
                    }
                }
                fprintf(out, "\n");
            }
            fclose(out);
        }
    }

    if (argc >= 4)
    {
        FILE *out = fopen(argv[3], "wb");
        if (out != NULL)
        {
            fprintf(out, "band_id,group_id,band,group,n,died,rule_denom,rule_resolved");
            fprintf(out, ",rule_days_median");
            fprintf(out, ",full_denom,full_resolved,full_days_median");
            fprintf(out, ",components_median,sofa_rel0,sofa_rel3,sofa_rel7");
            fprintf(out, ",full_rel0,full_rel3,full_rel7");
            fprintf(out, ",abx_after_onset_h,abx_after_culture_h");
            fprintf(out, ",shift_rule_platelets,shift_rule_bilirubin");
            fprintf(out, ",shift_rule_creatinine,shift_rule_map");
            fprintf(out, ",shift_clin_platelets,shift_clin_bilirubin");
            fprintf(out, ",shift_clin_creatinine,shift_clin_map");
            fprintf(out, ",icu_days,died_icu,hazard,hazard_low,hazard_high");
            fprintf(out, ",pair_platelets,pair_bilirubin,pair_creatinine,pair_map");
            fprintf(out, ",pre_platelets,pre_bilirubin,pre_creatinine,pre_map");
            fprintf(out, ",post_platelets,post_bilirubin,post_creatinine,post_map\n");
            for (int b = 0; b < BAND_SLOTS; ++b)
            {
                for (int g = 0; g < N_GROUPS; ++g)
                {
                    const cell_t *c = &cells[b][g];
                    fprintf(out, "%d,%d,%s,%s,%d,%d,%d,%d,", b, g,
                            (b == BAND_ALL) ? "all" : g_band_names[b],
                            g_group_names[g], c->n, c->died, c->rule_denom, c->rule_resolved);
                    if (c->n_metric[M_RULE_DAYS] > 0)
                    {
                        fprintf(out, "%.4g,", median(c->v[M_RULE_DAYS], c->n_metric[M_RULE_DAYS]));
                    }
                    else
                    {
                        fprintf(out, ",");
                    }
                    fprintf(out, "%d,%d,", c->full_denom, c->full_resolved);
                    if (c->n_metric[M_FULL_DAYS] > 0)
                    {
                        fprintf(out, "%.4g,", median(c->v[M_FULL_DAYS], c->n_metric[M_FULL_DAYS]));
                    }
                    else
                    {
                        fprintf(out, ",");
                    }
                    if (c->components_n > 0)
                    {
                        fprintf(out, "%.4g,", median(c->components, c->components_n));
                    }
                    else
                    {
                        fprintf(out, ",");
                    }
                    const int rels[3] = { 0, 3, 7 };
                    for (int r = 0; r < 3; ++r)
                    {
                        if (series_count(&s_sofa, g, rels[r]) > 0)
                        {
                            fprintf(out, "%.4g,", series_median(&s_sofa, g, rels[r]));
                        }
                        else
                        {
                            fprintf(out, ",");
                        }
                    }
                    for (int r = 0; r < 3; ++r)
                    {
                        if (series_count(&s_full, g, rels[r]) > 0)
                        {
                            fprintf(out, "%.4g,", series_median(&s_full, g, rels[r]));
                        }
                        else
                        {
                            fprintf(out, ",");
                        }
                    }
                    if (c->n_metric[M_ABX_AFTER_ONSET] > 0)
                    {
                        fprintf(out, "%.4g,",
                                median(c->v[M_ABX_AFTER_ONSET], c->n_metric[M_ABX_AFTER_ONSET]));
                    }
                    else
                    {
                        fprintf(out, ",");
                    }
                    if (c->n_metric[M_ABX_AFTER_CULTURE] > 0)
                    {
                        fprintf(out, "%.4g,",
                                median(c->v[M_ABX_AFTER_CULTURE],
                                       c->n_metric[M_ABX_AFTER_CULTURE]));
                    }
                    else
                    {
                        fprintf(out, ",");
                    }
                    /* Сдвиги органов за сутки после дня начала: по правилу eva
                     * и по клиническому началу. */
                    for (int m = M_SHIFT_RULE_PLT; m <= M_SHIFT_CLIN_MAP; ++m)
                    {
                        if (c->n_metric[m] > 0)
                        {
                            fprintf(out, "%.4g,", median(c->v[m], c->n_metric[m]));
                        }
                        else
                        {
                            fprintf(out, ",");
                        }
                    }
                    /* Сутки под риском и измеренный суточный риск смерти. */
                    fprintf(out, "%ld,%d,", c->icu_days, c->died_icu);
                    {
                        double lo     = 0.0;
                        double hi     = 0.0;
                        const double hazard = (c->icu_days > 0)
                                                  ? (double) c->died_icu / (double) c->icu_days
                                                  : 0.0;
                        wilson95(c->died_icu, c->icu_days, &lo, &hi);
                        fprintf(out, "%.6g,%.6g,%.6g,", hazard, lo, hi);
                    }
                    /* Движение тела за сутки: все пары дней, пары до первого
                     * антибиотика и пары после него. */
                    for (int m = M_PAIR_PLT; m <= M_POST_MAP; ++m)
                    {
                        if (c->n_metric[m] > 0)
                        {
                            fprintf(out, "%.4g,", median(c->v[m], c->n_metric[m]));
                        }
                        else
                        {
                            fprintf(out, ",");
                        }
                    }
                    fprintf(out, "\n");
                }
            }
            fclose(out);
        }
    }

    /* Распределения по полосам и группам в длинном формате: кирпич eva берёт
     * отсюда перцентили, а не только медианы. */
    if (argc >= 5)
    {
        FILE *out = fopen(argv[4], "wb");
        if (out != NULL)
        {
            fprintf(out, "band,group,metric,stat,value\n");
            for (int b = 0; b < BAND_SLOTS; ++b)
            {
                for (int g = 0; g < N_GROUPS; ++g)
                {
                    const cell_t *c = &cells[b][g];
                    const char *band =
                        (b == BAND_ALL) ? "all" : g_band_names[b];
                    for (int m = 0; m < N_METRIC; ++m)
                    {
                        const int n = c->n_metric[m];
                        fprintf(out, "%s,%s,%s,n,%d\n", band, g_group_names[g], g_metric_names[m],
                                n);
                        if (n == 0)
                        {
                            continue;
                        }
                        fprintf(out, "%s,%s,%s,p25,%.6g\n", band, g_group_names[g],
                                g_metric_names[m], percentile(c->v[m], n, 0.25));
                        fprintf(out, "%s,%s,%s,p50,%.6g\n", band, g_group_names[g],
                                g_metric_names[m], percentile(c->v[m], n, 0.50));
                        fprintf(out, "%s,%s,%s,p75,%.6g\n", band, g_group_names[g],
                                g_metric_names[m], percentile(c->v[m], n, 0.75));
                    }
                }
            }
            fclose(out);
        }
    }

    return 0;
}
