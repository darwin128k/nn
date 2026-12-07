/**
 * @file emit_eva_norms.c
 * @brief Выгрузка выученных норм в дерево eva — данные, а не код.
 *
 * Тренер (`train_norms`) оставляет в `out/norms_weights.c` веса сетей. В eva
 * эти веса ехать не должны: сеть внутри модели тянет за собой прямой проход и
 * функцию активации, а eva — это данные и правила. Поэтому наружу уходит
 * кривая: значение нормы для каждого показателя, пола и целого года возраста.
 *
 * Что делает инструмент:
 *   1. Для каждого из 18 выученных показателей, каждого пола и каждого возраста
 *      от 1 до 80 считает границы нормы (прямой проход по обученным весам).
 *      Ниже возраста, с которого показатель вообще измеряется (домен данных,
 *      `norms_domain.csv`), берётся норма самого младшего измеренного: сеть
 *      там экстраполирует и выдаёт мусор — например, отрицательное
 *      диастолическое у двухлетнего.
 *   2. Пишет C-файл с таблицей в дерево eva (генерируемый файл, ручная
 *      правка бессмысленна).
 *   3. Пишет CSV с теми же числами — им проверяется то, что eva читает из
 *      таблицы (свёрка «как в nn» против «как в eva»).
 *
 * Использование: emit_eva_norms <out/eva_curve.c> <out/eva_curve.csv>
 *                            [out/norms_domain.csv]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/norms.h"

#define AGE_FIRST 1
#define AGE_LAST 80

/** @brief Показатели в порядке выгрузки (совпадает с порядком в nn). */
static const char *IND_NAMES[NN_NORM_COUNT] = {
    "systolic", "diastolic", "hemoglobin", "rbc", "wbc", "platelets", "glucose", "cholesterol",
    "creatinine", "heart_rate", "bilirubin", "mean_arterial",
    "hba1c", "insulin", "vitamin_d", "transferrin",
    "albumin", "alkaline_phosphatase"};

/** @brief Те же показатели именами eva (::eva_body_indicator_t). */
static const char *EVA_NAMES[NN_NORM_COUNT] = {
    "eva_body_indicator_systolic", "eva_body_indicator_diastolic",
    "eva_body_indicator_hemoglobin", "eva_body_indicator_rbc", "eva_body_indicator_wbc",
    "eva_body_indicator_platelets", "eva_body_indicator_glucose",
    "eva_body_indicator_cholesterol", "eva_body_indicator_creatinine",
    "eva_body_indicator_heart_rate", "eva_body_indicator_bilirubin",
    "eva_body_indicator_mean_arterial",
    "eva_body_indicator_hba1c", "eva_body_indicator_insulin", "eva_body_indicator_vitamin_d",
    "eva_body_indicator_transferrin",
    "eva_body_indicator_albumin", "eva_body_indicator_alkaline_phosphatase"};

/** @brief Пол: 1 — мужской, 2 — женский (как в norms.h). */
static const int SEXES[2] = {2, 1};

/**
 * @brief Самый младший возраст с данными по каждому показателю.
 *
 * Читается из `norms_domain.csv` (тренер пишет его рядом с весами). Ниже
 * этого возраста данных нет: норма там — норма самого младшего измеренного.
 */
static int g_min_age[NN_NORM_COUNT];

/** @brief Прочитать домен данных: indicator,min_age — по одному на показатель. */
static int
read_domain(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[256];
    int   count = 0;
    int   header = 1;

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_norms: не могу открыть домен %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL && count < NN_NORM_COUNT)
    {
        char *comma = strchr(line, ',');

        if (comma == NULL)
        {
            continue;
        }
        *comma = '\0';
        if (header)
        {
            /* Первая строка — заголовок: «indicator,min_age». */
            header = 0;
            continue;
        }
        g_min_age[count] = atoi(comma + 1);
        if (g_min_age[count] < AGE_FIRST)
        {
            g_min_age[count] = AGE_FIRST;
        }
        ++count;
    }
    fclose(file);
    if (count != NN_NORM_COUNT)
    {
        fprintf(stderr, "emit_eva_norms: в домене %d показателей, а нужно %d\n", count,
                NN_NORM_COUNT);
        return 0;
    }
    return 1;
}

int
main(int argc, char **argv)
{
    const char *path_c = (argc > 1) ? argv[1] : "out/eva_curve.c";
    const char *path_csv = (argc > 2) ? argv[2] : "out/eva_curve.csv";
    const char *path_domain = (argc > 3) ? argv[3] : "out/norms_domain.csv";
    FILE       *file_c;
    FILE       *file_csv;
    int         count = 0;

    if (!read_domain(path_domain))
    {
        return 1;
    }

    /* Дерево eva живёт в LF, поэтому файл пишется в бинарном режиме: иначе
     * текстовый режим Windows превратит каждый \n в \r\n. */
    file_c = fopen(path_c, "wb");
    file_csv = fopen(path_csv, "wb");
    if (file_c == NULL || file_csv == NULL)
    {
        fprintf(stderr, "emit_eva_norms: не могу создать файлы\n");
        return 1;
    }

    fprintf(file_c,
            "/*\n"
            " * @file curve.c\n"
            " * @brief Кривая нормы: выученные границы по возрасту — сгенерировано.\n"
            " *\n"
            " * Данные: NHANES (CDC/NCHS), циклы 2015-2016, 2017-2018, 2021-2023.\n"
            " * Метод: эмпирические 2.5%% и 97.5%% процентили по возрастным полосам\n"
            " * (5 лет) и полу, затем сглаживание сетью как функция возраста и пола;\n"
            " * покрытие на отложенной выборке — 91.1%%-95.2%% измерений внутри нормы.\n"
            " *\n"
            " * Порядок данных: [показатель][пол][возраст][граница]. Показатели — как\n"
            " * в ::eva_body_indicator_t (выучены %d), пол — 0 женский, 1 мужской,\n"
            " * возраст — от 1 года до 80 (80 значит «80 и старше»), граница — 0 нижняя,\n"
            " * 1 верхняя.\n"
            " *\n"
            " * Ниже возраста, с которого показатель измерялся в данных (давление — с\n"
            " * восьми лет, гликированный гемоглобин и инсулин — с двенадцати), стоит\n"
            " * норма самого младшего измеренного: данных ниже нет, и сеть там только\n"
            " * экстраполирует.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла: он перезаписывается\n"
            " * инструментом emit_eva_norms проекта nn.\n"
            " */\n\n"
            "#include <eva/body/norm/learned/curve.h>\n\n",
            NN_NORM_COUNT);

    fprintf(file_c,
            "static const eva_body_indicator_t\n"
            "    eva_body_norm_learned_curve_indicators[EVA_BODY_NORM_LEARNED_COUNT] = {\n");
    for (int ind = 0; ind < NN_NORM_COUNT; ++ind)
    {
        fprintf(file_c, "        %s,\n", EVA_NAMES[ind]);
    }
    fprintf(file_c, "    };\n\n");

    fprintf(file_c,
            "static const lh_float_t\n"
            "    eva_body_norm_learned_curve_bounds[EVA_BODY_NORM_LEARNED_COUNT]\n"
            "                            [EVA_BODY_NORM_LEARNED_CURVE_SEX_COUNT]\n"
            "                            [EVA_BODY_NORM_LEARNED_CURVE_AGE_STEPS][2] = {\n");

    fprintf(file_csv, "indicator,sex,age,first,second\n");

    for (int ind = 0; ind < NN_NORM_COUNT; ++ind)
    {
        fprintf(file_c, "        /* %s */\n        {\n", IND_NAMES[ind]);
        for (int s = 0; s < 2; ++s)
        {
            const int sex = SEXES[s];

            fprintf(file_c, "            /* %s */\n            {\n",
                    (sex == 2) ? "женский" : "мужской");
            for (int age = AGE_FIRST; age <= AGE_LAST; ++age)
            {
                float lo = 0.0f;
                float hi = 0.0f;
                const int age_used = (age < g_min_age[ind]) ? g_min_age[ind] : age;

                nn_norms_get(ind, sex, (float) age_used, &lo, &hi);
                fprintf(file_csv, "%s,%d,%d,%.4f,%.4f\n", IND_NAMES[ind], sex, age, (double) lo,
                        (double) hi);
                if (age % 4 == 1)
                {
                    fprintf(file_c, "                /* %d */\n", age);
                }
                fprintf(file_c, "                    {%.4ff, %.4ff},\n", (double) lo, (double) hi);
                ++count;
            }
            fprintf(file_c, "            },\n");
        }
        fprintf(file_c, "        },\n");
    }

    fprintf(file_c, "    };\n\n");

    fprintf(file_c,
            "lh_bool_t\n"
            "eva_body_norm_learned_curve_has(eva_body_indicator_t indicator)\n"
            "{\n"
            "    for (lh_usize_t i = 0U; i < EVA_BODY_NORM_LEARNED_COUNT; ++i)\n"
            "    {\n"
            "        if (eva_body_norm_learned_curve_indicators[i] == indicator)\n"
            "        {\n"
            "            return lh_bool_true;\n"
            "        }\n"
            "    }\n"
            "    return lh_bool_false;\n"
            "}\n\n");

    fprintf(file_c,
            "lh_void\n"
            "eva_body_norm_learned_curve_get(eva_body_indicator_t indicator, eva_body_sex_t sex,\n"
            "                              lh_u16_t age_years, lh_float_t *first, lh_float_t *second)\n"
            "{\n"
            "    lh_usize_t index = EVA_BODY_NORM_LEARNED_COUNT;\n"
            "    lh_u16_t  age = age_years;\n"
            "    lh_u16_t  sex_index = (lh_u16_t) EVA_BODY_NORM_LEARNED_CURVE_SEX_FEMALE;\n"
            "\n"
            "    for (lh_usize_t i = 0U; i < EVA_BODY_NORM_LEARNED_COUNT; ++i)\n"
            "    {\n"
            "        if (eva_body_norm_learned_curve_indicators[i] == indicator)\n"
            "        {\n"
            "            index = i;\n"
            "            break;\n"
            "        }\n"
            "    }\n"
            "    if (index >= EVA_BODY_NORM_LEARNED_COUNT)\n"
            "    {\n"
            "        *first = 0.0f;\n"
            "        *second = 0.0f;\n"
            "        return;\n"
            "    }\n"
            "    if (sex == eva_body_sex_male)\n"
            "    {\n"
            "        sex_index = (lh_u16_t) EVA_BODY_NORM_LEARNED_CURVE_SEX_MALE;\n"
            "    }\n"
            "    if (age < EVA_BODY_NORM_LEARNED_CURVE_AGE_FIRST)\n"
            "    {\n"
            "        age = (lh_u16_t) EVA_BODY_NORM_LEARNED_CURVE_AGE_FIRST;\n"
            "    }\n"
            "    else if (age > EVA_BODY_NORM_LEARNED_CURVE_AGE_LAST)\n"
            "    {\n"
            "        age = (lh_u16_t) EVA_BODY_NORM_LEARNED_CURVE_AGE_LAST;\n"
            "    }\n"
            "    *first = eva_body_norm_learned_curve_bounds[index][sex_index]\n"
            "                                                    [age - EVA_BODY_NORM_LEARNED_CURVE_AGE_FIRST][0];\n"
            "    *second = eva_body_norm_learned_curve_bounds[index][sex_index]\n"
            "                                                     [age - EVA_BODY_NORM_LEARNED_CURVE_AGE_FIRST][1];\n"
            "}\n");

    fclose(file_c);
    fclose(file_csv);

    fprintf(stderr, "emit_eva_norms: выгружено %d значений в %s\n", count, path_c);
    return 0;
}
