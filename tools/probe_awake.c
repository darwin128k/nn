/* probe_awake.c - что даёт пул бодрствующих: дневные значения человека и их
 * движение в выученном витальном дне.
 *
 * usage: probe_awake [сколько_человекек]
 *
 * Печатает по людям 18-30 лет: дыхание и насыщение до и после шага выученного
 * витального дня (eva/body/day/learned/vitals) и сравнение с дневной нормой.
 *
 * Проверяемая вещь: до пула бодрствующих насыщение у человека не измерялось
 * никогда, и ветка сети, которая двигает SpO2, не работала вовсе.
 */

#include <eva/body.h>
#include <eva/body/day/learned/vitals.h>
#include <eva/body/measurement.h>
#include <eva/body/norm.h>
#include <eva/body/person.h>
#include <eva/body/respiratory.h>
#include <lh/core/random.h>
#include <stdio.h>
#include <stdlib.h>

int
main(int argc, char **argv)
{
    const int people = (argc > 1) ? atoi(argv[1]) : 5;
    lh_random_t random;
    int         moved_spo2 = 0;
    int         inside_spo2 = 0;
    int         inside_rate = 0;

    lh_random_init(&random, 4242U);

    for (int i = 0; i < people; ++i)
    {
        eva_body_t body;
        eva_body_norm_range_t range;
        float before_spo2;
        float before_rate;
        float after_spo2;
        float after_rate;

        eva_body_init(&body, eva_body_sex_male);
        eva_body_person_generate(&body, &random, eva_body_sex_male, 25U, 178.0f, 82.0f);

        before_spo2 = eva_body_respiratory_get_spo2(eva_body_get_respiratory(&body));
        before_rate = eva_body_respiratory_get_rate_per_min(eva_body_get_respiratory(&body));

        eva_body_day_learned_vitals_advance(&body);

        after_spo2 = eva_body_respiratory_get_spo2(eva_body_get_respiratory(&body));
        after_rate = eva_body_respiratory_get_rate_per_min(eva_body_get_respiratory(&body));

        if (after_spo2 != before_spo2)
        {
            ++moved_spo2;
        }

        eva_body_norm_get_range_measured(&range, eva_body_indicator_spo2, eva_body_sex_male, 25U,
                                         lh_bool_false);
        if (!eva_body_norm_range_is_below(&range, after_spo2)
            && !eva_body_norm_range_is_above(&range, after_spo2))
        {
            ++inside_spo2;
        }
        eva_body_norm_get_range_measured(&range, eva_body_indicator_respiratory_rate,
                                         eva_body_sex_male, 25U,
                                         eva_body_measurement_is_in_sleep(
                                             &body, eva_body_indicator_respiratory_rate));
        if (!eva_body_norm_range_is_below(&range, after_rate)
            && !eva_body_norm_range_is_above(&range, after_rate))
        {
            ++inside_rate;
        }

        printf("человек %2d: SpO2 %.4f -> %.4f, дыхание %.2f -> %.2f\n", i, (double) before_spo2,
               (double) after_spo2, (double) before_rate, (double) after_rate);
    }
    printf("насыщение сдвинулось сетью у %d из %d; после дня в дневной норме: SpO2 %d, дыхание %d\n",
           moved_spo2, people, inside_spo2, inside_rate);
    return 0;
}
