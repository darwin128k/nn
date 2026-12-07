/**
 * @file norms_check.c
 * @brief Проверка сгенерированных норм: границы из весов против таблицы eva.
 *
 * Использование: norms_check [показатель] — печатает границы по возрастам.
 */

#include <stdio.h>
#include <stdlib.h>

#include "norms.h"

static const char *NAMES[NN_NORM_COUNT] = {
    "systolic", "diastolic", "hemoglobin", "rbc", "wbc", "platelets", "glucose", "cholesterol",
    "creatinine", "heart_rate", "bilirubin", "mean_arterial"};

int
main(int argc, char **argv)
{
    const int only = (argc > 1) ? atoi(argv[1]) : -1;
    const int ages[6] = {2, 12, 25, 40, 60, 80};

    printf("%-12s %-4s %-4s %10s %10s\n", "показатель", "пол", "возраст", "нижняя", "верхняя");
    for (int ind = 0; ind < NN_NORM_COUNT; ++ind)
    {
        if (only >= 0 && ind != only)
        {
            continue;
        }
        for (int sex = 1; sex <= 2; ++sex)
        {
            for (int a = 0; a < 6; ++a)
            {
                float lo = 0.0f;
                float hi = 0.0f;

                nn_norms_get(ind, sex, (float) ages[a], &lo, &hi);
                printf("%-12s %-4d %-4d %10.2f %10.2f\n", NAMES[ind], sex, ages[a], lo, hi);
            }
        }
    }
    return 0;
}
