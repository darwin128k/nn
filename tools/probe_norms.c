/**
 * @file probe_norms.c
 * @brief Проба: прямой проход по выгруженным весам для указанного возраста и пола.
 *
 * Использование: probe_norms <indicator> <sex 1|2> <age> [<age> ...]
 */

#include <stdio.h>
#include <stdlib.h>

#include "../src/norms.h"

int
main(int argc, char **argv)
{
    int ind;
    int sex;

    if (argc < 4)
    {
        fprintf(stderr, "probe_norms: indicator sex age...\n");
        return 1;
    }
    ind = atoi(argv[1]);
    sex = atoi(argv[2]);
    for (int i = 3; i < argc; ++i)
    {
        const int age = atoi(argv[i]);
        float       lo = 0.0f;
        float       hi = 0.0f;

        nn_norms_get(ind, sex, (float) age, &lo, &hi);
        printf("ind=%d sex=%d age=%d input=%.6f  %.4f - %.4f\n", ind, sex, age,
               (double) nn_norm_age_input(age), (double) lo, (double) hi);
    }
    return 0;
}
