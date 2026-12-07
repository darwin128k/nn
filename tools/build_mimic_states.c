/**
 * @file build_mimic_states.c
 * @brief Дневные состояния тела из MIMIC-IV (PhysioNet), та же схема, что у
 *        Sepsis-2019: одна строка на день пребывания в ОРИТ.
 *
 * Назначение: измерить, что лечение делает с телом. В MIMIC-IV есть всё, чего
 * не хватало телу: препараты (inputevents, prescriptions), исход
 * (hospital_expire_flag), инфекция (микробиология) и показатели по дням.
 * Измерение идёт по коду eva: тот же набор показателей, тот же балл SOFA-4
 * (nn/src/sofa.h), то же правило «последнее изmеренное значение дня».
 *
 * Вход: каталог с подкаталогами hosp/ и icu/ (файлы CSV.gz). Разбирается и
 * демо-набор MIMIC-IV (2.2, открыт), и полный (3.1, по DUA): схема таблиц одна,
 * а itemid берутся не из списка, а из справочников d_items и d_labitems по
 * названию - версия набора может отличаться, а названия одинаковы.
 *
 * День считается от поступления в ОРИТ (intime), день 0 - первые сутки.
 * Значение показателя за день - последнее измеренное в этот день (как в
 * build_sepsis_states).
 *
 * Выход: CSV с колонками Sepsis-2019 (чтобы работали уже написанные
 * инструменты nn) и добавленными: лечение (антибиотики, вазопрессоры,
 * вентиляция), инфекция и исход.
 *
 * Запуск: build_mimic_states <каталог> <выход.csv>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#define N_IND 13
#define MAX_LINE 65536
#define MAX_FIELDS 128
#define MAX_DAYS_PER_STAY 400

static const char *const g_indicators[N_IND] = {
    "HR", "SBP", "DBP", "Resp", "O2Sat", "Temp", "Hgb", "WBC", "Platelets", "Glucose",
    "Creatinine", "MAP", "Bilirubin_total",
};

#define IDX_HR 0
#define IDX_SBP 1
#define IDX_DBP 2
#define IDX_RESP 3
#define IDX_SPO2 4
#define IDX_TEMP 5
#define IDX_HGB 6
#define IDX_WBC 7
#define IDX_PLT 8
#define IDX_GLU 9
#define IDX_CRE 10
#define IDX_MAP 11
#define IDX_BIL 12

/* Правдоподобные границы: значения вне их невозможны для живого человека и
 * в измерение не идут (те же границы, что в build_sepsis_states). */
static const double g_lo[N_IND] = {15.0, 20.0, 10.0, 0.5, 0.20, 25.0,
                                   30.0, 0.5, 10.0, 0.50, 10.0, 20.0, 0.1};
static const double g_hi[N_IND] = {300.0, 300.0, 150.0, 60.0, 1.0, 45.0,
                                   220.0, 100.0, 1200.0, 40.0, 1500.0, 160.0, 1100.0};

/* Множители перевода в единицы eva: SpO2 -> доля, глюкоза -> ммоль/л,
 * креатинин и билирубин -> мкмоль/л. Применяются, когда единица в данных
 * отличается от единицы eva (указана в uom строки). */
static const double g_scale[N_IND] = {1.0, 1.0, 1.0, 1.0, 0.01, 1.0, 1.0, 1.0,
                                       1.0, 0.05551, 88.4, 1.0, 17.104};

/* Антибиотики, которые считаем лечением инфекции (по названию препарата). */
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

/* ------------------------------------------------------------------------- */
/* Общие мелочи                                                               */

static int
contains_ci(const char *haystack, const char *needle)
{
    size_t nlen = strlen(needle);
    if (nlen == 0)
    {
        return 1;
    }
    for (const char *p = haystack; *p != '\0'; ++p)
    {
        size_t i = 0;
        while (i < nlen && p[i] != '\0')
        {
            char a = p[i];
            char b = needle[i];
            if (a >= 'A' && a <= 'Z')
            {
                a = (char) (a - 'A' + 'a');
            }
            if (b >= 'A' && b <= 'Z')
            {
                b = (char) (b - 'A' + 'a');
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

static int
parse_double(const char *text, double *out)
{
    if (text[0] == '\0' || text[0] == 'N' || text[0] == 'n')
    {
        return 0;
    }
    char  *end = NULL;
    double v   = strtod(text, &end);
    if (end == text)
    {
        return 0;
    }
    *out = v;
    return 1;
}

static long long
parse_long(const char *text)
{
    if (text[0] == '\0')
    {
        return 0;
    }
    return strtoll(text, NULL, 10);
}

/* Время "YYYY-MM-DD HH:MM:SS" в минутах от 2000-01-01 (days_from_civil).
 * Даты в MIMIC-IV сдвинуты, но внутри набора сравнимы. */
static long long
parse_time(const char *text)
{
    int year  = 0;
    int month = 0;
    int day   = 0;
    int hour  = 0;
    int min   = 0;

    if (sscanf(text, "%d-%d-%d %d:%d", &year, &month, &day, &hour, &min) < 3)
    {
        return -1;
    }

    int y = year;
    y -= (month <= 2) ? 1 : 0;
    const int      era  = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe  = (unsigned) (y - era * 400);
    const unsigned doy  = (unsigned) ((153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1);
    const unsigned doe  = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const long long days = (long long) era * 146097 + (long long) doe - 719468;

    return days * 1440 + (long long) hour * 60 + min;
}

/* ------------------------------------------------------------------------- */
/* Хеш-таблица: целочисленный ключ -> значение                               */

#define HASH_SIZE 1048576

typedef struct int_map
{
    long long *keys;
    int       *values;
    int        count;
    int        cap;
} int_map_t;

static void
map_init(int_map_t *map, int cap)
{
    map->cap = cap;
    map->count = 0;
    map->keys = malloc(sizeof(long long) * (size_t) cap);
    map->values = malloc(sizeof(int) * (size_t) cap);
    for (int i = 0; i < cap; ++i)
    {
        map->keys[i] = -1;
        map->values[i] = -1;
    }
}

static unsigned long long
hash_of(long long key)
{
    unsigned long long h = (unsigned long long) key;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ULL;
    h ^= h >> 33;
    return h;
}

static void
map_put(int_map_t *map, long long key, int value)
{
    if (map->count * 2 >= map->cap)
    {
        fprintf(stderr, "build_mimic_states: хеш переполнен\n");
        exit(1);
    }
    unsigned long long h = hash_of(key) & (unsigned long long) (map->cap - 1);
    while (map->keys[h] != -1)
    {
        if (map->keys[h] == key)
        {
            map->values[h] = value;
            return;
        }
        h = (h + 1) & (unsigned long long) (map->cap - 1);
    }
    map->keys[h] = key;
    map->values[h] = value;
    ++map->count;
}

static int
map_get(const int_map_t *map, long long key)
{
    unsigned long long h = hash_of(key) & (unsigned long long) (map->cap - 1);
    while (map->keys[h] != -1)
    {
        if (map->keys[h] == key)
        {
            return map->values[h];
        }
        h = (h + 1) & (unsigned long long) (map->cap - 1);
    }
    return -1;
}

/* ------------------------------------------------------------------------- */
/* Чтение CSV                                                                 */

typedef struct reader
{
    gzFile file;
    char   line[MAX_LINE];
    char  *fields[MAX_FIELDS];
    int    count;
} reader_t;


static int split_csv(char *line, char **fields, int max_fields);

static int
reader_open_optional(reader_t *r, const char *path)
{
    memset(r, 0, sizeof(*r));
    r->file = gzopen(path, "rb");
    if (r->file == NULL)
    {
        return 0;
    }
    if (gzgets(r->file, r->line, MAX_LINE) == NULL)
    {
        gzclose(r->file);
        r->file = NULL;
        return 0;
    }
    size_t len = strlen(r->line);
    while (len > 0 && (r->line[len - 1] == '\n' || r->line[len - 1] == '\r'))
    {
        r->line[--len] = '\0';
    }
    r->count = split_csv(r->line, r->fields, MAX_FIELDS);
    return 1;
}

/* Обязательный файл набора: нет его - измерять нечего. */
static void
require_file(const char *path)
{
    gzFile f = gzopen(path, "rb");
    if (f == NULL)
    {
        fprintf(stderr, "build_mimic_states: нет обязательного файла %s\n", path);
        exit(1);
    }
    gzclose(f);
}

/* Путь к файлу внутри каталога набора. */
static char *
join_path(char *out, size_t size, const char *dir, const char *name)
{
    snprintf(out, size, "%s/%s", dir, name);
    return out;
}

/* Разбор строки CSV с кавычками: значение в кавычках может содержать запятую,
 * кавычка внутри экранируется удвоением. */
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
reader_next(reader_t *r)
{
    if (gzgets(r->file, r->line, MAX_LINE) == NULL)
    {
        return 0;
    }
    size_t len = strlen(r->line);
    while (len > 0 && (r->line[len - 1] == '\n' || r->line[len - 1] == '\r'))
    {
        r->line[--len] = '\0';
    }
    r->count = split_csv(r->line, r->fields, MAX_FIELDS);
    return 1;
}

static void
reader_close(reader_t *r)
{
    if (r->file != NULL)
    {
        gzclose(r->file);
        r->file = NULL;
    }
}

static int
column_index(reader_t *r, const char *name)
{
    for (int i = 0; i < r->count; ++i)
    {
        if (strcmp(r->fields[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

static const char *
field_at(reader_t *r, int index)
{
    if (index < 0 || index >= r->count)
    {
        return "";
    }
    return r->fields[index];
}

/* ------------------------------------------------------------------------- */
/* Справочники itemid                                                          */

static int_map_t g_chart_item;  /* itemid -> номер показателя */
static int_map_t g_lab_item;    /* itemid -> номер показателя */
static int_map_t g_temp_f;      /* itemid температуры в градусах Фаренгейта */
static int_map_t g_temp_c;      /* itemid температуры в градусах Цельсия */
static int_map_t g_gcs_eye;     /* шкала комы: открытие глаз */
static int_map_t g_gcs_verbal;  /* шкала комы: речь */
static int_map_t g_gcs_motor;   /* шкала комы: двигательный */
static int_map_t g_gcs_total;   /* готовый балл шкалы комы */
static int_map_t g_pao2;        /* парциальное давление кислорода */
static int_map_t g_fio2;        /* доля кислорода во вдыхаемом воздухе */
static int_map_t g_urine;       /* выведенная моча */
static int_map_t g_vaso_item;   /* вазопрессор: itemid -> вид препарата */

/* Названия показателей vitals: отбор по названию строки справочника, а не по
 * списку itemid: в наборе есть версии CareVue и MetaVision, номера в них
 * разные, а названия одинаковые. */
static void
classify_chart_label(const char *label, int itemid)
{
    if (contains_ci(label, "alarm") != 0)
    {
        return;
    }
    if (contains_ci(label, "desat limit") != 0 || contains_ci(label, "sensor in place") != 0)
    {
        return;
    }
    if (contains_ci(label, "%o2") != 0 || contains_ci(label, "arterial o2") != 0)
    {
        return;
    }

    const int systolic    = contains_ci(label, "systolic") != 0;
    const int diastolic   = contains_ci(label, "diastolic") != 0;
    const int mean        = contains_ci(label, "mean") != 0;
    const int pressure    = contains_ci(label, "blood pressure") != 0;
    const int arterial    = contains_ci(label, "arterial") != 0;
    const int noninvasive = contains_ci(label, "non invasive") != 0;

    if (systolic && (pressure || arterial || noninvasive))
    {
        map_put(&g_chart_item, itemid, IDX_SBP);
        return;
    }
    if (diastolic && (pressure || arterial || noninvasive))
    {
        map_put(&g_chart_item, itemid, IDX_DBP);
        return;
    }
    if (mean && (pressure || arterial || noninvasive))
    {
        map_put(&g_chart_item, itemid, IDX_MAP);
        return;
    }
    if (strcmp(label, "Heart Rate") == 0)
    {
        map_put(&g_chart_item, itemid, IDX_HR);
        return;
    }
    if (strcmp(label, "Respiratory Rate") == 0)
    {
        map_put(&g_chart_item, itemid, IDX_RESP);
        return;
    }
    if (contains_ci(label, "o2 saturation") != 0 || contains_ci(label, "spo2") != 0 ||
        contains_ci(label, "pulse ox") != 0)
    {
        map_put(&g_chart_item, itemid, IDX_SPO2);
        return;
    }
    if (contains_ci(label, "temperature f") != 0 || strcmp(label, "Temperature Fahrenheit") == 0)
    {
        map_put(&g_chart_item, itemid, IDX_TEMP);
        map_put(&g_temp_f, itemid, 1);
        return;
    }
    if (contains_ci(label, "temperature c") != 0 || strcmp(label, "Temperature Celsius") == 0)
    {
        map_put(&g_chart_item, itemid, IDX_TEMP);
        map_put(&g_temp_c, itemid, 1);
    }
}

/* Шкала комы: три компонента или готовый балл. Названия в наборе разные
 * ("GCS - Eye Opening", "GCSEyeApacheIIValue", "GCS Total"), суть одна. */
static void
classify_gcs_label(const char *label, int itemid)
{
    if (contains_ci(label, "gcs") == 0)
    {
        return;
    }
    if (contains_ci(label, "eye") != 0)
    {
        map_put(&g_gcs_eye, itemid, 1);
    }
    else if (contains_ci(label, "verbal") != 0)
    {
        map_put(&g_gcs_verbal, itemid, 1);
    }
    else if (contains_ci(label, "motor") != 0)
    {
        map_put(&g_gcs_motor, itemid, 1);
    }
    else
    {
        map_put(&g_gcs_total, itemid, 1);
    }
}

/* Кислород: парциальное давление и доля во вдыхаемом воздухе. */
static void
classify_oxygen_label(const char *label, int itemid)
{
    if (contains_ci(label, "arterial o2 pressure") != 0 || contains_ci(label, "pao2") != 0)
    {
        map_put(&g_pao2, itemid, 1);
        return;
    }
    if (contains_ci(label, "fio2") != 0 && contains_ci(label, "challenge") == 0 &&
        contains_ci(label, "ecmo") == 0)
    {
        map_put(&g_fio2, itemid, 1);
        return;
    }
    /* В MetaVision доля кислорода во вдыхаемом воздухе называется "Inspired O2
     * Fraction": слова "fio2" в подписи нет, а это основной источник. Без
     * этой ветки дыхательный компонент SOFA остаётся пустым. */
    if (contains_ci(label, "inspired o2 fraction") != 0)
    {
        map_put(&g_fio2, itemid, 1);
    }
}

/* Вазопрессоры. В наборе CareVue (демо MIMIC-IV) у inputevents нет категории
 * "Vasopressor" - там "01-Drips" и подобные, - поэтому препарат опознаётся по
 * справочнику d_items, по названию. Значение карты - вид препарата:
 * 1 норадреналин, 2 допамин, 3 адреналин, 4 добутамин, 5 прочее (вазопресин,
 * фенилэфрин). В опубликованной таблице SOFA (Vincent 1996) дозы указаны
 * только для допамина, адреналина и норадреналина, поэтому для прочих важен
 * сам факт назначения. */
static void
classify_vasopressor_label(const char *label, int itemid)
{
    if (contains_ci(label, "intubation") != 0)
    {
        return;
    }
    int kind = 0;
    if (contains_ci(label, "norepinephrine") != 0)
    {
        kind = 1;
    }
    else if (contains_ci(label, "dopamine") != 0)
    {
        kind = 2;
    }
    else if (contains_ci(label, "epinephrine") != 0)
    {
        kind = 3;
    }
    else if (contains_ci(label, "dobutamine") != 0)
    {
        kind = 4;
    }
    else if (contains_ci(label, "phenylephrine") != 0 || contains_ci(label, "vasopressin") != 0)
    {
        kind = 5;
    }
    if (kind != 0)
    {
        map_put(&g_vaso_item, itemid, kind);
    }
}

/* Моча: выведенная. Остальные выделения (грудная трубка, стома, желчь) в
 * счёт мочи не идут, поэтому отбор строгий. */
static void
classify_urine_label(const char *label, int itemid)
{
    if (contains_ci(label, "urine out") != 0 || strcmp(label, "Foley") == 0 ||
        strcmp(label, "Void") == 0 || strcmp(label, "Condom Cath") == 0 ||
        strcmp(label, "Urine output_ApacheIV") == 0 ||
        strcmp(label, "Incontinent/voids (estimate)") == 0)
    {
        map_put(&g_urine, itemid, 1);
    }
}

/* Названия анализов: точное совпадение, кроме лейкоцитов и билирубина, где в
 * наборе есть варианты написания. */
static void
classify_lab_label(const char *label, int itemid)
{
    if (strcmp(label, "Platelet Count") == 0)
    {
        map_put(&g_lab_item, itemid, IDX_PLT);
    }
    else if (strcmp(label, "Hemoglobin") == 0)
    {
        map_put(&g_lab_item, itemid, IDX_HGB);
    }
    else if (strcmp(label, "White Blood Cell Count") == 0 ||
             strcmp(label, "White Blood Cells") == 0)
    {
        map_put(&g_lab_item, itemid, IDX_WBC);
    }
    else if (strcmp(label, "Glucose") == 0)
    {
        map_put(&g_lab_item, itemid, IDX_GLU);
    }
    else if (strcmp(label, "Creatinine") == 0)
    {
        map_put(&g_lab_item, itemid, IDX_CRE);
    }
    else if (strcmp(label, "Bilirubin, Total") == 0 || strcmp(label, "Bilirubin Total") == 0)
    {
        map_put(&g_lab_item, itemid, IDX_BIL);
    }
}

/* ------------------------------------------------------------------------- */
/* Пребывания в ОРИТ                                                           */

typedef struct day_state
{
    double value[N_IND];
    int    measured[N_IND];
    int    abx_events;
    int    vaso_events;
    int    vent_events;
    /* Полная SOFA: то, чего в Sepsis-2019 не было. */
    double gcs[3];           /* открытие глаз, речь, двигательный */
    int    gcs_has[3];
    double gcs_total;        /* готовый балл, если он записан в данных */
    int    gcs_total_measured;
    double pao2;
    int    pao2_measured;
    double fio2;             /* доля (0-1) */
    int    fio2_measured;
    double urine_ml;
    int    urine_measured;
    /* Дозы вазопрессоров за день: в опубликованной таблице SOFA балл ССС
     * зависит от дозы, а не только от факта назначения. */
    double vaso_dose_norepi;      /* норадреналин, мкг/кг/мин */
    double vaso_dose_dopamine;    /* допамин, мкг/кг/мин */
    double vaso_dose_epinephrine; /* адреналин, мкг/кг/мин */
    int    vaso_dobutamine;       /* добутамин: в таблице доза не нужна */
    int    vaso_other;            /* вазопресин, фенилэфрин: дозы в таблице нет */
} day_state_t;

typedef struct stay
{
    long long subject_id;
    long long hadm_id;
    long long stay_id;
    long long intime;
    long long outtime;
    int       age;
    int       male;
    int       died_hosp;
    int       died_icu;
    long long icu_minutes;
    long long hosp_minutes;
    long long abx_minutes;   /* первый антибиотик, минуты от intime; -1 нет */
    long long vaso_minutes;  /* первый вазопрессор */
    long long vent_minutes;  /* первая вентиляция */
    long long micro_minutes; /* первая положительная культура */
    int       next_stay;     /* другое пребывание того же приёма */
    day_state_t *days;
    int          day_count;
    int          day_cap;
} stay_t;

static stay_t  *g_stays;
static int      g_stay_count;
static int      g_stay_cap;
static int_map_t g_stay_index;  /* stay_id -> номер пребывания */
static int_map_t g_hadm_stay;   /* hadm_id -> первое пребывание приёма */

static int
stay_index_of(long long stay_id)
{
    const int found = map_get(&g_stay_index, stay_id);
    if (found >= 0)
    {
        return found;
    }
    if (g_stay_count >= g_stay_cap)
    {
        g_stay_cap = (g_stay_cap == 0) ? 1024 : g_stay_cap * 2;
        g_stays = realloc(g_stays, sizeof(stay_t) * (size_t) g_stay_cap);
    }
    stay_t *s = &g_stays[g_stay_count];
    memset(s, 0, sizeof(*s));
    s->stay_id      = stay_id;
    s->abx_minutes  = -1;
    s->vaso_minutes = -1;
    s->vent_minutes = -1;
    s->micro_minutes = -1;
    s->next_stay    = -1;
    map_put(&g_stay_index, stay_id, g_stay_count);
    ++g_stay_count;
    return g_stay_count - 1;
}

/* День пребывания (0 - первые сутки) для времени; -1, если время вне пребывания. */
static int
stay_day(const stay_t *stay, long long time)
{
    if (time < stay->intime)
    {
        return -1;
    }
    if (stay->outtime > 0 && time > stay->outtime)
    {
        return -1;
    }
    return (int) ((time - stay->intime) / 1440);
}

static day_state_t *
stay_day_state(stay_t *stay, int day)
{
    if (day < 0 || day >= MAX_DAYS_PER_STAY)
    {
        return NULL;
    }
    if (day >= stay->day_cap)
    {
        int cap = (stay->day_cap == 0) ? 8 : stay->day_cap;
        while (cap <= day)
        {
            cap *= 2;
        }
        stay->days = realloc(stay->days, sizeof(day_state_t) * (size_t) cap);
        memset(stay->days + stay->day_cap, 0,
               sizeof(day_state_t) * (size_t) (cap - stay->day_cap));
        stay->day_cap = cap;
    }
    if (day >= stay->day_count)
    {
        stay->day_count = day + 1;
    }
    return &stay->days[day];
}

/* Пребывание того же приёма, в которое попадает время (первое, если время
 * вне всех пребываний приёма). */
static stay_t *
stay_of_admission(long long subject_id, long long hadm_id, long long time)
{
    int index = map_get(&g_hadm_stay, hadm_id);
    if (index < 0)
    {
        return NULL;
    }
    stay_t *first = &g_stays[index];
    if (first->subject_id != subject_id)
    {
        return NULL;
    }
    for (stay_t *s = first; s != NULL; s = (s->next_stay >= 0) ? &g_stays[s->next_stay] : NULL)
    {
        if (time >= s->intime && (s->outtime <= 0 || time <= s->outtime))
        {
            return s;
        }
    }
    return first;
}

/* ------------------------------------------------------------------------- */
/* Пациенты и приёмы                                                          */

typedef struct patient
{
    long long subject_id;
    int       anchor_age;
    int       anchor_year;
    int       male;
} patient_t;

static patient_t *g_patients;
static int        g_patient_count;
static int        g_patient_cap;
static int_map_t  g_patient_index;

static patient_t *
patient_get(long long subject_id)
{
    const int found = map_get(&g_patient_index, subject_id);
    if (found >= 0)
    {
        return &g_patients[found];
    }
    if (g_patient_count >= g_patient_cap)
    {
        g_patient_cap = (g_patient_cap == 0) ? 1024 : g_patient_cap * 2;
        g_patients = realloc(g_patients, sizeof(patient_t) * (size_t) g_patient_cap);
    }
    patient_t *p = &g_patients[g_patient_count];
    memset(p, 0, sizeof(*p));
    p->subject_id = subject_id;
    map_put(&g_patient_index, subject_id, g_patient_count);
    ++g_patient_count;
    return p;
}

typedef struct admission
{
    long long subject_id;
    long long hadm_id;
    long long admit_time;
    int       admit_year;
    int       death_flag;
} admission_t;

static admission_t *g_admissions;
static int          g_admission_count;
static int          g_admission_cap;
static int_map_t    g_admission_index;

static admission_t *
admission_get(long long hadm_id)
{
    const int found = map_get(&g_admission_index, hadm_id);
    if (found >= 0)
    {
        return &g_admissions[found];
    }
    if (g_admission_count >= g_admission_cap)
    {
        g_admission_cap = (g_admission_cap == 0) ? 1024 : g_admission_cap * 2;
        g_admissions = realloc(g_admissions, sizeof(admission_t) * (size_t) g_admission_cap);
    }
    admission_t *a = &g_admissions[g_admission_count];
    memset(a, 0, sizeof(*a));
    a->hadm_id = hadm_id;
    map_put(&g_admission_index, hadm_id, g_admission_count);
    ++g_admission_count;
    return a;
}

/* ------------------------------------------------------------------------- */
/* Таблицы                                                                     */

static void
load_chart_items(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_id = column_index(&r, "itemid");
    const int col_label = column_index(&r, "label");
    const int col_link = column_index(&r, "linksto");
    while (reader_next(&r) != 0)
    {
        const long long itemid = parse_long(field_at(&r, col_id));
        const char *label = field_at(&r, col_label);
        if (itemid <= 0 || label[0] == '\0')
        {
            continue;
        }
        classify_chart_label(label, (int) itemid);
        classify_gcs_label(label, (int) itemid);
        classify_oxygen_label(label, (int) itemid);
        classify_vasopressor_label(label, (int) itemid);
        if (contains_ci(field_at(&r, col_link), "outputevents") != 0)
        {
            classify_urine_label(label, (int) itemid);
        }
    }
    reader_close(&r);
}

static void
load_lab_items(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_id = column_index(&r, "itemid");
    const int col_label = column_index(&r, "label");
    while (reader_next(&r) != 0)
    {
        const long long itemid = parse_long(field_at(&r, col_id));
        const char *label = field_at(&r, col_label);
        if (itemid > 0 && label[0] != '\0')
        {
            classify_lab_label(label, (int) itemid);
        }
    }
    reader_close(&r);
}

static void
load_patients(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_subject = column_index(&r, "subject_id");
    const int col_gender = column_index(&r, "gender");
    const int col_age = column_index(&r, "anchor_age");
    const int col_year = column_index(&r, "anchor_year");
    while (reader_next(&r) != 0)
    {
        patient_t *p = patient_get(parse_long(field_at(&r, col_subject)));
        p->male = (strcmp(field_at(&r, col_gender), "M") == 0) ? 1 : 0;
        p->anchor_age = (int) parse_long(field_at(&r, col_age));
        p->anchor_year = (int) parse_long(field_at(&r, col_year));
    }
    reader_close(&r);
}

static void
load_admissions(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_subject = column_index(&r, "subject_id");
    const int col_hadm = column_index(&r, "hadm_id");
    const int col_admit = column_index(&r, "admittime");
    const int col_death = column_index(&r, "hospital_expire_flag");
    while (reader_next(&r) != 0)
    {
        const long long hadm = parse_long(field_at(&r, col_hadm));
        admission_t *a = admission_get(hadm);
        a->subject_id = parse_long(field_at(&r, col_subject));
        a->admit_time = parse_time(field_at(&r, col_admit));
        a->death_flag = (int) parse_long(field_at(&r, col_death));
        char year_buf[8];
        snprintf(year_buf, sizeof(year_buf), "%.4s", field_at(&r, col_admit));
        a->admit_year = atoi(year_buf);
    }
    reader_close(&r);
}

static void
load_icustays(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_subject = column_index(&r, "subject_id");
    const int col_hadm = column_index(&r, "hadm_id");
    const int col_stay = column_index(&r, "stay_id");
    const int col_in = column_index(&r, "intime");
    const int col_out = column_index(&r, "outtime");

    while (reader_next(&r) != 0)
    {
        const long long stay_id = parse_long(field_at(&r, col_stay));
        const int stay_index = stay_index_of(stay_id);
        stay_t *s = &g_stays[stay_index];
        s->subject_id = parse_long(field_at(&r, col_subject));
        s->hadm_id = parse_long(field_at(&r, col_hadm));
        s->intime = parse_time(field_at(&r, col_in));
        s->outtime = parse_time(field_at(&r, col_out));
        if (s->intime < 0)
        {
            s->intime = 0;
        }
        if (s->outtime < s->intime)
        {
            s->outtime = s->intime;
        }
        s->icu_minutes = (s->outtime - s->intime);

        const int first = map_get(&g_hadm_stay, s->hadm_id);
        if (first < 0)
        {
            map_put(&g_hadm_stay, s->hadm_id, stay_index);
        }
        else
        {
            s->next_stay = g_stays[first].next_stay;
            g_stays[first].next_stay = stay_index;
        }
    }
    reader_close(&r);
}

/* Значение показателя с приведением к единицам eva. */
static double
convert_value(int index, const char *uom, double value)
{
    switch (index)
    {
        case IDX_SPO2:
            if (contains_ci(uom, "%") != 0 || value > 1.5)
            {
                value *= g_scale[index];
            }
            return value;
        case IDX_GLU:
        case IDX_CRE:
        case IDX_BIL:
            if (contains_ci(uom, "mg/dL") != 0)
            {
                value *= g_scale[index];
            }
            return value;
        case IDX_HGB:
            if (contains_ci(uom, "g/L") != 0)
            {
                value *= 0.1;
            }
            return value;
        case IDX_WBC:
        case IDX_PLT:
            if (contains_ci(uom, "/uL") != 0 && contains_ci(uom, "K/uL") == 0 &&
                contains_ci(uom, "10*3/uL") == 0)
            {
                value *= 1000.0;
            }
            return value;
        default:
            return value;
    }
}

/* Показатели из chartevents: последнее измеренное значение дня. */
static void
load_chartevents(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_stay = column_index(&r, "stay_id");
    const int col_time = column_index(&r, "charttime");
    const int col_item = column_index(&r, "itemid");
    const int col_value = column_index(&r, "valuenum");
    const int col_uom = column_index(&r, "valueuom");

    while (reader_next(&r) != 0)
    {
        const long long itemid = parse_long(field_at(&r, col_item));
        double value = 0.0;
        if (parse_double(field_at(&r, col_value), &value) == 0)
        {
            continue;
        }
        const int stay_index = map_get(&g_stay_index, parse_long(field_at(&r, col_stay)));
        if (stay_index < 0)
        {
            continue;
        }
        stay_t *s = &g_stays[stay_index];
        const long long time = parse_time(field_at(&r, col_time));
        day_state_t *d = stay_day_state(s, stay_day(s, time));
        if (d == NULL)
        {
            continue;
        }

        /* Шкала комы: три компонента или готовый балл. */
        if (map_get(&g_gcs_eye, itemid) >= 0)
        {
            if (value >= 1.0 && value <= 6.0)
            {
                d->gcs[0] = value;
                d->gcs_has[0] = 1;
            }
            continue;
        }
        if (map_get(&g_gcs_verbal, itemid) >= 0)
        {
            if (value >= 1.0 && value <= 5.0)
            {
                d->gcs[1] = value;
                d->gcs_has[1] = 1;
            }
            continue;
        }
        if (map_get(&g_gcs_motor, itemid) >= 0)
        {
            if (value >= 1.0 && value <= 6.0)
            {
                d->gcs[2] = value;
                d->gcs_has[2] = 1;
            }
            continue;
        }
        if (map_get(&g_gcs_total, itemid) >= 0)
        {
            if (value >= 3.0 && value <= 15.0)
            {
                d->gcs_total = value;
                d->gcs_total_measured = 1;
            }
            continue;
        }
        /* Кислород: PaO2 в мм рт. ст., FiO2 как доля. */
        if (map_get(&g_pao2, itemid) >= 0)
        {
            if (value > 20.0 && value < 700.0)
            {
                d->pao2 = value;
                d->pao2_measured = 1;
            }
            continue;
        }
        if (map_get(&g_fio2, itemid) >= 0)
        {
            double fraction = value;
            if (fraction > 1.0)
            {
                fraction /= 100.0;
            }
            if (fraction > 0.05 && fraction <= 1.0)
            {
                d->fio2 = fraction;
                d->fio2_measured = 1;
            }
            continue;
        }

        const int index = map_get(&g_chart_item, itemid);
        if (index < 0)
        {
            continue;
        }
        const char *uom = field_at(&r, col_uom);
        if (index == IDX_TEMP && map_get(&g_temp_f, itemid) >= 0)
        {
            value = (value - 32.0) * 5.0 / 9.0;
        }
        else
        {
            value = convert_value(index, uom, value);
        }
        if (value < g_lo[index] || value > g_hi[index])
        {
            continue;
        }

        d->value[index] = value;
        d->measured[index] = 1;
    }
    reader_close(&r);
}

/* Проверка давлений после чтения за день (как в build_sepsis_states):
 *   - диастолическое не ниже систолического - оба не измерены;
 *   - измеренное MAP, не сходящееся с давлением, - не измерено;
 *   - если MAP не измеряли, оно считается из давления: (SBP + 2 * DBP) / 3
 *     (в eva формула применяется в данных, а не в модели). */
static void
check_pressures(stay_t *stay)
{
    for (int d = 0; d < stay->day_count; ++d)
    {
        day_state_t *st = &stay->days[d];
        if (st->measured[IDX_SBP] != 0 && st->measured[IDX_DBP] != 0 &&
            st->value[IDX_DBP] >= st->value[IDX_SBP])
        {
            st->measured[IDX_SBP] = 0;
            st->measured[IDX_DBP] = 0;
        }
        if (st->measured[IDX_MAP] != 0 && st->measured[IDX_SBP] != 0 &&
            st->measured[IDX_DBP] != 0)
        {
            const double expected = (st->value[IDX_SBP] + 2.0 * st->value[IDX_DBP]) / 3.0;
            if (st->value[IDX_MAP] < expected - 30.0 || st->value[IDX_MAP] > expected + 30.0)
            {
                st->measured[IDX_MAP] = 0;
            }
        }
        if (st->measured[IDX_MAP] == 0 && st->measured[IDX_SBP] != 0 &&
            st->measured[IDX_DBP] != 0)
        {
            const double derived = (st->value[IDX_SBP] + 2.0 * st->value[IDX_DBP]) / 3.0;
            if (derived >= g_lo[IDX_MAP] && derived <= g_hi[IDX_MAP])
            {
                st->value[IDX_MAP] = derived;
                st->measured[IDX_MAP] = 1;
            }
        }
    }
}

/* Анализы из labevents: лаборатория не знает пребывания в ОРИТ, поэтому день
 * ищется по времени внутри пребывания того же приёма. */
static void
load_labevents(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_subject = column_index(&r, "subject_id");
    const int col_hadm = column_index(&r, "hadm_id");
    const int col_time = column_index(&r, "charttime");
    const int col_item = column_index(&r, "itemid");
    const int col_value = column_index(&r, "valuenum");
    const int col_uom = column_index(&r, "valueuom");

    while (reader_next(&r) != 0)
    {
        const int index = map_get(&g_lab_item, parse_long(field_at(&r, col_item)));
        if (index < 0)
        {
            continue;
        }
        double value = 0.0;
        if (parse_double(field_at(&r, col_value), &value) == 0)
        {
            continue;
        }
        value = convert_value(index, field_at(&r, col_uom), value);
        if (value < g_lo[index] || value > g_hi[index])
        {
            continue;
        }

        const long long subject = parse_long(field_at(&r, col_subject));
        const long long hadm = parse_long(field_at(&r, col_hadm));
        const long long time = parse_time(field_at(&r, col_time));
        stay_t *s = stay_of_admission(subject, hadm, time);
        if (s == NULL)
        {
            continue;
        }
        day_state_t *d = stay_day_state(s, stay_day(s, time));
        if (d == NULL)
        {
            continue;
        }
        d->value[index] = value;
        d->measured[index] = 1;
    }
    reader_close(&r);
}

/* Препарат: антибиотик ли по названию. */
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

/* Внутрибольничные назначения: первый антибиотик по времени. */
static void
load_prescriptions(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_subject = column_index(&r, "subject_id");
    const int col_hadm = column_index(&r, "hadm_id");
    const int col_time = column_index(&r, "starttime");
    const int col_drug = column_index(&r, "drug");

    while (reader_next(&r) != 0)
    {
        if (is_antibiotic(field_at(&r, col_drug)) == 0)
        {
            continue;
        }
        const long long subject = parse_long(field_at(&r, col_subject));
        const long long hadm = parse_long(field_at(&r, col_hadm));
        const long long time = parse_time(field_at(&r, col_time));
        if (time < 0)
        {
            continue;
        }
        stay_t *s = stay_of_admission(subject, hadm, time);
        if (s == NULL)
        {
            continue;
        }
        const long long rel = time - s->intime;
        if (s->abx_minutes < 0 || rel < s->abx_minutes)
        {
            s->abx_minutes = rel;
        }
    }
    reader_close(&r);
}

/* Доза вазопрессора в мкг/кг/мин - единица опубликованной таблицы SOFA.
 * В наборе скорость бывает в мкг/кг/мин (MetaVision) и в мкг/мин (CareVue),
 * во втором случае делим на массу тела. Вазопресин в единицах/час в таблице
 * SOFA не значится, поэтому для него дозы нет (-1). */
static double
vaso_dose_mcg_per_kg_min(const char *rate_text, const char *uom_text, double weight_kg)
{
    double rate = 0.0;
    if (parse_double(rate_text, &rate) == 0 || rate <= 0.0)
    {
        return -1.0;
    }
    if (contains_ci(uom_text, "mcg/kg/min") != 0)
    {
        return rate;
    }
    if (contains_ci(uom_text, "mcg/min") != 0 && weight_kg > 0.0)
    {
        return rate / weight_kg;
    }
    return -1.0;
}

/* Внутривенные введения: антибиотики и вазопрессоры. Вазопрессор опознаётся
 * и по категории заказа ("Vasopressor" в MetaVision), и по справочнику
 * препаратов (в CareVue категории нет - там "01-Drips" и подобные). */
static void
load_inputevents(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_stay = column_index(&r, "stay_id");
    const int col_time = column_index(&r, "starttime");
    const int col_category = column_index(&r, "ordercategoryname");
    const int col_item = column_index(&r, "itemid");
    const int col_rate = column_index(&r, "rate");
    const int col_rateuom = column_index(&r, "rateuom");
    const int col_weight = column_index(&r, "patientweight");

    while (reader_next(&r) != 0)
    {
        const char *category = field_at(&r, col_category);
        const long long itemid = parse_long(field_at(&r, col_item));
        const int kind = map_get(&g_vaso_item, itemid);
        const int is_abx = contains_ci(category, "Antibiotic") != 0;
        const int is_vaso = (contains_ci(category, "Vasopressor") != 0) || (kind >= 0);
        if (is_abx == 0 && is_vaso == 0)
        {
            continue;
        }
        const int stay_index = map_get(&g_stay_index, parse_long(field_at(&r, col_stay)));
        if (stay_index < 0)
        {
            continue;
        }
        stay_t *s = &g_stays[stay_index];
        const long long time = parse_time(field_at(&r, col_time));
        if (time < 0)
        {
            continue;
        }
        const long long rel = time - s->intime;
        const int day = stay_day(s, time);
        if (is_abx)
        {
            if (s->abx_minutes < 0 || rel < s->abx_minutes)
            {
                s->abx_minutes = rel;
            }
            day_state_t *d = stay_day_state(s, day);
            if (d != NULL)
            {
                d->abx_events++;
            }
        }
        else
        {
            if (s->vaso_minutes < 0 || rel < s->vaso_minutes)
            {
                s->vaso_minutes = rel;
            }
            day_state_t *d = stay_day_state(s, day);
            if (d != NULL)
            {
                d->vaso_events++;
                double weight = 0.0;
                if (col_weight >= 0)
                {
                    parse_double(field_at(&r, col_weight), &weight);
                }
                const double dose = vaso_dose_mcg_per_kg_min(field_at(&r, col_rate),
                                                          field_at(&r, col_rateuom), weight);
                switch (kind)
                {
                    case 1:
                        if (dose > d->vaso_dose_norepi) { d->vaso_dose_norepi = dose; }
                        if (dose < 0.0) { d->vaso_other = 1; }
                        break;
                    case 2:
                        if (dose > d->vaso_dose_dopamine) { d->vaso_dose_dopamine = dose; }
                        if (dose < 0.0) { d->vaso_other = 1; }
                        break;
                    case 3:
                        if (dose > d->vaso_dose_epinephrine) { d->vaso_dose_epinephrine = dose; }
                        if (dose < 0.0) { d->vaso_other = 1; }
                        break;
                    case 4:
                        d->vaso_dobutamine = 1;
                        break;
                    default:
                        d->vaso_other = 1;
                        break;
                }
            }
        }
    }
    reader_close(&r);
}

/* Выведенная моча за сутки: сумма записей дня. */
static void
load_outputevents(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_stay = column_index(&r, "stay_id");
    const int col_time = column_index(&r, "charttime");
    const int col_item = column_index(&r, "itemid");
    const int col_value = column_index(&r, "value");

    while (reader_next(&r) != 0)
    {
        const int itemid = (int) parse_long(field_at(&r, col_item));
        if (map_get(&g_urine, itemid) < 0)
        {
            continue;
        }
        double value = 0.0;
        if (parse_double(field_at(&r, col_value), &value) == 0)
        {
            continue;
        }
        if (value < 0.0 || value > 5000.0)
        {
            continue;
        }
        const int stay_index = map_get(&g_stay_index, parse_long(field_at(&r, col_stay)));
        if (stay_index < 0)
        {
            continue;
        }
        stay_t *s = &g_stays[stay_index];
        const long long time = parse_time(field_at(&r, col_time));
        day_state_t *d = stay_day_state(s, stay_day(s, time));
        if (d == NULL)
        {
            continue;
        }
        d->urine_ml += value;
        d->urine_measured = 1;
    }
    reader_close(&r);
}

/* Процедуры: вентиляция лёгких. */
static void
load_procedureevents(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_stay = column_index(&r, "stay_id");
    const int col_time = column_index(&r, "starttime");
    const int col_category = column_index(&r, "ordercategoryname");

    while (reader_next(&r) != 0)
    {
        if (contains_ci(field_at(&r, col_category), "Ventilation") == 0)
        {
            continue;
        }
        const int stay_index = map_get(&g_stay_index, parse_long(field_at(&r, col_stay)));
        if (stay_index < 0)
        {
            continue;
        }
        stay_t *s = &g_stays[stay_index];
        const long long time = parse_time(field_at(&r, col_time));
        if (time < 0)
        {
            continue;
        }
        const long long rel = time - s->intime;
        if (s->vent_minutes < 0 || rel < s->vent_minutes)
        {
            s->vent_minutes = rel;
        }
        day_state_t *d = stay_day_state(s, stay_day(s, time));
        if (d != NULL)
        {
            d->vent_events++;
        }
    }
    reader_close(&r);
}

/* Микробиология: положительная культура - инфекция. */
static void
load_microbiology(const char *path)
{
    reader_t r;
    if (reader_open_optional(&r, path) == 0)
    {
        return;
    }
    const int col_subject = column_index(&r, "subject_id");
    const int col_hadm = column_index(&r, "hadm_id");
    const int col_time = column_index(&r, "charttime");
    const int col_org = column_index(&r, "org_name");

    while (reader_next(&r) != 0)
    {
        if (field_at(&r, col_org)[0] == '\0')
        {
            continue;
        }
        const long long subject = parse_long(field_at(&r, col_subject));
        const long long hadm = parse_long(field_at(&r, col_hadm));
        const long long time = parse_time(field_at(&r, col_time));
        if (time < 0)
        {
            continue;
        }
        stay_t *s = stay_of_admission(subject, hadm, time);
        if (s == NULL)
        {
            continue;
        }
        const long long rel = time - s->intime;
        if (s->micro_minutes < 0 || rel < s->micro_minutes)
        {
            s->micro_minutes = rel;
        }
    }
    reader_close(&r);
}

/* ------------------------------------------------------------------------- */
/* Вывод                                                                       */

/* Часы от начала пребывания; -1, если события не было. */
static double
hours_of(long long minutes)
{
    if (minutes < 0)
    {
        return -1.0;
    }
    return (double) minutes / 60.0;
}

int
main(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: build_mimic_states <каталог> <выход.csv>\n");
        return 1;
    }
    const char *dir = argv[1];
    const char *out = argv[2];

    char path[1024];

    map_init(&g_chart_item, 1 << 17);
    map_init(&g_temp_f, 1 << 14);
    map_init(&g_temp_c, 1 << 14);
    map_init(&g_gcs_eye, 1 << 12);
    map_init(&g_gcs_verbal, 1 << 12);
    map_init(&g_gcs_motor, 1 << 12);
    map_init(&g_gcs_total, 1 << 12);
    map_init(&g_pao2, 1 << 13);
    map_init(&g_fio2, 1 << 13);
    map_init(&g_urine, 1 << 13);
    map_init(&g_vaso_item, 1 << 13);
    map_init(&g_lab_item, 1 << 16);
    map_init(&g_stay_index, 1 << 20);
    map_init(&g_hadm_stay, 1 << 20);
    map_init(&g_patient_index, 1 << 20);
    map_init(&g_admission_index, 1 << 20);

    join_path(path, sizeof(path), dir, "icu/d_items.csv.gz");
    require_file(path);
    load_chart_items(path);
    join_path(path, sizeof(path), dir, "hosp/d_labitems.csv.gz");
    require_file(path);
    load_lab_items(path);

    fprintf(stderr, "build_mimic_states: показателей vitals %d, анализов %d\n",
            g_chart_item.count, g_lab_item.count);

    join_path(path, sizeof(path), dir, "hosp/patients.csv.gz");
    require_file(path);
    load_patients(path);
    join_path(path, sizeof(path), dir, "hosp/admissions.csv.gz");
    require_file(path);
    load_admissions(path);
    join_path(path, sizeof(path), dir, "icu/icustays.csv.gz");
    require_file(path);
    load_icustays(path);

    /* Демография и исход приёма — по пребываниям. */
    for (int i = 0; i < g_stay_count; ++i)
    {
        stay_t *s = &g_stays[i];
        const int p_index = map_get(&g_patient_index, s->subject_id);
        if (p_index >= 0)
        {
            const patient_t *p = &g_patients[p_index];
            s->male = p->male;
            s->age = p->anchor_age;
            const int a_index = map_get(&g_admission_index, s->hadm_id);
            if (a_index >= 0)
            {
                const admission_t *a = &g_admissions[a_index];
                s->died_hosp = a->death_flag;
                if (p->anchor_year > 0 && a->admit_year > 0)
                {
                    s->age += a->admit_year - p->anchor_year;
                }
                if (a->admit_time > 0)
                {
                    s->hosp_minutes = s->outtime - a->admit_time;
                    if (s->hosp_minutes < 0)
                    {
                        s->hosp_minutes = 0;
                    }
                }
            }
        }
        if (s->age < 0)
        {
            s->age = 0;
        }
        if (s->age > 120)
        {
            s->age = 120;
        }
    }

    join_path(path, sizeof(path), dir, "icu/chartevents.csv.gz");
    require_file(path);
    load_chartevents(path);
    join_path(path, sizeof(path), dir, "hosp/labevents.csv.gz");
    require_file(path);
    load_labevents(path);
    join_path(path, sizeof(path), dir, "hosp/microbiologyevents.csv.gz");
    load_microbiology(path);
    join_path(path, sizeof(path), dir, "icu/inputevents.csv.gz");
    load_inputevents(path);
    join_path(path, sizeof(path), dir, "icu/outputevents.csv.gz");
    load_outputevents(path);
    join_path(path, sizeof(path), dir, "icu/procedureevents.csv.gz");
    load_procedureevents(path);
    join_path(path, sizeof(path), dir, "hosp/prescriptions.csv.gz");
    load_prescriptions(path);

    /* Проверка давлений по дням. */
    for (int i = 0; i < g_stay_count; ++i)
    {
        check_pressures(&g_stays[i]);
    }

    FILE *f = fopen(out, "wb");
    if (f == NULL)
    {
        fprintf(stderr, "build_mimic_states: не могу создать %s\n", out);
        return 1;
    }

    fprintf(f, "caseid,day,n_measured");
    for (int i = 0; i < N_IND; ++i)
    {
        fprintf(f, ",%s", g_indicators[i]);
    }
    for (int i = 0; i < N_IND; ++i)
    {
        fprintf(f, ",m_%s", g_indicators[i]);
    }
    fprintf(f, ",age,male,icu_hours,abx_hours,abx_day,abx_events,vaso_hours,vent_hours");
    fprintf(f, ",micro_hours,died_hosp,died_icu,icu_los_h,hosp_los_h");
    fprintf(f, ",gcs,m_gcs,pao2,m_pao2,fio2,m_fio2,urine_ml,m_urine,vaso_events");
    fprintf(f, ",vaso_norepi,vaso_dopamine,vaso_epinephrine,vaso_dobutamine,vaso_other,vent_day\n");

    long rows = 0;
    for (int i = 0; i < g_stay_count; ++i)
    {
        stay_t *s = &g_stays[i];
        const int abx_day = (s->abx_minutes >= 0) ? (int) (s->abx_minutes / 1440) : -1;
        for (int d = 0; d < s->day_count; ++d)
        {
            day_state_t *st = &s->days[d];
            int n_measured = 0;
            for (int k = 0; k < N_IND; ++k)
            {
                n_measured += st->measured[k];
            }
            if (n_measured == 0)
            {
                continue;
            }
            fprintf(f, "%lld,%d,%d", s->stay_id, d, n_measured);
            for (int k = 0; k < N_IND; ++k)
            {
                fprintf(f, ",%.6g", st->value[k]);
            }
            for (int k = 0; k < N_IND; ++k)
            {
                fprintf(f, ",%d", st->measured[k]);
            }
            fprintf(f, ",%d,%d,%.6g", s->age, s->male, (double) s->icu_minutes / 60.0);
            fprintf(f, ",%.6g,%d,%d", hours_of(s->abx_minutes), abx_day, st->abx_events);
            fprintf(f, ",%.6g,%.6g,%.6g", hours_of(s->vaso_minutes), hours_of(s->vent_minutes),
                    hours_of(s->micro_minutes));
            fprintf(f, ",%d,%d,%.6g,%.6g", s->died_hosp, s->died_icu,
                    (double) s->icu_minutes / 60.0, (double) s->hosp_minutes / 60.0);

            /* Шкала комы: готовый балл или сумма трёх компонентов. */
            double gcs = 0.0;
            int    gcs_measured = 0;
            if (st->gcs_total_measured != 0)
            {
                gcs = st->gcs_total;
                gcs_measured = 1;
            }
            else if (st->gcs_has[0] != 0 && st->gcs_has[1] != 0 && st->gcs_has[2] != 0)
            {
                gcs = st->gcs[0] + st->gcs[1] + st->gcs[2];
                gcs_measured = 1;
            }
            fprintf(f, ",%.6g,%d,%.6g,%d,%.6g,%d,%.6g,%d,%d", gcs, gcs_measured, st->pao2,
                    st->pao2_measured, st->fio2, st->fio2_measured, st->urine_ml,
                    st->urine_measured, st->vaso_events);
            fprintf(f, ",%.6g,%.6g,%.6g,%d,%d,%d\n", st->vaso_dose_norepi, st->vaso_dose_dopamine,
                    st->vaso_dose_epinephrine, st->vaso_dobutamine, st->vaso_other,
                    (st->vent_events > 0) ? 1 : 0);
            ++rows;
        }
    }
    fclose(f);

    fprintf(stderr, "build_mimic_states: пребываний %d, строк %ld\n", g_stay_count, rows);
    return 0;
}
