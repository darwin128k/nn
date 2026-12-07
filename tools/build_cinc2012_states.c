/**
 * @file build_cinc2012_states.c
 * @brief Дневные состояния тела из набора CinC Challenge 2012 (PhysioNet, открытый).
 *
 * Назначение: масштаб без анкет. Набор «Predicting Mortality of ICU Patients»
 * (PhysioNet/CinC Challenge 2012, версия 1.0.0) — 12 000 коек ОРИТ, Open Access,
 * лицензия ODC: анкета, DUA и референт не нужны. В исходах каждой койки уже
 * посчитан SOFA (Ferreira et al., JAMA 2001), поэтому набор годится и для
 * проверки нашего счёта: сверка идёт отдельным инструментом
 * (nn/tools/check_cinc2012_sofa.c).
 *
 * Формат записи: CSV-подобный текст, строки «время,параметр,значение», время —
 * «ЧЧ:ММ» от поступления в ОРИТ (до 47:59), значение −1 означает «не измерено».
 * День считается от поступления: день 0 — первые сутки, день 1 — вторые; в данных
 * только первые 48 часов, длинного хода болезни здесь нет.
 *
 * Два разных правила, и это важно:
 *
 *   - состояние тела за день — последнее измеренное значение (то же правило, что
 *     в build_mimic_states и build_sepsis_states);
 *   - балл SOFA за день — худший компонент за день (так определена шкала: SOFA —
 *     это худший балл в окне, а не последний).
 *
 * Единицы приведены к единицам eva: билирубин и креатинин — в мкмоль/л, глюкоза
 * — в ммоль/л, насыщение — в долю, тромбоциты и лейкоциты — в ×10⁹/л. Множители
 * взяты из единиц самого набора; в отчёт печатается наблюдаемый диапазон по
 * каждому параметру — по нему единицы и проверяются, а не по памяти.
 *
 * Диурез — поток: за день значения складываются. Сколько измерений в дне —
 * отдельная колонка: если их мало, сумма занижена, и почечный компонент по
 * диурезу недооценивает тяжесть. Поэтому в выгрузке два варианта почечного
 * балла и два варианта суммы: с диурезом и только по креатинину; какой ближе к
 * официальному SOFA, показывает отдельный инструмент.
 *
 * Балл SOFA-6 считается по общим порогам nn/src/sofa.h: одно место, чтобы числа
 * не разошлись между наборами. Вазопрессоров в наборе нет, поэтому сердечно-
 * сосудистый компонент выше одного балла не набирает.
 *
 * Использование: build_cinc2012_states <выход.csv> <каталог> <исходы.txt> [<каталог> <исходы.txt> ...]
 *
 * Файл исходов используется как список записей: в нём RecordID всех коек
 * набора, а имя файла записи — сам RecordID. Наборов может быть несколько
 * (set-a и set-b): их состояния пишутся в один файл подряд.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sofa.h"

#define MAX_LINE 512
#define MAX_DAYS 2
#define MINUTES_PER_DAY (24 * 60)

/* Показатели записи. Порядок не важен — важно, чтобы каждый параметр стоял
 * на своём месте. */
enum
{
    P_HR = 0,
    P_RESPRATE,
    P_TEMP,
    P_URINE,
    P_SAO2,
    P_FIO2,
    P_PAO2,
    P_PACO2,
    P_PH,
    P_GCS,
    P_PLATELETS,
    P_WBC,
    P_HCT,
    P_BILIRUBIN,
    P_CREATININE,
    P_BUN,
    P_GLUCOSE,
    P_NA,
    P_K,
    P_HCO3,
    P_LACTATE,
    P_ALBUMIN,
    P_CHOLESTEROL,
    P_MAP,
    P_SYSABP,
    P_DIASABP,
    P_NISYSABP,
    P_NIDIASABP,
    P_NIMAP,
    P_MECHVENT,
    P_WEIGHT,
    P_HEIGHT,
    P_ICU_TYPE,
    P_AGE,
    P_GENDER,
    P_COUNT
};

/* Названия параметров в наборе. */
static const char *const g_param_names[P_COUNT] = {
    "HR",         "RespRate",  "Temp",       "Urine",       "SaO2",     "FiO2",      "PaO2",
    "PaCO2",      "pH",        "GCS",        "Platelets",   "WBC",      "HCT",       "Bilirubin",
    "Creatinine", "BUN",       "Glucose",    "Na",          "K",        "HCO3",      "Lactate",
    "Albumin",    "Cholesterol", "MAP",      "SysABP",      "DiasABP",  "NISysABP",  "NIDiasABP",
    "NIMAP",      "MechVent",  "Weight",     "Height",      "ICUType",  "Age",       "Gender",
};

/* Единицы набора — печатаются в отчёте вместе с наблюдаемым диапазоном. */
static const char *const g_param_units[P_COUNT] = {
    "bpm",    /* HR */
    "1/min",  /* RespRate */
    "C",      /* Temp */
    "ml",     /* Urine */
    "%",      /* SaO2 */
    "доля",   /* FiO2 */
    "mmHg",   /* PaO2 */
    "mmHg",   /* PaCO2 */
    "-",      /* pH */
    "балл",   /* GCS */
    "10^9/л", /* Platelets */
    "10^9/л", /* WBC */
    "%",      /* HCT */
    "mg/dL",  /* Bilirubin */
    "mg/dL",  /* Creatinine */
    "mg/dL",  /* BUN */
    "mg/dL",  /* Glucose */
    "mEq/л",  /* Na */
    "mEq/л",  /* K */
    "mEq/л",  /* HCO3 */
    "mmol/л", /* Lactate */
    "g/dL",   /* Albumin */
    "mg/dL",  /* Cholesterol */
    "mmHg",   /* MAP */
    "mmHg",   /* SysABP */
    "mmHg",   /* DiasABP */
    "mmHg",   /* NISysABP */
    "mmHg",   /* NIDiasABP */
    "mmHg",   /* NIMAP */
    "-",      /* MechVent */
    "kg",     /* Weight */
    "cm",     /* Height */
    "тип",    /* ICUType */
    "лет",    /* Age */
    "0/1",    /* Gender */
};

/* Границы правдоподобности: вне их значение невозможно для живого человека и
 * в измерение не идёт (те же границы, что в build_mimic_states). */
static const double g_lo[P_COUNT] = {
    15.0, 4.0, 25.0, 0.0, 50.0, 0.05, 20.0, 10.0, 6.5, 3.0, 5.0, 0.1, 5.0, 0.05, 0.1,
    1.0,  10.0, 90.0, 1.5, 3.0, 0.2, 0.5, 20.0, 20.0, 30.0, 10.0, 30.0, 10.0, 0.0,
    0.0,  1.0,  30.0, 1.0,  0.0,  0.0};
static const double g_hi[P_COUNT] = {
    300.0, 60.0, 45.0, 5000.0, 100.0, 1.0, 700.0, 150.0, 7.8, 15.0, 1200.0, 100.0,
    70.0, 110.0, 25.0, 300.0, 1000.0, 190.0, 9.0, 60.0, 30.0, 7.0, 1500.0, 250.0, 300.0,
    200.0, 300.0, 200.0, 250.0, 1.0, 400.0, 250.0, 4.0, 120.0, 2.0};

/* Множители перевода в единицы eva. */
static const double g_scale[P_COUNT] = {
    1.0, 1.0, 1.0, 1.0, 0.01, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 17.104, 88.4,
    1.0, 0.05551, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0,
    1.0, 1.0, 1.0, 1.0, 1.0};

/* Параметры, которые в наборе есть, но в тело не идут: идентификатор записи,
 * магний, ферменты печени и тропонины. В шкале SOFA их нет (печень считается по
 * билирубину, сердце — по давлению и вазопрессорам), поэтому в измерение они не
 * идут, но в отчёте считаются: чтобы «неизвестных параметров» не осталось и
 * было видно, что данные не потеряны молча. */
static const char *const g_ignored_names[] = {"RecordID", "Mg",  "AST", "ALT",
                                               "ALP",     "TroponinT", "TroponinI"};
#define N_IGNORED ((int) (sizeof(g_ignored_names) / sizeof(g_ignored_names[0])))

/** @brief Состояние одного дня пребывания. */
typedef struct
{
    double last[P_COUNT];    /**< последнее измерение за день */
    double lowest[P_COUNT];  /**< наименьшее измерение за день */
    double highest[P_COUNT]; /**< наибольшее измерение за день */
    int    has[P_COUNT];    /**< было ли измерение */
    double urine_ml;        /**< диурез за день, мл */
    int    urine_entries;   /**< сколько измерений диуреза в дне */
    double ratio_min;       /**< наименьшее PaO₂/FiO₂ за день */
    int    has_ratio;       /**< измерялось ли вообще дыхание */
    int    fio2_assumed;    /**< хоть одна PaO₂ без записанной FiO₂ */
    double map_pair_low;    /**< наименьший MAP из неинвазивных пар */
    int    has_map_pair;
    double fio2_value;      /**< последняя записанная FiO₂ */
    int    fio2_known;      /**< была ли записана FiO₂ */
} day_t;

/** @brief Описание одной койки. */
typedef struct
{
    int    record_id;
    int    age;
    int    gender;
    int    icu_type;
    double height_cm;
    day_t days[MAX_DAYS];
    int    rejected;      /**< отброшено неправдоподобных значений */
    int    unknown_lines; /**< строки с незнакомым параметром */
} stay_t;

/* Наблюдаемые диапазоны по каждому параметру — в единицах набора: по ним
 * проверяются единицы, а не память. */
static int    g_stat_count[P_COUNT];
static double g_stat_min[P_COUNT];
static double g_stat_max[P_COUNT];
static int    g_reject_count[P_COUNT];
static int    g_ignored_count[N_IGNORED];

static int
split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *p = line;

    while (count < max_fields)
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

/** @brief Индекс параметра по названию; -1, если такого нет. */
static int
param_index(const char *name)
{
    for (int i = 0; i < P_COUNT; ++i)
    {
        if (strcmp(name, g_param_names[i]) == 0)
        {
            return i;
        }
    }
    return -1;
}

/** @brief Индекс параметра, который в наборе есть, но в тело не идёт; -1, если
 *         такого нет. */
static int
ignored_index(const char *name)
{
    for (int i = 0; i < N_IGNORED; ++i)
    {
        if (strcmp(name, g_ignored_names[i]) == 0)
        {
            return i;
        }
    }
    return -1;
}

/** @brief Минуты от поступления в ОРИТ из «ЧЧ:ММ». */
static int
parse_time(const char *text)
{
    int hh = 0;
    int mm = 0;

    if (sscanf(text, "%d:%d", &hh, &mm) != 2)
    {
        return -1;
    }
    return hh * 60 + mm;
}

/** @brief Запомнить измерение в дне: последнее, наименьшее, наибольшее. */
static void
note_value(day_t *day, int index, double value)
{
    if (day->has[index] == 0)
    {
        day->lowest[index] = value;
        day->highest[index] = value;
        day->has[index] = 1;
    }
    else
    {
        if (value < day->lowest[index])
        {
            day->lowest[index] = value;
        }
        if (value > day->highest[index])
        {
            day->highest[index] = value;
        }
    }
    day->last[index] = value;
}

/** @brief Разбор одной записи: строки «время,параметр,значение». */
static int
read_stay(const char *path, stay_t *stay)
{
    FILE *file = fopen(path, "r");
    char  line[MAX_LINE];

    if (file == NULL)
    {
        return 0;
    }
    memset(stay, 0, sizeof(*stay));
    stay->age = -1;
    stay->gender = -1;
    stay->icu_type = -1;
    stay->height_cm = -1.0;

    while (fgets(line, sizeof(line), file) != NULL)
    {
        char *fields[4];
        int   count = split_csv(line, fields, 4);
        int   minute;
        int   index;
        double value;

        if (count < 3)
        {
            continue;
        }
        if (strcmp(fields[0], "Time") == 0)
        {
            continue; /* заголовок */
        }
        minute = parse_time(fields[0]);
        if (minute < 0 || minute >= MAX_DAYS * MINUTES_PER_DAY)
        {
            continue;
        }
        if (ignored_index(fields[1]) >= 0)
        {
            ++g_ignored_count[ignored_index(fields[1])];
            continue;
        }
        index = param_index(fields[1]);
        if (index < 0)
        {
            ++stay->unknown_lines;
            continue;
        }
        value = atof(fields[2]);
        if (value < 0.0)
        {
            continue; /* −1 означает «не измерено» */
        }
        if (value < g_lo[index] || value > g_hi[index])
        {
            ++stay->rejected;
            ++g_reject_count[index];
            continue;
        }

        if (g_stat_count[index] == 0)
        {
            g_stat_min[index] = value;
            g_stat_max[index] = value;
        }
        else
        {
            if (value < g_stat_min[index])
            {
                g_stat_min[index] = value;
            }
            if (value > g_stat_max[index])
            {
                g_stat_max[index] = value;
            }
        }
        ++g_stat_count[index];

        {
            day_t *day = &stay->days[minute / MINUTES_PER_DAY];

            if (index == P_URINE)
            {
                /* Диурез — поток: за день складывается. */
                day->urine_ml += value;
                ++day->urine_entries;
                continue;
            }
            if (index == P_FIO2)
            {
                day->fio2_value = value;
                day->fio2_known = 1;
            }
            if (index == P_PAO2)
            {
                /* Дыхание: худшее отношение PaO₂/FiO₂ за день. Без записанной
                 * FiO₂ считаем воздух: 0,21, и отмечаем это отдельно. */
                const double fio2 = day->fio2_known ? day->fio2_value : 0.21;
                const double ratio = value / fio2;

                if (day->fio2_known == 0)
                {
                    day->fio2_assumed = 1;
                }
                if (day->has_ratio == 0 || ratio < day->ratio_min)
                {
                    day->ratio_min = ratio;
                    day->has_ratio = 1;
                }
            }
            note_value(day, index, value * g_scale[index]);
        }
    }
    fclose(file);

    /* Описания койки: возраст, пол, тип ОРИТ, рост. */
    for (int d = 0; d < MAX_DAYS; ++d)
    {
        day_t *day = &stay->days[d];

        if (stay->age < 0 && day->has[P_AGE])
        {
            stay->age = (int) day->last[P_AGE];
        }
        if (stay->gender < 0 && day->has[P_GENDER])
        {
            stay->gender = (int) day->last[P_GENDER];
        }
        if (stay->icu_type < 0 && day->has[P_ICU_TYPE])
        {
            stay->icu_type = (int) day->last[P_ICU_TYPE];
        }
        if (stay->height_cm < 0.0 && day->has[P_HEIGHT])
        {
            stay->height_cm = day->last[P_HEIGHT];
        }
        /* MAP из неинвазивной пары: считаем, как только известны оба числа. */
        if (day->has[P_SYSABP] && day->has[P_DIASABP])
        {
            const double map = (day->last[P_SYSABP] + 2.0 * day->last[P_DIASABP]) / 3.0;

            if (day->has_map_pair == 0 || map < day->map_pair_low)
            {
                day->map_pair_low = map;
                day->has_map_pair = 1;
            }
        }
        if (day->has[P_NISYSABP] && day->has[P_NIDIASABP])
        {
            const double map = (day->last[P_NISYSABP] + 2.0 * day->last[P_NIDIASABP]) / 3.0;

            if (day->has_map_pair == 0 || map < day->map_pair_low)
            {
                day->map_pair_low = map;
                day->has_map_pair = 1;
            }
        }
    }
    return 1;
}

/** @brief MAP дня: последний — для состояния, худший — для балла SOFA. */
static void
map_of(const day_t *day, double *last, double *worst, int *has)
{
    double worst_value = 0.0;
    int    worst_count = 0;

    *last = -1.0;
    *worst = -1.0;
    *has = 0;

    if (day->has[P_MAP])
    {
        *last = day->last[P_MAP];
        worst_value = day->lowest[P_MAP];
        worst_count = 1;
        *has = 1;
    }
    else if (day->has[P_NIMAP])
    {
        *last = day->last[P_NIMAP];
        worst_value = day->lowest[P_NIMAP];
        worst_count = 1;
        *has = 1;
    }
    else if (day->has_map_pair)
    {
        *last = day->map_pair_low;
        worst_value = day->map_pair_low;
        worst_count = 1;
        *has = 1;
    }
    if (worst_count == 1)
    {
        *worst = worst_value;
    }
}

/** @brief Балл почек по диурезу за сутки (без креатинина). */
static int
renal_by_urine(double urine_ml)
{
    if (urine_ml < SOFA_URINE_B4)
    {
        return 4;
    }
    if (urine_ml < SOFA_URINE_B3)
    {
        return 3;
    }
    return 0;
}

/**
 * @brief Баллы SOFA-6 за день: компоненты, сумма и число посчитанных
 *        компонентов.
 *
 * @param day День пребывания.
 * @param parts Число посчитанных компонентов (0…6).
 * @param total Сумма баллов.
 * @param total_creat То же, но почечный компонент только по креатинину.
 * @param comp Баллы компонентов: дыхание, свёртывание, печень, ССС, ЦНС, почки.
 * @param comp_creat То же, но почки только по креатинину.
 * @param mask Битовая маска посчитанных компонентов.
 * @param mask_creat То же, но почечный компонент только по креатинину.
 */
static void
sofa_of_day(const day_t *day, int *parts, int *total, int *total_creat, int comp[6],
            int comp_creat[6], int *mask, int *mask_creat)
{
    int    resp = 0;
    int    coag = 0;
    int    liver = 0;
    int    cardio = 0;
    int    cns = 0;
    int    renal = 0;
    int    renal_creat = 0;
    int    count = 0;
    int    bits = 0;
    int    has_creat = 0;
    int    ventilated = (day->has[P_MECHVENT] && day->highest[P_MECHVENT] > 0.5) ? 1 : 0;
    double map_last = -1.0;
    double map_worst = -1.0;
    int    has_map = 0;

    map_of(day, &map_last, &map_worst, &has_map);

    if (day->has_ratio)
    {
        /* Отношение уже посчитано: худшее за день. FiO₂ = 1 — отношение не
         * меняется, пороги те же. */
        resp = sofa_grade_respiratory(day->ratio_min, 1.0, ventilated);
        ++count;
        bits |= 1;
    }
    if (day->has[P_PLATELETS])
    {
        coag = sofa_grade_coagulation(day->lowest[P_PLATELETS]);
        ++count;
        bits |= 2;
    }
    if (day->has[P_BILIRUBIN])
    {
        liver = sofa_grade_liver(day->highest[P_BILIRUBIN]);
        ++count;
        bits |= 4;
    }
    if (has_map)
    {
        /* Вазопрессоров в наборе нет: выше одного балла не набрать. */
        cardio = sofa_grade_cardiovascular(map_worst);
        ++count;
        bits |= 8;
    }
    if (day->has[P_GCS])
    {
        cns = sofa_grade_cns(day->lowest[P_GCS]);
        ++count;
        bits |= 16;
    }
    if (day->has[P_CREATININE])
    {
        /* Худший из двух: по креатинину и по диурезу за сутки. */
        renal = sofa_grade_renal_full(day->highest[P_CREATININE], day->urine_ml);
        renal_creat = sofa_grade_renal(day->highest[P_CREATININE]);
        ++count;
        bits |= 32;
        has_creat = 1;
    }
    else if (day->urine_entries > 0)
    {
        renal = renal_by_urine(day->urine_ml);
        ++count;
        bits |= 32;
    }
    *parts = count;
    *total = resp + coag + liver + cardio + cns + renal;
    *total_creat = resp + coag + liver + cardio + cns + renal_creat;
    *mask = bits;
    /* Без диуреза почечный компонент есть только там, где измерен креатинин. */
    *mask_creat = has_creat ? (bits | 32) : (bits & ~32);
    comp[0] = resp;
    comp[1] = coag;
    comp[2] = liver;
    comp[3] = cardio;
    comp[4] = cns;
    comp[5] = renal;
    comp_creat[0] = resp;
    comp_creat[1] = coag;
    comp_creat[2] = liver;
    comp_creat[3] = cardio;
    comp_creat[4] = cns;
    comp_creat[5] = renal_creat;
}

/**
 * @brief SOFA по окну пребывания: худший балл каждого компонента за окно.
 *
 * Так определена шкала: SOFA — это худший балл в окне, а не худший день целиком.
 * Компонент, измеренный только в одном дне окна, берётся из этого дня.
 *
 * @param comp Баллы компонентов по дням.
 * @param mask Битовая маска посчитанных компонентов по дням.
 * @param parts Число посчитанных компонентов (0…6).
 * @param total Сумма баллов.
 */
static void
sofa_of_window(const int comp[MAX_DAYS][6], const int mask[MAX_DAYS], int *parts, int *total)
{
    int count = 0;
    int sum = 0;

    for (int c = 0; c < 6; ++c)
    {
        int worst = 0;

        if ((mask[0] & (1 << c)) == 0 && (mask[1] & (1 << c)) == 0)
        {
            continue;
        }
        ++count;
        if (mask[0] & (1 << c))
        {
            worst = comp[0][c];
        }
        if ((mask[1] & (1 << c)) && comp[1][c] > worst)
        {
            worst = comp[1][c];
        }
        sum += worst;
    }
    *parts = count;
    *total = sum;
}

/** @brief Значение параметра дня или −1, если его не было. */
static double
value_of(const day_t *day, int index)
{
    return day->has[index] ? day->last[index] : -1.0;
}

/** @brief Вес дня: записанный вес дня, иначе последний известный. */
static double
weight_of(const stay_t *stay, const day_t *day)
{
    if (day->has[P_WEIGHT])
    {
        return day->last[P_WEIGHT];
    }
    for (int d = MAX_DAYS - 1; d >= 0; --d)
    {
        if (stay->days[d].has[P_WEIGHT])
        {
            return stay->days[d].last[P_WEIGHT];
        }
    }
    return -1.0;
}

/**
 * @brief Обработка одного набора: каталог с записями и файл исходов.
 *
 * @param dir Каталог с файлами записей.
 * @param path_outcomes Файл исходов: в нём RecordID всех коек набора.
 * @param file_out Открытый файл состояний.
 * @return Число прочитанных записей; -1, если исходы не открылись.
 */
static int
process_set(const char *dir, const char *path_outcomes, FILE *file_out)
{
    FILE *file_outcomes;
    char  line[MAX_LINE];
    int   records = 0;
    int   written = 0;
    int   missing = 0;
    int   rejected_total = 0;
    int   unknown_total = 0;
    int   urine_rows = 0;
    int   urine_huge = 0;
    double urine_sum = 0.0;

    memset(g_stat_count, 0, sizeof(g_stat_count));
    memset(g_stat_min, 0, sizeof(g_stat_min));
    memset(g_stat_max, 0, sizeof(g_stat_max));
    memset(g_reject_count, 0, sizeof(g_reject_count));
    memset(g_ignored_count, 0, sizeof(g_ignored_count));

    file_outcomes = fopen(path_outcomes, "r");
    if (file_outcomes == NULL)
    {
        fprintf(stderr, "build_cinc2012_states: не могу открыть %s\n", path_outcomes);
        return -1;
    }

    /* Первая строка файла исходов — заголовок. */
    if (fgets(line, sizeof(line), file_outcomes) == NULL)
    {
        fprintf(stderr, "build_cinc2012_states: пустой файл исходов\n");
        fclose(file_outcomes);
        return -1;
    }

    while (fgets(line, sizeof(line), file_outcomes) != NULL)
    {
        char  *fields[8];
        int    count = split_csv(line, fields, 8);
        int    record_id;
        char   path[1024];
        stay_t stay;

        if (count < 1)
        {
            continue;
        }
        record_id = atoi(fields[0]);
        if (record_id <= 0)
        {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%d.txt", dir, record_id);
        if (!read_stay(path, &stay))
        {
            ++missing;
            continue;
        }
        stay.record_id = record_id;
        rejected_total += stay.rejected;
        unknown_total += stay.unknown_lines;
        ++records;

        int comp[MAX_DAYS][6];
        int comp_creat[MAX_DAYS][6];
        int mask[MAX_DAYS];
        int mask_creat[MAX_DAYS];
        int parts[MAX_DAYS];
        int total[MAX_DAYS];
        int total_creat[MAX_DAYS];
        int window_parts = 0;
        int window_total = 0;
        int window_parts_creat = 0;
        int window_total_creat = 0;

        for (int d = 0; d < MAX_DAYS; ++d)
        {
            sofa_of_day(&stay.days[d], &parts[d], &total[d], &total_creat[d], comp[d],
                        comp_creat[d], &mask[d], &mask_creat[d]);
        }
        sofa_of_window(comp, mask, &window_parts, &window_total);
        sofa_of_window(comp_creat, mask_creat, &window_parts_creat, &window_total_creat);

        for (int d = 0; d < MAX_DAYS; ++d)
        {
            const day_t *day = &stay.days[d];
            double       map_last = -1.0;
            double       map_worst = -1.0;
            int          has_map = 0;
            int          any = 0;

            map_of(day, &map_last, &map_worst, &has_map);

            for (int i = 0; i < P_COUNT; ++i)
            {
                if (day->has[i])
                {
                    any = 1;
                    break;
                }
            }
            if (any == 0 && day->urine_entries == 0)
            {
                continue; /* дня нет */
            }

            if (day->urine_entries > 0)
            {
                ++urine_rows;
                urine_sum += day->urine_ml;
                if (day->urine_ml > 5000.0)
                {
                    ++urine_huge;
                }
            }

            fprintf(file_out,
                    "%d,%d,%d,%d,%.1f,%.1f,%d,"
                    "%.1f,%.1f,%.1f,%.1f,%d,"
                    "%.4f,%.4f,%.1f,%.1f,%.3f,%.1f,%.1f,%.1f,%.1f,"
                    "%.2f,%.2f,%.1f,%.3f,%.1f,%.2f,%.1f,%.2f,%.2f,%.1f,%.2f,%.1f,"
                    "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",
                    record_id, d, stay.age, stay.gender, stay.height_cm,
                    weight_of(&stay, day), stay.icu_type,
                    value_of(day, P_HR), value_of(day, P_RESPRATE), value_of(day, P_TEMP),
                    day->urine_entries > 0 ? day->urine_ml : -1.0, day->urine_entries,
                    value_of(day, P_SAO2), value_of(day, P_FIO2), value_of(day, P_PAO2),
                    value_of(day, P_PACO2), value_of(day, P_PH), value_of(day, P_GCS),
                    value_of(day, P_PLATELETS), value_of(day, P_WBC), value_of(day, P_HCT),
                    value_of(day, P_BILIRUBIN), value_of(day, P_CREATININE),
                    value_of(day, P_BUN), value_of(day, P_GLUCOSE), value_of(day, P_NA),
                    value_of(day, P_K), value_of(day, P_HCO3), value_of(day, P_LACTATE),
                    value_of(day, P_ALBUMIN), value_of(day, P_CHOLESTEROL),
                    has_map ? map_last : -1.0,
                    day->has[P_MECHVENT] ? day->last[P_MECHVENT] : -1.0,
                    comp[d][0], comp[d][1], comp[d][2], comp[d][3], comp[d][4], comp[d][5],
                    total[d], parts[d], total_creat[d], day->fio2_assumed,
                    window_total, window_parts, window_total_creat, window_parts_creat);
            ++written;
        }
    }
    fclose(file_outcomes);

    fprintf(stderr,
            "build_cinc2012_states: %s: записей=%d, строк=%d, нет файла=%d, "
            "отброшено неправдоподобных=%d, неизвестных параметров=%d\n",
            dir, records, written, missing, rejected_total, unknown_total);
    fprintf(stderr, "--- параметры в единицах набора (проверка единиц по диапазону) ---\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        if (g_stat_count[i] == 0)
        {
            continue;
        }
        fprintf(stderr, "  %-12s %-6s n=%-9d min=%-12.4g max=%-12.4g", g_param_names[i],
                g_param_units[i], g_stat_count[i], g_stat_min[i], g_stat_max[i]);
        if (g_reject_count[i] > 0)
        {
            fprintf(stderr, "  отброшено вне границ: %d", g_reject_count[i]);
        }
        fprintf(stderr, "\n");
    }
    fprintf(stderr, "--- параметры набора, которые в тело не идут ---\n");
    for (int i = 0; i < N_IGNORED; ++i)
    {
        fprintf(stderr, "  %-12s n=%d\n", g_ignored_names[i], g_ignored_count[i]);
    }
    if (urine_rows > 0)
    {
        fprintf(stderr,
                "--- диурез: строк с измерением=%d, средняя сумма за день=%.0f мл, "
                "сумма >5000 мл: %d строк ---\n",
                urine_rows, urine_sum / (double) urine_rows, urine_huge);
    }
    return records;
}

int
main(int argc, char **argv)
{
    const char *path_out;
    FILE       *file_out;
    int         total_records = 0;

    if (argc < 5 || ((argc - 2) % 2) != 0)
    {
        fprintf(stderr,
                "usage: build_cinc2012_states <выход.csv> <каталог> <исходы.txt> "
                "[<каталог> <исходы.txt> ...]\n");
        return 1;
    }
    path_out = argv[1];

    file_out = fopen(path_out, "wb");
    if (file_out == NULL)
    {
        fprintf(stderr, "build_cinc2012_states: не могу создать %s\n", path_out);
        return 1;
    }

    fprintf(file_out,
            "record_id,day,age,gender,height_cm,weight_kg,icu_type,hr,resp_rate,temp,urine_ml,"
            "urine_entries,sao2,fio2,pao2,paco2,ph,gcs,platelets,wbc,hct,bilirubin_umol,"
            "creatinine_umol,bun_mgdl,glucose_mmol,na,k,hco3,lactate,albumin_gdl,"
            "cholesterol_mgdl,map,mechvent,sofa_resp,sofa_coag,sofa_liver,sofa_cv,sofa_cns,"
            "sofa_renal,sofa_total,sofa_parts,sofa_total_creat,fio2_assumed,"
            "sofa_window_total,sofa_window_parts,sofa_window_total_creat,"
            "sofa_window_parts_creat\n");

    for (int i = 2; i + 1 < argc; i += 2)
    {
        const int records = process_set(argv[i], argv[i + 1], file_out);

        if (records < 0)
        {
            fclose(file_out);
            return 1;
        }
        total_records += records;
    }
    fclose(file_out);

    fprintf(stderr, "build_cinc2012_states: всего записей=%d\n", total_records);
    return 0;
}