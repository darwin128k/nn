/**
 * @file check_eva_norms.c
 * @brief Сверка: что eva читает из своей таблицы, против чисел обучения.
 *
 * Инструмент живёт в проекте nn, а проверяет дерево eva: для каждой строки
 * `out/eva_curve.csv` (показатель, пол, возраст, границы) он спрашивает у eva
 * норму через публичный API и сравнивает. Расхождение больше 0,001 — ошибка
 * выгрузки или чтения таблицы.
 *
 * Использование: check_eva_norms <eva_curve.csv> <каталог сборки eva>
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <eva/body/norm.h>
#include <eva/body/norm/learned.h>

static const char *IND_NAMES[] = {"systolic",   "diastolic", "hemoglobin",   "rbc",
                                  "wbc",        "platelets", "glucose",      "cholesterol",
                                  "creatinine", "heart_rate", "bilirubin",   "mean_arterial",
                                  "hba1c",      "insulin",   "vitamin_d",   "transferrin",
                                  "albumin",    "alkaline_phosphatase"};

static int
indicator_of(const char *name)
{
    /* Порядок eva: систолическое, диастолическое, гемоглобин, эритроциты,
     * лейкоциты, тромбоциты, глюкоза, холестерин, креатинин, пульс,
     * билирубин, среднее артериальное, затем четыре эндокринных и два
     * печёночных - они добавлены в конец перечисления. */
    static const eva_body_indicator_t ORDER[] = {
        eva_body_indicator_systolic,   eva_body_indicator_diastolic,
        eva_body_indicator_hemoglobin, eva_body_indicator_rbc,
        eva_body_indicator_wbc,        eva_body_indicator_platelets,
        eva_body_indicator_glucose,    eva_body_indicator_cholesterol,
        eva_body_indicator_creatinine, eva_body_indicator_heart_rate,
        eva_body_indicator_bilirubin,  eva_body_indicator_mean_arterial,
        eva_body_indicator_hba1c,      eva_body_indicator_insulin,
        eva_body_indicator_vitamin_d,  eva_body_indicator_transferrin,
        eva_body_indicator_albumin,    eva_body_indicator_alkaline_phosphatase};

    for (size_t i = 0U; i < sizeof(ORDER) / sizeof(ORDER[0]); ++i)
    {
        if (strcmp(name, IND_NAMES[i]) == 0)
        {
            return (int) ORDER[i];
        }
    }
    return -1;
}

int
main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "out/eva_curve.csv";
    FILE       *file = fopen(path, "r");
    char        line[512];
    int         rows = 0;
    int         bad = 0;
    double      worst = 0.0;

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_norms: не могу открыть %s\n", path);
        return 1;
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        fclose(file);
        return 1;
    }
    while (fgets(line, sizeof(line), file) != NULL)
    {
        char   name[64];
        int    sex = 0;
        int    age = 0;
        double first = 0.0;
        double second = 0.0;
        int    index;
        eva_body_norm_range_t range;

        if (sscanf(line, "%63[^,],%d,%d,%lf,%lf", name, &sex, &age, &first, &second) != 5)
        {
            continue;
        }
        index = indicator_of(name);
        if (index < 0)
        {
            continue;
        }
        eva_body_norm_learned_get_range(&range, (eva_body_indicator_t) index,
                                         (sex == 1) ? eva_body_sex_male : eva_body_sex_female,
                                         (lh_u16_t) age);
        {
            const double d1 = fabs((double) eva_body_norm_range_get_first(&range) - first);
            const double d2 = fabs((double) eva_body_norm_range_get_second(&range) - second);
            const double d = (d1 > d2) ? d1 : d2;

            if (d > worst)
            {
                worst = d;
            }
            if (d > 0.001)
            {
                ++bad;
                if (bad < 10)
                {
                    fprintf(stderr, "check_eva_norms: %s sex=%d age=%d: %.4f..%.4f, ожидалось "
                                    "%.4f..%.4f\n",
                            name, sex, age, (double) eva_body_norm_range_get_first(&range),
                            (double) eva_body_norm_range_get_second(&range), first, second);
                }
            }
        }
        ++rows;
    }
    fclose(file);

    fprintf(stderr, "check_eva_norms: строк=%d, расхождений=%d, максимум=%.6f\n", rows, bad, worst);
    return (bad == 0) ? 0 : 1;
}
