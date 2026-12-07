/**
 * @file probe_sofa.c
 * @brief Разведка: чем заполнены колонки Sepsis-2019, из которых считается SOFA.
 *
 * Задача: понять, какие компоненты шкалы organ dysfunction вообще есть в
 * открытом наборе и с какой полнотой. SOFA (Sepsis-3) считается по шести
 * органам: дыхание (PaO₂/FiO₂), свёртывание (тромбоциты), печень (билирубин),
 * сердечно-сосудистая система (MAP или вазопрессоры), ЦНС (GCS), почки
 * (креатинин). В наборе Sepsis-2019 GCS нет, а PaO₂ нет - только SpO₂, SaO₂,
 * FiO₂ и PaCO₂.
 *
 * Инструмент ничего не решает: он считает, сколько часов и сколько дней
 * колонка заполнена, и показывает разброс значений. Решение по SOFA принимается
 * после того, как видно, что данных хватает.
 *
 * Запуск: probe_sofa <каталог> [сколько файлов взять]
 */

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FILES 400
#define MAX_COLS 41

/* Колонки, которые интересуют, и их номера в шапке набора. */
static const char *const g_wanted[] = {
    "O2Sat", "SaO2", "FiO2", "PaCO2", "pH", "Platelets", "Creatinine",
    "Bilirubin_total", "Bilirubin_direct", "Lactate", "MAP", "SBP", "DBP",
};
#define WANTED_COUNT ((int) (sizeof(g_wanted) / sizeof(g_wanted[0])))

typedef struct column
{
    const char *name;
    int         index;
    long        hours;
    long        values;
    double      min;
    double      max;
    double      sum;
} column_t;

static column_t g_columns[WANTED_COUNT];
static int      g_column_count;

/* Номер колонки в шапке по имени. */
static int column_index(const char *header, const char *name)
{
    const char *p = header;
    int         col = 0;

    while (*p)
    {
        const char *end = strchr(p, '|');
        size_t      len = (end != NULL) ? (size_t) (end - p) : strlen(p);

        while (len > 0U && (p[len - 1U] == '\n' || p[len - 1U] == '\r'))
        {
            --len;
        }
        if (len == strlen(name) && strncmp(p, name, len) == 0)
        {
            return col;
        }
        col++;
        if (end == NULL)
        {
            break;
        }
        p = end + 1;
    }
    return -1;
}

/* Разбирает значение; "NaN" и пустое поле - значения нет. */
static int parse_double(const char *text, double *out)
{
    if (text[0] == '\0' || text[0] == 'N')
    {
        return 0;
    }
    *out = atof(text);
    return 1;
}

int main(int argc, char **argv)
{
    const char *dir_path = (argc > 1) ? argv[1] : "H:/Projects/nn/data/sepsis/training_setA";
    const int   limit    = (argc > 2) ? atoi(argv[2]) : MAX_FILES;

    DIR *dir = opendir(dir_path);
    if (!dir)
    {
        fprintf(stderr, "probe_sofa: cannot open %s\n", dir_path);
        return 1;
    }

    char  **names = NULL;
    size_t count  = 0;
    size_t cap    = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL)
    {
        const size_t len = strlen(entry->d_name);

        if (len < 5 || strcmp(entry->d_name + len - 4, ".psv") != 0)
        {
            continue;
        }
        if (count == cap)
        {
            cap = (cap == 0) ? 1024 : cap * 2;
            names = (char **) realloc(names, cap * sizeof(char *));
        }
        names[count] = (char *) malloc(len + 1);
        memcpy(names[count], entry->d_name, len + 1);
        count++;
        if ((int) count >= limit)
        {
            break;
        }
    }
    closedir(dir);

    long total_hours = 0;
    for (size_t f = 0; f < count; ++f)
    {
        char path[1024];

        snprintf(path, sizeof(path), "%s/%s", dir_path, names[f]);
        FILE *file = fopen(path, "rb");
        if (!file)
        {
            continue;
        }

        char line[4096];
        if (!fgets(line, sizeof(line), file))
        {
            fclose(file);
            continue;
        }

        if (g_column_count == 0)
        {
            for (int i = 0; i < WANTED_COUNT; ++i)
            {
                g_columns[i].name  = g_wanted[i];
                g_columns[i].index = column_index(line, g_wanted[i]);
                g_columns[i].min   = 1e300;
                g_columns[i].max   = -1e300;
            }
            g_column_count = WANTED_COUNT;
        }

        while (fgets(line, sizeof(line), file))
        {
            total_hours++;
            int  col = 0;
            char *p  = line;

            while (p && *p)
            {
                char *bar = strchr(p, '|');

                if (bar)
                {
                    *bar = '\0';
                }
                for (int i = 0; i < WANTED_COUNT; ++i)
                {
                    if (g_columns[i].index != col)
                    {
                        continue;
                    }
                    double value = 0.0;

                    g_columns[i].hours++;
                    if (parse_double(p, &value))
                    {
                        g_columns[i].values++;
                        g_columns[i].sum += value;
                        if (value < g_columns[i].min)
                        {
                            g_columns[i].min = value;
                        }
                        if (value > g_columns[i].max)
                        {
                            g_columns[i].max = value;
                        }
                    }
                }
                col++;
                p = bar ? bar + 1 : NULL;
            }
        }
        fclose(file);
    }

    printf("probe_sofa: файлов=%zu, часов=%ld\n", count, total_hours);
    printf("%-18s %8s %10s %8s %12s %12s\n", "колонка", "часов", "заполнено", "доля", "минимум",
           "максимум");
    for (int i = 0; i < WANTED_COUNT; ++i)
    {
        if (g_columns[i].index < 0)
        {
            printf("%-18s %8s\n", g_columns[i].name, "НЕТ");
            continue;
        }
        const double share = g_columns[i].hours ? (double) g_columns[i].values / (double) g_columns[i].hours
                                                 : 0.0;
        printf("%-18s %8ld %10ld %7.1f%% %12.4g %12.4g\n", g_columns[i].name, g_columns[i].hours,
               g_columns[i].values, share * 100.0, g_columns[i].min, g_columns[i].max);
    }
    return 0;
}
