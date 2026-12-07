/**
 * @file check_eva_day.c
 * @brief Сверка: eva считает те же сдвиги за день, что выучены в nn.
 *
 * Инструмент обучения (`train_day_model`) оставляет таблицы проб: состояния
 * и предсказанные ими сдвиги. Здесь эти состояния подаются в eva — её сети —
 * и результат сравнивается с выученным.
 *
 * Смысл проверки: сеть, веса и нормировка должны совпадать сразу в четырёх
 * местах (порядок показателей, единицы, деление на отклонение, раскладка
 * входов). Ошибка в любом из них тихо портит физику мира, и по тестам eva это
 * не видно.
 *
 * Проверяются обе модели: кровь (пять показателей VitalDB) и витальные
 * (шесть показателей Sepsis).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <eva/body/day/learned.h>
#include <eva/body/day/learned/weights.h>
#include <eva/body/day/learned/vitals.h>
#include <eva/body/day/learned/vitals/weights.h>

#define MAX_ROWS 64
#define MAX_COLS 32

typedef struct probe
{
    char   name[64];
    int    age;
    int    male;
    double value[MAX_COLS];
    double drift[MAX_COLS];
    int    count;
} probe_t;

static probe_t g_probes[MAX_ROWS];
static int     g_probe_count;

/* Читает таблицу проб: первая колонка — имя, затем возраст, пол, значения. */
static void read_states(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "check_eva_day: no file %s\n", path);
        exit(1);
    }
    char line[1024];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }
    while (fgets(line, sizeof(line), f) && g_probe_count < MAX_ROWS)
    {
        probe_t *p = &g_probes[g_probe_count];
        memset(p, 0, sizeof(*p));
        char *token = strtok(line, ",");
        int   col   = 0;
        while (token && col < MAX_COLS)
        {
            if (col == 0)
            {
                snprintf(p->name, sizeof(p->name), "%s", token);
            }
            else if (col == 1)
            {
                p->age = atoi(token);
            }
            else if (col == 2)
            {
                p->male = atoi(token);
            }
            else
            {
                p->value[col - 3] = atof(token);
                p->count++;
            }
            col++;
            token = strtok(NULL, ",");
        }
        g_probe_count++;
    }
    fclose(f);
}

static void read_drifts(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "check_eva_day: no file %s\n", path);
        exit(1);
    }
    char line[1024];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }
    while (fgets(line, sizeof(line), f))
    {
        char   name[64] = {0};
        double d[MAX_COLS];
        int    count = 0;

        memset(d, 0, sizeof(d));
        char *token = strtok(line, ",");
        int   col   = 0;
        while (token && col < MAX_COLS)
        {
            if (col == 0)
            {
                snprintf(name, sizeof(name), "%s", token);
            }
            else
            {
                d[col - 1] = atof(token);
                count++;
            }
            col++;
            token = strtok(NULL, ",");
        }
        for (int i = 0; i < g_probe_count; ++i)
        {
            if (strcmp(g_probes[i].name, name) == 0)
            {
                for (int m = 0; m < count && m < MAX_COLS; ++m)
                {
                    g_probes[i].drift[m] = d[m];
                }
            }
        }
    }
    fclose(f);
}

/* Сверяет одну модель: inputs — состояние, weights — нормировка. */
static int check_model(const char *title, const float *mean, const float *sd, int out_count,
                       lh_float_t (*forward)(const lh_float_t *, lh_float_t *))
{
    int failures = 0;

    printf("--- %s\n", title);
    for (int i = 0; i < g_probe_count; ++i)
    {
        const probe_t *p = &g_probes[i];

        lh_float_t input[EVA_BODY_DAY_LEARNED_VITALS_IN];
        lh_float_t output[EVA_BODY_DAY_LEARNED_VITALS_OUT];

        memset(input, 0, sizeof(input));
        memset(output, 0, sizeof(output));
        for (int m = 0; m < out_count; ++m)
        {
            input[m] = (lh_float_t) ((p->value[m] - (double) mean[m]) / (double) sd[m]);
            input[out_count + m] = 1.0F;
        }
        input[out_count * 2]     = (lh_float_t) p->age / 100.0F;
        input[out_count * 2 + 1] = (lh_float_t) p->male;

        forward(input, output);

        printf("%-18s", p->name);
        for (int m = 0; m < out_count; ++m)
        {
            const double got  = (double) output[m] * (double) sd[m];
            const double want = p->drift[m];
            const double diff = got - want;
            const double tol  = 1e-3 * ((want < 0.0 ? -want : want) + 1.0);

            if (diff > tol || diff < -tol)
            {
                failures++;
                printf(" [mismatch %d: eva %.4f vs nn %.4f]", m, got, want);
            }
            printf(" %.4f", got);
        }
        printf("\n");
    }
    return failures;
}

static lh_float_t forward_labs(const lh_float_t *input, lh_float_t *output)
{
    eva_body_day_learned_forward(input, output);
    return 0.0F;
}

static lh_float_t forward_vitals(const lh_float_t *input, lh_float_t *output)
{
    eva_body_day_learned_vitals_forward(input, output);
    return 0.0F;
}

int main(int argc, char **argv)
{
    const char *states_path =
        (argc > 1) ? argv[1] : "H:/Projects/nn/out/day_probe_states.csv";
    const char *drifts_path = (argc > 2) ? argv[2] : "H:/Projects/nn/out/day_probe_drift.csv";

    read_states(states_path);
    read_drifts(drifts_path);
    if (g_probe_count == 0)
    {
        fprintf(stderr, "check_eva_day: no probes\n");
        return 1;
    }

    int failures = check_model("кровь (VitalDB)", eva_body_day_learned_mean,
                               eva_body_day_learned_sd, 5, forward_labs);

    if (argc > 4)
    {
        g_probe_count = 0;
        read_states(argv[3]);
        read_drifts(argv[4]);
        failures += check_model("витальные (Sepsis)", eva_body_day_learned_vitals_mean,
                                 eva_body_day_learned_vitals_sd, 6, forward_vitals);
    }

    if (failures > 0)
    {
        fprintf(stderr, "check_eva_day: %d mismatches\n", failures);
        return 1;
    }
    printf("check_eva_day: probes match\n");
    return 0;
}
