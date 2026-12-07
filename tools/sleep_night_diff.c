/* sleep_night_diff.c — сдвиг ночных чисел: окно часов суток против фактического сна.
 *
 * usage: sleep_night_diff <sleep_night.csv> <out.txt>
 *
 * Печатает отчёт: по каждому человеку старое и новое значение дыхания и
 * температуры, величину сдвига, и итог по пулу — насколько сдвинулись медиана,
 * границы (2,5 и 97,5 процентили) и доля людей, у которых новое значение
 * вышло за старые границы.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PEOPLE 512

/** @brief Один человек: старое и новое ночное значение. */
typedef struct
{
    char   file[64];
    int    age;
    int    male;
    double old_respiratory;
    double new_respiratory;
    double old_temperature;
    double new_temperature;
} person_t;

static person_t g_people[MAX_PEOPLE];
static int      g_count = 0;

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/** @brief Квантиль по отсортированному срезу (сортировка внутри). */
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

/** @brief Медиана набора. */
static double
median_of(double *values, int count)
{
    return quantile_of(values, count, 0.5);
}

int
main(int argc, char **argv)
{
    const char *path_in;
    const char *path_out;
    FILE       *in;
    FILE       *out;
    char        line[512];
    double      old_r[MAX_PEOPLE];
    double      new_r[MAX_PEOPLE];
    double      old_t[MAX_PEOPLE];
    double      new_t[MAX_PEOPLE];
    int         n_old_r = 0;
    int         n_new_r = 0;
    int         n_old_t = 0;
    int         n_new_t = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: sleep_night_diff <sleep_night.csv> <out.txt>\n");
        return 1;
    }
    path_in  = argv[1];
    path_out = argv[2];

    in = fopen(path_in, "r");
    if (in == NULL)
    {
        fprintf(stderr, "sleep_night_diff: не могу открыть %s\n", path_in);
        return 1;
    }
    if (fgets(line, sizeof(line), in) == NULL)
    {
        fclose(in);
        return 1;
    }
    while (fgets(line, sizeof(line), in) != NULL)
    {
        char   file[64];
        int    age = 0;
        int    male = 0;
        double old_r_value = 0.0;
        double new_r_value = 0.0;
        double old_t_value = 0.0;
        double new_t_value = 0.0;
        int    old_hours = 0;
        int    new_hours = 0;
        double sleep_seconds = 0.0;
        double onset = 0.0;
        double end = 0.0;
        int    fields;

        fields = sscanf(line, "%63[^,],%d,%d,%lf,%lf,%lf,%lf,%d,%d,%lf,%lf,%lf", file, &age, &male,
                        &old_r_value, &new_r_value, &old_t_value, &new_t_value, &old_hours,
                        &new_hours, &sleep_seconds, &onset, &end);
        if (fields < 9 || g_count >= MAX_PEOPLE)
        {
            continue;
        }
        memcpy(g_people[g_count].file, file, sizeof g_people[g_count].file);
        g_people[g_count].age            = age;
        g_people[g_count].male           = male;
        g_people[g_count].old_respiratory = old_r_value;
        g_people[g_count].new_respiratory = new_r_value;
        g_people[g_count].old_temperature = old_t_value;
        g_people[g_count].new_temperature = new_t_value;
        ++g_count;
        if (old_r_value > 0.0)
        {
            old_r[n_old_r++] = old_r_value;
        }
        if (new_r_value > 0.0)
        {
            new_r[n_new_r++] = new_r_value;
        }
        if (old_t_value > 0.0)
        {
            old_t[n_old_t++] = old_t_value;
        }
        if (new_t_value > 0.0)
        {
            new_t[n_new_t++] = new_t_value;
        }
    }
    fclose(in);

    out = fopen(path_out, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "sleep_night_diff: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(out, "=== Сдвиг ночных чисел: окно 23-05 против фактического сна ===\n");
    fprintf(out, "людей: %d\n\n", g_count);

    /* Дыхание. */
    {
        const double old_lo = quantile_of(old_r, n_old_r, 0.025);
        const double old_hi = quantile_of(old_r, n_old_r, 0.975);
        const double new_lo = quantile_of(new_r, n_new_r, 0.025);
        const double new_hi = quantile_of(new_r, n_new_r, 0.975);
        const double old_med = median_of(old_r, n_old_r);
        const double new_med = median_of(new_r, n_new_r);
        int         outside = 0;
        int         compared = 0;
        double      sum_shift = 0.0;

        for (int i = 0; i < g_count; ++i)
        {
            const double old_value = g_people[i].old_respiratory;
            const double new_value = g_people[i].new_respiratory;

            if (old_value <= 0.0 || new_value <= 0.0)
            {
                continue;
            }
            ++compared;
            sum_shift += new_value - old_value;
            if ((new_value < old_lo) || (new_value > old_hi))
            {
                ++outside;
            }
        }
        fprintf(out, "ДЫХАНИЕ (в минуту):\n");
        fprintf(out, "  старое: медиана %.2f, границы [%.2f ; %.2f], людей %d\n", old_med, old_lo,
                old_hi, n_old_r);
        fprintf(out, "  новое:  медиана %.2f, границы [%.2f ; %.2f], людей %d\n", new_med, new_lo,
                new_hi, n_new_r);
        fprintf(out, "  сдвиг медианы: %+.3f\n", new_med - old_med);
        fprintf(out, "  средний сдвиг по человеку: %+.3f (сравнено %d)\n",
                (compared > 0) ? sum_shift / (double) compared : 0.0, compared);
        fprintf(out, "  новое значение вышло за старые границы у %d из %d (%.1f %%)\n", outside,
                compared,
                (compared > 0) ? 100.0 * (double) outside / (double) compared : 0.0);
        fprintf(out, "  нижняя граница: %+.3f, верхняя: %+.3f\n\n", new_lo - old_lo, new_hi - old_hi);
    }
    /* Температура. */
    {
        const double old_lo = quantile_of(old_t, n_old_t, 0.025);
        const double old_hi = quantile_of(old_t, n_old_t, 0.975);
        const double new_lo = quantile_of(new_t, n_new_t, 0.025);
        const double new_hi = quantile_of(new_t, n_new_t, 0.975);
        const double old_med = median_of(old_t, n_old_t);
        const double new_med = median_of(new_t, n_new_t);
        int         outside = 0;
        int         compared = 0;
        double      sum_shift = 0.0;

        for (int i = 0; i < g_count; ++i)
        {
            const double old_value = g_people[i].old_temperature;
            const double new_value = g_people[i].new_temperature;

            if (old_value <= 0.0 || new_value <= 0.0)
            {
                continue;
            }
            ++compared;
            sum_shift += new_value - old_value;
            if ((new_value < old_lo) || (new_value > old_hi))
            {
                ++outside;
            }
        }
        fprintf(out, "ТЕМПЕРАТУРА (°C):\n");
        fprintf(out, "  старое: медиана %.3f, границы [%.3f ; %.3f], людей %d\n", old_med, old_lo,
                old_hi, n_old_t);
        fprintf(out, "  новое:  медиана %.3f, границы [%.3f ; %.3f], людей %d\n", new_med, new_lo,
                new_hi, n_new_t);
        fprintf(out, "  сдвиг медианы: %+.4f\n", new_med - old_med);
        fprintf(out, "  средний сдвиг по человеку: %+.4f (сравнено %d)\n",
                (compared > 0) ? sum_shift / (double) compared : 0.0, compared);
        fprintf(out, "  новое значение вышло за старые границы у %d из %d (%.1f %%)\n", outside,
                compared,
                (compared > 0) ? 100.0 * (double) outside / (double) compared : 0.0);
        fprintf(out, "  нижняя граница: %+.4f, верхняя: %+.4f\n\n", new_lo - old_lo, new_hi - old_hi);
    }
    /* Люди с самым большим сдвигом. */
    fprintf(out, "НАИБОЛЬШИЕ СДВИГИ ДЫХАНИЯ:\n");
    {
        int order[MAX_PEOPLE];

        for (int i = 0; i < g_count; ++i)
        {
            order[i] = i;
        }
        for (int i = 1; i < g_count; ++i)
        {
            const int key = order[i];
            int       j   = i - 1;

            while (j >= 0
                   && fabs(g_people[order[j]].new_respiratory - g_people[order[j]].old_respiratory)
                          < fabs(g_people[key].new_respiratory - g_people[key].old_respiratory))
            {
                order[j + 1] = order[j];
                --j;
            }
            order[j + 1] = key;
        }
        for (int i = 0; i < 10 && i < g_count; ++i)
        {
            const person_t *p = &g_people[order[i]];

            fprintf(out, "  %s возраст %d: %.2f -> %.2f (%+.2f)\n", p->file, p->age,
                    p->old_respiratory, p->new_respiratory,
                    p->new_respiratory - p->old_respiratory);
        }
    }
    fclose(out);
    return 0;
}
