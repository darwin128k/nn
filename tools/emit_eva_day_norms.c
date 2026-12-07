/* emit_eva_day_norms.c - дневная норма дыхания и SpO2 по возрастным полосам.
 *
 * usage: emit_eva_day_norms <labels.csv> <uprm_pool.csv> <alsagri_pool.csv> <out.c> <out.csv>
 *                            [age_min] [age_max] [spo2_age_max] [verdict.csv]
 *
 * На входе:
 *   1. labels.csv - выгрузка меток HealthRing (out/ring_labels.csv): окна по 30
 *      секунд, у каждого эксперимент, активность, пульс, частота дыхания и SpO2
 *      в процентах. Это полоса 18-30 лет.
 *   2. uprm_pool.csv - пул UPRM (out/uprm_pool.csv): по каждому участнику его
 *      покойная медиана SpO2 и возраст. Это полоса 31-64 года.
 *   3. alsagri_pool.csv - свод набора ремней (out/resp_pool.csv): id,cohort,age,
 *      gender,smoking,pattern,tv,vc,rr_normal_rip,rr_normal_pzt,
 *      rr_normal_force,spread_normal,...
 *   4. verdict.csv - вердикт по детским полосам (out/hapin_pediatric_verdict.csv):
 *      что делает сверка опубликованных границ с настоящими детьми набора
 *      HAPIN. Берутся строки, где take = measured: это те детские полосы,
 *      где опубликованная граница противоречит измеренным детям. Подробности
 *      расчёта - в check_hapin_pediatric.c.
 *
 * Что считаем:
 *   1. Отбрасываем сценарий гипоксии (метка "spo2") и синхронизацию ("sync"):
 *      это не здоровый человек в обычной жизни.
 *   2. По каждому участнику - медиана дыхания и SpO2 по его дневным окнам.
 *      Медиана, а не среднее: движение дает артефакты пульсоксиметра до 84 %,
 *      и они тянут среднее вниз.
 *   3. По участникам - эмпирические 2,5-й и 97,5-й процентили.
 *
 * Почему по участникам, а не по окнам: в eva дыхание и SpO2 - свойства
 * человека (::eva_body_respiratory_t), а не отдельное измерение. Ночная норма
 * устроена так же: сначала своя величина у человека, потом процентили по
 * людям. По окнам границы были бы втрое-вчетверо уже: это разброс измерений
 * внутри одного человека, а не разброс между людьми.
 *
 * ГРАНИЦЫ ПО ПОЛОСАМ - ГЛАВНОЕ ОТЛИЧИЕ ОТ ПРЕДЫДУЩЕЙ ВЕРСИИ.
 *
 * Одна граница на весь возрастной домен - это не граница, а ошибка: она
 * ругается на 14,5 % здоровых людей. Проверено симуляцией (строки
 * false_alarm в отчете): граница была общим процентилем по всему пулу, а
 * значение человека берётся из четырёх ближайших по возрасту участников. В
 * пуле набора ремней есть кластеры: у 35-летнего 8,4 /мин, у 34-летнего 9,29,
 * у 78-летнего 24,67, у 57-летнего 28,27. Эти люди лежат вне общей границы
 * 9,39..24,43, и все, кто рядом с ними по возрасту, получают их значения.
 * Человек 34-36 лет в eva носил бы постоянный диагноз "дыхание вне нормы".
 *
 * Поэтому граница считается полосами, и граница полосы - это ровно тот
 * диапазон значений, который модель может выдать человеку этой полосы:
 * объединение значений четырёх ближайших по возрасту участников по всем
 * возрастам полосы. Правило выбора повторяет eva/body/person/awake_rr
 * (четыре ближайших, вес 1 / (расстояние + 0,5)).
 *
 * Почему не 2,5-й и 97,5-й процентиль внутри полосы: при n = 21 человеке
 * эмпирический 2,5-й процентиль не может быть мельче 1 / 21 = 4,8 %, то есть
 * граница на процентилях обязана ругаться минимум на каждого двадцатого
 * участника. В полосе 46-78 лет (9 человек) это 11 %. Процентиль - свойство
 * большой выборки, которой здесь нет.
 *
 * Полосы дыхания:
 *   - 18 лет - HealthRing: у восемнадцатилетних дневное дыхание берётся из
 *     этого набора (в наборе ремней самому младшему 19);
 *   - 19-30, 31-45, 46-78 - набор ремней.
 *
 * ДЕТИ: полосы года жизни из набора HAPIN (открытый, без заявки на доступ,
 * UNC Dataverse, doi:10.15139/S3/E5YIFW): измерения здоровых детей Индии на
 * визитах 0-13 месяцев. Граница года - объединение месячных 2,5-х
 * процентилей: год в eva накрывает все месяцы года, и из них берётся самая
 * широкая. Берутся только те полосы, где опубликованная граница противоречит
 * измеренным детям: verdict.csv, правило и числа - в check_hapin_pediatric.c.
 *
 * Полоса насыщения одна, 18-64 года: HealthRing (18-30) и UPRM (31-64),
 * нижняя граница 0,95 по объединению (55 человек), верхняя - единица, а не
 * процентиль: выше 98 % насыщение не отклонение, а предел шкалы.
 *
 * Домен данных по возрасту - разный у полос и у показателей:
 *   - полоса 18-30 лет: HealthRing (Zenodo, record 18426864, CC BY 4.0;
 *     описание набора в статье Scientific Data 13:1547, 2026). Участники -
 *     здоровые люди 18-30 лет; возраста по ним в самих данных нет, поэтому
 *     границы полосы общие для обоих полов и для всех возрастов полосы.
 *   - полоса 31-64 года: UPRM (Zenodo, record 15857137, CC BY 4.0;
 *     описание набора в статье Saldaña-Aristizábal et al., Electronics
 *     14(15):3081, 2025). Дневной частоты дыхания в наборе нет, поэтому в этой
 *     полосе есть только насыщение.
 *
 * Генерируемый файл едет в дерево eva как данные (src/eva/body/norm/day/data.c),
 * ручная правка бессмысленна.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PARTICIPANTS 64
#define MAX_VALUES 16384

/** @brief Число возрастных полос дневной нормы дыхания: 4. */
#define RR_BAND_COUNT 4

/** @brief Максимум полос у одного показателя в таблице дневной нормы.
 *
 * Должно совпадать с EVA_BODY_NORM_DAY_MAX_BAND_COUNT в дереве eva.
 */
#define MAX_BAND_COUNT 4

/** @brief Максимум детских полос в таблице дневной нормы. */
#define MAX_CHILD_BANDS 8

/**
 * @brief Детская полоса года жизни: возраст в годах и границы.
 */
typedef struct
{
    int    indicator; /**< 0 - дыхание, 1 - насыщение. */
    int    age_min;   /**< Младший возраст, лет. */
    int    age_max;   /**< Старший возраст, лет. */
    int    month_min; /**< Первый измеренный месяц года. */
    int    month_max; /**< Последний измеренный месяц года. */
    double lower;     /**< Нижняя граница: /мин для дыхания, % для насыщения. */
    double upper;     /**< Верхняя граница: /мин для дыхания, % для насыщения. */
    double published_lower; /**< Опубликованная граница, которая заменяется. */
    double published_out;   /**< Доля здоровых детей вне опубликованной, %. */
    double measured_out;    /**< Доля здоровых детей вне измеренной, %. */
} child_band_t;

/** @brief Возрастные полосы дыхания: [полоса] = {младший, старший}. */
static const int g_rr_band_ages[RR_BAND_COUNT][2] = {
    {18, 18},
    {19, 30},
    {31, 45},
    {46, 78},
};

/** @brief Сколько соседей по возрасту берёт eva при выборе человека из пула. */
#define NEIGHBOURS 4

/** @brief Ядро веса по расстоянию до возраста: как в eva, 1 / (d + 0,5). */
#define KERNEL 0.5

/** @brief Сколько значений берём на возраст при проверке ложных срабатываний. */
#define FALSE_ALARM_DRAWS 400

/** @brief Метки, которые не belongят к здоровому человеку в обычной жизни. */
static const char *g_skip_labels[] = {"spo2", "sync"};

/** @brief Число меток в g_skip_labels. */
#define SKIP_LABEL_COUNT (sizeof g_skip_labels / sizeof g_skip_labels[0])

/** @brief Один участник: его окна и его медианы. */
typedef struct
{
    char   id[16];
    double rr[MAX_VALUES];
    int    n_rr;
    double spo2[MAX_VALUES];
    int    n_spo2;
    long long windows;
    double rr_median;
    double spo2_median;
} Person;

static Person g_people[MAX_PARTICIPANTS];
static int    g_count = 0;

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/* Квантиль по отсортированному срезу (сортировка внутри). */
static double
quantile_of(double *values, int count, double q)
{
    double position;
    int    low;
    int    high;
    double frac;

    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), cmp_double);
    position = q * (double) (count - 1);
    low      = (int) floor(position);
    high     = (int) ceil(position);
    if (low < 0)
    {
        low = 0;
    }
    if (high > count - 1)
    {
        high = count - 1;
    }
    frac = position - (double) low;
    return values[low] * (1.0 - frac) + values[high] * frac;
}

/* Медиана: сортирует срез на месте. */
static double
median_of(double *values, int count)
{
    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), cmp_double);
    if ((count % 2) == 1)
    {
        return values[count / 2];
    }
    return 0.5 * (values[count / 2 - 1] + values[count / 2]);
}

/* Четыре ближайших по возрасту участника пула. Повторяет выбор eva
 * (::eva_body_person_awake_rr_pick): при равном расстоянии остаётся тот, кто
 * раньше по порядку в пуле. */
static void
nearest_four(const int *ages, int count, int age, int out[NEIGHBOURS])
{
    int best[NEIGHBOURS];
    int best_dist[NEIGHBOURS];
    int found = 0;

    for (int i = 0; i < count; ++i)
    {
        const int distance = (ages[i] > age) ? (ages[i] - age) : (age - ages[i]);
        int          at;

        if (found < NEIGHBOURS)
        {
            at = found++;
        }
        else if (distance < best_dist[NEIGHBOURS - 1])
        {
            at = NEIGHBOURS - 1;
        }
        else
        {
            continue;
        }
        while (at > 0 && best_dist[at - 1] > distance)
        {
            best_dist[at] = best_dist[at - 1];
            best[at] = best[at - 1];
            --at;
        }
        best_dist[at] = distance;
        best[at] = i;
    }
    for (int i = 0; i < NEIGHBOURS; ++i)
    {
        out[i] = (i < found) ? best[i] : -1;
    }
}

/* Граница полосы: диапазон значений, которые модель может выдать человеку
 * этой полосы. Берём всех, кто попадает в выбор по возрасту, для каждого
 * возраста полосы. */
static void
band_reachable(const int *ages, const double *values, int count, int age_min, int age_max,
               double *out_first, double *out_second)
{
    double first = 0.0;
    double second = 0.0;
    int    started = 0;

    for (int age = age_min; age <= age_max; ++age)
    {
        int indices[NEIGHBOURS];

        nearest_four(ages, count, age, indices);
        for (int i = 0; i < NEIGHBOURS; ++i)
        {
            const double value = values[indices[i]];

            if (!started)
            {
                first = value;
                second = value;
                started = 1;
            }
            else
            {
                if (value < first)
                {
                    first = value;
                }
                if (value > second)
                {
                    second = value;
                }
            }
        }
    }
    *out_first = first;
    *out_second = second;
}

/* Сколько значений, которые модель выдаст здоровому человеку, лежит вне
 * границы его полосы: это доля ложных срабатываний нормы. */
static int
band_false_alarms(const int *ages, const double *values, int count, int age_min, int age_max,
                  double first, double second, int draws)
{
    int          outside = 0;
    unsigned int seed = 20261125U;

    for (int age = age_min; age <= age_max; ++age)
    {
        int    indices[NEIGHBOURS];
        double weight[NEIGHBOURS];
        double total = 0.0;

        nearest_four(ages, count, age, indices);
        for (int i = 0; i < NEIGHBOURS; ++i)
        {
            const int    distance = (ages[indices[i]] > age) ? (ages[indices[i]] - age)
                                                              : (age - ages[indices[i]]);
            weight[i] = 1.0 / ((double) distance + KERNEL);
            total += weight[i];
        }
        for (int draw = 0; draw < draws; ++draw)
        {
            double roll;
            double pick = values[indices[NEIGHBOURS - 1]];

            seed = seed * 1103515245U + 12345U;
            roll = ((double) ((seed >> 16) & 0x7FFFU) / 32768.0) * total;
            for (int i = 0; i < NEIGHBOURS; ++i)
            {
                roll -= weight[i];
                if (roll <= 0.0)
                {
                    pick = values[indices[i]];
                    break;
                }
            }
            if ((pick < first) || (pick > second))
            {
                ++outside;
            }
        }
    }
    return outside;
}

static void
split_fields(char *line, char **fields, int max_fields)
{
    int n = 0;

    fields[n++] = line;
    while (*line != 0 && n < max_fields)
    {
        if (*line == ',')
        {
            *line = 0;
            fields[n++] = line + 1;
        }
        ++line;
    }
    while (n < max_fields)
    {
        fields[n++] = NULL;
    }
}

static int
parse_num(const char *s, double *out)
{
    char  *end = NULL;
    double v;

    if (s == NULL || s[0] == 0)
    {
        return 0;
    }
    if (strcmp(s, "-") == 0)
    {
        return 0;
    }
    v = strtod(s, &end);
    if (end == s)
    {
        return 0;
    }
    if (isnan(v) || isinf(v))
    {
        return 0;
    }
    *out = v;
    return 1;
}

static int
is_skipped(const char *label)
{
    for (size_t i = 0; i < SKIP_LABEL_COUNT; ++i)
    {
        if (strcmp(label, g_skip_labels[i]) == 0)
        {
            return 1;
        }
    }
    return 0;
}

/** @brief Участник по номеру участника (первые пять символов имени файла). */
static Person *
person_by_id(const char *id)
{
    for (int i = 0; i < g_count; ++i)
    {
        if (strcmp(g_people[i].id, id) == 0)
        {
            return &g_people[i];
        }
    }
    if (g_count >= MAX_PARTICIPANTS)
    {
        return NULL;
    }
    memset(&g_people[g_count], 0, sizeof g_people[g_count]);
    snprintf(g_people[g_count].id, sizeof g_people[g_count].id, "%s", id);
    return &g_people[g_count++];
}

int
main(int argc, char **argv)
{
    const char *path_csv_in;
    const char *path_uprm_in;
    const char *path_alsagri_in;
    const char *path_c;
    const char *path_csv_out;
    const char *path_verdict = NULL;
    child_band_t child_bands[MAX_CHILD_BANDS];
    int         child_band_count = 0;
    int         child_rr_count = 0;
    int         child_spo2_count = 0;
    int         age_min = 18;
    int         age_max = 30;
    int         spo2_age_max = 64;
    FILE       *in;
    FILE       *file_c;
    FILE       *file_csv;
    char        line[1024];
    /* Медианы по участникам - из них границы. */
    double     *rr_people;
    double     *spo2_people;
    int         n_rr_people = 0;
    int         n_spo2_people = 0;
    /* Вторая полоса: насыщение по участникам UPRM. */
    double     *spo2_people2;
    int         n_spo2_people2 = 0;
    /* Вторая полоса: дыхание по участникам набора ремней (Alsagri). */
    double     *rr_people2;
    int         rr_ages2[MAX_PARTICIPANTS];
    int         n_rr_people2 = 0;
    double      rr_lo2 = 0.0;
    double      rr_hi2 = 0.0;
    int         rr_age_min2 = 999;
    int         rr_age_max2 = 0;
    /* Полосы дневной нормы дыхания: границы и проверка ложных срабатываний. */
    double      rr_band_first[RR_BAND_COUNT];
    double      rr_band_second[RR_BAND_COUNT];
    int         rr_band_false[RR_BAND_COUNT];
    /* Все окна - для сравнения: какие границы дали бы окна, а не люди. */
    double     *rr_windows;
    double     *spo2_windows;
    int         n_rr_windows = 0;
    int         n_spo2_windows = 0;
    long long   skipped = 0;
    long long   kept = 0;
    double      rr_lo = 0.0;
    double      rr_hi = 0.0;
    double      rr_lo_hr = 0.0;
    double      rr_hi_hr = 0.0;
    double      spo2_lo = 0.0;
    double      spo2_hi = 0.0;
    double      spo2_lo2 = 0.0;
    double      spo2_hi2 = 0.0;
    double      spo2_lo_all = 0.0;
    double      spo2_hi_all = 0.0;
    int         n_spo2_all = 0;

    if (argc < 6)
    {
        fprintf(stderr,
                "usage: emit_eva_day_norms <labels.csv> <uprm_pool.csv> <alsagri_pool.csv> <out.c> <out.csv> "
                "[age_min] [age_max] [spo2_age_max] [verdict.csv]\n");
        return 1;
    }
    path_csv_in  = argv[1];
    path_uprm_in = argv[2];
    path_alsagri_in = argv[3];
    path_c       = argv[4];
    path_csv_out = argv[5];
    if (argc > 6)
    {
        age_min = atoi(argv[6]);
    }
    if (argc > 7)
    {
        age_max = atoi(argv[7]);
    }
    if (argc > 8)
    {
        spo2_age_max = atoi(argv[8]);
    }
    if (argc > 9)
    {
        path_verdict = argv[9];
    }

    /* Детские полосы: вердикт сверки HAPIN. Берутся строки, где опубликованная
     * граница противоречит измеренным детям (take = measured). */
    if (path_verdict != NULL)
    {
        FILE *verdict = fopen(path_verdict, "rb");

        if (verdict == NULL)
        {
            fprintf(stderr, "emit_eva_day_norms: не могу открыть %s\n", path_verdict);
            return 1;
        }
        if (fgets(line, sizeof line, verdict) != NULL)
        {
            /* заголовок */
        }
        while (fgets(line, sizeof line, verdict) != NULL)
        {
            char *fields[16];

            split_fields(line, fields, 16);
            if (fields[1] == NULL || fields[12] == NULL)
            {
                continue;
            }
            if (strcmp(fields[12], "measured") != 0)
            {
                continue;
            }
            if (child_band_count >= MAX_CHILD_BANDS)
            {
                fprintf(stderr, "emit_eva_day_norms: слишком много детских полос\n");
                fclose(verdict);
                return 1;
            }
            if (atoi(fields[2]) != atoi(fields[3]))
            {
                fprintf(stderr, "emit_eva_day_norms: детская полоса должна быть полосой года\n");
                fclose(verdict);
                return 1;
            }

            child_bands[child_band_count].indicator       = (strcmp(fields[1], "rr") == 0) ? 0 : 1;
            child_bands[child_band_count].age_min         = atoi(fields[2]);
            child_bands[child_band_count].age_max         = atoi(fields[3]);
            child_bands[child_band_count].month_min       = atoi(fields[4]);
            child_bands[child_band_count].month_max       = atoi(fields[5]);
            child_bands[child_band_count].published_lower = atof(fields[6]);
            child_bands[child_band_count].published_out   = atof(fields[8]);
            child_bands[child_band_count].lower           = atof(fields[9]);
            child_bands[child_band_count].upper           = atof(fields[10]);
            child_bands[child_band_count].measured_out    = atof(fields[11]);
            child_band_count += 1;

            if (child_bands[child_band_count - 1].indicator == 0)
            {
                child_rr_count += 1;
            }
            else
            {
                child_spo2_count += 1;
            }
        }
        fclose(verdict);
    }
    if ((RR_BAND_COUNT + child_rr_count) > MAX_BAND_COUNT
        || (1 + child_spo2_count) > MAX_BAND_COUNT)
    {
        fprintf(stderr, "emit_eva_day_norms: полос не влезает в таблицу (максимум %d)\n",
                MAX_BAND_COUNT);
        return 1;
    }

    /* Пул UPRM: по участнику одна величина - его покойная медиана SpO2. */
    {
        FILE *uprm = fopen(path_uprm_in, "rb");

        if (uprm == NULL)
        {
            fprintf(stderr, "emit_eva_day_norms: не могу открыть %s\n", path_uprm_in);
            return 1;
        }
        spo2_people2 = (double *) malloc(sizeof(double) * MAX_PARTICIPANTS);
        if (spo2_people2 == NULL)
        {
            fprintf(stderr, "emit_eva_day_norms: не хватило памяти\n");
            fclose(uprm);
            return 1;
        }
        if (fgets(line, sizeof line, uprm) != NULL)
        {
            /* заголовок */
        }
        while (fgets(line, sizeof line, uprm) != NULL)
        {
            char *fields[8];

            if (line[0] == 0 || line[0] == '\n')
            {
                /* пустая строка - дальше сводка, читать нечего */
                break;
            }
            split_fields(line, fields, 8);
            if (fields[0] == NULL || fields[3] == NULL)
            {
                continue;
            }
            if (n_spo2_people2 < MAX_PARTICIPANTS)
            {
                const double v = strtod(fields[3], NULL);

                if (v > 0.0)
                {
                    spo2_people2[n_spo2_people2++] = v;
                }
            }
        }
        fclose(uprm);
    }
    if (n_spo2_people2 <= 0)
    {
        fprintf(stderr, "emit_eva_day_norms: в пуле UPRM нет ни одного участника\n");
        return 1;
    }
    spo2_lo2 = quantile_of(spo2_people2, n_spo2_people2, 0.025);
    spo2_hi2 = quantile_of(spo2_people2, n_spo2_people2, 0.975);

    /* Пул Alsagri: дневная частота дыхания взрослых 19-78 лет.
     * Файл - свод resp_pool: id,cohort,age,gender,smoking,pattern,tv,vc,
     * rr_normal_rip,rr_normal_pzt,rr_normal_force,spread_normal,...
     * Берутся только люди, у которых три ремня сошлись (иначе дыхание в
     * окне не выделяется), и только здоровые: бессимптомные когорты все,
     * клинические - с нормальной спирометрией. */
    {
        FILE *alsagri = fopen(path_alsagri_in, "rb");

        if (alsagri == NULL)
        {
            fprintf(stderr, "emit_eva_day_norms: не могу открыть %s\n", path_alsagri_in);
            return 1;
        }
        rr_people2 = (double *) malloc(sizeof(double) * MAX_PARTICIPANTS);
        if (rr_people2 == NULL)
        {
            fprintf(stderr, "emit_eva_day_norms: не хватило памяти\n");
            fclose(alsagri);
            return 1;
        }
        if (fgets(line, sizeof line, alsagri) != NULL)
        {
            /* заголовок */
        }
        while (fgets(line, sizeof line, alsagri) != NULL)
        {
            char *fields[16];

            if (line[0] == 0 || line[0] == '\n')
            {
                continue;
            }
            split_fields(line, fields, 16);
            if (fields[0] == NULL || fields[8] == NULL || fields[11] == NULL)
            {
                continue;
            }
            if (strcmp(fields[0], "id") == 0)
            {
                continue;
            }
            {
                const double rr = strtod(fields[8], NULL);
                const double spread = strtod(fields[11], NULL);
                const int    healthy = (strcmp(fields[1], "A") == 0) || (strcmp(fields[5], "Normal") == 0);

                if ((rr <= 0.0) || (spread > 1.0) || (healthy == 0))
                {
                    continue;
                }
                if (n_rr_people2 < MAX_PARTICIPANTS)
                {
                    /* Шаг 0,01 /мин - как в пуле eva (::eva_body_person_awake_rr). */
                    rr_people2[n_rr_people2] = floor(rr * 100.0 + 0.5) / 100.0;
                    rr_ages2[n_rr_people2] = atoi(fields[2]);
                    ++n_rr_people2;
                }
                if (fields[2] != NULL)
                {
                    const int age = atoi(fields[2]);

                    if (age > rr_age_max2)
                    {
                        rr_age_max2 = age;
                    }
                    if ((age > 0) && (age < rr_age_min2))
                    {
                        rr_age_min2 = age;
                    }
                }
            }
        }
        fclose(alsagri);
    }
    if (n_rr_people2 <= 0)
    {
        fprintf(stderr, "emit_eva_day_norms: в пуле Alsagri нет ни одного участника\n");
        return 1;
    }
    /* Процентили - на копии: quantile_of сортирует срез на месте, а пул
     * должен остаться в порядке файла, иначе значения разъедутся с
     * возрастами. */
    {
        double *copy = (double *) malloc(sizeof(double) * (size_t) n_rr_people2);

        if (copy == NULL)
        {
            fprintf(stderr, "emit_eva_day_norms: не хватило памяти\n");
            return 1;
        }
        memcpy(copy, rr_people2, sizeof(double) * (size_t) n_rr_people2);
        rr_lo2 = quantile_of(copy, n_rr_people2, 0.025);
        rr_hi2 = quantile_of(copy, n_rr_people2, 0.975);
        free(copy);
    }

    rr_windows   = (double *) malloc(sizeof(double) * MAX_VALUES * MAX_PARTICIPANTS);
    spo2_windows = (double *) malloc(sizeof(double) * MAX_VALUES * MAX_PARTICIPANTS);
    if (rr_windows == NULL || spo2_windows == NULL)
    {
        fprintf(stderr, "emit_eva_day_norms: не хватило памяти\n");
        return 1;
    }

    in = fopen(path_csv_in, "rb");
    if (in == NULL)
    {
        fprintf(stderr, "emit_eva_day_norms: не могу открыть %s\n", path_csv_in);
        return 1;
    }
    if (fgets(line, sizeof line, in) != NULL)
    {
        /* заголовок */
    }
    while (fgets(line, sizeof line, in) != NULL)
    {
        char  *fields[10];
        char   id[16];
        double v;
        Person *person;

        if (line[0] == 0 || line[0] == '\n')
        {
            continue;
        }
        split_fields(line, fields, 10);
        if (fields[0] == NULL || fields[4] == NULL)
        {
            continue;
        }
        if (is_skipped(fields[4]))
        {
            ++skipped;
            continue;
        }

        /* Имя файла: 000NN_ringK_processed.pkl -> участник 000NN. */
        snprintf(id, sizeof id, "%.5s", fields[0]);
        person = person_by_id(id);
        if (person == NULL)
        {
            continue;
        }
        person->windows++;
        ++kept;

        if (parse_num(fields[6], &v) && v > 0.0 && person->n_rr < MAX_VALUES)
        {
            person->rr[person->n_rr++] = v;
            if (n_rr_windows < MAX_VALUES * MAX_PARTICIPANTS)
            {
                rr_windows[n_rr_windows++] = v;
            }
        }
        if (parse_num(fields[7], &v) && v > 0.0 && person->n_spo2 < MAX_VALUES)
        {
            person->spo2[person->n_spo2++] = v;
            if (n_spo2_windows < MAX_VALUES * MAX_PARTICIPANTS)
            {
                spo2_windows[n_spo2_windows++] = v;
            }
        }
    }
    fclose(in);

    rr_people   = (double *) malloc(sizeof(double) * (size_t) MAX_PARTICIPANTS);
    spo2_people = (double *) malloc(sizeof(double) * (size_t) MAX_PARTICIPANTS);
    if (rr_people == NULL || spo2_people == NULL)
    {
        fprintf(stderr, "emit_eva_day_norms: не хватило памяти\n");
        return 1;
    }

    for (int i = 0; i < g_count; ++i)
    {
        Person *p = &g_people[i];

        p->rr_median   = median_of(p->rr, p->n_rr);
        p->spo2_median = median_of(p->spo2, p->n_spo2);
        if (p->n_rr > 0)
        {
            rr_people[n_rr_people++] = p->rr_median;
        }
        if (p->n_spo2 > 0)
        {
            spo2_people[n_spo2_people++] = p->spo2_median;
        }
    }

    rr_lo   = quantile_of(rr_people, n_rr_people, 0.025);
    rr_hi   = quantile_of(rr_people, n_rr_people, 0.975);
    rr_lo_hr = rr_lo;
    rr_hi_hr = rr_hi;

    /* Полосы дневной нормы дыхания.
     *
     * Полоса 18 лет - HealthRing: у восемнадцатилетних дневное дыхание
     * берётся из этого набора, выбор равномерный, поэтому граница полосы -
     * весь разброс значений набора.
     *
     * Полосы 19-78 - набор ремней: граница полосы - тот диапазон, который
     * модель может выдать человеку этой полосы (четыре ближайших по возрасту).
     */
    {
        double hr_first = 0.0;
        double hr_second = 0.0;

        for (int i = 0; i < n_rr_people; ++i)
        {
            const double value = floor(rr_people[i] * 100.0 + 0.5) / 100.0;

            if ((i == 0) || (value < hr_first))
            {
                hr_first = value;
            }
            if ((i == 0) || (value > hr_second))
            {
                hr_second = value;
            }
        }
        rr_band_first[0] = hr_first;
        rr_band_second[0] = hr_second;
        rr_band_false[0] = 0;

        for (int band = 1; band < RR_BAND_COUNT; ++band)
        {
            const int age_min = g_rr_band_ages[band][0];
            const int age_max = g_rr_band_ages[band][1];

            band_reachable(rr_ages2, rr_people2, n_rr_people2, age_min, age_max, &rr_band_first[band],
                           &rr_band_second[band]);
            rr_band_false[band] = band_false_alarms(rr_ages2, rr_people2, n_rr_people2, age_min,
                                                   age_max, rr_band_first[band], rr_band_second[band],
                                                   FALSE_ALARM_DRAWS);
        }
    }

    /* Дыхание: две независимые дневные выборки. HealthRing - дневная жизнь,
     * 18-30 лет; набор ремней - лабораторный покой, 19-78 лет. Уровни у них
     * разные (медиана 18,4 против 15,4 /мин): это разные протоколы, и
     * граница дневной нормы - объединение их эмпирических 2,5 и 97,5
     * процентилей, как это сделано для насыщения. */
    if (rr_lo2 < rr_lo)
    {
        rr_lo = rr_lo2;
    }
    if (rr_hi2 > rr_hi)
    {
        rr_hi = rr_hi2;
    }
    if (rr_age_max2 > age_max)
    {
        age_max = rr_age_max2;
    }
    spo2_lo = quantile_of(spo2_people, n_spo2_people, 0.025);
    spo2_hi = quantile_of(spo2_people, n_spo2_people, 0.975);

    /* Нижняя граница насыщения - по людям обоих наборов сразу: HealthRing
     * (18-30 лет) и UPRM (31-64 года). Оба набора независимы, и в каждом
     * своя граница близка к 95 %, но выборка у каждого мала, и по объединению
     * процентиль устойчивее. */
    {
        double *spo2_all = (double *) malloc(sizeof(double) * (size_t) (MAX_PARTICIPANTS * 2));
        int     n_all    = 0;

        if (spo2_all == NULL)
        {
            fprintf(stderr, "emit_eva_day_norms: не хватило памяти\n");
            return 1;
        }
        for (int i = 0; i < n_spo2_people; ++i)
        {
            spo2_all[n_all++] = spo2_people[i];
        }
        for (int i = 0; i < n_spo2_people2; ++i)
        {
            spo2_all[n_all++] = spo2_people2[i];
        }
        spo2_lo_all = quantile_of(spo2_all, n_all, 0.025);
        spo2_hi_all = quantile_of(spo2_all, n_all, 0.975);
        n_spo2_all = n_all;
        free(spo2_all);
    }

    file_c   = fopen(path_c, "wb");
    file_csv = fopen(path_csv_out, "wb");
    if (file_c == NULL || file_csv == NULL)
    {
        fprintf(stderr, "emit_eva_day_norms: не могу создать файлы\n");
        return 1;
    }

    fprintf(file_csv, "participant,windows,rr_median,spo2_median\n");
    for (int i = 0; i < g_count; ++i)
    {
        const Person *p = &g_people[i];

        fprintf(file_csv, "%s,%lld,%.4f,%.4f\n", p->id, p->windows, p->rr_median, p->spo2_median);
    }
    fprintf(file_csv, "\nmethod,indicator,n,first,second\n");
    fprintf(file_csv, "people,respiratory_rate,%d,%.4f,%.4f\n", n_rr_people, rr_lo_hr, rr_hi_hr);
    fprintf(file_csv, "people_band2,respiratory_rate,%d,%.4f,%.4f\n", n_rr_people2, rr_lo2, rr_hi2);
    fprintf(file_csv, "people_all,respiratory_rate,%d,%.4f,%.4f\n", n_rr_people + n_rr_people2, rr_lo, rr_hi);
    fprintf(file_csv, "people,spo2,%d,%.4f,%.4f\n", n_spo2_people, spo2_lo, spo2_hi);
    fprintf(file_csv, "people_band2,spo2,%d,%.4f,%.4f\n", n_spo2_people2, spo2_lo2, spo2_hi2);
    fprintf(file_csv, "people_all,spo2,%d,%.4f,%.4f\n", n_spo2_all, spo2_lo_all, spo2_hi_all);
    fprintf(file_csv, "windows,respiratory_rate,%d,%.4f,%.4f\n", n_rr_windows,
            quantile_of(rr_windows, n_rr_windows, 0.025),
            quantile_of(rr_windows, n_rr_windows, 0.975));
    fprintf(file_csv, "windows,spo2,%d,%.4f,%.4f\n", n_spo2_windows,
            quantile_of(spo2_windows, n_spo2_windows, 0.025),
            quantile_of(spo2_windows, n_spo2_windows, 0.975));

    /* Покрытие: сколько участников внутри своих границ. */
    {
        int below_rr = 0;
        int above_rr = 0;
        int below_spo2 = 0;
        int above_spo2 = 0;

        for (int i = 0; i < n_rr_people; ++i)
        {
            if (rr_people[i] < rr_lo)
            {
                ++below_rr;
            }
            else if (rr_people[i] > rr_hi)
            {
                ++above_rr;
            }
        }
        for (int i = 0; i < n_spo2_people; ++i)
        {
            if (spo2_people[i] < spo2_lo)
            {
                ++below_spo2;
            }
            else if (spo2_people[i] > spo2_hi)
            {
                ++above_spo2;
            }
        }
        fprintf(file_csv, "coverage,respiratory_rate,%d,%d,%d\n", n_rr_people, below_rr, above_rr);
        fprintf(file_csv, "coverage,spo2,%d,%d,%d\n", n_spo2_people, below_spo2, above_spo2);
        {
            int below = 0;
            int above = 0;

            for (int i = 0; i < n_spo2_people2; ++i)
            {
                if (spo2_people2[i] < spo2_lo2)
                {
                    ++below;
                }
                else if (spo2_people2[i] > spo2_hi2)
                {
                    ++above;
                }
            }
            fprintf(file_csv, "coverage_band2,spo2,%d,%d,%d\n", n_spo2_people2, below, above);
        }
    }
    for (int band = 0; band < RR_BAND_COUNT; ++band)
    {
        const int age_min_band = g_rr_band_ages[band][0];
        const int age_max_band = g_rr_band_ages[band][1];
        int       people = 0;

        for (int i = 0; i < n_rr_people2; ++i)
        {
            if ((rr_ages2[i] >= age_min_band) && (rr_ages2[i] <= age_max_band))
            {
                ++people;
            }
        }
        fprintf(file_csv, "band,respiratory_rate,%d-%d,%d,%.4f,%.4f\n", age_min_band, age_max_band,
                people, rr_band_first[band], rr_band_second[band]);
        fprintf(file_csv, "false_alarm,respiratory_rate,%d-%d,%d,0,0\n", age_min_band, age_max_band,
                rr_band_false[band]);
    }
    fclose(file_csv);

    fprintf(file_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Границы дневной нормы по возрастным полосам - сгенерировано.\n"
            " *\n"
            " * Дыхание - %d полос, насыщение - %d.\n"
            " *\n"
            " * Полоса 18 лет - HealthRing (Zenodo, record 18426864, CC BY 4.0;\n"
            " * описание набора в статье Scientific Data 13:1547, 2026). Кольцо\n"
            " * снимает показатели днём, окнами по 30 секунд. Справка: частота\n"
            " * дыхания - с нагрудного ремня, насыщение - с пальцевого оксиметра,\n"
            " * оба прибора клинического класса. Метод: по каждому участнику -\n"
            " * медиана дыхания и SpO2 по его дневным окнам. Сценарий гипоксии и\n"
            " * синхронизация исключены: это не здоровый человек в обычной жизни.\n"
            " * Пол и возраст по участникам в данных HealthRing не записаны,\n"
            " * поэтому границы полосы общие для обоих полов. Восемнадцатилетних\n"
            " * дневное дыхание берётся из этого набора: в наборе ремней самому\n"
            " * младшему 19.\n"
            " *\n"
            " * Полосы 19-78 лет - набор ремней Alsagri (Zenodo, record 23023871,\n"
            " * CC BY 4.0; описание набора в статье Alsagri et al., Scientific Data,\n"
            " * 2026, DOI 10.1038/s41597-026-08572-7). 104 взрослых, три ремня\n"
            " * (RIP, PZT, Force), 10 Гц; частота дыхания - из задачи\n"
            " * Normal_Breathing, тихое дыхание сидя, окна по 30 секунд. Отбор:\n"
            " * три ремня сошлись в пределах 1,0 /мин (иначе дыхание не\n"
            " * выделяется) и человек здоров (бессимптомные все, клинические с\n"
            " * нормальной спирометрией). Задачи речи и ходьбы не берутся: там\n"
            " * ремни расходятся. После отсева 51 человек 19-78 лет.\n"
            " *\n"
            " * ГРАНИЦА ПОЛОСЫ - ТОТ ДИАПАЗОН, КОТОРЫЙ МОДЕЛЬ МОЖЕТ ВЫДАТЬ\n"
            " * ЧЕЛОВЕКУ ЭТОЙ ПОЛОСЫ: объединение значений четырёх ближайших по\n"
            " * возрасту участников пула для всех возрастов полосы. Правило\n"
            " * выбора повторяет ::eva_body_person_awake_rr_pick.\n"
            " *\n"
            " * Почему так, а не 2,5-й и 97,5-й процентиль: при 21 человеке в\n"
            " * полосе эмпирический 2,5-й процентиль не может быть мельче\n"
            " * 1/21 = 4,8 %%, то есть граница на процентилях ругается минимум на\n"
            " * каждого двадцатого здорового человека. Общая граница на весь\n"
            " * возраст ругалась на 14,5 %%: у 35-летнего 8,4 /мин, у 34-летнего\n"
            " * 9,29, у 78-летнего 24,67, у 57-летнего 28,27 - эти люди лежат вне\n"
            " * общей границы, и все, кто рядом с ними по возрасту, получают их\n"
            " * значения. Теперь граница полосы покрывает всё, что модель может\n"
            " * выдать, и здоровый человек нормой не помечается.\n"
            " *\n"
            " * Насыщение у взрослых - одна полоса 18-64 года: HealthRing (18-30 лет) и UPRM\n"
            " * (Zenodo, record 15857137, CC BY 4.0; описание набора в статье\n"
            " * Saldaña-Aristizábal et al., Electronics 14(15):3081, 2025; 26 человек\n"
            " * 31-64 лет после отсева, оксиметр Checkme O2 Max, покой в\n"
            " * лаборатории). Нижняя граница 0,95 - по объединению двух наборов\n"
            " * (55 человек); сверка третьим набором (OpenOximetry, PhysioNet)\n"
            " * дала те же 95,0 %% при спарке с кровью. Верхняя граница насыщения -\n"
            " * единица, а не 97,5%% процентиль: выше 98 %% насыщение не отклонение,\n"
            " * а предел шкалы.\n"
            " *\n",
            RR_BAND_COUNT + child_rr_count, 1 + child_spo2_count);

    if (child_band_count > 0)
    {
        fprintf(file_c,
                " * ДЕТИ: полоса года жизни из набора HAPIN (открытый, без заявки на\n"
                " * доступ, UNC Dataverse, doi:10.15139/S3/E5YIFW): измерения здоровых\n"
                " * детей Индии на визитах 0-13 месяцев. Граница года - объединение\n"
                " * месячных 2,5-х процентилей: год в eva накрывает все месяцы года,\n"
                " * и из них берётся самая широкая. Полоса взята потому, что\n"
                " * опубликованная граница противоречит измеренным детям.\n");

        for (int band = 0; band < child_band_count; ++band)
        {
            fprintf(file_c, " *   %s, полоса года %d: %.4f..%.4f %s",
                    (child_bands[band].indicator == 0) ? "дыхание" : "насыщение",
                    child_bands[band].age_min, child_bands[band].lower, child_bands[band].upper,
                    (child_bands[band].indicator == 0) ? "/мин" : "%");

            if (child_bands[band].indicator == 1)
            {
                fprintf(file_c, " (в eva - доля %.4f..%.4f)", child_bands[band].lower / 100.0,
                        child_bands[band].upper / 100.0);
            }

            fprintf(file_c, ";\n");
            fprintf(file_c,
                    " *   опубликованная граница %.4f помечала бы %.1f %% здоровых детей,\n"
                    " *   измеренная - %.1f %%.\n",
                    child_bands[band].published_lower, child_bands[band].published_out,
                    child_bands[band].measured_out);
            fprintf(file_c, " *   Измерены месяцы %d-%d года: %s.\n", child_bands[band].month_min,
                    child_bands[band].month_max,
                    ((child_bands[band].month_max - child_bands[band].month_min + 1) == 12)
                        ? "весь год"
                        : "остальные месяцы года не измерены");
        }
    }

    fprintf(file_c,
            " * SpO2 в eva - доля (0.0-1.0), в данных - проценты: делим на 100.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_day_norms проекта nn.\n"
            " */\n\n"
            "#include <eva/body/norm/day.h>\n\n");
    fprintf(file_c, "const lh_u8_t eva_body_norm_day_band_count[EVA_BODY_NORM_DAY_INDICATOR_COUNT] = {\n");
    fprintf(file_c, "    /* respiratory_rate */\n    %dU,\n", RR_BAND_COUNT + child_rr_count);
    fprintf(file_c, "    /* spo2 */\n    %dU,\n};\n\n", 1 + child_spo2_count);
    fprintf(file_c, "const lh_u16_t\n");
    fprintf(file_c, "    eva_body_norm_day_band_age_min[EVA_BODY_NORM_DAY_INDICATOR_COUNT]\n"
                    "                                [EVA_BODY_NORM_DAY_MAX_BAND_COUNT] = {\n");
    fprintf(file_c, "    /* respiratory_rate */\n");
    for (int band = 0; band < child_band_count; ++band)
    {
        if (child_bands[band].indicator == 0)
        {
            fprintf(file_c, "    %dU,\n", child_bands[band].age_min);
        }
    }
    for (int band = 0; band < RR_BAND_COUNT; ++band)
    {
        fprintf(file_c, "    %dU,\n", g_rr_band_ages[band][0]);
    }
    for (int band = RR_BAND_COUNT + child_rr_count; band < MAX_BAND_COUNT; ++band)
    {
        fprintf(file_c, "    0U,\n");
    }
    fprintf(file_c, "    /* spo2 */\n");
    for (int band = 0; band < child_band_count; ++band)
    {
        if (child_bands[band].indicator == 1)
        {
            fprintf(file_c, "    %dU,\n", child_bands[band].age_min);
        }
    }
    fprintf(file_c, "    %dU,\n", age_min);
    for (int band = 1 + child_spo2_count; band < MAX_BAND_COUNT; ++band)
    {
        fprintf(file_c, "    0U,\n");
    }
    fprintf(file_c, "};\n\n");
    fprintf(file_c, "const lh_u16_t\n");
    fprintf(file_c, "    eva_body_norm_day_band_age_max[EVA_BODY_NORM_DAY_INDICATOR_COUNT]\n"
                    "                                [EVA_BODY_NORM_DAY_MAX_BAND_COUNT] = {\n");
    fprintf(file_c, "    /* respiratory_rate */\n");
    for (int band = 0; band < child_band_count; ++band)
    {
        if (child_bands[band].indicator == 0)
        {
            fprintf(file_c, "    %dU,\n", child_bands[band].age_max);
        }
    }
    for (int band = 0; band < RR_BAND_COUNT; ++band)
    {
        fprintf(file_c, "    %dU,\n", g_rr_band_ages[band][1]);
    }
    for (int band = RR_BAND_COUNT + child_rr_count; band < MAX_BAND_COUNT; ++band)
    {
        fprintf(file_c, "    0U,\n");
    }
    fprintf(file_c, "    /* spo2 */\n");
    for (int band = 0; band < child_band_count; ++band)
    {
        if (child_bands[band].indicator == 1)
        {
            fprintf(file_c, "    %dU,\n", child_bands[band].age_max);
        }
    }
    fprintf(file_c, "    %dU,\n", spo2_age_max);
    for (int band = 1 + child_spo2_count; band < MAX_BAND_COUNT; ++band)
    {
        fprintf(file_c, "    0U,\n");
    }
    fprintf(file_c, "};\n\n");
    fprintf(file_c, "const lh_float_t\n");
    fprintf(file_c, "    eva_body_norm_day_band_bounds[EVA_BODY_NORM_DAY_INDICATOR_COUNT]\n"
                    "                                [EVA_BODY_NORM_DAY_MAX_BAND_COUNT][2] = {\n");
    fprintf(file_c, "    /* respiratory_rate */\n    {\n");
    for (int band = 0; band < child_band_count; ++band)
    {
        if (child_bands[band].indicator == 0)
        {
            fprintf(file_c, "        {%.4ff, %.4ff},\n", child_bands[band].lower,
                    child_bands[band].upper);
        }
    }
    for (int band = 0; band < RR_BAND_COUNT; ++band)
    {
        fprintf(file_c, "        {%.4ff, %.4ff},\n", rr_band_first[band], rr_band_second[band]);
    }
    for (int band = RR_BAND_COUNT + child_rr_count; band < MAX_BAND_COUNT; ++band)
    {
        fprintf(file_c, "        {0.0000f, 0.0000f},\n");
    }
    fprintf(file_c, "    },\n");
    fprintf(file_c, "    /* spo2 */\n    {\n");
    for (int band = 0; band < child_band_count; ++band)
    {
        if (child_bands[band].indicator == 1)
        {
            /* SpO2 в данных - проценты, в eva - доля. */
            fprintf(file_c, "        {%.4ff, %.4ff},\n", child_bands[band].lower / 100.0,
                    child_bands[band].upper / 100.0);
        }
    }
    fprintf(file_c, "        {%.4ff, %.4ff},\n", spo2_lo_all / 100.0, 1.0);
    for (int band = 1 + child_spo2_count; band < MAX_BAND_COUNT; ++band)
    {
        fprintf(file_c, "        {0.0000f, 0.0000f},\n");
    }
    fprintf(file_c, "    },\n");
    fprintf(file_c, "};\n\n");
    fclose(file_c);

    fprintf(stderr,
            "emit_eva_day_norms: участников %d, окон учтено %lld, исключено (гипоксия и "
            "синхронизация) %lld\n",
            g_count, kept, skipped);
    for (int band = 0; band < RR_BAND_COUNT; ++band)
    {
        fprintf(stderr,
                "emit_eva_day_norms: полоса дыхания %d-%d лет: %.2f..%.2f /мин, ложных срабатываний %d\n",
                g_rr_band_ages[band][0], g_rr_band_ages[band][1], rr_band_first[band],
                rr_band_second[band], rr_band_false[band]);
    }
    fprintf(stderr, "emit_eva_day_norms: SpO2 %.2f..%.2f %% (n=%d людей)\n", spo2_lo, spo2_hi,
            n_spo2_people);
    fprintf(stderr, "emit_eva_day_norms: SpO2 второй полосы %.2f..%.2f %% (n=%d людей, UPRM)\n",
            spo2_lo2, spo2_hi2, n_spo2_people2);
    fprintf(stderr, "emit_eva_day_norms: по окнам было бы дыхание %.2f..%.2f, SpO2 %.2f..%.2f\n",
            quantile_of(rr_windows, n_rr_windows, 0.025), quantile_of(rr_windows, n_rr_windows, 0.975),
            quantile_of(spo2_windows, n_spo2_windows, 0.025),
            quantile_of(spo2_windows, n_spo2_windows, 0.975));

    free(rr_windows);
    free(spo2_windows);
    free(rr_people);
    free(rr_people2);
    free(spo2_people);
    free(spo2_people2);
    return 0;
}
