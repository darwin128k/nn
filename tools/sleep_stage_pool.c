/* sleep_stage_pool.c — стадии сна по людям: пул для кирпича eva.
 *
 * usage: sleep_stage_pool <sleep_night.csv> <out.csv>
 *
 * На входе — ночи из build_sleep_night: по строке одна ночь, с колонками
 * стадий главного эпизода сна (main_sleep_s, main_period_s, main_rem_s,
 * main_n1_s, main_n2_s, main_n3_s, main_n4_s).
 *
 * На выходе — по человеку: file,age,male,nights,sleep_s,period_s,rem_s,n1_s,
 * n2_s,n3_s,n4_s, где каждая величина — медиана ночей человека.
 *
 * Почему по людям, а не по ночам. В Sleep-EDF у человека две ночи:
 * SC4001E0 и SC4002E0 — это один и тот же человек в разные ночи, а 153
 * записи — это 78 человек. Ночная норма кирпича берёт четыре ближайших по
 * возрасту, и если обе ночи одного человека попадают в четверку, то полосу
 * держат два-три человека вместо четырёх. Значение человека — медиана его
 * ночей: так же, как в пуле спящихся (sleepers.csv).
 *
 * Медиана от ночей, а не от долей. Доли стадий считаются от времени сна
 * своей ночи, поэтому сначала берётся медиана секунд, и уже из неё — доля:
 * у человека с двумя ночами медиана двух значений это их среднее, и доля
 * получается ровно такой, как если бы обе ночи сложили и поделили.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_NIGHTS 512
#define MAX_PEOPLE 256

/** @brief Сколько величин считается на человека. */
#define QUANTITIES 7

/** @brief Человек: его ночи и медианы по величинам. */
typedef struct
{
    char   person[16];
    int    age;
    int    male;
    int    night_count;
    double values[MAX_NIGHTS][QUANTITIES];
} person_t;

/** @brief Список людей: порядок совпадает с порядком первого появления ночи. */
static person_t g_people[MAX_PEOPLE];
static int      g_people_count = 0;

/**
 * @brief Ключ человека: первые пять символов имени.
 *
 * В Sleep-EDF у одного человека две ночи: SC4001E0 и SC4002E0 — это один и
 * тот же человек в две разные ночи. Пять символов — «SC400» — и есть человек.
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
 * @brief Найти человека по ключу или создать нового.
 *
 * @return Человек; если пул полон — ::lh_null.
 */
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

/** @brief Сравнение двух вещественных чисел для сортировки. */
static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/**
 * @brief Медиана набора.
 *
 * @param values Набор; сортируется на месте.
 * @param count Число значений.
 * @return Медиана; 0, если набор пуст.
 */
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

int
main(int argc, char **argv)
{
    const char *path_in;
    const char *path_out;
    FILE       *file_in;
    FILE       *file_out;
    char        line[1024];

    if (argc < 3)
    {
        fprintf(stderr, "usage: sleep_stage_pool <sleep_night.csv> <out.csv>\n");
        return 1;
    }
    path_in  = argv[1];
    path_out = argv[2];

    file_in = fopen(path_in, "r");
    if (file_in == NULL)
    {
        fprintf(stderr, "sleep_stage_pool: не могу открыть %s\n", path_in);
        return 1;
    }
    if (fgets(line, sizeof(line), file_in) == NULL)
    {
        fclose(file_in);
        return 1;
    }
    while (fgets(line, sizeof(line), file_in) != NULL)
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
        double quantity[QUANTITIES];
        int    fields;
        char    key[16];
        person_t *person;

        fields = sscanf(line,
                        "%63[^,],%d,%d,%lf,%lf,%lf,%lf,%d,%d,%lf,%lf,%lf,"
                        "%lf,%lf,%lf,%lf,%lf,%lf,%lf",
                        file, &age, &male, &old_r, &new_r, &old_t, &new_t, &old_hours, &new_hours,
                        &sleep_seconds, &onset, &end, &quantity[0], &quantity[1], &quantity[2],
                        &quantity[3], &quantity[4], &quantity[5], &quantity[6]);
        if (fields < 19)
        {
            fprintf(stderr, "sleep_stage_pool: строка без стадий: %s", line);
            continue;
        }
        person_key(file, key, (int) sizeof key);
        person = find_person(key, age, male);
        if (person == NULL || person->night_count >= MAX_NIGHTS)
        {
            continue;
        }
        for (int q = 0; q < QUANTITIES; ++q)
        {
            person->values[person->night_count][q] = quantity[q];
        }
        ++person->night_count;
    }
    fclose(file_in);

    file_out = fopen(path_out, "wb");
    if (file_out == NULL)
    {
        fprintf(stderr, "sleep_stage_pool: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(file_out, "file,age,male,nights,sleep_s,period_s,rem_s,n1_s,n2_s,n3_s,n4_s\n");
    for (int i = 0; i < g_people_count; ++i)
    {
        person_t *person = &g_people[i];
        double    medians[QUANTITIES];

        for (int q = 0; q < QUANTITIES; ++q)
        {
            double values[MAX_NIGHTS];

            for (int n = 0; n < person->night_count; ++n)
            {
                values[n] = person->values[n][q];
            }
            medians[q] = median_of(values, person->night_count);
        }
        fprintf(file_out, "%s,%d,%d,%d,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f\n", person->person,
                person->age, person->male, person->night_count, medians[0], medians[1], medians[2],
                medians[3], medians[4], medians[5], medians[6]);
    }
    fclose(file_out);
    fprintf(stderr, "sleep_stage_pool: выгружено %d человек\n", g_people_count);
    return 0;
}
