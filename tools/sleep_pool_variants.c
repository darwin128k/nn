/* sleep_pool_variants.c — три варианта пула спящихся для сравнения норм.
 *
 * usage: sleep_pool_variants <sleep_night.csv> <variant_a.csv> <variant_b.csv>
 *                            <variant_c.csv> <variant_d.csv>
 *
 * Вариант A — как сейчас: 153 записи, окно часов суток 23-05, каждая запись
 * отдельным человеком.
 *
 * Вариант B — 153 записи, но ночь по фактическим эпохам сна (гипнограмма).
 *
 * Вариант C — 78 человек (по две ночи у одного человека — это один человек, а не
 * два), ночь по фактическому сну, по человеку медиана из его ночей.
 *
 * Вариант D — 78 человек, ночь по часовому окну (изоляция: что даёт сама
 * агрегация по людям).
 *
 * Формат как у sleepers.csv: file,age,male,hours,respiratory_rate,core_temperature
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NIGHTS 512
#define MAX_PEOPLE 256

/** @brief Ночь: одна запись с обоими способами считать. */
typedef struct
{
    char   file[64];
    char   person[16];
    int    age;
    int    male;
    double old_respiratory;
    double new_respiratory;
    double old_temperature;
    double new_temperature;
} night_t;

/** @brief Человек: его ночи. */
typedef struct
{
    char   person[16];
    int    age;
    int    male;
    int    night_count;
    double old_respiratory[MAX_NIGHTS];
    double new_respiratory[MAX_NIGHTS];
    double old_temperature[MAX_NIGHTS];
    double new_temperature[MAX_NIGHTS];
} person_t;

static night_t   g_nights[MAX_NIGHTS];
static int       g_night_count = 0;
static person_t  g_people[MAX_PEOPLE];
static int       g_people_count = 0;

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/** @brief Медиана набора. */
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
    return (values[count / 2 - 1] + values[count / 2]) / 2.0;
}

/**
 * @brief Ключ человека: первые пять символов имени.
 *
 * В Sleep-EDF у одного человека две ночи: SC4001E0 и SC4002E0 — это один и тот
 * же человек в две разные ночи. Пять символов — «SC400» — и есть человек.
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

/** @brief Найти или создать человека по ключу. */
static person_t *
find_person(const char *key, int age, int male)
{
    for (int i = 0; i < g_people_count; ++i)
    {
        if (strcmp(g_people[i].person, key) == 0)
        {
            return &g_people[i];
        }
    }
    if (g_people_count >= MAX_PEOPLE)
    {
        return NULL;
    }
    {
        person_t *person = &g_people[g_people_count++];

        memset(person, 0, sizeof(*person));
        snprintf(person->person, sizeof(person->person), "%s", key);
        person->age  = age;
        person->male = male;
        return person;
    }
}

/**
 * @brief Записать вариант пула: по ночам или по людям.
 *
 * @param path Путь файла.
 * @param by_person 1 — по людям (медиана из ночей), 0 — по ночам.
 * @param use_new 1 — ночь по фактическому сну, 0 — по часовому окну.
 */
static int
write_variant(const char *path, int by_person, int use_new)
{
    FILE *out = fopen(path, "wb");

    if (out == NULL)
    {
        fprintf(stderr, "sleep_pool_variants: не могу создать %s\n", path);
        return 0;
    }
    fprintf(out, "file,age,male,hours,respiratory_rate,core_temperature\n");
    if (by_person)
    {
        for (int i = 0; i < g_people_count; ++i)
        {
            const person_t *person = &g_people[i];
            double         respiratory[MAX_NIGHTS];
            double         temperature[MAX_NIGHTS];
            int            r_count = 0;
            int            t_count = 0;
            int            hours = 0;

            for (int n = 0; n < person->night_count; ++n)
            {
                const double value = use_new ? person->new_respiratory[n]
                                             : person->old_respiratory[n];
                const double temp  = use_new ? person->new_temperature[n]
                                             : person->old_temperature[n];

                if (value > 0.0)
                {
                    respiratory[r_count++] = value;
                }
                if (temp > 0.0)
                {
                    temperature[t_count++] = temp;
                }
            }
            if (r_count == 0)
            {
                continue;
            }
            hours = person->night_count;
            fprintf(out, "%s,%d,%d,%d,%.4f,%.4f\n", person->person, person->age, person->male,
                    hours, median_of(respiratory, r_count), median_of(temperature, t_count));
        }
    }
    else
    {
        for (int i = 0; i < g_night_count; ++i)
        {
            const night_t *night = &g_nights[i];
            const double  respiratory = use_new ? night->new_respiratory : night->old_respiratory;
            const double  temperature = use_new ? night->new_temperature : night->old_temperature;

            if (respiratory <= 0.0)
            {
                continue;
            }
            fprintf(out, "%s,%d,%d,1,%.4f,%.4f\n", night->file, night->age, night->male,
                    respiratory, temperature);
        }
    }
    fclose(out);
    return 1;
}

int
main(int argc, char **argv)
{
    const char *path_in;
    FILE       *in;
    char        line[512];

    if (argc < 6)
    {
        fprintf(stderr,
                "usage: sleep_pool_variants <sleep_night.csv> <a.csv> <b.csv> <c.csv> <d.csv>\n");
        return 1;
    }
    path_in = argv[1];

    in = fopen(path_in, "r");
    if (in == NULL)
    {
        fprintf(stderr, "sleep_pool_variants: не могу открыть %s\n", path_in);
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
        double old_r = 0.0;
        double new_r = 0.0;
        double old_t = 0.0;
        double new_t = 0.0;
        int    old_hours = 0;
        int    new_hours = 0;
        double sleep_seconds = 0.0;
        double onset = 0.0;
        double end = 0.0;
        int    fields;
        night_t *night;
        person_t *person;
        char    key[16];

        fields = sscanf(line, "%63[^,],%d,%d,%lf,%lf,%lf,%lf,%d,%d,%lf,%lf,%lf", file, &age, &male,
                        &old_r, &new_r, &old_t, &new_t, &old_hours, &new_hours, &sleep_seconds,
                        &onset, &end);
        if (fields < 9 || g_night_count >= MAX_NIGHTS)
        {
            continue;
        }
        night = &g_nights[g_night_count++];
        memcpy(night->file, file, sizeof night->file);
        night->age            = age;
        night->male           = male;
        night->old_respiratory = old_r;
        night->new_respiratory = new_r;
        night->old_temperature = old_t;
        night->new_temperature = new_t;
        person_key(file, key, (int) sizeof key);
        memcpy(night->person, key, sizeof night->person);
        person = find_person(key, age, male);
        if (person == NULL)
        {
            continue;
        }
        if (person->night_count < MAX_NIGHTS)
        {
            person->old_respiratory[person->night_count] = old_r;
            person->new_respiratory[person->night_count] = new_r;
            person->old_temperature[person->night_count] = old_t;
            person->new_temperature[person->night_count] = new_t;
            ++person->night_count;
        }
    }
    fclose(in);

    if (!write_variant(argv[2], 0, 0) || !write_variant(argv[3], 0, 1) ||
        !write_variant(argv[4], 1, 1) || !write_variant(argv[5], 1, 0))
    {
        return 1;
    }
    fprintf(stderr, "sleep_pool_variants: ночей %d, людей %d\n", g_night_count, g_people_count);
    return 0;
}
