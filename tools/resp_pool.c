/* resp_pool.c - свод дневной частоты дыхания по набору Alsagri.
 *
 * usage: resp_pool <meta_a.csv> <meta_c.csv> <resp_rr2.csv> <out.csv>
 *
 * Входы:
 *   meta_a.csv - метаданные бессимптомных (выгрузка xlsx_rows);
 *   meta_c.csv - метаданные клинических;
 *   resp_rr2.csv - результат resp_rr2 (участник, задача, три ремня).
 *
 * Выход: по участнику - возраст, когорт, пол, курение, спирометрия и
 *        частота дыхания по каждой задаче и каждому ремню.
 *
 * Связка идёт по идентификатору: в метаданных "A_P_1", в сигналах "AP1",
 * поэтому сравнение идёт без подчёркиваний. Ключ дыхания - задача
 * Normal_Breathing: тихое дыхание сидя, единственное состояние, где три
 * ремня сходятся между собой; на речи и ходьбе спектр плоский, дыхание
 * не выделяется.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Максимум участников. */
#define MAX_PEOPLE 256

/** @brief Максимум задач. */
#define MAX_TASKS 8

/** @brief Допуск расхождения ремней, /мин. */
#define BELT_TOLERANCE 1.0

struct person
{
    char   id[32];
    char   cohort[8];
    int    age;
    char   gender[8];
    int    smoking;
    char   pattern[24];
    double tv;
    double vc;
    double rr[MAX_TASKS][3];
    int    windows[MAX_TASKS];
    int    has_rr;
};

static int
split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *cursor = line;

    while (count < max_fields)
    {
        char *comma;
        char *write = cursor;

        fields[count] = cursor;
        if ((*cursor == '"') && (cursor[1] != '\0'))
        {
            ++cursor;
            while (*cursor != '\0')
            {
                if ((*cursor == '"') && (cursor[1] == '"'))
                {
                    *write++ = '"';
                    cursor += 2;
                    continue;
                }
                if (*cursor == '"')
                {
                    ++cursor;
                    break;
                }
                *write++ = *cursor++;
            }
            comma = strchr(cursor, ',');
        }
        else
        {
            comma = strchr(cursor, ',');
            if (comma != NULL)
            {
                /* переносим содержимое поля назад, если кавычек не было */
                const size_t len = (size_t) (comma - cursor);

                memmove(write, cursor, len);
                write += len;
                cursor = comma;
            }
        }
        ++count;
        if (comma == NULL)
        {
            break;
        }
        *write = '\0';
        cursor = comma + 1;
    }
    return count;
}

static void
strip_underscores(char *value)
{
    char *write = value;

    for (const char *read = value; *read != '\0'; ++read)
    {
        if (*read != '_')
        {
            *write++ = *read;
        }
    }
    *write = '\0';
}

static void
trim(char *value)
{
    size_t len = strlen(value);

    while ((len > 0U) && ((value[len - 1U] == ' ') || (value[len - 1U] == '\t') || (value[len - 1U] == '\r')
                         || (value[len - 1U] == '\n')))
    {
        value[--len] = '\0';
    }
}

static int
find_column(char **header, int count, const char *name)
{
    for (int i = 0; i < count; ++i)
    {
        if (strcmp(header[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

static int
load_meta(const char *path, const char *cohort, struct person *people, int *count)
{
    FILE *in = fopen(path, "rb");
    char  line[4096];
    char *fields[80];
    int   header_read = 0;
    int   column_id = -1;
    int   column_age = -1;
    int   column_gender = -1;
    int   column_smoking = -1;
    int   column_pattern = -1;
    int   column_tv = -1;
    int   column_vc = -1;

    if (in == NULL)
    {
        fprintf(stderr, "resp_pool: нет файла %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), in) != NULL)
    {
        const int n = split_csv(line, fields, 80);

        if (header_read == 0)
        {
            /* Первая строка может быть заголовком группы, вторая - имена. */
            if (find_column(fields, n, "Participant_ID") < 0)
            {
                continue;
            }
            column_id = find_column(fields, n, "Participant_ID");
            column_age = find_column(fields, n, "Age");
            column_gender = find_column(fields, n, "Gender");
            column_smoking = find_column(fields, n, "Smoking status (0= non smoker, 1= current smoker, 2= ex smoker");
            column_pattern = find_column(fields, n, "Potential_Respiratory_Pattern_Based_on_Spirometric_Thresholds");
            column_tv = find_column(fields, n, "TV [L]");
            column_vc = find_column(fields, n, "VC");
            header_read = 1;
            continue;
        }
        if (n <= column_id)
        {
            continue;
        }
        if (*fields[column_id] == '\0')
        {
            continue;
        }
        if (*count >= MAX_PEOPLE)
        {
            break;
        }
        struct person *p = &people[*count];

        snprintf(p->id, sizeof(p->id), "%s", fields[column_id]);
        strip_underscores(p->id);
        snprintf(p->cohort, sizeof(p->cohort), "%s", cohort);
        p->age = (column_age >= 0) ? atoi(fields[column_age]) : 0;
        if (column_gender >= 0)
        {
            snprintf(p->gender, sizeof(p->gender), "%s", fields[column_gender]);
            trim(p->gender);
        }
        p->smoking = (column_smoking >= 0) ? atoi(fields[column_smoking]) : -1;
        if (column_pattern >= 0)
        {
            snprintf(p->pattern, sizeof(p->pattern), "%s", fields[column_pattern]);
            trim(p->pattern);
        }
        p->tv = (column_tv >= 0) ? atof(fields[column_tv]) : 0.0;
        p->vc = (column_vc >= 0) ? atof(fields[column_vc]) : 0.0;
        ++(*count);
    }
    fclose(in);
    return 1;
}

static const char *
task_index(const char *task)
{
    if (strcmp(task, "Normal_Breathing") == 0)
    {
        return "Normal_Breathing";
    }
    if (strcmp(task, "Controlled_Breathing") == 0)
    {
        return "Controlled_Breathing";
    }
    if (strcmp(task, "Speech_Breathing") == 0)
    {
        return "Speech_Breathing";
    }
    if (strcmp(task, "Breathing_While_Walking") == 0)
    {
        return "Breathing_While_Walking";
    }
    if (strcmp(task, "Spirometry_Test") == 0)
    {
        return "Spirometry_Test";
    }
    return NULL;
}

static int
sort_double(const void *a, const void *b)
{
    const double left = *(const double *) a;
    const double right = *(const double *) b;

    if (left < right)
    {
        return -1;
    }
    if (left > right)
    {
        return 1;
    }
    return 0;
}

static double
percentile(double *values, int count, double q)
{
    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), sort_double);
    if (count == 1)
    {
        return values[0];
    }
    const double pos = q * (double) (count - 1);
    const int    lo = (int) floor(pos);
    const int    hi = (lo + 1 < count) ? (lo + 1) : (count - 1);
    const double frac = pos - (double) lo;

    return values[lo] * (1.0 - frac) + values[hi] * frac;
}

static void
print_band(const char *title, double *values, int count)
{
    if (count <= 0)
    {
        printf("%s: нет данных\n", title);
        return;
    }
    printf("%s: n=%d  медиана %.2f  p2,5 %.2f  p97,5 %.2f  мин %.2f  макс %.2f\n", title, count,
           percentile(values, count, 0.5), percentile(values, count, 0.025), percentile(values, count, 0.975),
           percentile(values, count, 0.0), percentile(values, count, 1.0));
}

int
main(int argc, char **argv)
{
    struct person people[MAX_PEOPLE];
    int           count = 0;
    FILE         *in;
    FILE         *out;
    char          line[4096];

    if (argc < 5)
    {
        fprintf(stderr, "usage: resp_pool <meta_a.csv> <meta_c.csv> <resp_rr2.csv> <out.csv>\n");
        return 1;
    }
    if (!load_meta(argv[1], "A", people, &count))
    {
        return 1;
    }
    if (!load_meta(argv[2], "C", people, &count))
    {
        return 1;
    }

    in = fopen(argv[3], "rb");
    if (in == NULL)
    {
        fprintf(stderr, "resp_pool: нет файла %s\n", argv[3]);
        return 1;
    }
    while (fgets(line, sizeof(line), in) != NULL)
    {
        char *fields[24];
        int   n = split_csv(line, fields, 24);

        if ((n < 12) || (strcmp(fields[0], "participant") == 0))
        {
            continue;
        }
        const char *task = task_index(fields[1]);
        int         slot = -1;

        if (task == NULL)
        {
            continue;
        }
        for (int i = 0; i < MAX_TASKS; ++i)
        {
            if (strcmp(task, people[0].id) == 0)
            {
                break;
            }
        }
        /* Слот задачи определяем по её номеру в списке. */
        if (strcmp(task, "Normal_Breathing") == 0)
        {
            slot = 0;
        }
        else if (strcmp(task, "Controlled_Breathing") == 0)
        {
            slot = 1;
        }
        else if (strcmp(task, "Speech_Breathing") == 0)
        {
            slot = 2;
        }
        else if (strcmp(task, "Breathing_While_Walking") == 0)
        {
            slot = 3;
        }
        else
        {
            slot = 4;
        }
        for (int i = 0; i < count; ++i)
        {
            if (strcmp(people[i].id, fields[0]) != 0)
            {
                continue;
            }
            people[i].rr[slot][0] = atof(fields[4]);
            people[i].rr[slot][1] = atof(fields[5]);
            people[i].rr[slot][2] = atof(fields[6]);
            people[i].windows[slot] = atoi(fields[3]);
            people[i].has_rr = 1;
            break;
        }
    }
    fclose(in);

    out = fopen(argv[4], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "resp_pool: не могу создать %s\n", argv[4]);
        return 1;
    }
    fprintf(out, "id,cohort,age,gender,smoking,pattern,tv,vc,rr_normal_rip,rr_normal_pzt,rr_normal_force,"
                 "spread_normal,rr_ctrl_rip,rr_speech_rip,rr_walk_rip,rr_spirometry_rip\n");
    for (int i = 0; i < count; ++i)
    {
        const struct person *p = &people[i];
        const double        spread = fmax(fmax(p->rr[0][0], p->rr[0][1]), p->rr[0][2])
                                     - fmin(fmin(p->rr[0][0], p->rr[0][1]), p->rr[0][2]);

        fprintf(out, "%s,%s,%d,%s,%d,%s,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n", p->id, p->cohort,
                p->age, p->gender, p->smoking, p->pattern, p->tv, p->vc, p->rr[0][0], p->rr[0][1], p->rr[0][2],
                spread, p->rr[1][0], p->rr[2][0], p->rr[3][0], p->rr[4][0]);
    }
    fclose(out);

    /* Свод: покой (Normal_Breathing) с фильтром согласия ремней. */
    {
        static double all_rip[MAX_PEOPLE];
        static double all_belt[MAX_PEOPLE];
        static double agreed_rip[MAX_PEOPLE];
        static double asym_rip[MAX_PEOPLE];
        static double clin_rip[MAX_PEOPLE];
        int          n_all = 0;
        int          n_agreed = 0;
        int          n_asym = 0;
        int          n_clin = 0;
        int          n_old = 0;
        static double old_rip[MAX_PEOPLE];

        for (int i = 0; i < count; ++i)
        {
            const struct person *p = &people[i];
            const double        spread = fmax(fmax(p->rr[0][0], p->rr[0][1]), p->rr[0][2])
                                         - fmin(fmin(p->rr[0][0], p->rr[0][1]), p->rr[0][2]);
            const double        belt = (p->rr[0][0] + p->rr[0][1] + p->rr[0][2]) / 3.0;

            if ((p->has_rr == 0) || (p->rr[0][0] <= 0.0))
            {
                continue;
            }
            all_rip[n_all++] = p->rr[0][0];
            all_belt[n_all - 1] = belt;
            if (spread <= BELT_TOLERANCE)
            {
                agreed_rip[n_agreed++] = p->rr[0][0];
            }
            if (strcmp(p->cohort, "A") == 0)
            {
                asym_rip[n_asym++] = p->rr[0][0];
            }
            else
            {
                clin_rip[n_clin++] = p->rr[0][0];
            }
            if (p->age >= 65)
            {
                old_rip[n_old++] = p->rr[0][0];
            }
        }
        print_band("покой, все участники (RIP)", all_rip, n_all);
        print_band("покой, все участники (среднее трёх ремней)", all_belt, n_all);
        print_band("покой, ремни сошлись (разброс <= 1,0 /мин)", agreed_rip, n_agreed);
        print_band("покой, бессимптомные", asym_rip, n_asym);
        print_band("покой, клинические", clin_rip, n_clin);
        print_band("покой, 65+", old_rip, n_old);
        printf("согласие ремней: %d из %d (%.1f %%)\n", n_agreed, n_all,
               (n_all > 0) ? (100.0 * (double) n_agreed / (double) n_all) : 0.0);

        /* Разбивка по возрасту: норму надо строить отдельно для полос. */
        {
            static double band[4][MAX_PEOPLE];
            int          band_n[4];
            const char  *band_name[4] = {"18-30", "31-45", "46-64", "65+"};

            for (int i = 0; i < 4; ++i)
            {
                band_n[i] = 0;
            }
            for (int i = 0; i < count; ++i)
            {
                const struct person *p = &people[i];
                const double        spread = fmax(fmax(p->rr[0][0], p->rr[0][1]), p->rr[0][2])
                                             - fmin(fmin(p->rr[0][0], p->rr[0][1]), p->rr[0][2]);
                int                 slot;

                if ((p->has_rr == 0) || (p->rr[0][0] <= 0.0) || (spread > BELT_TOLERANCE))
                {
                    continue;
                }
                if (p->age <= 30)
                {
                    slot = 0;
                }
                else if (p->age <= 45)
                {
                    slot = 1;
                }
                else if (p->age <= 64)
                {
                    slot = 2;
                }
                else
                {
                    slot = 3;
                }
                band[slot][band_n[slot]++] = p->rr[0][0];
            }
            for (int i = 0; i < 4; ++i)
            {
                char title[64];

                snprintf(title, sizeof(title), "покой, %s", band_name[i]);
                print_band(title, band[i], band_n[i]);
            }
        }

        /* Пул "нормальных": бессимптомные плюс клинические с нормальной
         * спирометрией. У клинической когорты возраст дотягивается до 85,
         * а тип дыхания проверяется по спирометрии, а не по ярлыку. */
        {
            static double pool[MAX_PEOPLE];
            static double pool_asym[MAX_PEOPLE];
            static double pool_clin[MAX_PEOPLE];
            int          n_pool = 0;
            int          n_pool_asym = 0;
            int          n_pool_clin = 0;
            int          age_min = 999;
            int          age_max = 0;
            int          n_obstr = 0;
            int          n_restr = 0;

            for (int i = 0; i < count; ++i)
            {
                const struct person *p = &people[i];
                const double        spread = fmax(fmax(p->rr[0][0], p->rr[0][1]), p->rr[0][2])
                                             - fmin(fmin(p->rr[0][0], p->rr[0][1]), p->rr[0][2]);
                int                 normal_spirometry;

                if (strcmp(p->pattern, "Obstructive") == 0)
                {
                    ++n_obstr;
                }
                else if (strcmp(p->pattern, "Restrictive") == 0)
                {
                    ++n_restr;
                }
                normal_spirometry = (strcmp(p->pattern, "Normal") == 0);
                if ((p->has_rr == 0) || (p->rr[0][0] <= 0.0) || (spread > BELT_TOLERANCE))
                {
                    continue;
                }
                if ((strcmp(p->cohort, "A") == 0) || (normal_spirometry != 0))
                {
                    pool[n_pool++] = p->rr[0][0];
                    if (p->age < age_min)
                    {
                        age_min = p->age;
                    }
                    if (p->age > age_max)
                    {
                        age_max = p->age;
                    }
                    if (strcmp(p->cohort, "A") == 0)
                    {
                        pool_asym[n_pool_asym++] = p->rr[0][0];
                    }
                    else
                    {
                        pool_clin[n_pool_clin++] = p->rr[0][0];
                    }
                }
            }
            print_band("пул (бессимптомные + нормальная спирометрия)", pool, n_pool);
            print_band("пул, бессимптомные", pool_asym, n_pool_asym);
            print_band("пул, клинические с нормальной спирометрией", pool_clin, n_pool_clin);
            printf("возраст в пуле: %d-%d; обструктивных %d, рестриктивных %d\n", age_min, age_max, n_obstr, n_restr);
        }
    }
    return 0;
}
