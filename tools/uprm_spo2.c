/*
 * uprm_spo2.c - покойное дневное насыщение по участникам набора UPRM.
 *
 * usage: uprm_spo2 <out.csv> <demographics.csv> <subjects dir>
 *
 * Набор UPRM (Zenodo 15857137, CC BY 4.0): 60 здоровых человек 19-64 лет,
 * SpO2 0,5 Гц с клинического оксиметра Checkme O2 Max, протокол повседневных
 * дел. Файл участника - BiomarkersSubjectNN.csv с колонками
 * SpO2,HR,ActivityLabel; метка активности 0 - это сидя (покой), остальные
 * метки - активности (складывание вещей, подметание, ходьба 5,6 км/ч, подъём
 * груза, велосипед).
 *
 * Для человека нужна его величина в покое, а не нагрузка: берём только метку 0.
 * Демография (возраст, пол) - из SubjectsInfo.xlsx, разобранного инструментом
 * xlsx_rows в CSV.
 *
 * На выходе CSV: участник, возраст, пол, число покойных замеров, медиана и
 * среднее насыщения в покое, затем то же по всем замерам.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINE 1024
#define MAX_ROWS 256
#define MAX_VALUES 4096

typedef struct
{
    int    id;
    int    age;
    int    male;
    char   label[64];
} person_t;

typedef struct
{
    double values[MAX_VALUES];
    int    count;
} samples_t;

static void
trim(char *s)
{
    size_t n = strlen(s);

    while ((n > 0U) && ((s[n - 1U] == ' ') || (s[n - 1U] == '\t') || (s[n - 1U] == '\r') ||
                        (s[n - 1U] == '\n')))
    {
        s[--n] = 0;
    }
}

/**
 * @brief Разделить строку CSV по запятым: до @p max полей.
 * @return Число полей.
 */
static int
split(char *line, char **fields, int max)
{
    int n = 0;

    fields[n++] = line;
    while ((n < max) && (*line != 0))
    {
        if (*line == ',')
        {
            *line = 0;
            fields[n++] = line + 1;
        }
        ++line;
    }
    return n;
}

static int
compare_double(const void *a, const void *b)
{
    const double x = *(const double *) a;
    const double y = *(const double *) b;

    if (x < y)
    {
        return -1;
    }
    if (x > y)
    {
        return 1;
    }
    return 0;
}

/**
 * @brief Медиана и среднее по массиву значений.
 */
static void
stats(double *values, int count, double *median_out, double *mean_out)
{
    double sum = 0.0;

    *median_out = 0.0;
    *mean_out   = 0.0;
    if (count <= 0)
    {
        return;
    }
    for (int i = 0; i < count; ++i)
    {
        sum += values[i];
    }
    *mean_out = sum / (double) count;
    qsort(values, (size_t) count, sizeof(double), compare_double);
    if ((count % 2) == 1)
    {
        *median_out = values[count / 2];
    }
    else
    {
        *median_out = 0.5 * (values[count / 2 - 1] + values[count / 2]);
    }
}

/**
 * @brief Прочитать демографию: номер участника, возраст, пол.
 */
static int
read_people(const char *path, person_t *people, int max)
{
    FILE *f = fopen(path, "rb");
    char  line[MAX_LINE];
    int   count = 0;
    int   first = 1;

    if (f == NULL)
    {
        fprintf(stderr, "uprm_spo2: не могу открыть %s\n", path);
        return 0;
    }
    while ((fgets(line, (int) sizeof line, f) != NULL) && (count < max))
    {
        char *fields[16];
        int   n;

        trim(line);
        if (line[0] == 0)
        {
            continue;
        }
        n = split(line, fields, 16);
        if (first)
        {
            first = 0;
            continue;
        }
        if (n < 3)
        {
            continue;
        }
        people[count].id   = atoi(fields[0]);
        people[count].age  = atoi(fields[2]);
        people[count].male = (strncmp(fields[1], "M", 1) == 0) ? 1 : 0;
        snprintf(people[count].label, sizeof people[count].label, "%s", fields[0]);
        ++count;
    }
    fclose(f);
    return count;
}

int
main(int argc, char **argv)
{
    person_t people[MAX_ROWS];
    FILE    *out;
    int      n_people;

    if (argc < 4)
    {
        fprintf(stderr, "usage: uprm_spo2 <out.csv> <demographics.csv> <subjects dir>\n");
        return 1;
    }
    n_people = read_people(argv[2], people, MAX_ROWS);
    if (n_people <= 0)
    {
        return 1;
    }
    out = fopen(argv[1], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "uprm_spo2: не могу открыть %s на запись\n", argv[1]);
        return 1;
    }
    fprintf(out, "participant,age,male,n_rest,spo2_rest_median,spo2_rest_mean,n_all,spo2_all_median\n");

    for (int p = 0; p < n_people; ++p)
    {
        char  path[1024];
        FILE *f;
        char  line[MAX_LINE];
        samples_t rest;
        samples_t all;
        double median_rest = 0.0;
        double mean_rest = 0.0;
        double median_all = 0.0;
        double mean_all = 0.0;

        rest.count = 0;
        all.count  = 0;

        snprintf(path, sizeof path, "%s\\Subject%02d\\BiomarkersSubject%02d.csv", argv[3], people[p].id,
                 people[p].id);
        f = fopen(path, "rb");
        if (f == NULL)
        {
            snprintf(path, sizeof path, "%s/Subject%02d/BiomarkersSubject%02d.csv", argv[3], people[p].id,
                     people[p].id);
            f = fopen(path, "rb");
        }
        if (f == NULL)
        {
            fprintf(stderr, "uprm_spo2: нет файла участника %d\n", people[p].id);
            continue;
        }
        if (fgets(line, (int) sizeof line, f) == NULL)
        {
            fclose(f);
            continue;
        }
        while (fgets(line, (int) sizeof line, f) != NULL)
        {
            char  *fields[8];
            int    n;
            double spo2;
            double label;

            trim(line);
            if (line[0] == 0)
            {
                continue;
            }
            n = split(line, fields, 8);
            if (n < 3)
            {
                continue;
            }
            spo2 = atof(fields[0]);
            label = atof(fields[2]);
            if ((spo2 <= 0.0) || (spo2 > 100.0))
            {
                continue;
            }
            if (all.count < MAX_VALUES)
            {
                all.values[all.count++] = spo2;
            }
            if ((label == 0.0) && (rest.count < MAX_VALUES))
            {
                rest.values[rest.count++] = spo2;
            }
        }
        fclose(f);

        if (rest.count <= 0)
        {
            fprintf(stderr, "uprm_spo2: участник %d — нет покойных замеров\n", people[p].id);
            continue;
        }
        stats(rest.values, rest.count, &median_rest, &mean_rest);
        stats(all.values, all.count, &median_all, &mean_all);
        fprintf(out, "%d,%d,%d,%d,%.4f,%.4f,%d,%.4f\n", people[p].id, people[p].age, people[p].male,
                rest.count, median_rest, mean_rest, all.count, median_all);
    }

    fclose(out);
    return 0;
}
