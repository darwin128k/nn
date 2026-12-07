/* measure_eicu_comorbidity.c - меняет ли сопутствующая болезнь исход инфекции.
 *
 * usage: measure_eicu_comorbidity <patients.csv> <past_history.csv.gz>
 *
 * На входе:
 *   patients.csv     - когорта ОРИТ, собранная ранее: caseid,age,male,max_sofa,
 *                      band,died_hosp,died_icu. Полоса band непустая - это
 *                      сепсис по правилу eva (полосы 0, 1, 2 - разные пороги).
 *   past_history.csv.gz - анамнез eICU: patientunitstayid и pasthistoryvalue
 *                      ("hypertension requiring treatment", "insulin dependent
 *                      diabetes", "CHF", "COPD - moderate", ...).
 *
 * Что считает:
 *   1. Для каждой сопутствующей болезни - умерли ли те, у кого она есть, чаще
 *      тех, у кого её нет. Сравнение идёт по полосам тяжести (band), иначе
 *      сравнение врёт: больной с диабетом и так тяжелее, и разница может быть
 *      не болезнью, а тяжестью.
 *   2. Сводный шанс по MH (Mantel-Haenszel) со стратами по полосам и 95 % доверительный
 *      интервал (Robins-Breslow-Greenland).
 *
 * Важная оговорка про "нет болезни": отсутствие записи в анамнезе - это не
 * "здоров". Поэтому группа "без болезни" - это те, у кого запись в анамнезе
 * есть, а нужной болезни в ней нет. Те, у кого записи нет вообще, считаются
 * отдельно и в сравнение не входят.
 */

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#define MAX_PATIENTS 8000
#define MAX_DISEASES 16

/** @brief Сопутствующая болезнь: как её найти в анамнезе. */
typedef struct
{
    const char *name;
    const char *needles[4];
} disease_def_t;

/**
 * @brief Болезни, которые ищем в анамнезе eICU.
 *
 * Подстроки ищутся без учёта регистра.
 */
static const disease_def_t g_diseases[MAX_DISEASES] = {
    { "диабет", { "diabetes", 0, 0, 0 } },
    { "гипертония", { "hypertension", 0, 0, 0 } },
    { "сердечная недостаточность", { "chf", "congestive heart failure", 0, 0 } },
    { "ХОБЛ", { "copd", 0, 0, 0 } },
    { "астма", { "asthma", 0, 0, 0 } },
    { "щитовидка", { "hypothyroidism", "hyperthyroidism", "thyroid", 0 } },
    { "инсульт", { "stroke", 0, 0, 0 } },
    { "инфаркт", { "mi -", "myocardial infarct", "heart attack", 0 } },
    { "фибрилляция предсердий", { "atrial fibrillation", 0, 0, 0 } },
    { "болезнь печени", { "liver", "cirrhosis", "hepatitis", 0 } },
    { "болезнь почек", { "renal", "dialysis", "chronic kidney", "ckd" } },
    { "сосуды", { "peripheral vascular", 0, 0, 0 } }
};

#define DISEASE_COUNT 12

/** @brief Полоса возраста. */
#define AGE_BANDS 4
/** @brief Полоса тяжести по максимальному SOFA. */
#define SOFA_BANDS 4

/** @brief Пациент когорты ОРИТ. */
typedef struct
{
    long caseid;
    int  age;
    int  male;
    int  max_sofa;
    int  band;    /**< -1 - не сепсис, 0..2 - полоса сепсиса. */
    int  died_hosp;
    int  died_icu;
    int  has_record; /**< Есть ли запись в анамнезе. */
    int  flags[MAX_DISEASES];
} patient_t;

static patient_t g_patients[MAX_PATIENTS];
static int        g_patients_count = 0;

/**
 * @brief Разделить строку CSV на поля по запятой.
 *
 * @param line Строка.
 * @param fields Куда класть поля.
 * @param max_fields Сколько полей взять.
 * @return Сколько полей получилось.
 */
static int
split_csv(const char *line, char **fields, int max_fields)
{
    int         count = 0;
    const char *p     = line;

    while (count < max_fields)
    {
        if (*p == '"')
        {
            ++p;
            fields[count] = (char *) p;
            while (*p != 0 && *p != '"')
            {
                ++p;
            }
            if (*p == '"')
            {
                *((char *) p) = 0;
                ++p;
            }
        }
        else
        {
            fields[count] = (char *) p;
            while (*p != 0 && *p != ',' && *p != '\n' && *p != '\r')
            {
                ++p;
            }
            if (*p == ',')
            {
                *((char *) p) = 0;
                ++p;
            }
            else if (*p != 0)
            {
                *((char *) p) = 0;
            }
        }
        ++count;
        if (*p == 0)
        {
            break;
        }
    }
    return count;
}

/**
 * @brief Найти поле по имени в первой строке.
 *
 * @param fields Поля.
 * @param count Сколько полей.
 * @param name Имя поля.
 * @return Индекс поля или -1.
 */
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

/**
 * @brief Есть ли в тексте подстрока без учёта регистра.
 *
 * @param text Текст.
 * @param needle Подстрока.
 * @return 1, если есть; 0, если нет.
 */
static int
contains_ci(const char *text, const char *needle)
{
    size_t length = strlen(needle);

    for (size_t i = 0; text[i] != 0; ++i)
    {
        size_t k = 0;

        while (k < length && text[i + k] != 0
               && tolower((unsigned char) text[i + k]) == tolower((unsigned char) needle[k]))
        {
            ++k;
        }
        if (k == length)
        {
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Найти пациента по идентификатору пребывания.
 *
 * @param caseid Идентификатор.
 * @return Индекс пациента или -1.
 */
static int
find_patient(long caseid)
{
    for (int i = 0; i < g_patients_count; ++i)
    {
        if (g_patients[i].caseid == caseid)
        {
            return i;
        }
    }
    return -1;
}

/**
 * @brief Прочитать когорту ОРИТ.
 *
 * @param path Файл CSV.
 * @return 0, если прочитан; 1, если нет.
 */
static int
read_patients(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[1024];
    char *fields[64];
    int   count;
    int   i_caseid;
    int   i_age;
    int   i_male;
    int   i_sofa;
    int   i_band;
    int   i_died_hosp;
    int   i_died_icu;

    if (file == NULL)
    {
        fprintf(stderr, "measure_eicu_comorbidity: не открылся %s\n", path);
        return 1;
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        fclose(file);
        return 1;
    }
    count    = split_csv(line, fields, 64);
    i_caseid = col_index(fields, count, "caseid");
    i_age    = col_index(fields, count, "age");
    i_male   = col_index(fields, count, "male");
    i_sofa   = col_index(fields, count, "max_sofa");
    i_band   = col_index(fields, count, "band");
    i_died_hosp = col_index(fields, count, "died_hosp");
    i_died_icu  = col_index(fields, count, "died_icu");
    if (i_caseid < 0 || i_age < 0 || i_male < 0 || i_sofa < 0 || i_band < 0 || i_died_hosp < 0
        || i_died_icu < 0)
    {
        fprintf(stderr, "measure_eicu_comorbidity: в %s нет нужных столбцов\n", path);
        fclose(file);
        return 1;
    }
    while (fgets(line, sizeof(line), file) != NULL)
    {
        patient_t *patient;

        count = split_csv(line, fields, 64);
        if (count <= i_died_icu || g_patients_count >= MAX_PATIENTS)
        {
            continue;
        }
        patient = &g_patients[g_patients_count];
        patient->caseid = atol(fields[i_caseid]);
        patient->age    = atoi(fields[i_age]);
        patient->male   = atoi(fields[i_male]);
        patient->max_sofa = atoi(fields[i_sofa]);
        patient->band   = (fields[i_band][0] == 0) ? -1 : atoi(fields[i_band]);
        patient->died_hosp = atoi(fields[i_died_hosp]);
        patient->died_icu  = atoi(fields[i_died_icu]);
        patient->has_record = 0;
        for (int i = 0; i < MAX_DISEASES; ++i)
        {
            patient->flags[i] = 0;
        }
        ++g_patients_count;
    }
    fclose(file);
    return 0;
}

/**
 * @brief Прочитать анамнез и разнести сопутствующие по пациентам.
 *
 * @param path Файл pastHistory.csv.gz.
 * @return 0, если прочитан; 1, если нет.
 */
static int
read_past_history(const char *path)
{
    gzFile file = gzopen(path, "rb");
    char   line[1024];
    char  *fields[16];
    int    count;
    int    i_id;
    int    i_value;

    if (file == NULL)
    {
        fprintf(stderr, "measure_eicu_comorbidity: не открылся %s\n", path);
        return 1;
    }
    if (gzgets(file, line, (int) sizeof(line)) == NULL)
    {
        gzclose(file);
        return 1;
    }
    count    = split_csv(line, fields, 16);
    i_id     = col_index(fields, count, "patientunitstayid");
    i_value = col_index(fields, count, "pasthistoryvalue");
    while (gzgets(file, line, (int) sizeof(line)) != NULL)
    {
        int index;

        count = split_csv(line, fields, 16);
        if (count <= i_value)
        {
            continue;
        }
        index = find_patient(atol(fields[i_id]));
        if (index < 0)
        {
            continue;
        }
        g_patients[index].has_record = 1;
        for (int i = 0; i < MAX_DISEASES; ++i)
        {
            for (int k = 0; k < 4 && g_diseases[i].needles[k] != 0; ++k)
            {
                if (contains_ci(fields[i_value], g_diseases[i].needles[k]))
                {
                    g_patients[index].flags[i] = 1;
                    break;
                }
            }
        }
    }
    gzclose(file);
    return 0;
}

/**
 * @brief Один срез сравнения: когорта и полоса.
 */
typedef struct
{
    int a; /**< С болезнью, умерли. */
    int b; /**< С болезнью, не умерли. */
    int c; /**< Без болезни, умерли. */
    int d; /**< Без болезни, не умерли. */
} stratum_t;

/**
 * @brief Полоса возраста.
 *
 * @param age Возраст, лет.
 * @return 0 - до 40, 1 - 40-59, 2 - 60-74, 3 - 75 и старше.
 */
static int
age_band(int age)
{
    if (age < 40)
    {
        return 0;
    }
    if (age < 60)
    {
        return 1;
    }
    if (age < 75)
    {
        return 2;
    }
    return 3;
}

/**
 * @brief Полоса тяжести по максимальному SOFA за пребывание.
 *
 * @param sofa Максимальный SOFA.
 * @return 0 - до 4, 1 - 4-6, 2 - 7-9, 3 - 10 и выше.
 */
static int
sofa_band(int sofa)
{
    if (sofa < 4)
    {
        return 0;
    }
    if (sofa < 7)
    {
        return 1;
    }
    if (sofa < 10)
    {
        return 2;
    }
    return 3;
}

/**
 * @brief Разнести когорту по слоям.
 *
 * @param disease Номер болезни.
 * @param cohort 0 - все пребывания (слои: возраст × тяжесть), 1 - только
 *                сепсис (слои: полоса сепсиса × возраст).
 * @param strata Куда класть слои.
 * @return Сколько слоёв получилось.
 */
static int
fill_strata(int disease, int cohort, stratum_t *strata)
{
    int count = (cohort == 0) ? (AGE_BANDS * SOFA_BANDS) : (3 * AGE_BANDS);

    for (int i = 0; i < count; ++i)
    {
        strata[i].a = 0;
        strata[i].b = 0;
        strata[i].c = 0;
        strata[i].d = 0;
    }
    for (int i = 0; i < g_patients_count; ++i)
    {
        const patient_t *patient = &g_patients[i];
        int             index;

        if (!patient->has_record)
        {
            continue;
        }
        if (cohort == 0)
        {
            index = age_band(patient->age) * SOFA_BANDS + sofa_band(patient->max_sofa);
        }
        else
        {
            if (patient->band < 0)
            {
                continue;
            }
            index = patient->band * AGE_BANDS + age_band(patient->age);
        }
        if (patient->flags[disease])
        {
            if (patient->died_hosp)
            {
                ++strata[index].a;
            }
            else
            {
                ++strata[index].b;
            }
        }
        else
        {
            if (patient->died_hosp)
            {
                ++strata[index].c;
            }
            else
            {
                ++strata[index].d;
            }
        }
    }
    return count;
}

/**
 * @brief Шанс MH по слоям и его доверительный интервал.
 *
 * В пустых ячейках добавлено 0,5 (Haldane-Anscombe): без этого MH на
 * разреженных таблицах систематически занижает шанс - в полосе, где у
 * больных не было ни одной смерти, вклад в числитель становится нулевым.
 *
 * @param strata Слои.
 * @param count Сколько слоёв.
 * @param odds Отношение шансов.
 * @param low Нижняя граница.
 * @param high Верхняя граница.
 * @return 1, если шанс посчитан; 0, если данных не хватило.
 */
static int
mantel_haenszel(const stratum_t *strata, int count, double *odds, double *low, double *high)
{
    double s1 = 0.0;
    double s2 = 0.0;
    double s3 = 0.0;
    double s4 = 0.0;
    double theta;
    double variance;
    double standard;

    for (int i = 0; i < count; ++i)
    {
        double a = (double) strata[i].a + 0.5;
        double b = (double) strata[i].b + 0.5;
        double c = (double) strata[i].c + 0.5;
        double d = (double) strata[i].d + 0.5;
        double n = a + b + c + d;

        s1 += a * d / n;
        s2 += b * c / n;
        s3 += a * d * (a + d) / (n * n);
        s4 += b * c * (b + c) / (n * n);
    }
    if (s2 <= 0.0 || s1 <= 0.0)
    {
        return 0;
    }
    theta    = s1 / s2;
    variance = (s3 + theta * theta * s4) / (s2 * s2);
    if (variance <= 0.0)
    {
        *odds = theta;
        *low  = 0.0;
        *high = 0.0;
        return 1;
    }
    standard = sqrt(variance);
    *odds     = theta;
    *low      = exp(log(theta) - 1.96 * standard);
    *high     = exp(log(theta) + 1.96 * standard);
    return 1;
}

/**
 * @brief Напечатать разбор одной болезни.
 *
 * @param disease Номер болезни.
 */
static void
report_disease(int disease)
{
    stratum_t strata[3 * AGE_BANDS];
    double    odds;
    double    low;
    double    high;
    int       with_sick = 0;
    int       with_dead = 0;
    int       without_sick = 0;
    int       without_dead = 0;
    int       strata_count;

    strata_count = fill_strata(disease, 0, strata);
    for (int i = 0; i < strata_count; ++i)
    {
        with_sick += strata[i].a;
        with_dead += strata[i].b;
        without_sick += strata[i].c;
        without_dead += strata[i].d;
    }
    printf("\n%s\n", g_diseases[disease].name);
    if (with_sick + with_dead < 10 || without_sick + without_dead < 10)
    {
        printf("  с болезнью %d, без %d - слишком мало, чтобы сравнивать\n", with_sick + with_dead,
               without_sick + without_dead);
        return;
    }
    printf("  все пребывания: с болезнью %d (умерли %d, %.1f %%), без %d (умерли %d, %.1f %%)\n",
           with_sick + with_dead, with_sick, 100.0 * (double) with_sick / (double) (with_sick + with_dead),
           without_sick + without_dead, without_sick,
           100.0 * (double) without_sick / (double) (without_sick + without_dead));
    {
        double age_sick = 0.0;
        double age_well = 0.0;
        double sofa_sick = 0.0;
        double sofa_well = 0.0;
        int    n_sick = 0;
        int    n_well = 0;

        for (int i = 0; i < g_patients_count; ++i)
        {
            const patient_t *patient = &g_patients[i];

            if (!patient->has_record)
            {
                continue;
            }
            if (patient->flags[disease])
            {
                age_sick += (double) patient->age;
                sofa_sick += (double) patient->max_sofa;
                ++n_sick;
            }
            else
            {
                age_well += (double) patient->age;
                sofa_well += (double) patient->max_sofa;
                ++n_well;
            }
        }
        printf("  подмена: возраст %.1f против %.1f лет, тяжесть SOFA %.1f против %.1f\n",
               (n_sick > 0) ? age_sick / (double) n_sick : 0.0,
               (n_well > 0) ? age_well / (double) n_well : 0.0,
               (n_sick > 0) ? sofa_sick / (double) n_sick : 0.0,
               (n_well > 0) ? sofa_well / (double) n_well : 0.0);
    }
    if (mantel_haenszel(strata, strata_count, &odds, &low, &high))
    {
        printf("  MH-шанс по слоям (возраст × тяжесть): %.2f (95 %%: %.2f - %.2f)\n", odds, low, high);
    }
    strata_count = fill_strata(disease, 1, strata);
    if (mantel_haenszel(strata, strata_count, &odds, &low, &high))
    {
        printf("  MH-шанс по слоям (сепсис × возраст): %.2f (95 %%: %.2f - %.2f)\n", odds, low, high);
    }
    else
    {
        printf("  MH-шанс по слоям (сепсис × возраст): данных не хватило\n");
    }
}

int
main(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: measure_eicu_comorbidity <patients.csv> <past_history.csv.gz>\n");
        return 1;
    }
    if (read_patients(argv[1]) != 0)
    {
        return 1;
    }
    fprintf(stderr, "measure_eicu_comorbidity: пациентов %d\n", g_patients_count);
    if (read_past_history(argv[2]) != 0)
    {
        return 1;
    }

    {
        int with_record = 0;
        int septic      = 0;
        int septic_with = 0;
        int died_septic = 0;

        for (int i = 0; i < g_patients_count; ++i)
        {
            if (g_patients[i].has_record)
            {
                ++with_record;
            }
            if (g_patients[i].band >= 0)
            {
                ++septic;
                if (g_patients[i].has_record)
                {
                    ++septic_with;
                }
                if (g_patients[i].died_hosp)
                {
                    ++died_septic;
                }
            }
        }
        printf("=== Когорта ===\n");
        printf("пребываний %d, с записью анамнеза %d\n", g_patients_count, with_record);
        printf("сепсис: %d (с записью анамнеза %d), умерли в больнице %d (%.1f %%)\n", septic,
               septic_with, died_septic, 100.0 * (double) died_septic / (double) septic);
    }

    printf("\n=== Сопутствующая болезнь и исход (смерть в больнице) ===\n");
    for (int disease = 0; disease < MAX_DISEASES; ++disease)
    {
        report_disease(disease);
    }
    return 0;
}
