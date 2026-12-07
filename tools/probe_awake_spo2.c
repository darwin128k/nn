/* probe_awake_spo2.c - дневное насыщение у взрослых 31-64 лет: попадает ли
 * значение человека в дневную норму.
 *
 * usage: probe_awake_spo2 [сколько_человек_на_возраст]
 *
 * Печатает по возрастам 18..64: сколько сгенерированных людей попали в
 * дневную норму насыщения (0,95..1,00), сколько ниже её и сколько выше, и как
 * это меняется после шага выученного витального дня (eva/body/day/learned/vitals).
 *
 * Проверяемая вещь: пул UPRM даёт взрослому насыщение 95,62..98,00 %, а сеть
 * выученного дня двигает насыщение вниз (до -1,25 п.п.). Если бы у человека
 * 31-64 лет насыщение уходило под 95 %, модель показывала бы ложное отклонение
 * у здорового.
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
    const int per_age = (argc > 1) ? atoi(argv[1]) : 200;
    int         inside_young = 0;
    int         inside_old = 0;
    int         young = 0;
    int         old = 0;
    int         moved = 0;

    for (int age = 18; age <= 64; ++age)
    {
        lh_random_t random;
        int         inside = 0;
        int         below = 0;
        int         above = 0;

        lh_random_init(&random, (unsigned) (1000U + (unsigned) age));

        for (int i = 0; i < per_age; ++i)
        {
            eva_body_t             body;
            eva_body_norm_range_t range;
            float                 before;
            float                 after;

            eva_body_init(&body, eva_body_sex_male);
            eva_body_person_generate(&body, &random, eva_body_sex_male, (lh_u16_t) age, 178.0f,
                                     82.0f);

            before = eva_body_respiratory_get_spo2(eva_body_get_respiratory(&body));

            eva_body_day_learned_vitals_advance(&body);

            after = eva_body_respiratory_get_spo2(eva_body_get_respiratory(&body));
            if (after != before)
            {
                ++moved;
            }

            eva_body_norm_get_range_measured(&range, eva_body_indicator_spo2, eva_body_sex_male,
                                             (lh_u16_t) age, lh_bool_false);
            if (eva_body_norm_range_is_below(&range, after))
            {
                ++below;
            }
            else if (eva_body_norm_range_is_above(&range, after))
            {
                ++above;
            }
            else
            {
                ++inside;
            }
        }

        printf("возраст %2d: внутри %4d, ниже %3d, выше %3d (из %d)\n", age, inside, below, above,
               per_age);

        if (age <= 30)
        {
            inside_young += inside;
            young += per_age;
        }
        else
        {
            inside_old += inside;
            old += per_age;
        }
    }

    printf("\n18-30 лет: внутри нормы %d из %d (%.1f %%)\n", inside_young, young,
           100.0 * (double) inside_young / (double) young);
    printf("31-64 лет: внутри нормы %d из %d (%.1f %%)\n", inside_old, old,
           100.0 * (double) inside_old / (double) old);
    printf("сеть сдвинула насыщение у %d человек\n", moved);
    return 0;
}
