/**
 * @file check_eva_outcome.c
 * @brief Сверка кирпича eva/body/outcome с расчётом nn на настоящих пребываниях.
 *
 * Зачем: кирпич в дереве eva и расчёт в nn должны давать одно и то же, иначе
 * мир получит числа, которых нет в измерении. Инструмент проверяет два
 * свойства на реальных данных:
 *
 *   1. **Риск совпадает.** Для каждого пребывания из эталонных строк
 *      (outcome_rows.csv) строится тело с тем же баллом SOFA-4 и тем же
 *      возрастом, и риск, посчитанный деревом, сравнивается с эталонным.
 *   2. **Балл не разошёлся с nn.** Для каждой дневной строки состояний
 *      берутся настоящие значения тромбоцитов, билирубина, давления и
 *      креатинина; балл считается дважды: порогами nn (nn/src/sofa.h) и
 *      кирпичом дерева (eva/body/dysfunction). Это ловит расхождение
 *      порогов между двумя реализациями шкалы.
 *   3. **Суточный риск совпадает.** Для каждого дня под риском
 *      (outcome_hazard_rows.csv) строится тело с тем же баллом SOFA-4 и тем
 *      же возрастом, и горизонт, посчитанный деревом, сравнивается с
 *      эталонным.
 *
 * Оба свойства проверяются на всех пребываниях сразу; ожидается ноль
 * расхождений в обоих.
 *
 * Использование: check_eva_outcome <outcome_rows.csv> <cinc_states.csv>
 *                 <eicu_states.csv> <отчёт.txt> <outcome_hazard_rows.csv>
 */

#include <eva/body/dysfunction.h>
#include <eva/body/outcome.h>

#include "outcome_common.h"
#include "sofa.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Допустимое расхождение риска: дерево считает в float. */
#define RISK_TOLERANCE 1e-5

/** @brief Значения из середины полосы публикации: тромбоциты, билирубин, давление, креатинин. */
static const double k_platelets[5]  = { 200.0, 125.0, 75.0, 35.0, 10.0 };
static const double k_bilirubin[5]  = { 10.0, 27.0, 68.0, 153.0, 300.0 };
static const double k_creatinine[5] = { 80.0, 140.0, 240.0, 375.0, 500.0 };

/**
 * @brief Собрать тело с заданным баллом SOFA-4.
 *
 * Балл раскладывается по компонентам: свёртывание, печень, сердечно-сосудистая
 * система (не выше одного балла) и почки. Значения берутся из середины полосы
 * публикации, поэтому балл получается ровно заданным.
 *
 * @param score Балл SOFA-4.
 * @param age_years Возраст, лет.
 * @return Тело.
 */
static eva_body_t
make_body_with_score(int score, int age_years)
{
    eva_body_t                 body;
    eva_body_blood_t         *blood;
    eva_body_cardiovascular_t *cardio;
    int                        rest   = score;
    int                        coag   = 0;
    int                        liver  = 0;
    int                        cardio_score = 0;
    int                        renal  = 0;

    if (rest > 4)
    {
        coag = 4;
        rest -= 4;
    }
    else
    {
        coag = rest;
        rest = 0;
    }
    if (rest > 4)
    {
        liver = 4;
        rest -= 4;
    }
    else
    {
        liver = rest;
        rest = 0;
    }
    if (rest > 1)
    {
        cardio_score = 1;
        rest -= 1;
    }
    else
    {
        cardio_score = rest;
        rest = 0;
    }
    if (rest > 4)
    {
        renal = 4;
        rest -= 4;
    }
    else
    {
        renal = rest;
        rest = 0;
    }

    eva_body_init(&body, eva_body_sex_male);
    blood  = eva_body_get_blood_mut(&body);
    cardio = eva_body_get_cardiovascular_mut(&body);

    eva_body_blood_set_platelet_count(blood, (lh_float_t) k_platelets[coag]);
    eva_body_blood_set_platelet_count_measured(blood, lh_bool_true);
    eva_body_blood_set_bilirubin(blood, (lh_float_t) k_bilirubin[liver]);
    eva_body_blood_set_bilirubin_measured(blood, lh_bool_true);
    eva_body_blood_set_creatinine(blood, (lh_float_t) k_creatinine[renal]);
    eva_body_blood_set_creatinine_measured(blood, lh_bool_true);
    eva_body_cardiovascular_set_mean_arterial(cardio, (cardio_score == 0) ? 80.0f : 60.0f);
    eva_body_cardiovascular_set_mean_arterial_measured(cardio, lh_bool_true);
    eva_body_set_age_years(&body, (lh_u16_t) age_years);

    return body;
}

/**
 * @brief Проверить, что дерево и nn считают балл SOFA-4 одинаково.
 *
 * @param path Путь к CSV состояний.
 * @param columns Номера колонок.
 * @param cohort Название набора для отчёта.
 * @param checked Сколько строк проверено.
 * @param diverged Сколько строк разошлось.
 * @param skipped Сколько строк пропущено (нет данных для балла).
 * @return 0 - расхождений нет; 1 - ошибка чтения.
 */
static int
check_scores(const char *path, const outcome_columns_t *columns, const char *cohort, long *checked,
             long *diverged, long *skipped)
{
    FILE *file = fopen(path, "rb");
    char  line[OUTCOME_MAX_LINE];
    char *fields[OUTCOME_MAX_FIELDS];

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_outcome: не могу открыть %s\n", path);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        const int n = outcome_split_csv(line, fields, OUTCOME_MAX_FIELDS);
        const double platelets = atof(fields[columns->platelets]);
        const double bilirubin = atof(fields[columns->bilirubin]);
        const double map = atof(fields[columns->mean_arterial]);
        const double creatinine = atof(fields[columns->creatinine]);
        eva_body_t  body;
        lh_u8_t     eva_score = 0U;
        int         nn_score;

        if (n <= columns->creatinine)
        {
            continue;
        }
        if (platelets < 0.0 || map < 0.0 || creatinine < 0.0)
        {
            ++*skipped;
            continue;
        }
        eva_body_init(&body, eva_body_sex_male);
        eva_body_blood_set_platelet_count(eva_body_get_blood_mut(&body), (lh_float_t) platelets);
        eva_body_blood_set_platelet_count_measured(eva_body_get_blood_mut(&body), lh_bool_true);
        eva_body_blood_set_bilirubin(eva_body_get_blood_mut(&body), (lh_float_t) bilirubin);
        eva_body_blood_set_bilirubin_measured(eva_body_get_blood_mut(&body), lh_bool_true);
        eva_body_blood_set_creatinine(eva_body_get_blood_mut(&body), (lh_float_t) creatinine);
        eva_body_blood_set_creatinine_measured(eva_body_get_blood_mut(&body), lh_bool_true);
        eva_body_cardiovascular_set_mean_arterial(eva_body_get_cardiovascular_mut(&body),
                                                  (lh_float_t) map);
        eva_body_cardiovascular_set_mean_arterial_measured(eva_body_get_cardiovascular_mut(&body),
                                                            lh_bool_true);

        if (eva_body_dysfunction_try_score(&body, &eva_score) != lh_bool_true)
        {
            ++*skipped;
            continue;
        }
        nn_score = sofa_grade_coagulation(platelets) + sofa_grade_liver(bilirubin)
                   + sofa_grade_cardiovascular(map) + sofa_grade_renal(creatinine);
        ++*checked;
        if ((int) eva_score != nn_score)
        {
            ++*diverged;
            if (*diverged <= 10)
            {
                fprintf(stderr,
                        "check_eva_outcome: %s: балл разошёлся: дерево %u, nn %d "
                        "(тромбоциты %.1f, билирубин %.1f, давление %.1f, креатинин %.1f)\n",
                        cohort, (unsigned) eva_score, nn_score, platelets, bilirubin, map, creatinine);
            }
        }
    }
    fclose(file);
    return 0;
}

/**
 * @brief Проверить, что дерево и nn считают суточный риск одинаково.
 *
 * @param path Путь к CSV дней под риском с эталонным риском.
 * @param checked Сколько дней проверено.
 * @param diverged Сколько дней разошлось.
 * @param skipped Сколько дней пропущено (нет возраста или балла).
 * @param worst Наибольшее расхождение.
 * @return 0 - расхождений нет; 1 - ошибка чтения.
 */
static int
check_hazard(const char *path, long *checked, long *diverged, long *skipped, double *worst)
{
    FILE *file = fopen(path, "rb");
    char  line[OUTCOME_MAX_LINE];
    char *fields[OUTCOME_MAX_FIELDS];

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_outcome: не могу открыть %s\n", path);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        const int n = outcome_split_csv(line, fields, OUTCOME_MAX_FIELDS);
        int       score;
        int       age;
        double    reference;
        eva_body_t body;
        lh_float_t hazard = 0.0f;

        if (n < 7)
        {
            continue;
        }
        age      = atoi(fields[2]);
        score    = atoi(fields[3]);
        reference = atof(fields[6]);
        if (age <= 0 || score < 0)
        {
            ++*skipped;
            continue;
        }
        body = make_body_with_score(score, age);
        ++*checked;
        if (eva_body_outcome_try_hazard(&body, &hazard) != lh_bool_true)
        {
            ++*diverged;
            continue;
        }
        {
            const double diff = fabs((double) hazard - reference);

            if (diff > *worst)
            {
                *worst = diff;
            }
            if (diff > RISK_TOLERANCE)
            {
                ++*diverged;
                if (*diverged <= 10)
                {
                    fprintf(stderr, "check_eva_outcome: суточный риск разошёлся: балл %d, возраст %d, "
                                    "дерево %.6f, эталон %.6f\n",
                            score, age, (double) hazard, reference);
                }
            }
        }
    }
    fclose(file);
    return 0;
}

int
main(int argc, char **argv)
{
    FILE                 *file = NULL;
    FILE                 *report = NULL;
    char                  line[OUTCOME_MAX_LINE];
    char                 *fields[OUTCOME_MAX_FIELDS];
    const outcome_columns_t columns_cinc = { 2, 18, 21, 31, 22, 33, 34, 35, 36, 37, 38, 41 };
    const outcome_columns_t columns_eicu = { 2, 16, 20, 19, 18, 29, 30, 31, 32, 33, 34, 37 };
    long                   rows_checked = 0;
    long                   rows_bad     = 0;
    long                   score_checked = 0;
    long                   score_bad     = 0;
    long                   score_skipped = 0;
    long                   hazard_checked = 0;
    long                   hazard_bad     = 0;
    long                   hazard_skipped = 0;
    double                 hazard_worst   = 0.0;
    double                 worst = 0.0;

    if (argc != 6)
    {
        fprintf(stderr, "usage: check_eva_outcome <outcome_rows.csv> <cinc_states.csv> "
                        "<eicu_states.csv> <отчёт.txt> <outcome_hazard_rows.csv>\n");
        return 1;
    }
    file = fopen(argv[1], "rb");
    if (file == NULL)
    {
        fprintf(stderr, "check_eva_outcome: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        fprintf(stderr, "check_eva_outcome: пустой файл %s\n", argv[1]);
        return 1;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        const int n = outcome_split_csv(line, fields, OUTCOME_MAX_FIELDS);
        int       score;
        int       age;
        double    reference;
        eva_body_t body;
        lh_float_t risk = 0.0f;

        if (n < 14)
        {
            continue;
        }
        score    = atoi(fields[3]);
        age      = atoi(fields[2]);
        reference = atof(fields[12]);
        body      = make_body_with_score(score, age);
        ++rows_checked;
        if (eva_body_outcome_try_risk(&body, &risk) != lh_bool_true)
        {
            ++rows_bad;
            continue;
        }
        {
            const double diff = fabs((double) risk - reference);

            if (diff > worst)
            {
                worst = diff;
            }
            if (diff > RISK_TOLERANCE)
            {
                ++rows_bad;
                if (rows_bad <= 10)
                {
                    fprintf(stderr, "check_eva_outcome: риск разошёлся: балл %d, возраст %d, "
                                    "дерево %.6f, эталон %.6f\n",
                            score, age, (double) risk, reference);
                }
            }
        }
    }
    fclose(file);

    if (check_scores(argv[2], &columns_cinc, "cinc", &score_checked, &score_bad, &score_skipped) != 0
        || check_scores(argv[3], &columns_eicu, "eicu", &score_checked, &score_bad, &score_skipped)
               != 0)
    {
        return 1;
    }

    if (check_hazard(argv[5], &hazard_checked, &hazard_bad, &hazard_skipped, &hazard_worst) != 0)
    {
        return 1;
    }

    report = fopen(argv[4], "wb");
    if (report == NULL)
    {
        fprintf(stderr, "check_eva_outcome: не могу создать %s\n", argv[4]);
        return 1;
    }
    fprintf(report, "Сверка кирпича eva/body/outcome с расчётом nn\n");
    fprintf(report, "=========================================================\n\n");
    fprintf(report, "1. риск смерти: пребываний проверено %ld, расхождений %ld\n", rows_checked,
            rows_bad);
    fprintf(report, "   наибольшее расхождение: %.8f (допуск %.0e)\n", worst, RISK_TOLERANCE);
    fprintf(report, "2. балл SOFA-4: строк проверено %ld, расхождений %ld, пропущено %ld\n",
            score_checked, score_bad, score_skipped);
    fprintf(report, "   (дерево и nn считают балл по одним и тем же значениям: тромбоциты,\n");
    fprintf(report, "    билирубин, среднее артериальное давление, креатинин)\n");
    fprintf(report, "3. суточный риск: дней проверено %ld, расхождений %ld, пропущено %ld\n",
            hazard_checked, hazard_bad, hazard_skipped);
    fprintf(report, "   наибольшее расхождение: %.8f (допуск %.0e)\n", hazard_worst, RISK_TOLERANCE);
    fprintf(report, "\nитог: %s\n",
            (rows_bad == 0 && score_bad == 0 && hazard_bad == 0) ? "расхождений нет"
                                                                 : "ЕСТЬ РАСХОЖДЕНИЯ");
    fclose(report);
    fprintf(stderr, "check_eva_outcome: строк=%ld, расхождений риска=%ld, строк балла=%ld, "
                    "расхождений балла=%ld, дней=%ld, расхождений суточного риска=%ld\n",
            rows_checked, rows_bad, score_checked, score_bad, hazard_checked, hazard_bad);
    return (rows_bad == 0 && score_bad == 0 && hazard_bad == 0) ? 0 : 2;
}
