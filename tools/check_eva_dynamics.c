/**
 * @file check_eva_dynamics.c
 * @brief Сверка: дерево eva считает динамику тела так же, как nn.
 *
 * Инструмент `emit_eva_dynamics` оставляет эталонные строки: амплитуды
 * показателей, строки связи давления и MAP, пары суток с шагом MAP. Здесь они
 * подаются в дерево — в кирпич eva/body/dynamics — и результат сравнивается с
 * эталоном.
 *
 * Смысл проверки: числа в дереве приходят генератором, но кирпич может
 * использовать их не так, как их посчитали: перепутать показатели, взять не
 * тот коэффициент, сложить формулу иначе. По тестам дерева это не видно —
 * тесты проверяют дерево само по себе.
 *
 * Проверяется:
 *
 *   1. таблица внутрисуточного разброса и объёмы выборки совпадают с nn;
 *   2. MAP, посчитанный деревом из давления, совпадает с эталоном на всех
 *      строках связи;
 *   3. шаг MAP, посчитанный деревом, совпадает с эталоном на всех парах суток.
 *
 * Дополнительно в отчёт идёт честная величина: насколько измеренный MAP
 * расходится с тем, что даёт дерево, — то есть остаток, который давлением не
 * объясняется.
 *
 * Использование: check_eva_dynamics <amplitude.csv> <map_rows.csv>
 *                 <step_rows.csv> <отчёт.txt>
 */

#include <eva/body/dynamics.h>
#include <eva/body/dynamics/map.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINE 4096
#define MAX_FIELDS 16
#define TOLERANCE 1e-4

/**
 * @brief Расхождение в пределах точности дерева.
 *
 * Дерево считает в float, эталон посчитан в double, поэтому допуск относительный:
 * на значении 200 мм рт. ст. округление float даёт около 2 · 10⁻⁵.
 *
 * @param tree Что посчитало дерево.
 * @param reference Что посчитал nn.
 * @return 1, если значения совпадают в пределах допуска.
 */
static int
close_enough(double tree, double reference)
{
    return fabs(tree - reference) <= TOLERANCE * (1.0 + fabs(reference));
}

/** @brief Разрезать строку CSV по запятым. */
static int
split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *p     = line;

    while (count < max_fields)
    {
        char *comma = strchr(p, ',');

        fields[count++] = p;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        p      = comma + 1;
    }
    return count;
}

/** @brief Сравнение для сортировки по значению. */
static int
cmp_double(const void *a, const void *b)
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
 * @brief Квантиль отсортированного массива.
 *
 * @param values Отсортированные значения.
 * @param count Число значений.
 * @param q Квантиль: 0,25 / 0,5 / 0,75.
 * @return Значение квантиля или 0, если значений нет.
 */
static double
quantile(const double *values, int count, double q)
{
    double pos;
    int    lo;
    int    hi;

    if (count <= 0)
    {
        return 0.0;
    }
    pos = q * (double) (count - 1);
    lo  = (int) floor(pos);
    hi  = lo + 1;
    if (hi >= count)
    {
        hi = count - 1;
    }
    return values[lo] + (values[hi] - values[lo]) * (pos - (double) lo);
}

/**
 * @brief Сверить таблицу амплитуд с деревом.
 *
 * @param path Путь к CSV амплитуд.
 * @param checked Сколько показателей проверено.
 * @param diverged Сколько разошлось.
 * @return 0 - расхождений нет; 1 - ошибка чтения.
 */
static int
check_amplitude(const char *path, long *checked, long *diverged)
{
    FILE  *file = fopen(path, "rb");
    char   line[MAX_LINE];
    char  *fields[MAX_FIELDS];
    long   index = -1;

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_dynamics: не могу открыть %s\n", path);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        const int n = split_csv(line, fields, MAX_FIELDS);
        double    amplitude;
        long      days;
        long      rows;

        if (n < 4)
        {
            continue;
        }
        amplitude = atof(fields[1]);
        days     = atol(fields[2]);
        rows     = atol(fields[3]);
        if (strcmp(fields[0], "HR") == 0)
        {
            index = EVA_BODY_DYNAMICS_INDEX_HEART_RATE;
        }
        else if (strcmp(fields[0], "SBP") == 0)
        {
            index = EVA_BODY_DYNAMICS_INDEX_SYSTOLIC;
        }
        else if (strcmp(fields[0], "DBP") == 0)
        {
            index = EVA_BODY_DYNAMICS_INDEX_DIASTOLIC;
        }
        else if (strcmp(fields[0], "MAP") == 0)
        {
            index = EVA_BODY_DYNAMICS_INDEX_MEAN_ARTERIAL;
        }
        else if (strcmp(fields[0], "Resp") == 0)
        {
            index = EVA_BODY_DYNAMICS_INDEX_RESPIRATORY_RATE;
        }
        else if (strcmp(fields[0], "O2Sat") == 0)
        {
            index = EVA_BODY_DYNAMICS_INDEX_SPO2;
        }
        else if (strcmp(fields[0], "Temp") == 0)
        {
            index = EVA_BODY_DYNAMICS_INDEX_TEMPERATURE;
        }
        else
        {
            continue;
        }
        ++*checked;
        if (fabs((double) eva_body_dynamics_amplitude[index] - amplitude) > TOLERANCE
            || (long) eva_body_dynamics_amplitude_days[index] != days
            || (long) eva_body_dynamics_rows[index] != rows)
        {
            ++*diverged;
            fprintf(stderr, "check_eva_dynamics: амплитуда %s разошлась: дерево %.6f (%u суток, %u строк), "
                            "эталон %.6f (%ld суток, %ld строк)\n",
                    fields[0], (double) eva_body_dynamics_amplitude[index],
                    eva_body_dynamics_amplitude_days[index], eva_body_dynamics_rows[index], amplitude, days,
                    rows);
        }
    }
    fclose(file);
    return 0;
}

/**
 * @brief Сверить связь давления и MAP с деревом.
 *
 * @param path Путь к CSV строк связи.
 * @param checked Сколько строк проверено.
 * @param diverged Сколько разошлось.
 * @param residual Куда класть остатки (измеренный MAP минус дерево).
 * @param max_residual Сколько остатков помещается.
 * @param residual_count Сколько остатков набрано.
 * @return 0 - расхождений нет; 1 - ошибка чтения.
 */
static int
check_map(const char *path, long *checked, long *diverged, double *residual, int max_residual,
          int *residual_count)
{
    FILE *file = fopen(path, "rb");
    char  line[MAX_LINE];
    char *fields[MAX_FIELDS];

    *residual_count = 0;

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_dynamics: не могу открыть %s\n", path);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        const int      n = split_csv(line, fields, MAX_FIELDS);
        double         systolic;
        double         diastolic;
        double         measured;
        double         reference;
        lh_float_t     tree;

        if (n < 4)
        {
            continue;
        }
        systolic  = atof(fields[0]);
        diastolic = atof(fields[1]);
        measured  = atof(fields[2]);
        reference = atof(fields[3]);
        tree      = eva_body_dynamics_map_of((lh_float_t) systolic, (lh_float_t) diastolic);

        ++*checked;
        if (!close_enough((double) tree, reference))
        {
            ++*diverged;
            if (*diverged <= 10)
            {
                fprintf(stderr, "check_eva_dynamics: MAP разошёлся: давление %.2f/%.2f, дерево %.6f, "
                                "эталон %.6f\n",
                        systolic, diastolic, (double) tree, reference);
            }
        }
        if (*residual_count < max_residual)
        {
            residual[(*residual_count)++] = measured - (double) tree;
        }
    }
    fclose(file);
    return 0;
}

/**
 * @brief Сверить шаг MAP с деревом.
 *
 * @param path Путь к CSV пар суток.
 * @param checked Сколько пар проверено.
 * @param diverged Сколько разошлось.
 * @return 0 - расхождений нет; 1 - ошибка чтения.
 */
static int
check_step(const char *path, long *checked, long *diverged)
{
    FILE *file = fopen(path, "rb");
    char  line[MAX_LINE];
    char *fields[MAX_FIELDS];

    if (file == NULL)
    {
        fprintf(stderr, "check_eva_dynamics: не могу открыть %s\n", path);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        const int    n = split_csv(line, fields, MAX_FIELDS);
        double       systolic;
        double       diastolic;
        double       reference;
        lh_float_t   tree;

        if (n < 4)
        {
            continue;
        }
        systolic  = atof(fields[0]);
        diastolic = atof(fields[1]);
        reference = atof(fields[3]);
        tree      = eva_body_dynamics_map_step((lh_float_t) systolic, (lh_float_t) diastolic);

        ++*checked;
        if (!close_enough((double) tree, reference))
        {
            ++*diverged;
            if (*diverged <= 10)
            {
                fprintf(stderr, "check_eva_dynamics: шаг MAP разошёлся: дерево %.6f, эталон %.6f\n",
                        (double) tree, reference);
            }
        }
    }
    fclose(file);
    return 0;
}

int
main(int argc, char **argv)
{
    static double residual[50000];
    long         amplitude_checked = 0;
    long         amplitude_bad     = 0;
    long         map_checked       = 0;
    long         map_bad           = 0;
    long         step_checked      = 0;
    long         step_bad          = 0;
    int          residual_count    = 0;
    FILE        *report;

    if (argc != 5)
    {
        fprintf(stderr, "usage: check_eva_dynamics <amplitude.csv> <map_rows.csv> <step_rows.csv> "
                        "<отчёт.txt>\n");
        return 1;
    }
    if (check_amplitude(argv[1], &amplitude_checked, &amplitude_bad) != 0
        || check_map(argv[2], &map_checked, &map_bad, residual, (int) (sizeof(residual)
                                                                        / sizeof(residual[0])),
                     &residual_count) != 0
        || check_step(argv[3], &step_checked, &step_bad) != 0)
    {
        return 1;
    }

    report = fopen(argv[4], "wb");
    if (report == NULL)
    {
        fprintf(stderr, "check_eva_dynamics: не могу создать %s\n", argv[4]);
        return 1;
    }
    fprintf(report, "Сверка динамики тела: дерево eva против измерения nn\n");
    fprintf(report, "=========================================================\n\n");
    fprintf(report, "1. внутрисуточный разброс: показателей проверено %ld, расхождений %ld\n",
            amplitude_checked, amplitude_bad);
    fprintf(report, "2. MAP из давления: строк проверено %ld, расхождений %ld\n", map_checked, map_bad);
    fprintf(report, "3. шаг MAP: пар суток проверено %ld, расхождений %ld\n", step_checked, step_bad);
    if (residual_count > 0)
    {
        qsort(residual, (size_t) residual_count, sizeof(double), cmp_double);
        fprintf(report, "\nостаток, который давлением не объясняется:\n");
        fprintf(report, "   медиана %.3f мм рт. ст., p25 %.3f, p75 %.3f\n",
                quantile(residual, residual_count, 0.5), quantile(residual, residual_count, 0.25),
                quantile(residual, residual_count, 0.75));
    }
    fprintf(report, "\nитог: %s\n",
            (amplitude_bad == 0 && map_bad == 0 && step_bad == 0) ? "расхождений нет"
                                                                 : "ЕСТЬ РАСХОЖДЕНИЯ");
    fclose(report);

    fprintf(stderr, "check_eva_dynamics: показателей=%ld (расхождений %ld), строк MAP=%ld (расхождений %ld), "
                    "пар суток=%ld (расхождений %ld)\n",
            amplitude_checked, amplitude_bad, map_checked, map_bad, step_checked, step_bad);
    return (amplitude_bad == 0 && map_bad == 0 && step_bad == 0) ? 0 : 2;
}
