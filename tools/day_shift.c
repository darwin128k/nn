/* day_shift.c - насколько ночные значения людей попадают в дневную норму.
 *
 * usage: day_shift <sleepers.csv> <ring_day_norms.csv>
 *
 * На входе:
 *   sleepers.csv         - ночные значения: file,age,male,hours,rr,temperature
 *                          (Sleep-EDF, полисоннография);
 *   ring_day_norms.csv   - дневные значения: participant,windows,rr_median,spo2_median
 *                          (HealthRing, кольцо днём).
 *
 * Что считаем:
 *   - распределение ночного дыхания по людям (Sleep-EDF) и дневного (HealthRing);
 *   - сдвиг "день минус ночь" для дыхания: медиана дневных минус медиана ночных,
 *     причём ночные берём у людей того же возраста, что и в HealthRing;
 *   - покрытие дневной нормы: сколько людей с ночным значением попадают в
 *     границы дневной нормы как есть и со сдвигом.
 *
 * Вопрос, на который отвечает: что делать с дыханием человека днём. Сейчас у
 * eva ночное значение просто переезжает в день, а дневная норма (12.21-22.45)
 * посчитана по людям, которые днём и не спали.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Границы дневной нормы дыхания (из emit_eva_day_norms). */
#define DAY_RR_LOW 12.2054
#define DAY_RR_HIGH 22.4456

/** @brief Младший возраст участников HealthRing, лет. */
#define RING_AGE_MIN 18

/** @brief Старший возраст участников HealthRing, лет. */
#define RING_AGE_MAX 30

#define MAX_VALUES 1024

/** @brief Возраст каждого ночного человека. */
static int g_age[MAX_VALUES];

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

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

int
main(int argc, char **argv)
{
    FILE  *f;
    char   line[1024];
    double night[MAX_VALUES];
    int    night_count = 0;
    double night_same_age[MAX_VALUES];
    int    night_same_count = 0;
    double night_shifted[MAX_VALUES];
    double day[MAX_VALUES];
    int    day_count = 0;
    double spo2[MAX_VALUES];
    int    spo2_count = 0;
    int    night_ages = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: day_shift <sleepers.csv> <ring_day_norms.csv>\n");
        return 1;
    }

    /* Ночные значения: Sleep-EDF. */
    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "day_shift: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fgets(line, sizeof line, f) != NULL)
    {
        /* заголовок */
    }
    while (fgets(line, sizeof line, f) != NULL)
    {
        char *fields[8];
        int   age = 0;
        double rr = 0.0;

        if (line[0] == 0 || line[0] == '\n')
        {
            continue;
        }
        split_fields(line, fields, 8);
        if (fields[1] == NULL || fields[4] == NULL)
        {
            continue;
        }
        age = atoi(fields[1]);
        rr  = atof(fields[4]);
        if (rr <= 0.0 || night_count >= MAX_VALUES)
        {
            continue;
        }
        night[night_count++] = rr;
        g_age[night_count - 1] = age;
        if (age >= RING_AGE_MIN && age <= RING_AGE_MAX)
        {
            night_same_age[night_same_count++] = rr;
            night_shifted[night_ages++] = rr;
        }
    }
    fclose(f);

    /* Дневные значения: HealthRing. */
    f = fopen(argv[2], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "day_shift: не могу открыть %s\n", argv[2]);
        return 1;
    }
    if (fgets(line, sizeof line, f) != NULL)
    {
        /* заголовок */
    }
    while (fgets(line, sizeof line, f) != NULL)
    {
        char *fields[6];
        double rr = 0.0;
        double s = 0.0;

        if (line[0] == 0 || line[0] == '\n')
        {
            continue;
        }
        split_fields(line, fields, 6);
        if (fields[0] == NULL || fields[2] == NULL)
        {
            continue;
        }
        /* В отчёте emit_eva_day_norms первые строки - люди, дальше сводка. */
        if (fields[0][0] < '0' || fields[0][0] > '9')
        {
            continue;
        }
        rr = atof(fields[2]);
        s  = atof(fields[3]);
        if (rr > 0.0 && day_count < MAX_VALUES)
        {
            day[day_count++] = rr;
        }
        if (s > 0.0 && spo2_count < MAX_VALUES)
        {
            spo2[spo2_count++] = s;
        }
    }
    fclose(f);

    {
        const double night_median = median_of(night, night_count);
        const double night_same_median = median_of(night_same_age, night_same_count);
        const double day_median = median_of(day, day_count);
        const double shift_same = day_median - night_same_median;
        const double shift_all = day_median - night_median;
        int   below = 0;
        int   within = 0;
        int   above = 0;
        int   below_shift = 0;
        int   within_shift = 0;
        int   above_shift = 0;
        int   spo2_below = 0;
        int   spo2_above = 0;

        for (int i = 0; i < night_count; ++i)
        {
            if (night[i] < DAY_RR_LOW)
            {
                ++below;
            }
            else if (night[i] > DAY_RR_HIGH)
            {
                ++above;
            }
            else
            {
                ++within;
            }
        }
        for (int i = 0; i < night_ages; ++i)
        {
            const double shifted = night_shifted[i] + shift_same;

            if (shifted < DAY_RR_LOW)
            {
                ++below_shift;
            }
            else if (shifted > DAY_RR_HIGH)
            {
                ++above_shift;
            }
            else
            {
                ++within_shift;
            }
        }
        /* Тот же сдвиг, но ко всем ночным людям: это то, что делает eva. */
        {
            int    below_all = 0;
            int    within_all = 0;
            int    above_all = 0;
            double shifted_all[MAX_VALUES];
            int    n_shifted_all = 0;

            for (int i = 0; i < night_count; ++i)
            {
                const double shifted = night[i] + shift_same;

                shifted_all[n_shifted_all++] = shifted;
                if (shifted < DAY_RR_LOW)
                {
                    ++below_all;
                }
                else if (shifted > DAY_RR_HIGH)
                {
                    ++above_all;
                }
                else
                {
                    ++within_all;
                }
            }
            printf("  плюс сдвиг ко всем ночным: ниже %d, в норме %d, выше %d (из %d)\n", below_all,
                   within_all, above_all, night_count);
            printf("  сдвинутые значения: %.2f..%.2f\n", shifted_all[0],
                   shifted_all[n_shifted_all - 1]);
        }
        /*
         * Предварительная норма (клиническая, 12-20 /мин) - для тех, кому
         * дневной нормы из данных нет: людям старше 30 и младше 18.
         */
        {
            int    below_old = 0;
            int    within_old = 0;
            int    above_old = 0;
            int    below_old_shift = 0;
            int    within_old_shift = 0;
            int    above_old_shift = 0;
            int    n_old = 0;

            for (int i = 0; i < night_count; ++i)
            {
                const double shifted = night[i] + shift_same;

                if (g_age[i] <= RING_AGE_MAX)
                {
                    continue;
                }
                ++n_old;
                if (night[i] < 12.0)
                {
                    ++below_old;
                }
                else if (night[i] > 20.0)
                {
                    ++above_old;
                }
                else
                {
                    ++within_old;
                }
                if (shifted < 12.0)
                {
                    ++below_old_shift;
                }
                else if (shifted > 20.0)
                {
                    ++above_old_shift;
                }
                else
                {
                    ++within_old_shift;
                }
            }
            printf("предварительная норма 12..20 для людей старше %d (n=%d):\n", RING_AGE_MAX, n_old);
            printf("  ночное значение как есть: ниже %d, в норме %d, выше %d\n", below_old,
                   within_old, above_old);
            printf("  плюс сдвиг: ниже %d, в норме %d, выше %d\n", below_old_shift, within_old_shift,
                   above_old_shift);
        }
        for (int i = 0; i < spo2_count; ++i)
        {
            if (spo2[i] < 95.0)
            {
                ++spo2_below;
            }
            if (spo2[i] > 100.0)
            {
                ++spo2_above;
            }
        }

        printf("ночь (Sleep-EDF): n=%d, медиана %.2f, 2.5%% %.2f, 97.5%% %.2f, всего %.2f..%.2f\n",
               night_count, night_median, quantile_of(night, night_count, 0.025),
               quantile_of(night, night_count, 0.975), night[0], night[night_count - 1]);
        printf("ночь того же возраста (%d-%d): n=%d, медиана %.2f\n", RING_AGE_MIN, RING_AGE_MAX,
               night_same_count, night_same_median);
        printf("день (HealthRing): n=%d, медиана %.2f, 2.5%% %.2f, 97.5%% %.2f, всего %.2f..%.2f\n",
               day_count, day_median, quantile_of(day, day_count, 0.025),
               quantile_of(day, day_count, 0.975), day[0], day[day_count - 1]);
        printf("сдвиг \"день минус ночь\": %.2f (по ночным того же возраста), %.2f (по всем ночным)\n",
               shift_same, shift_all);
        printf("покрытие дневной нормы %.2f..%.2f:\n", DAY_RR_LOW, DAY_RR_HIGH);
        printf("  ночное значение как есть: ниже %d, в норме %d, выше %d (из %d)\n", below,
               within, above, night_count);
        printf("  ночное значение плюс сдвиг: ниже %d, в норме %d, выше %d (из %d)\n", below_shift,
               within_shift, above_shift, night_ages);
        printf("SpO2 (HealthRing): n=%d, медиана %.2f, ниже 95: %d, выше 100: %d\n", spo2_count,
               median_of(spo2, spo2_count), spo2_below, spo2_above);
    }
    return 0;
}
