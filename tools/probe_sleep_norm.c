/* probe_sleep_norm.c — сколько отклонений диагностика находит у здоровых людей.
 *
 * usage: probe_sleep_norm [people]
 *
 * Генерирует людей через eva (возраст 25-90, оба пола) и считает находки
 * диагностики по каждому показателю. Три состояния:
 *
 *   1. как есть: ночные значения дыхания и температуры сравниваются с ночной
 *      нормой;
 *   2. ночные пометки снимаются: то же ночное значение сравнивается с дневной
 *      нормой — это цена потери контекста измерения;
 *   3. значение переводится в дневное (ночь плюс выученный сдвиг) и
 *      сравнивается с дневной нормой: так выглядит настоящий день.
 *
 * Разница между 1 и 3 — сколько ложных отклонений у здоровых людей уходит
 * вместе с ночной нормой и суточным ходом.
 */

#include <stdio.h>
#include <stdlib.h>

#include <eva/body.h>
#include <eva/body/measurement.h>
#include <eva/body/day/vitals/temperature.h>
#include <eva/body/person.h>
#include <eva/diagnosis/find.h>
#include <lh/core/random.h>

#define DEFAULT_PEOPLE 500U

static const char *IND_NAMES[EVA_BODY_INDICATOR_COUNT] = {
    "sbp", "dbp", "hr", "resp", "spo2", "temp", "hgb", "rbc", "wbc", "plt", "glu", "chol", "crea"};

int
main(int argc, char **argv)
{
    const unsigned int people = (argc > 1) ? (unsigned int) atoi(argv[1]) : DEFAULT_PEOPLE;
    unsigned int       night_findings[EVA_BODY_INDICATOR_COUNT];
    unsigned int       day_findings[EVA_BODY_INDICATOR_COUNT];
    unsigned int       night_people = 0U;
    unsigned int       day_people = 0U;
    unsigned int       real_people = 0U;
    unsigned int       real_findings[EVA_BODY_INDICATOR_COUNT];
    lh_random_t        random;

    for (unsigned int i = 0U; i < EVA_BODY_INDICATOR_COUNT; ++i)
    {
        night_findings[i] = 0U;
        day_findings[i] = 0U;
        real_findings[i] = 0U;
    }

    lh_random_init(&random, 20261123U);

    for (unsigned int i = 0U; i < people; ++i)
    {
        eva_body_t                body;
        eva_diagnosis_finding_t    findings[EVA_BODY_INDICATOR_COUNT];
        const lh_u16_t             age = (lh_u16_t) (25U + (i % 66U));
        const eva_body_sex_t       sex = ((i % 2U) == 0U) ? eva_body_sex_male : eva_body_sex_female;
        const lh_float_t           height = (sex == eva_body_sex_male) ? 176.0f : 164.0f;
        const lh_float_t           weight = (sex == eva_body_sex_male) ? 80.0f : 68.0f;
        lh_usize_t                 count;
        eva_body_init(&body, sex);
        eva_body_person_generate(&body, &random, sex, age, height, weight);

        count = eva_diagnosis_find(&body, findings, EVA_BODY_INDICATOR_COUNT);
        if (count > 0U)
        {
            ++night_people;
        }
        for (lh_usize_t f = 0U; f < count; ++f)
        {
            ++night_findings[eva_diagnosis_finding_get_indicator(&findings[f])];
        }

        eva_body_measurement_set_in_sleep(&body, eva_body_indicator_respiratory_rate, lh_bool_false);
        eva_body_measurement_set_in_sleep(&body, eva_body_indicator_temperature, lh_bool_false);

        count = eva_diagnosis_find(&body, findings, EVA_BODY_INDICATOR_COUNT);
        if (count > 0U)
        {
            ++day_people;
        }
        for (lh_usize_t f = 0U; f < count; ++f)
        {
            ++day_findings[eva_diagnosis_finding_get_indicator(&findings[f])];
        }

        /* Настоящий день: ночная температура плюс сдвиг, дневная норма. */
        if (eva_body_get_core_temperature_night_measured(&body) == lh_bool_true)
        {
            eva_body_set_core_temperature(
                &body, eva_body_day_vitals_temperature_day_value(
                           eva_body_get_core_temperature_night(&body)));
        }
        count = eva_diagnosis_find(&body, findings, EVA_BODY_INDICATOR_COUNT);
        if (count > 0U)
        {
            ++real_people;
        }
        for (lh_usize_t f = 0U; f < count; ++f)
        {
            ++real_findings[eva_diagnosis_finding_get_indicator(&findings[f])];
        }
    }

    printf("людей: %u\n", people);
    printf("с ночной нормой: отклонений у %u людей (%.1f%%)\n", night_people,
           100.0 * (double) night_people / (double) people);
    printf("с дневной нормой вместо ночной: отклонений у %u людей (%.1f%%)\n", day_people,
           100.0 * (double) day_people / (double) people);
    printf("настоящий день: отклонений у %u людей (%.1f%%)\n", real_people,
           100.0 * (double) real_people / (double) people);
    printf("\n%-6s %8s %8s %8s\n", "показ.", "ночная", "без ноч.", "день");
    for (unsigned int i = 0U; i < EVA_BODY_INDICATOR_COUNT; ++i)
    {
        if (night_findings[i] == 0U && day_findings[i] == 0U && real_findings[i] == 0U)
        {
            continue;
        }
        printf("%-6s %8u %8u %8u\n", IND_NAMES[i], night_findings[i], day_findings[i],
               real_findings[i]);
    }
    return 0;
}
