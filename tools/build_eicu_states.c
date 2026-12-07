/**
 * @file build_eicu_states.c
 * @brief Дневные состояния тела из eICU-CRD Demo v2.0 (PhysioNet, открытый).
 *
 * Назначение: второй открытый источник для конвейера SOFA-6, кроме CinC
 * Challenge 2012. Набор eICU-CRD (демо-версия 2.0) — 2 520 коек ОРИТ, 20
 * больниц, Open Data Commons: анкета, DUA и референт не нужны. В отличие от
 * CinC, здесь всё пребывание в ОРИТ, а не первые 48 часов, поэтому балл SOFA
 * считается и по дням, и по всему пребыванию.
 *
 * Таблицы набора:
 *
 *   patient.csv.gz            — пребывания: возраст, пол, рост, вес, исход в
 *                                больнице;
 *   lab.csv.gz                — лаборатория по времени (смещение в минутах от
 *                                поступления в ОРИТ);
 *   vitalPeriodic.csv.gz      — MetaVision: vitals по времени;
 *   vitalAperiodic.csv.gz     — CareVue: неинвазивное давление по времени;
 *   intakeOutput.csv.gz       — ввод и вывод, в том числе моча (дискретные записи);
 *   treatment.csv.gz          — назначения, среди них механическая вентиляция;
 *   apacheApsVar.csv.gz       — переменные APACHE при поступлении, среди них
 *                                шкала комы Глазго (глаза + речь + движения);
 *   apachePatientResult.csv.gz — балл APACHE и исходы: смерть в больнице, срок
 *                                пребывания в ОРИТ.
 *
 * День считается от поступления в ОРИТ: день 0 — первые сутки. Смещения до
 * поступления (отрицательные) в измерение не идут: это данные из приёмного
 * отделения, а не из ОРИТ; их число печатается в отчёте.
 *
 * Балл SOFA-6 считается по общим порогам nn/src/sofa.h — одно место на все
 * наборы. Как и в build_cinc2012_states, за день берётся худший компонент:
 * SOFA — это худший балл в окне, а не последний. Есть две разницы с CinC:
 *
 *   - шкала комы берётся из APACHE (одно значение на поступление), поэтому
 *     компонент ЦНС посчитан только для дня 0;
 *   - пребывание длиннее 48 часов, поэтому кроме балла за день считается балл
 *     по всему пребыванию (худший балл каждого компонента за все дни).
 *
 * Использование: build_eicu_states <каталог> <выход.csv>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "sofa.h"

#define MAX_LINE 65536
#define MAX_FIELDS 64
#define MAX_STAYS 4000
#define MAX_DAYS 60
#define HASH_SIZE 8192
#define MINUTES_PER_DAY (24 * 60)
#define FIO2_RING 4

/* Сколько интервалов ИВЛ держим на пребывание. */
#define VENT_MAX 64

/* Показатели. Порядок тот же, что в build_mimic_states, плюс то, что нужно
 * шкале SOFA. */
enum
{
    P_HR = 0,
    P_SBP,
    P_DBP,
    P_RESP,
    P_SAO2,
    P_TEMP,
    P_HGB,
    P_HCT,
    P_WBC,
    P_PLT,
    P_GLU,
    P_CRE,
    P_MAP,
    P_BIL,
    P_PAO2,
    P_FIO2,
    P_PACO2,
    P_PH,
    P_GCS,
    P_COUNT
};

static const char *const g_param_names[P_COUNT] = {
    "HR",      "SBP",       "DBP",       "Resp",    "O2Sat",      "Temp",     "Hgb",
    "Hct",     "WBC",       "Platelets", "Glucose", "Creatinine", "MAP",      "Bilirubin_total",
    "PaO2",    "FiO2",      "PaCO2",     "pH",      "GCS",
};

/* Единицы в наборе — те же, что в build_mimic_states: глюкоза в ммоль/л,
 * креатинин и билирубин в мкмоль/л, насыщение в доле. */
static const double g_scale[P_COUNT] = {
    1.0, 1.0, 1.0, 1.0, 0.01, 1.0, 1.0, 1.0, 1.0, 1.0, 0.05551, 88.4, 1.0, 17.104,
    1.0, 1.0, 1.0, 1.0, 1.0};

/* Границы правдоподобности: вне их значение невозможно для живого человека. */
static const double g_lo[P_COUNT] = {
    15.0, 20.0, 10.0, 0.5, 0.20, 25.0, 2.0, 5.0, 0.1, 5.0, 0.50, 10.0, 20.0, 0.1,
    20.0, 0.05, 10.0, 6.5, 3.0};
static const double g_hi[P_COUNT] = {
    300.0, 300.0, 150.0, 60.0, 1.0, 45.0, 22.0, 70.0, 100.0, 1200.0, 40.0, 1500.0, 160.0,
    1100.0, 700.0, 1.0, 150.0, 7.8, 15.0};

/** @brief Состояние одного дня пребывания. */
typedef struct
{
    double last[P_COUNT];    /**< последнее измерение за день */
    double lowest[P_COUNT];  /**< наименьшее измерение за день */
    double highest[P_COUNT]; /**< наибольшее измерение за день */
    int    has[P_COUNT];     /**< было ли измерение */
    double urine_ml;         /**< диурез за день, мл */
    int    urine_entries;    /**< сколько записей мочи в дне */
    double ratio_min;        /**< наименьшее PaO₂/FiO₂ за день */
    int    has_ratio;
    int    fio2_assumed;     /**< хоть одна PaO₂ без записанной FiO₂ */
    int    ventilated;       /**< была ли механическая вентиляция */
    /* Лечение: что назначали и проводили в этот день. */
    int    abx_events;      /**< назначений антибиотика в дне */
    int    vaso_events;     /**< инфузий вазопрессора в дне */
    double vaso_norepi;     /**< доза норадреналина, мкг/кг/мин */
    double vaso_dopamine;   /**< доза дофамина, мкг/кг/мин */
    double vaso_epinephrine;/**< доза адреналина, мкг/кг/мин */
    int    vaso_dobutamine; /**< была ли инфузия добутамина */
    int    vaso_other;      /**< прочие вазопрессоры (вазопрессин и другие) */
    int    vent_minutes;    /**< минут ИВЛ в дне */
} day_t;

/** @brief Описание одного пребывания. */
typedef struct
{
    int    record_id;
    int    age;
    int    gender;    /**< 0 - женщина, 1 - мужчина */
    int    unit_type; /**< 1 - CCU, 2 - кардиохирургия, 3 - терапия, 4 - хирургия */
    int    apache_score;
    int    death;         /**< 1 - умер в больнице (по таблице исходов) */
    int    death_patient; /**< 1 - умер в больнице (по таблице пребываний) */
    int    death_icu;     /**< 1 - умер в ОРИТ (по таблице пребываний) */
    int    icu_days; /**< срок пребывания в ОРИТ, сутки */
    double icu_hours; /**< срок пребывания в ОРИТ, часы */
    /* Лечение: до какого момента от поступления это случилось; -1, если не было. */
    double abx_hours;   /**< часы до первого антибиотика */
    int    abx_day;     /**< день первого антибиотика; -1 */
    double vaso_hours;  /**< часы до первого вазопрессора */
    double vent_hours;  /**< часы до первой ИВЛ */
    double micro_hours; /**< часы до первого положительного посева */
    /* Интервалы ИВЛ: в respiratoryCare один и тот же период описан в нескольких
     * строках (текущий и предыдущий), поэтому интервалы собираются, а потом
     * сливаются — иначе минуты вентиляции считаются дважды. */
    int    vent_count;
    int    vent_begin[VENT_MAX];
    int    vent_end[VENT_MAX];
    double height_cm;
    double weight_kg;
    /* Последние измеренные FiO₂ по смещению: газы крови приходят одной
     * панелью, и PaO₂ берётся в паре со своей FiO₂, а не с чужой. */
    int    fio2_offset[FIO2_RING];
    double fio2_value[FIO2_RING];
    int    fio2_next;
    day_t  days[MAX_DAYS];
} stay_t;

static stay_t *g_stays;
static int     g_hash[HASH_SIZE];
static int     g_stays_count;

/* Наблюдаемые диапазоны по показателям — в единицах nn: по ним проверяются
 * единицы, а не память. */
static int    g_stat_count[P_COUNT];
static int    g_rejected;
static double g_stat_min[P_COUNT];
static double g_stat_max[P_COUNT];

/** @brief Ячейка хеша для идентификатора пребывания. */
static int
hash_slot(int id)
{
    unsigned int h = (unsigned int) id % HASH_SIZE;

    while (g_hash[h] != 0)
    {
        if (g_stays[g_hash[h] - 1].record_id == id)
        {
            return h;
        }
        h = (h + 1) % HASH_SIZE;
    }
    return (int) h;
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
}

/** @brief Разбор строки CSV с кавычками: значение в кавычках может содержать
 *         запятую, кавычка внутри экранируется удвоением. */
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

/** @brief Индекс столбца по имени; -1, если такого столбца нет. */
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

/** @brief Сравнение без учёта регистра. */
static int
equals_ci(const char *a, const char *b)
{
    for (;; ++a, ++b)
    {
        int ca = *a;
        int cb = *b;

        if (ca >= 'A' && ca <= 'Z')
        {
            ca = ca - 'A' + 'a';
        }
        if (cb >= 'A' && cb <= 'Z')
        {
            cb = cb - 'A' + 'a';
        }
        if (ca != cb)
        {
            return 0;
        }
        if (ca == '\0')
        {
            return 1;
        }
    }
}

/**
 * @brief Показатель по названию анализа; -1, если такого в модели нет.
 *
 * Названия в eICU приведены к нижнему регистру, а единицы у них разные
 * («mmol/L», «mEq/L», «MEQ/L» и пусто), поэтому единица не сверяется: она
 * печатается в отчёте, а перевод в единицы nn сделан по названию анализа.
 */
static int
lab_index(const char *name)
{
    if (equals_ci(name, "Hct"))
    {
        return P_HCT;
    }
    if (equals_ci(name, "Hgb"))
    {
        return P_HGB;
    }
    if (equals_ci(name, "platelets x 1000"))
    {
        return P_PLT;
    }
    if (equals_ci(name, "WBC x 1000"))
    {
        return P_WBC;
    }
    if (equals_ci(name, "creatinine"))
    {
        return P_CRE;
    }
    if (equals_ci(name, "glucose") || equals_ci(name, "bedside glucose"))
    {
        return P_GLU;
    }
    if (equals_ci(name, "total bilirubin"))
    {
        return P_BIL;
    }
    if (equals_ci(name, "pH"))
    {
        return P_PH;
    }
    if (equals_ci(name, "paO2"))
    {
        return P_PAO2;
    }
    if (equals_ci(name, "paCO2"))
    {
        return P_PACO2;
    }
    if (equals_ci(name, "FiO2"))
    {
        return P_FIO2;
    }
    if (equals_ci(name, "O2 Sat (%)"))
    {
        return P_SAO2;
    }
    return -1;
}

/** @brief Анализы, которых нет в модели eva: в измерение они не идут, но их
 *         наличие считается, чтобы данные не потерялись молча. */
static int
is_extra_lab(const char *name)
{
    static const char *const g_extra[] = {"BUN",       "sodium",    "potassium",
                                          "bicarbonate", "HCO3",    "lactate",
                                          "albumin",   "total cholesterol", "calcium",
                                          "magnesium", "chloride",  "anion gap",
                                          "Total CO2", "AST (SGOT)", "ALT (SGPT)",
                                          "alkaline phos.", "troponin - I", "troponin - T",
                                          "TSH",       "free T4",   "T4",
                                          "T3",        "cortisol"};
    const int count = (int) (sizeof(g_extra) / sizeof(g_extra[0]));

    for (int i = 0; i < count; ++i)
    {
        if (equals_ci(name, g_extra[i]))
        {
            return 1;
        }
    }
    return 0;
}

/* Неизвестные анализы: имена и число измерений. Список ограничен - в отчёте
 * показываются самые частые, остальные считаются общим числом. */
#define MAX_UNKNOWN_NAMES 24

typedef struct
{
    char name[64];
    int  count;
} unknown_t;

static unknown_t g_unknown[MAX_UNKNOWN_NAMES];
static int       g_unknown_count;

/** @brief Запомнить неизвестный анализ: имя и число измерений. */
static void
note_unknown(const char *name)
{
    for (int i = 0; i < g_unknown_count; ++i)
    {
        if (equals_ci(g_unknown[i].name, name))
        {
            ++g_unknown[i].count;
            return;
        }
    }
    if (g_unknown_count < MAX_UNKNOWN_NAMES)
    {
        snprintf(g_unknown[g_unknown_count].name, sizeof(g_unknown[0].name), "%s", name);
        g_unknown[g_unknown_count].count = 1;
        ++g_unknown_count;
    }
}

/** @brief Запомнить измерение в дне: последнее, наименьшее, наибольшее. */
static void
note_value(day_t *day, int index, double value)
{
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

/**
 * @brief Взять измерение, если оно правдоподобно; иначе отбросить.
 *
 * Границы заданы в единицах nn, поэтому перевод единиц должен быть уже сделан:
 * сырые миллиграммы на децилитр сравнивать с миллимолями на литр нельзя.
 *
 * @param day День пребывания.
 * @param index Показатель.
 * @param value Значение в единицах nn.
 * @return 1, если значение взято; 0, если отброшено как неправдоподобное.
 */
static int
take_value(day_t *day, int index, double value)
{
    if (value < g_lo[index] || value > g_hi[index])
    {
        ++g_rejected;
        return 0;
    }
    note_value(day, index, value);
    return 1;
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
 * @brief Баллы SOFA-6 за день.
 *
 * @param day День пребывания.
 * @param parts Число посчитанных компонентов (0…6).
 * @param total Сумма баллов.
 * @param total_creat То же, но почки только по креатинину.
 * @param comp Баллы компонентов: дыхание, свёртывание, печень, ССС, ЦНС, почки.
 * @param mask Битовая маска посчитанных компонентов.
 */
static void
sofa_of_day(const day_t *day, int *parts, int *total, int *total_creat, int comp[6], int *mask)
{
    int resp = 0;
    int coag = 0;
    int liver = 0;
    int cardio = 0;
    int cns = 0;
    int renal = 0;
    int renal_creat = 0;
    int count = 0;
    int bits = 0;

    if (day->has_ratio)
    {
        resp = sofa_grade_respiratory(day->ratio_min, 1.0, day->ventilated);
        ++count;
        bits |= 1;
    }
    if (day->has[P_PLT])
    {
        coag = sofa_grade_coagulation(day->lowest[P_PLT]);
        ++count;
        bits |= 2;
    }
    if (day->has[P_BIL])
    {
        liver = sofa_grade_liver(day->highest[P_BIL]);
        ++count;
        bits |= 4;
    }
    if (day->has[P_MAP])
    {
        /* Вазопрессоров в наборе нет: выше одного балла не набрать. */
        cardio = sofa_grade_cardiovascular(day->lowest[P_MAP]);
        ++count;
        bits |= 8;
    }
    if (day->has[P_GCS])
    {
        cns = sofa_grade_cns(day->lowest[P_GCS]);
        ++count;
        bits |= 16;
    }
    if (day->has[P_CRE])
    {
        renal = sofa_grade_renal_full(day->highest[P_CRE], day->urine_ml);
        renal_creat = sofa_grade_renal(day->highest[P_CRE]);
        ++count;
        bits |= 32;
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
    comp[0] = resp;
    comp[1] = coag;
    comp[2] = liver;
    comp[3] = cardio;
    comp[4] = cns;
    comp[5] = renal;
}

/** @brief Есть ли в дне хоть что-то измеренное. */
static int
day_has_data(const day_t *day)
{
    for (int i = 0; i < P_COUNT; ++i)
    {
        if (day->has[i])
        {
            return 1;
        }
    }
    return 0;
}

/** @brief SOFA по пребыванию: худший балл каждого компонента за все дни. */
static void
sofa_of_stay(const stay_t *stay, int *parts, int *total)
{
    int count = 0;
    int sum = 0;

    for (int c = 0; c < 6; ++c)
    {
        int worst = 0;
        int seen = 0;

        for (int d = 0; d < MAX_DAYS; ++d)
        {
            int   parts_day = 0;
            int   total_day = 0;
            int   total_creat_day = 0;
            int   comp[6];
            int   mask = 0;

            if (day_has_data(&stay->days[d]) == 0)
            {
                continue;
            }
            sofa_of_day(&stay->days[d], &parts_day, &total_day, &total_creat_day, comp, &mask);
            if ((mask & (1 << c)) == 0)
            {
                continue;
            }
            if (seen == 0 || comp[c] > worst)
            {
                worst = comp[c];
            }
            seen = 1;
        }
        if (seen == 0)
        {
            continue;
        }
        ++count;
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

/* ------------------------------------------------------------------------- */
/* Лечение: антибиотики, вазопрессоры, ИВЛ, посевы                            */
/* ------------------------------------------------------------------------- */

/* Антибиотики, которые считаем лечением инфекции (по названию препарата).
 * Список тот же, что в build_mimic_states: мера один и тот же препарат. */
static const char *const g_antibiotics[] = {
    "ceftriaxone", "cefepime", "ceftazidime", "cefotaxime", "cefoxitin", "cefazolin",
    "ceftolozane", "ceftazobactam", "piperacillin", "piperacillin-tazobactam",
    "tazobactam", "meropenem", "imipenem", "ertapenem", "aztreonam", "vancomycin",
    "linezolid", "daptomycin", "clindamycin", "erythromycin", "azithromycin",
    "clarithromycin", "levofloxacin", "moxifloxacin", "ciprofloxacin", "ofloxacin",
    "metronidazole", "tinidazole", "gentamicin", "tobramycin", "amikacin",
    "trimethoprim", "sulfamethoxazole", "doxycycline", "minocycline", "rifampin",
    "rifampicin", "colistin", "polymyxin", "fosfomycin", "rifabutin", "amoxicillin",
    "ampicillin", "sulbactam",
};
#define N_ANTIBIOTICS ((int) (sizeof(g_antibiotics) / sizeof(g_antibiotics[0])))

/* Вазопрессоры: вид по названию препарата. */
#define VASO_NONE 0
#define VASO_NOREPI 1
#define VASO_DOPAMINE 2
#define VASO_EPINEPHRINE 3
#define VASO_DOBUTAMINE 4
#define VASO_OTHER 5

/** @brief Есть ли подстрока без учёта регистра. */
static int
contains_ci(const char *text, const char *needle)
{
    size_t nlen = strlen(needle);

    if (nlen == 0)
    {
        return 1;
    }
    for (const char *p = text; *p != '\0'; ++p)
    {
        size_t i = 0;
        while (i < nlen)
        {
            int a = p[i];
            int b = needle[i];

            if (a >= 'A' && a <= 'Z')
            {
                a = a - 'A' + 'a';
            }
            if (b >= 'A' && b <= 'Z')
            {
                b = b - 'A' + 'a';
            }
            if (a != b)
            {
                break;
            }
            ++i;
        }
        if (i == nlen)
        {
            return 1;
        }
    }
    return 0;
}

/** @brief Антибиотик ли препарат по названию. */
static int
is_antibiotic(const char *drug)
{
    for (int i = 0; i < N_ANTIBIOTICS; ++i)
    {
        if (contains_ci(drug, g_antibiotics[i]) != 0)
        {
            return 1;
        }
    }
    return 0;
}

/** @brief Какой вазопрессор по названию. */
static int
vaso_kind(const char *drug)
{
    if (contains_ci(drug, "norepinephrine") != 0)
    {
        return VASO_NOREPI;
    }
    if (contains_ci(drug, "dopamine") != 0)
    {
        return VASO_DOPAMINE;
    }
    if (contains_ci(drug, "epinephrine") != 0 || contains_ci(drug, "adrenaline") != 0)
    {
        return VASO_EPINEPHRINE;
    }
    if (contains_ci(drug, "dobutamine") != 0)
    {
        return VASO_DOBUTAMINE;
    }
    if (contains_ci(drug, "vasopressin") != 0 || contains_ci(drug, "phenylephrine") != 0
        || contains_ci(drug, "milrinone") != 0 || contains_ci(drug, "vasoactive") != 0)
    {
        return VASO_OTHER;
    }
    return VASO_NONE;
}

/**
 * @brief Доза вазопрессора в мкг/кг/мин — единица таблицы SOFA.
 *
 * В eICU единица записана в названии препарата: «Norepinephrine (mcg/kg/min)»,
 * «... (mcg/min)», «... (mg/hr)», «Vasopressin (units/hour)». Дозы в единицах
 * в час (вазопрессин) в таблице SOFA нет, для них доза -1.
 */
static double
vaso_dose_mcg_per_kg_min(const char *drug, const char *rate_text, double weight_kg)
{
    double rate = 0.0;

    if (rate_text == NULL || rate_text[0] == '\0')
    {
        return -1.0;
    }
    rate = atof(rate_text);
    if (rate <= 0.0)
    {
        return -1.0;
    }
    if (contains_ci(drug, "mcg/kg/min") != 0)
    {
        return rate;
    }
    if (contains_ci(drug, "mcg/min") != 0 && weight_kg > 0.0)
    {
        return rate / weight_kg;
    }
    if (contains_ci(drug, "mg/hr") != 0 && weight_kg > 0.0)
    {
        return rate * 1000.0 / 60.0 / weight_kg;
    }
    return -1.0;
}

/** @brief День пребывания по смещению в минутах; -1, если это до поступления. */
static int
day_of_offset(int offset)
{
    if (offset < 0)
    {
        return -1;
    }
    return offset / MINUTES_PER_DAY;
}

/**
 * @brief Антибиотики: medication.csv.gz.
 *
 * В таблице есть drugorderoffset (когда назначили) и drugstartoffset (когда
 * начали). Для «когда начали лечить» берётся drugstartoffset, а если его нет —
 * drugorderoffset: в eICU назначение часто и есть начало введения.
 */
static void
load_medication(const char *dir)
{
    char  path[1024];
    gzFile file;
    char  line[MAX_LINE];
    char *fields[MAX_FIELDS];
    int   count;
    int   i_id;
    int   i_start;
    int   i_order;
    int   i_drug;
    int   i_cancelled;

    snprintf(path, sizeof(path), "%s/medication.csv.gz", dir);
    file = gzopen(path, "rb");
    if (file == NULL)
    {
        return;
    }
    if (gzgets(file, line, MAX_LINE) == NULL)
    {
        gzclose(file);
        return;
    }
    count = split_csv(line, fields, MAX_FIELDS);
    i_id        = col_index(fields, count, "patientunitstayid");
    i_start     = col_index(fields, count, "drugstartoffset");
    i_order     = col_index(fields, count, "drugorderoffset");
    i_drug      = col_index(fields, count, "drugname");
    i_cancelled = col_index(fields, count, "drugordercancelled");

    while (gzgets(file, line, MAX_LINE) != NULL)
    {
        int index;
        int offset;
        int day;

        count = split_csv(line, fields, MAX_FIELDS);
        if (count <= i_id || i_drug < 0 || i_drug >= count)
        {
            continue;
        }
        if (i_cancelled >= 0 && i_cancelled < count
            && strcmp(fields[i_cancelled], "Yes") == 0)
        {
            continue; /* назначение отменено: препарата не давали */
        }
        if (is_antibiotic(fields[i_drug]) == 0)
        {
            continue;
        }
        index = stay_index(atoi(fields[i_id]));
        if (index < 0)
        {
            continue;
        }
        offset = atoi(fields[i_start >= 0 && i_start < count ? i_start : i_order]);
        if (offset == -9999) /* в eICU это «нет данных» */
        {
            offset = atoi(fields[i_order >= 0 && i_order < count ? i_order : i_start]);
            if (offset == -9999)
            {
                continue;
            }
        }
        if (g_stays[index].abx_hours < 0 || offset < g_stays[index].abx_hours)
        {
            g_stays[index].abx_hours = (double) offset / 60.0;
            g_stays[index].abx_day   = day_of_offset(offset);
        }
        day = day_of_offset(offset);
        if (day >= 0 && day < MAX_DAYS)
        {
            ++g_stays[index].days[day].abx_events;
        }
    }
    gzclose(file);
}

/**
 * @brief Вазопрессоры: infusiondrug.csv.gz.
 *
 * Это непрерывные введения: строка — одна инфузия, назначенная на момент
 * infusionoffset. Доза — в названии препарата (см. vaso_dose_mcg_per_kg_min).
 */
static void
load_infusiondrug(const char *dir)
{
    char  path[1024];
    gzFile file;
    char  line[MAX_LINE];
    char *fields[MAX_FIELDS];
    int   count;
    int   i_id;
    int   i_offset;
    int   i_drug;
    int   i_rate;

    snprintf(path, sizeof(path), "%s/infusiondrug.csv.gz", dir);
    file = gzopen(path, "rb");
    if (file == NULL)
    {
        return;
    }
    if (gzgets(file, line, MAX_LINE) == NULL)
    {
        gzclose(file);
        return;
    }
    count = split_csv(line, fields, MAX_FIELDS);
    i_id     = col_index(fields, count, "patientunitstayid");
    i_offset = col_index(fields, count, "infusionoffset");
    i_drug   = col_index(fields, count, "drugname");
    i_rate   = col_index(fields, count, "drugrate");

    while (gzgets(file, line, MAX_LINE) != NULL)
    {
        int    index;
        int    offset;
        int    day;
        int    kind;
        double dose;

        count = split_csv(line, fields, MAX_FIELDS);
        if (count <= i_id || i_drug < 0 || i_drug >= count)
        {
            continue;
        }
        kind = vaso_kind(fields[i_drug]);
        if (kind == VASO_NONE)
        {
            continue;
        }
        index = stay_index(atoi(fields[i_id]));
        if (index < 0)
        {
            continue;
        }
        offset = atoi(fields[i_offset >= 0 && i_offset < count ? i_offset : i_id]);
        if (g_stays[index].vaso_hours < 0 || offset < g_stays[index].vaso_hours)
        {
            g_stays[index].vaso_hours = (double) offset / 60.0;
        }
        day = day_of_offset(offset);
        if (day < 0 || day >= MAX_DAYS)
        {
            continue;
        }
        dose = vaso_dose_mcg_per_kg_min(fields[i_drug],
                                       (i_rate >= 0 && i_rate < count) ? fields[i_rate] : "",
                                       g_stays[index].weight_kg);
        {
            day_t *d = &g_stays[index].days[day];

            ++d->vaso_events;
            if (kind == VASO_NOREPI && dose > d->vaso_norepi)
            {
                d->vaso_norepi = dose;
            }
            else if (kind == VASO_DOPAMINE && dose > d->vaso_dopamine)
            {
                d->vaso_dopamine = dose;
            }
            else if (kind == VASO_EPINEPHRINE && dose > d->vaso_epinephrine)
            {
                d->vaso_epinephrine = dose;
            }
            else if (kind == VASO_DOBUTAMINE)
            {
                d->vaso_dobutamine = 1;
            }
            else if (kind == VASO_OTHER)
            {
                d->vaso_other = 1;
            }
        }
    }
    gzclose(file);
}

/**
 * @brief Разложить интервал ИВЛ по дням пребывания.
 *
 * Начало интервала может быть до поступления в ОРИТ: тогда считаем с поступления.
 */
static void
vent_add_minutes(stay_t *stay, int begin, int end)
{
    int day;

    if (begin < 0)
    {
        begin = 0;
    }
    if (end <= begin)
    {
        return;
    }
    for (day = begin / MINUTES_PER_DAY; day <= (end - 1) / MINUTES_PER_DAY; ++day)
    {
        int from = (day * MINUTES_PER_DAY > begin) ? day * MINUTES_PER_DAY : begin;
        int to   = ((day + 1) * MINUTES_PER_DAY < end) ? (day + 1) * MINUTES_PER_DAY : end;

        if (day >= 0 && day < MAX_DAYS)
        {
            stay->days[day].vent_minutes += (to - from);
        }
    }
}

/**
 * @brief Слить интервалы ИВЛ и разложить их по дням.
 *
 * В respiratoryCare один и тот же период вентиляции описан несколько раз
 * (текущий интервал в ранних строках, предыдущий — в поздних), поэтому
 * интервалы сначала объединяются, а минуты считаются по объединённым.
 */
static void
finish_ventilation(int records)
{
    for (int i = 0; i < records; ++i)
    {
        stay_t *stay = &g_stays[i];
        int     order[VENT_MAX];
        int     n = stay->vent_count;
        int     cur_begin;
        int     cur_end;
        int     a;

        if (n == 0)
        {
            continue;
        }
        for (a = 0; a < n; ++a)
        {
            order[a] = a;
        }
        for (a = 1; a < n; ++a)
        {
            int key = order[a];
            int b = a - 1;

            while (b >= 0 && stay->vent_begin[order[b]] > stay->vent_begin[key])
            {
                order[b + 1] = order[b];
                --b;
            }
            order[b + 1] = key;
        }
        cur_begin = stay->vent_begin[order[0]];
        cur_end   = stay->vent_end[order[0]];
        for (a = 1; a < n; ++a)
        {
            int b = stay->vent_begin[order[a]];
            int e = stay->vent_end[order[a]];

            if (b <= cur_end)
            {
                if (e > cur_end)
                {
                    cur_end = e;
                }
            }
            else
            {
                vent_add_minutes(stay, cur_begin, cur_end);
                cur_begin = b;
                cur_end   = e;
            }
        }
        vent_add_minutes(stay, cur_begin, cur_end);
        if (stay->vent_hours < 0.0 || (double) cur_begin < stay->vent_hours * 60.0)
        {
            stay->vent_hours = (double) cur_begin / 60.0;
        }
    }
}

/**
 * @brief ИВЛ: respiratoryCare.csv.gz.
 *
 * В строке записаны интервалы вентиляции: ventstartoffset/ventendoffset — текущий
 * интервал, priorventstartoffset/priorventendoffset — предыдущий. Отрезок в
 * минутах отсчитывается от поступления в ОРИТ; конец 0 при ненулевом начале
 * означает, что вентиляция не закончилась (её конец — выписка из ОРИТ).
 */
static void
load_respiratorycare(const char *dir)
{
    char  path[1024];
    gzFile file;
    char  line[MAX_LINE];
    char *fields[MAX_FIELDS];
    int   count;
    int   i_id;
    int   i_vs;
    int   i_ve;
    int   i_ps;
    int   i_pe;

    snprintf(path, sizeof(path), "%s/respiratoryCare.csv.gz", dir);
    file = gzopen(path, "rb");
    if (file == NULL)
    {
        return;
    }
    if (gzgets(file, line, MAX_LINE) == NULL)
    {
        gzclose(file);
        return;
    }
    count = split_csv(line, fields, MAX_FIELDS);
    i_id = col_index(fields, count, "patientunitstayid");
    i_vs = col_index(fields, count, "ventstartoffset");
    i_ve = col_index(fields, count, "ventendoffset");
    i_ps = col_index(fields, count, "priorventstartoffset");
    i_pe = col_index(fields, count, "priorventendoffset");

    while (gzgets(file, line, MAX_LINE) != NULL)
    {
        int index;
        int starts[2];
        int ends[2];
        int part;

        count = split_csv(line, fields, MAX_FIELDS);
        if (count <= i_id)
        {
            continue;
        }
        index = stay_index(atoi(fields[i_id]));
        if (index < 0)
        {
            continue;
        }
        starts[0] = (i_vs >= 0 && i_vs < count) ? atoi(fields[i_vs]) : 0;
        ends[0]   = (i_ve >= 0 && i_ve < count) ? atoi(fields[i_ve]) : 0;
        starts[1] = (i_ps >= 0 && i_ps < count) ? atoi(fields[i_ps]) : 0;
        ends[1]   = (i_pe >= 0 && i_pe < count) ? atoi(fields[i_pe]) : 0;

        for (part = 0; part < 2; ++part)
        {
            int begin = starts[part];
            int stop  = ends[part];

            if (begin == 0 && stop == 0)
            {
                continue; /* интервала нет */
            }
            if (stop == 0)
            {
                /* Вентиляция не закончилась: конец — выписка из ОРИТ. */
                stop = (int) (g_stays[index].icu_hours * 60.0);
            }
            if (g_stays[index].vent_count < VENT_MAX)
            {
                int n = g_stays[index].vent_count;

                g_stays[index].vent_begin[n] = begin;
                g_stays[index].vent_end[n]   = stop;
                ++g_stays[index].vent_count;
            }
        }
    }
    gzclose(file);
}

/**
 * @brief Посевы: microLab.csv.gz.
 *
 * Отдельного признака «положительный» в таблице нет: посев положителен, если
 * в поле organism есть возбудитель. Пусто и «mixed flora» — не положительный.
 */
static void
load_microlab(const char *dir)
{
    char  path[1024];
    gzFile file;
    char  line[MAX_LINE];
    char *fields[MAX_FIELDS];
    int   count;
    int   i_id;
    int   i_offset;
    int   i_organism;

    snprintf(path, sizeof(path), "%s/microLab.csv.gz", dir);
    file = gzopen(path, "rb");
    if (file == NULL)
    {
        return;
    }
    if (gzgets(file, line, MAX_LINE) == NULL)
    {
        gzclose(file);
        return;
    }
    count = split_csv(line, fields, MAX_FIELDS);
    i_id      = col_index(fields, count, "patientunitstayid");
    i_offset  = col_index(fields, count, "culturetakenoffset");
    i_organism = col_index(fields, count, "organism");

    while (gzgets(file, line, MAX_LINE) != NULL)
    {
        int    index;
        int    offset;
        char  *organism;

        count = split_csv(line, fields, MAX_FIELDS);
        if (count <= i_id || i_organism < 0 || i_organism >= count)
        {
            continue;
        }
        organism = fields[i_organism];
        if (organism[0] == '\0' || contains_ci(organism, "mixed flora") != 0)
        {
            continue;
        }
        index = stay_index(atoi(fields[i_id]));
        if (index < 0)
        {
            continue;
        }
        offset = atoi(fields[i_offset >= 0 && i_offset < count ? i_offset : i_id]);
        if (g_stays[index].micro_hours < 0 || offset < g_stays[index].micro_hours * 60.0)
        {
            g_stays[index].micro_hours = (double) offset / 60.0;
        }
    }
    gzclose(file);
}

int
main(int argc, char **argv)
{
    const char *dir;
    const char *path_out;
    FILE       *file_out;
    char        path[1024];
    char        line[MAX_LINE];
    int         records = 0;
    int         written = 0;
    int         skipped_before = 0;
    int         skipped_long = 0;
    int         unknown_labs = 0;
    int         extra_labs = 0;

    int         gcs_stays = 0;
    int         vent_days = 0;
    int         urine_days = 0;
    double      urine_sum = 0.0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: build_eicu_states <каталог> <выход.csv>\n");
        return 1;
    }
    dir = argv[1];
    path_out = argv[2];

    g_stays = calloc(MAX_STAYS, sizeof(stay_t));
    if (g_stays == NULL)
    {
        fprintf(stderr, "build_eicu_states: не хватило памяти\n");
        return 1;
    }

    /* Пребывания: patient.csv.gz */
    snprintf(path, sizeof(path), "%s/patient.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_gender;
        int    i_age;
        int    i_height;
        int    i_weight;
        int    i_unit;
        int    i_status;
        int    i_icu_status;
        int    i_icu_end;
        int    i_icu_start;

        if (file == NULL)
        {
            fprintf(stderr, "build_eicu_states: нет файла %s\n", path);
            return 1;
        }
        if (gzgets(file, line, MAX_LINE) == NULL)
        {
            fprintf(stderr, "build_eicu_states: пустой %s\n", path);
            return 1;
        }
        count = split_csv(line, fields, MAX_FIELDS);
        i_id = col_index(fields, count, "patientunitstayid");
        i_gender = col_index(fields, count, "gender");
        i_age = col_index(fields, count, "age");
        i_height = col_index(fields, count, "admissionheight");
        i_weight = col_index(fields, count, "admissionweight");
        i_unit = col_index(fields, count, "unittype");
        i_status = col_index(fields, count, "hospitaldischargestatus");
        i_icu_status = col_index(fields, count, "unitdischargestatus");
        i_icu_end = col_index(fields, count, "unitdischargeoffset");
        i_icu_start = col_index(fields, count, "unitadmitoffset");
        if (i_id < 0 || i_age < 0)
        {
            fprintf(stderr, "build_eicu_states: в patient.csv.gz нет нужных столбцов\n");
            return 1;
        }
        while (gzgets(file, line, MAX_LINE) != NULL)
        {
            stay_t *stay;
            int     id;

            count = split_csv(line, fields, MAX_FIELDS);
            if (count <= i_id)
            {
                continue;
            }
            id = atoi(fields[i_id]);
            if (id <= 0 || records >= MAX_STAYS)
            {
                continue;
            }
            stay = &g_stays[records];
            memset(stay, 0, sizeof(*stay));
            stay->record_id = id;
            stay->abx_hours   = -1.0;
            stay->abx_day     = -1;
            stay->vaso_hours  = -1.0;
            stay->vent_hours  = -1.0;
            stay->micro_hours = -1.0;
            stay->age = (i_age < count && fields[i_age][0] != '\0') ? atoi(fields[i_age]) : -1;
            if (stay->age > 89)
            {
                stay->age = 89; /* в наборе возраст старше 89 заменён на 89 */
            }
            if (i_gender >= 0 && i_gender < count)
            {
                stay->gender = (strcmp(fields[i_gender], "Male") == 0) ? 1 : 0;
            }
            if (i_height >= 0 && i_height < count && fields[i_height][0] != '\0')
            {
                stay->height_cm = atof(fields[i_height]);
            }
            if (i_weight >= 0 && i_weight < count && fields[i_weight][0] != '\0')
            {
                stay->weight_kg = atof(fields[i_weight]);
            }
            if (i_unit >= 0 && i_unit < count)
            {
                if (strstr(fields[i_unit], "Coronary") != NULL)
                {
                    stay->unit_type = 1;
                }
                else if (strstr(fields[i_unit], "Cardiac Surgery") != NULL)
                {
                    stay->unit_type = 2;
                }
                else if (strstr(fields[i_unit], "Medical") != NULL)
                {
                    stay->unit_type = 3;
                }
                else if (strstr(fields[i_unit], "Surgical") != NULL)
                {
                    stay->unit_type = 4;
                }
            }
            if (i_status >= 0 && i_status < count)
            {
                stay->death_patient = (strcmp(fields[i_status], "Expired") == 0) ? 1 : 0;
            }
            if (i_icu_status >= 0 && i_icu_status < count)
            {
                stay->death_icu = (strcmp(fields[i_icu_status], "Expired") == 0) ? 1 : 0;
            }
            if (i_icu_start >= 0 && i_icu_start < count && i_icu_end >= 0 && i_icu_end < count)
            {
                stay->icu_hours = ((double) atoi(fields[i_icu_end]) - (double) atoi(fields[i_icu_start]))
                                  / 60.0;
            }
            stay_insert(id);
            ++records;
        }
        gzclose(file);
    }
    fprintf(stderr, "build_eicu_states: пребываний=%d\n", records);

    /* Исходы и балл APACHE: apachePatientResult.csv.gz */
    snprintf(path, sizeof(path), "%s/apachePatientResult.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_score;
        int    i_icu;
        int    i_death;
        int    i_version;

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                count = split_csv(line, fields, MAX_FIELDS);
                i_id = col_index(fields, count, "patientunitstayid");
                i_score = col_index(fields, count, "apachescore");
                i_icu = col_index(fields, count, "actualiculos");
                i_death = col_index(fields, count, "actualhospitalmortality");
                i_version = col_index(fields, count, "apacheversion");
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    int index;

                    count = split_csv(line, fields, MAX_FIELDS);
                    if (count <= i_id)
                    {
                        continue;
                    }
                    index = stay_index(atoi(fields[i_id]));
                    if (index < 0)
                    {
                        continue;
                    }
                    /* В таблице по нескольку строк на пребывание: версии IV и
                     * IVa. Берём версию IV, а если её нет - IVa. */
                    if (i_version >= 0 && i_version < count)
                    {
                        if (strcmp(fields[i_version], "IV") != 0
                            && g_stays[index].apache_score >= 0)
                        {
                            continue;
                        }
                    }
                    if (i_score >= 0 && i_score < count)
                    {
                        g_stays[index].apache_score = atoi(fields[i_score]);
                    }
                    if (i_icu >= 0 && i_icu < count)
                    {
                        g_stays[index].icu_days = (int) atof(fields[i_icu]);
                    }
                    if (i_death >= 0 && i_death < count && strcmp(fields[i_death], "EXPIRED") == 0)
                    {
                        g_stays[index].death = 1;
                    }
                }
            }
            gzclose(file);
        }
    }

    /* Шкала комы из APACHE: apacheApsVar.csv.gz (глаза + речь + движения).
     * В APACHE эти три числа — и есть очки шкалы комы по каждой части, так
     * что шкала комы равна их сумме (4 + 5 + 6 = 15 — норма). */
    snprintf(path, sizeof(path), "%s/apacheApsVar.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_eyes;
        int    i_motor;
        int    i_verbal;

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                count = split_csv(line, fields, MAX_FIELDS);
                i_id = col_index(fields, count, "patientunitstayid");
                i_eyes = col_index(fields, count, "eyes");
                i_motor = col_index(fields, count, "motor");
                i_verbal = col_index(fields, count, "verbal");
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    int    index;
                    int    gcs;
                    double eyes;
                    double motor;
                    double verbal;

                    count = split_csv(line, fields, MAX_FIELDS);
                    if (count <= i_id)
                    {
                        continue;
                    }
                    index = stay_index(atoi(fields[i_id]));
                    if (index < 0)
                    {
                        continue;
                    }
                    eyes = (i_eyes >= 0 && i_eyes < count) ? atof(fields[i_eyes]) : -1.0;
                    motor = (i_motor >= 0 && i_motor < count) ? atof(fields[i_motor]) : -1.0;
                    verbal = (i_verbal >= 0 && i_verbal < count) ? atof(fields[i_verbal]) : -1.0;
                    if (eyes < 0.0 || motor < 0.0 || verbal < 0.0)
                    {
                        continue;
                    }
                    gcs = (int) (eyes + verbal + motor);
                    if (gcs < 3 || gcs > 15)
                    {
                        continue;
                    }
                    take_value(&g_stays[index].days[0], P_GCS, (double) gcs);
                    ++gcs_stays;
                }
            }
            gzclose(file);
        }
    }

    /* Лаборатория: lab.csv.gz */
    snprintf(path, sizeof(path), "%s/lab.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_offset;
        int    i_name;
        int    i_value;

        if (file == NULL)
        {
            fprintf(stderr, "build_eicu_states: нет файла %s\n", path);
            return 1;
        }
        if (gzgets(file, line, MAX_LINE) == NULL)
        {
            fprintf(stderr, "build_eicu_states: пустой %s\n", path);
            return 1;
        }
        count = split_csv(line, fields, MAX_FIELDS);
        i_id = col_index(fields, count, "patientunitstayid");
        i_offset = col_index(fields, count, "labresultoffset");
        i_name = col_index(fields, count, "labname");
        i_value = col_index(fields, count, "labresult");
        while (gzgets(file, line, MAX_LINE) != NULL)
        {
            int    index;
            int    offset;
            int    day;
            int    lab;
            double value;

            count = split_csv(line, fields, MAX_FIELDS);
            if (count <= i_value || count <= i_offset)
            {
                continue;
            }
            index = stay_index(atoi(fields[i_id]));
            if (index < 0)
            {
                continue;
            }
            lab = lab_index(fields[i_name]);
            if (lab < 0)
            {
                if (is_extra_lab(fields[i_name]))
                {
                    ++extra_labs;
                }
                else
                {
                    ++unknown_labs;
                    note_unknown(fields[i_name]);
                }
                continue;
            }
            offset = atoi(fields[i_offset]);
            if (offset < 0)
            {
                ++skipped_before;
                continue;
            }
            day = offset / MINUTES_PER_DAY;
            if (day >= MAX_DAYS)
            {
                ++skipped_long;
                continue;
            }
            value = atof(fields[i_value]);
            if (lab == P_SAO2 || lab == P_FIO2)
            {
                /* Насыщение и доля кислорода в наборе в процентах. */
                if (value > 1.0)
                {
                    value = value / 100.0;
                }
            }
            value *= g_scale[lab];

            if (lab == P_FIO2)
            {
                stay_t *stay = &g_stays[index];
                const int slot = stay->fio2_next;

                if (take_value(&stay->days[day], P_FIO2, value) == 0)
                {
                    continue;
                }
                stay->fio2_offset[slot] = offset;
                stay->fio2_value[slot] = value;
                stay->fio2_next = (slot + 1) % FIO2_RING;
                continue;
            }
            if (lab == P_PAO2)
            {
                /* Газы крови приходят одной панелью: у PaO₂ своя FiO₂ с тем же
                 * смещением. Если её нет — берём последнюю измеренную в дне, а
                 * если и её нет, то воздух (0,21) с отдельной отметкой. */
                stay_t *stay = &g_stays[index];
                day_t  *day_state = &stay->days[day];
                double  fio2 = -1.0;

                if (take_value(day_state, P_PAO2, value) == 0)
                {
                    continue;
                }
                for (int k = 0; k < FIO2_RING; ++k)
                {
                    if (stay->fio2_value[k] > 0.0 && stay->fio2_offset[k] == offset)
                    {
                        fio2 = stay->fio2_value[k];
                        break;
                    }
                }
                if (fio2 < 0.0 && day_state->has[P_FIO2])
                {
                    fio2 = day_state->last[P_FIO2];
                }
                if (fio2 < 0.0)
                {
                    fio2 = 0.21;
                    day_state->fio2_assumed = 1;
                }
                {
                    const double ratio = value / fio2;

                    if (day_state->has_ratio == 0 || ratio < day_state->ratio_min)
                    {
                        day_state->ratio_min = ratio;
                        day_state->has_ratio = 1;
                    }
                }
                continue;
            }
            take_value(&g_stays[index].days[day], lab, value);
        }
        gzclose(file);
    }

    /* Vitals: vitalPeriodic.csv.gz (MetaVision). */
    snprintf(path, sizeof(path), "%s/vitalPeriodic.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_offset;
        int    i_temp;
        int    i_sao2;
        int    i_hr;
        int    i_resp;
        int    i_sys;
        int    i_dia;
        int    i_mean;

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                count = split_csv(line, fields, MAX_FIELDS);
                i_id = col_index(fields, count, "patientunitstayid");
                i_offset = col_index(fields, count, "observationoffset");
                i_temp = col_index(fields, count, "temperature");
                i_sao2 = col_index(fields, count, "sao2");
                i_hr = col_index(fields, count, "heartrate");
                i_resp = col_index(fields, count, "respiration");
                i_sys = col_index(fields, count, "systemicsystolic");
                i_dia = col_index(fields, count, "systemicdiastolic");
                i_mean = col_index(fields, count, "systemicmean");
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    int    index;
                    int    offset;
                    int    day;
                    day_t *day_state;

                    count = split_csv(line, fields, MAX_FIELDS);
                    if (count <= i_id)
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
                        ++skipped_before;
                        continue;
                    }
                    day = offset / MINUTES_PER_DAY;
                    if (day >= MAX_DAYS)
                    {
                        ++skipped_long;
                        continue;
                    }
                    day_state = &g_stays[index].days[day];

                    if (i_temp >= 0 && i_temp < count && fields[i_temp][0] != '\0')
                    {
                        take_value(day_state, P_TEMP, atof(fields[i_temp]));
                    }
                    if (i_sao2 >= 0 && i_sao2 < count && fields[i_sao2][0] != '\0')
                    {
                        take_value(day_state, P_SAO2, atof(fields[i_sao2]) / 100.0);
                    }
                    if (i_hr >= 0 && i_hr < count && fields[i_hr][0] != '\0')
                    {
                        take_value(day_state, P_HR, atof(fields[i_hr]));
                    }
                    if (i_resp >= 0 && i_resp < count && fields[i_resp][0] != '\0')
                    {
                        take_value(day_state, P_RESP, atof(fields[i_resp]));
                    }
                    if (i_sys >= 0 && i_sys < count && fields[i_sys][0] != '\0')
                    {
                        take_value(day_state, P_SBP, atof(fields[i_sys]));
                    }
                    if (i_dia >= 0 && i_dia < count && fields[i_dia][0] != '\0')
                    {
                        take_value(day_state, P_DBP, atof(fields[i_dia]));
                    }
                    if (i_mean >= 0 && i_mean < count && fields[i_mean][0] != '\0')
                    {
                        take_value(day_state, P_MAP, atof(fields[i_mean]));
                    }
                    else if (day_state->has[P_SBP] && day_state->has[P_DBP])
                    {
                        const double map =
                            (day_state->last[P_SBP] + 2.0 * day_state->last[P_DBP]) / 3.0;

                        take_value(day_state, P_MAP, map);
                    }
                }
            }
            gzclose(file);
        }
    }

    /* Vitals: vitalAperiodic.csv.gz (CareVue, неинвазивное давление). */
    snprintf(path, sizeof(path), "%s/vitalAperiodic.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_offset;
        int    i_sys;
        int    i_dia;
        int    i_mean;

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                count = split_csv(line, fields, MAX_FIELDS);
                i_id = col_index(fields, count, "patientunitstayid");
                i_offset = col_index(fields, count, "observationoffset");
                i_sys = col_index(fields, count, "noninvasivesystolic");
                i_dia = col_index(fields, count, "noninvasivediastolic");
                i_mean = col_index(fields, count, "noninvasivemean");
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    int    index;
                    int    offset;
                    int    day;
                    day_t *day_state;

                    count = split_csv(line, fields, MAX_FIELDS);
                    if (count <= i_id)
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
                        ++skipped_before;
                        continue;
                    }
                    day = offset / MINUTES_PER_DAY;
                    if (day >= MAX_DAYS)
                    {
                        ++skipped_long;
                        continue;
                    }
                    day_state = &g_stays[index].days[day];

                    if (i_sys >= 0 && i_sys < count && fields[i_sys][0] != '\0')
                    {
                        take_value(day_state, P_SBP, atof(fields[i_sys]));
                    }
                    if (i_dia >= 0 && i_dia < count && fields[i_dia][0] != '\0')
                    {
                        take_value(day_state, P_DBP, atof(fields[i_dia]));
                    }
                    if (i_mean >= 0 && i_mean < count && fields[i_mean][0] != '\0')
                    {
                        take_value(day_state, P_MAP, atof(fields[i_mean]));
                    }
                }
            }
            gzclose(file);
        }
    }

    /* Моча: intakeOutput.csv.gz, строки с путём «...|Output (ml)|Urine». */
    snprintf(path, sizeof(path), "%s/intakeOutput.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_offset;
        int    i_path;
        int    i_value;

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                count = split_csv(line, fields, MAX_FIELDS);
                i_id = col_index(fields, count, "patientunitstayid");
                i_offset = col_index(fields, count, "intakeoutputoffset");
                i_path = col_index(fields, count, "cellpath");
                i_value = col_index(fields, count, "cellvaluenumeric");
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    int    index;
                    int    offset;
                    int    day;
                    double value;

                    count = split_csv(line, fields, MAX_FIELDS);
                    if (count <= i_value || count <= i_offset)
                    {
                        continue;
                    }
                    if (i_path >= 0 && i_path < count
                        && strstr(fields[i_path], "|Output (ml)|Urine") == NULL)
                    {
                        continue;
                    }
                    index = stay_index(atoi(fields[i_id]));
                    if (index < 0)
                    {
                        continue;
                    }
                    value = atof(fields[i_value]);
                    if (value < 0.0 || value > 5000.0)
                    {
                        continue;
                    }
                    offset = atoi(fields[i_offset]);
                    if (offset < 0)
                    {
                        ++skipped_before;
                        continue;
                    }
                    day = offset / MINUTES_PER_DAY;
                    if (day >= MAX_DAYS)
                    {
                        ++skipped_long;
                        continue;
                    }
                    g_stays[index].days[day].urine_ml += value;
                    ++g_stays[index].days[day].urine_entries;
                }
            }
            gzclose(file);
        }
    }

    /* Лечение: антибиотики, вазопрессоры, ИВЛ, посевы. */
    load_medication(dir);
    load_infusiondrug(dir);
    load_respiratorycare(dir);
    load_microlab(dir);
    finish_ventilation(records);

    /* Вентиляция: treatment.csv.gz, «...|mechanical ventilation». */
    snprintf(path, sizeof(path), "%s/treatment.csv.gz", dir);
    {
        gzFile file = gzopen(path, "rb");
        char  *fields[MAX_FIELDS];
        int    count;
        int    i_id;
        int    i_offset;
        int    i_string;

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                count = split_csv(line, fields, MAX_FIELDS);
                i_id = col_index(fields, count, "patientunitstayid");
                i_offset = col_index(fields, count, "treatmentoffset");
                i_string = col_index(fields, count, "treatmentstring");
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    int index;
                    int offset;
                    int day;

                    count = split_csv(line, fields, MAX_FIELDS);
                    if (count <= i_id)
                    {
                        continue;
                    }
                    if (i_string >= 0 && i_string < count
                        && strstr(fields[i_string], "mechanical ventilation") == NULL)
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
                        ++skipped_before;
                        continue;
                    }
                    day = offset / MINUTES_PER_DAY;
                    if (day >= MAX_DAYS)
                    {
                        ++skipped_long;
                        continue;
                    }
                    g_stays[index].days[day].ventilated = 1;
                }
            }
            gzclose(file);
        }
    }

    /* Выгрузка: своя строка на день пребывания. */
    file_out = fopen(path_out, "wb");
    if (file_out == NULL)
    {
        fprintf(stderr, "build_eicu_states: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(file_out,
            "record_id,day,age,gender,height_cm,weight_kg,unit_type,"
            "hr,sbp,dbp,resp_rate,sao2,temp,hgb,hct,wbc,platelets,glucose_mmol,"
            "creatinine_umol,map,bilirubin_umol,pao2,fio2,paco2,ph,gcs,"
            "urine_ml,urine_entries,mechvent,sofa_resp,sofa_coag,sofa_liver,sofa_cv,"
            "sofa_cns,sofa_renal,sofa_total,sofa_parts,sofa_total_creat,fio2_assumed,"
            "stay_sofa_total,stay_sofa_parts,apache_score,in_hospital_death,"
            "hospital_status_patient,icu_days,"
            /* Что измерено в этот день: без этих флагов «-1» не отличить от
             * измеренного значения. */
            "m_hr,m_sbp,m_dbp,m_resp_rate,m_sao2,m_temp,m_hgb,m_hct,m_wbc,m_platelets,"
            "m_glucose_mmol,m_creatinine_umol,m_map,m_bilirubin_umol,m_pao2,m_fio2,"
            "m_paco2,m_ph,m_gcs,m_urine,"
            /* Лечение: до какого момента что-то было и что делали в этот день. */
            "abx_hours,abx_day,abx_events,vaso_hours,vent_hours,micro_hours,icu_hours,"
            "died_icu,vaso_events,vaso_norepi,vaso_dopamine,vaso_epinephrine,"
            "vaso_dobutamine,vaso_other,vent_minutes\n");

    for (int i = 0; i < records; ++i)
    {
        stay_t *stay = &g_stays[i];
        int     stay_parts = 0;
        int     stay_total = 0;

        sofa_of_stay(stay, &stay_parts, &stay_total);

        for (int d = 0; d < MAX_DAYS; ++d)
        {
            const day_t *day = &stay->days[d];
            int          parts = 0;
            int          total = 0;
            int          total_creat = 0;
            int          day_comp[6];
            int          mask = 0;

            if (day_has_data(day) == 0 && day->urine_entries == 0 && day->ventilated == 0
                && day->abx_events == 0 && day->vaso_events == 0 && day->vent_minutes == 0)
            {
                continue;
            }
            sofa_of_day(day, &parts, &total, &total_creat, day_comp, &mask);

            if (day->urine_entries > 0)
            {
                ++urine_days;
                urine_sum += day->urine_ml;
            }
            if (day->ventilated)
            {
                ++vent_days;
            }

            fprintf(file_out,
                    "%d,%d,%d,%d,%.1f,%.1f,%d,"
                    "%.1f,%.1f,%.1f,%.1f,%.4f,%.1f,%.2f,%.1f,%.1f,%.1f,%.3f,"
                    "%.2f,%.1f,%.2f,%.1f,%.4f,%.1f,%.3f,%.1f,"
                    "%.1f,%d,%d,"
                    "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
                    "%d,%d,%d,%d,%d,%d,",
                    stay->record_id, d, stay->age, stay->gender, stay->height_cm, stay->weight_kg,
                    stay->unit_type,
                    value_of(day, P_HR), value_of(day, P_SBP), value_of(day, P_DBP),
                    value_of(day, P_RESP), value_of(day, P_SAO2), value_of(day, P_TEMP),
                    value_of(day, P_HGB), value_of(day, P_HCT), value_of(day, P_WBC),
                    value_of(day, P_PLT), value_of(day, P_GLU), value_of(day, P_CRE),
                    value_of(day, P_MAP), value_of(day, P_BIL), value_of(day, P_PAO2),
                    value_of(day, P_FIO2), value_of(day, P_PACO2), value_of(day, P_PH),
                    value_of(day, P_GCS),
                    day->urine_entries > 0 ? day->urine_ml : -1.0, day->urine_entries,
                    day->ventilated,
                    day_comp[0], day_comp[1], day_comp[2], day_comp[3], day_comp[4], day_comp[5],
                    total, parts, total_creat, day->fio2_assumed,
                    stay_total, stay_parts, stay->apache_score, stay->death, stay->death_patient,
                    stay->icu_days);
            fprintf(file_out,
                    "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
                    "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,"
                    "%.6g,%d,%d,%.6g,%.6g,%.6g,%.6g,%d,"
                    "%d,%.6g,%.6g,%.6g,%d,%d,%d\n",
                    day->has[P_HR], day->has[P_SBP], day->has[P_DBP], day->has[P_RESP],
                    day->has[P_SAO2], day->has[P_TEMP], day->has[P_HGB], day->has[P_HCT],
                    day->has[P_WBC], day->has[P_PLT],
                    day->has[P_GLU], day->has[P_CRE], day->has[P_MAP], day->has[P_BIL],
                    day->has[P_PAO2], day->has[P_FIO2], day->has[P_PACO2], day->has[P_PH],
                    day->has[P_GCS], (day->urine_entries > 0) ? 1 : 0,
                    stay->abx_hours, stay->abx_day, day->abx_events, stay->vaso_hours,
                    stay->vent_hours, stay->micro_hours, stay->icu_hours, stay->death_icu,
                    day->vaso_events, day->vaso_norepi, day->vaso_dopamine, day->vaso_epinephrine,
                    day->vaso_dobutamine, day->vaso_other, day->vent_minutes);
            ++written;
        }
    }
    fclose(file_out);

    fprintf(stderr,
            "build_eicu_states: пребываний=%d, строк=%d, до поступления в ОРИТ=%d, "
            "за пределом %d дней=%d, анализов вне модели=%d, неизвестных анализов=%d, "
            "отброшено вне границ=%d\n",
            records, written, skipped_before, MAX_DAYS, skipped_long, extra_labs, unknown_labs,
            g_rejected);
    fprintf(stderr, "--- прочее ---\n");
    fprintf(stderr, "  пребываний со шкалой комы: %d\n", gcs_stays);
    fprintf(stderr, "  дней с механической вентиляцией: %d\n", vent_days);
    fprintf(stderr, "  дней с измеренной мочой: %d, средняя сумма за день: %.0f мл\n", urine_days,
            (urine_days > 0) ? urine_sum / (double) urine_days : 0.0);
    {
        int stays_abx = 0;
        int stays_vaso = 0;
        int stays_vent = 0;
        int stays_micro = 0;
        int stays_vent_minutes = 0;
        double abx_sum = 0.0;
        int    abx_n = 0;

        for (int i = 0; i < records; ++i)
        {
            if (g_stays[i].abx_hours >= 0.0)
            {
                ++stays_abx;
                abx_sum += g_stays[i].abx_hours;
                ++abx_n;
            }
            if (g_stays[i].vaso_hours >= 0.0)
            {
                ++stays_vaso;
            }
            if (g_stays[i].vent_hours >= 0.0)
            {
                ++stays_vent;
            }
            if (g_stays[i].micro_hours >= 0.0)
            {
                ++stays_micro;
            }
            for (int d = 0; d < MAX_DAYS; ++d)
            {
                if (g_stays[i].days[d].vent_minutes > 0)
                {
                    ++stays_vent_minutes;
                    break;
                }
            }
        }
        fprintf(stderr, "--- лечение ---\n");
        fprintf(stderr, "  пребываний с антибиотиком: %d (среднее время до первого: %.1f ч)\n",
                stays_abx, (abx_n > 0) ? abx_sum / (double) abx_n : 0.0);
        fprintf(stderr, "  пребываний с вазопрессором: %d\n", stays_vaso);
        fprintf(stderr, "  пребываний с ИВЛ по времени: %d, с минутами ИВЛ: %d\n", stays_vent,
                stays_vent_minutes);
        fprintf(stderr, "  пребываний с положительным посевом: %d\n", stays_micro);
    }
    fprintf(stderr, "--- показатели в единицах nn (проверка единиц по диапазону) ---\n");
    for (int i = 0; i < P_COUNT; ++i)
    {
        if (g_stat_count[i] == 0)
        {
            continue;
        }
        fprintf(stderr, "  %-16s n=%-9d min=%-12.4g max=%-12.4g\n", g_param_names[i],
                g_stat_count[i], g_stat_min[i], g_stat_max[i]);
    }
    fprintf(stderr, "--- анализы, которые в модель не идут (самые частые) ---\n");
    for (;;)
    {
        int best = -1;

        for (int i = 0; i < g_unknown_count; ++i)
        {
            if (g_unknown[i].count > 0
                && (best < 0 || g_unknown[i].count > g_unknown[best].count))
            {
                best = i;
            }
        }
        if (best < 0)
        {
            break;
        }
        fprintf(stderr, "  %-28s %d\n", g_unknown[best].name, g_unknown[best].count);
        g_unknown[best].count = 0;
    }
    return 0;
}
