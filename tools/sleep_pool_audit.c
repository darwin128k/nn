/* sleep_pool_audit.c — сколько разных людей стоит за «четырьмя ближайшими».
 *
 * usage: sleep_pool_audit <pool.csv> <out.txt>
 *
 * На входе — пул в формате sleepers.csv: file,age,male,hours,respiratory_rate,
 * core_temperature.
 *
 * Границы ночной нормы считаются как достижимый диапазон: для каждого человека
 * ячейки берутся четыре ближайших по возрасту спящих того же пола. Именно эти
 * четыре значения и формируют полосу. Вопрос, который этот инструмент отвечает:
 * сколько РАЗНЫХ людей стоят за этими четырьмя записями.
 *
 * В Sleep-EDF у одного человека две ночи: SC4001E0 и SC4002E0 — это один и тот
 * же человек в разные ночи. Если обе ночи попадают в четверку ближайших, то
 * полосу нормы фактически держат два-три человека, а не четыре. Пул из 153
 * записей — это 78 человек, и это надо видеть своими глазами, а не знать.
 *
 * Правила выбора повторяют emit_eva_sleep_norms и eva:
 *   - четыре ближайших по возрасту, тот же пол;
 *   - при равном расстоянии остаётся тот, кто раньше по порядку в пуле;
 *   - человек — это первые пять символов имени файла.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PEOPLE 512
#define NEIGHBOURS 4
#define BAND_COUNT 2
#define SEX_COUNT 2

/** @brief Один человек в пуле: запись (одна ночь). */
typedef struct
{
    char   file[64];
    char   person[8];
    int    age;
    int    male;
    int    has_respiratory;
    int    has_temperature;
} entry_t;

static entry_t g_people[MAX_PEOPLE];
static int     g_count = 0;

/** @brief Полоса возраста: 0 — 25-49, 1 — 50 и старше. */
static int
band_of(int age)
{
    return (age >= 50) ? 1 : 0;
}

/**
 * @brief Ключ человека: первые пять символов имени файла.
 *
 * SC4001E0 и SC4002E0 дают один ключ «SC400» — это один человек в две ночи.
 */
static void
person_key(const char *file, char *key, int size)
{
    int n = 0;

    while (file[n] != 0 && n < 5 && n < size - 1)
    {
        key[n] = file[n];
        ++n;
    }
    key[n] = 0;
}

/**
 * @brief Четыре ближайших по возрасту спящих нужного пола.
 *
 * Повторяет emit_eva_sleep_norms и eva: при равном расстоянии остаётся тот, кто
 * раньше по порядку в пуле.
 */
static void
nearest_four(int sex, int age, int out[NEIGHBOURS])
{
    int best[NEIGHBOURS];
    int best_dist[NEIGHBOURS];
    int found = 0;

    for (int i = 0; i < g_count; ++i)
    {
        const int sex_i = (g_people[i].male != 0) ? 1 : 0;
        int       distance;
        int       at;

        if (sex_i != sex)
        {
            continue;
        }
        distance = (g_people[i].age > age) ? (g_people[i].age - age) : (age - g_people[i].age);
        if (found < NEIGHBOURS)
        {
            at = found++;
        }
        else if (distance < best_dist[NEIGHBOURS - 1])
        {
            at = NEIGHBOURS - 1;
        }
        else
        {
            continue;
        }
        while (at > 0 && best_dist[at - 1] > distance)
        {
            best_dist[at] = best_dist[at - 1];
            best[at]      = best[at - 1];
            --at;
        }
        best_dist[at] = distance;
        best[at]      = i;
    }
    for (int i = 0; i < NEIGHBOURS; ++i)
    {
        out[i] = (i < found) ? best[i] : -1;
    }
}

int
main(int argc, char **argv)
{
    const char *path_in;
    const char *path_out;
    FILE       *in;
    FILE       *out;
    char        line[512];

    /* По ячейкам: сколько записей, сколько разных людей, сколько разных людей
     * в четверке ближайших. */
    int cell_entries[SEX_COUNT][BAND_COUNT];
    int cell_persons[SEX_COUNT][BAND_COUNT];
    int cell_persons_resp[SEX_COUNT][BAND_COUNT];
    int cell_persons_temp[SEX_COUNT][BAND_COUNT];
    int cell_sum_distinct[SEX_COUNT][BAND_COUNT];
    int cell_min_distinct[SEX_COUNT][BAND_COUNT];
    int cell_max_distinct[SEX_COUNT][BAND_COUNT];
    int cell_samples[SEX_COUNT][BAND_COUNT];

    if (argc < 3)
    {
        fprintf(stderr, "usage: sleep_pool_audit <pool.csv> <out.txt>\n");
        return 1;
    }
    path_in  = argv[1];
    path_out = argv[2];

    for (int sex = 0; sex < SEX_COUNT; ++sex)
    {
        for (int band = 0; band < BAND_COUNT; ++band)
        {
            cell_entries[sex][band]      = 0;
            cell_persons[sex][band]      = 0;
            cell_persons_resp[sex][band] = 0;
            cell_persons_temp[sex][band] = 0;
            cell_sum_distinct[sex][band] = 0;
            cell_min_distinct[sex][band] = 4;
            cell_max_distinct[sex][band] = 0;
            cell_samples[sex][band]      = 0;
        }
    }

    in = fopen(path_in, "r");
    if (in == NULL)
    {
        fprintf(stderr, "sleep_pool_audit: не могу открыть %s\n", path_in);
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
        int    hours = 0;
        double respiratory = 0.0;
        double temperature = 0.0;
        int    fields;

        fields = sscanf(line, "%63[^,],%d,%d,%d,%lf,%lf", file, &age, &male, &hours, &respiratory,
                        &temperature);
        if (fields < 5 || g_count >= MAX_PEOPLE)
        {
            continue;
        }
        memcpy(g_people[g_count].file, file, sizeof g_people[g_count].file);
        person_key(file, g_people[g_count].person, (int) sizeof g_people[g_count].person);
        g_people[g_count].age  = age;
        g_people[g_count].male = male;
        g_people[g_count].has_respiratory = (respiratory > 0.0) ? 1 : 0;
        g_people[g_count].has_temperature = (temperature > 0.0) ? 1 : 0;
        ++g_count;
    }
    fclose(in);

    for (int i = 0; i < g_count; ++i)
    {
        const int sex  = (g_people[i].male != 0) ? 1 : 0;
        const int band = band_of(g_people[i].age);
        int       indices[NEIGHBOURS];
        int       distinct = 0;

        ++cell_entries[sex][band];
        nearest_four(sex, g_people[i].age, indices);
        for (int k = 0; k < NEIGHBOURS; ++k)
        {
            const int j = indices[k];
            int       known = 0;

            if (j < 0)
            {
                continue;
            }
            for (int m = 0; m < k; ++m)
            {
                if (indices[m] >= 0 && strcmp(g_people[indices[m]].person, g_people[j].person) == 0)
                {
                    known = 1;
                }
            }
            if (!known)
            {
                ++distinct;
            }
        }
        cell_sum_distinct[sex][band] += distinct;
        ++cell_samples[sex][band];
        if (distinct < cell_min_distinct[sex][band])
        {
            cell_min_distinct[sex][band] = distinct;
        }
        if (distinct > cell_max_distinct[sex][band])
        {
            cell_max_distinct[sex][band] = distinct;
        }
    }

    /* Сколько разных людей в каждой ячейке: записи одного человека считаем
     * один раз. Отдельно — по показателям: в ячейку попадает человек, у
     * которого измерено хотя бы одно значение. */
    for (int sex = 0; sex < SEX_COUNT; ++sex)
    {
        for (int band = 0; band < BAND_COUNT; ++band)
        {
            for (int i = 0; i < g_count; ++i)
            {
                const int sex_i  = (g_people[i].male != 0) ? 1 : 0;
                const int band_i = band_of(g_people[i].age);
                int       known  = 0;

                if (sex_i != sex || band_i != band)
                {
                    continue;
                }
                for (int j = 0; j < i; ++j)
                {
                    const int sex_j  = (g_people[j].male != 0) ? 1 : 0;
                    const int band_j = band_of(g_people[j].age);

                    if (sex_j == sex && band_j == band &&
                        strcmp(g_people[i].person, g_people[j].person) == 0)
                    {
                        known = 1;
                    }
                }
                if (!known)
                {
                    ++cell_persons[sex][band];
                }
            }
            for (int i = 0; i < g_count; ++i)
            {
                const int sex_i  = (g_people[i].male != 0) ? 1 : 0;
                const int band_i = band_of(g_people[i].age);
                int       known  = 0;

                if (sex_i != sex || band_i != band)
                {
                    continue;
                }
                for (int j = 0; j < i; ++j)
                {
                    const int sex_j  = (g_people[j].male != 0) ? 1 : 0;
                    const int band_j = band_of(g_people[j].age);

                    if (sex_j == sex && band_j == band &&
                        strcmp(g_people[i].person, g_people[j].person) == 0)
                    {
                        known = 1;
                    }
                }
                if (known)
                {
                    continue;
                }
                for (int j = 0; j < g_count; ++j)
                {
                    const int sex_j  = (g_people[j].male != 0) ? 1 : 0;
                    const int band_j = band_of(g_people[j].age);

                    if (sex_j == sex && band_j == band &&
                        strcmp(g_people[i].person, g_people[j].person) == 0)
                    {
                        if (g_people[j].has_respiratory)
                        {
                            known |= 1;
                        }
                        if (g_people[j].has_temperature)
                        {
                            known |= 2;
                        }
                    }
                }
                if (known & 1)
                {
                    ++cell_persons_resp[sex][band];
                }
                if (known & 2)
                {
                    ++cell_persons_temp[sex][band];
                }
            }
        }
    }

    out = fopen(path_out, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "sleep_pool_audit: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(out, "=== Кто стоит за «четырьмя ближайшими» ===\n");
    fprintf(out, "записей в пуле: %d\n\n", g_count);
    fprintf(out, "пол  полоса  записей  людей  дыхание  температура  "
                 "разныхлюдей_в_четверке  мин  макс\n");
    for (int sex = 0; sex < SEX_COUNT; ++sex)
    {
        for (int band = 0; band < BAND_COUNT; ++band)
        {
            const double mean =
                (cell_samples[sex][band] > 0)
                    ? (double) cell_sum_distinct[sex][band] / (double) cell_samples[sex][band]
                    : 0.0;

            fprintf(out, "%-4s %-6s %8d %7d %8d %11d %21.2f %4d %5d\n",
                    (sex == 1) ? "муж" : "жен", (band == 1) ? "50+" : "25-49",
                    cell_entries[sex][band], cell_persons[sex][band],
                    cell_persons_resp[sex][band], cell_persons_temp[sex][band], mean,
                    cell_min_distinct[sex][band], cell_max_distinct[sex][band]);
        }
    }
    fclose(out);
    fprintf(stderr, "sleep_pool_audit: записей %d, отчёт %s\n", g_count, path_out);
    return 0;
}
