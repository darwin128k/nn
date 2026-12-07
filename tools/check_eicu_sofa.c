/**
 * @file check_eicu_sofa.c
 * @brief Наш SOFA-6 на настоящих исходах: eICU-CRD Demo v2.0 (PhysioNet).
 *
 * Зачем: в наборе eICU есть то, чего нет в CinC, — исход. Известно, умер ли
 * пациент в больнице, и организаторами посчитан балл APACHE. Значит, наш счёт
 * SOFA можно проверить не только против опубликованной величины, но и как
 * предсказатель исхода:
 *
 *   - сколько умерло и как наш балл различает умерших и выживших;
 *   - правило «SOFA ≥ 2» (то же, что в eva для сепсиса): чувствительность,
 *     специфичность и положительная предсказательная ценность;
 *   - то же для APACHE: в демо-наборе есть только версия IV (медиана 48), II
 *     нет, поэтому порог для APACHE ищется тот же, что и для нашего SOFA, —
 *     по одному критерию (максимум min(чувствительность, +P));
 *   - полосы APACHE IV по опубликованной шкале риска (0–49, 50–59, 60–69,
 *     70–79, 80–89, 90–99, 100 и выше), чтобы сравнение шкал было видно.
 *
 * Оговорки честные:
 *
 *   - умерло 8 % пребываний, и смерть в больнице — это не сепсис, а исход
 *     вообще, куда входят и другие причины;
 *   - две таблицы набора дают разный исход (таблица исходов APACHE и таблица
 *     пребываний), расхождение посчитано и показано;
 *   - APACHE IV есть не у всех пребываний (у 1838 из 2520), поэтому по
 *     APACHE сравнение идёт на тех, где он есть.
 *
 * Использование: check_eicu_sofa <состояния.csv> <отчёт.txt> <строки.csv>
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINE 65536
#define MAX_FIELDS 64
#define MAX_STAYS 4000
#define APACHE_BANDS 7

/** @brief Одно пребывание: наш балл, балл APACHE и исход. */
typedef struct
{
    int record_id;
    int sofa;
    int sofa_parts;
    int apache;
    int death;   /**< исход по таблице исходов */
    int death2;  /**< исход по таблице пребываний */
    int icu_days;
    int days;
} stay_row_t;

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
        p = comma + 1;
    }
    if (count > 0)
    {
        char  *last = fields[count - 1];
        size_t len = strlen(last);

        while (len > 0 && (last[len - 1] == '\n' || last[len - 1] == '\r'))
        {
            last[--len] = '\0';
        }
    }
    return count;
}

/** @brief Корреляция Пирсона. */
static double
pearson(const double *x, const double *y, int count)
{
    double mean_x = 0.0;
    double mean_y = 0.0;
    double sxy = 0.0;
    double sxx = 0.0;
    double syy = 0.0;

    if (count < 2)
    {
        return 0.0;
    }
    for (int i = 0; i < count; ++i)
    {
        mean_x += x[i];
        mean_y += y[i];
    }
    mean_x /= (double) count;
    mean_y /= (double) count;
    for (int i = 0; i < count; ++i)
    {
        const double dx = x[i] - mean_x;
        const double dy = y[i] - mean_y;

        sxy += dx * dy;
        sxx += dx * dx;
        syy += dy * dy;
    }
    if (sxx <= 0.0 || syy <= 0.0)
    {
        return 0.0;
    }
    return sxy / sqrt(sxx * syy);
}

/** @brief Метрики правила «балл ≥ порога» против исхода. */
typedef struct
{
    int tp;
    int fp;
    int tn;
    int fn;
} rule_t;

static void
rule_apply(const stay_row_t *rows, int count, int use_apache, int threshold, rule_t *rule)
{
    rule->tp = 0;
    rule->fp = 0;
    rule->tn = 0;
    rule->fn = 0;

    for (int i = 0; i < count; ++i)
    {
        int score;
        int flag;

        if (rows[i].death < 0)
        {
            continue;
        }
        if (use_apache)
        {
            if (rows[i].apache < 0)
            {
                continue;
            }
            score = rows[i].apache;
        }
        else
        {
            if (rows[i].sofa < 0)
            {
                continue;
            }
            score = rows[i].sofa;
        }
        flag = (score >= threshold) ? 1 : 0;
        if (rows[i].death == 1 && flag == 1)
        {
            ++rule->tp;
        }
        else if (rows[i].death == 0 && flag == 1)
        {
            ++rule->fp;
        }
        else if (rows[i].death == 1 && flag == 0)
        {
            ++rule->fn;
        }
        else
        {
            ++rule->tn;
        }
    }
}

/** @brief Лучший порог по критерию max(min(чувствительность, +P)). */
static int
best_threshold(const stay_row_t *rows, int count, int use_apache, int max_threshold, double *score)
{
    int    best = 1;
    double best_score = -1.0;

    for (int t = 1; t <= max_threshold; ++t)
    {
        rule_t rule;

        rule_apply(rows, count, use_apache, t, &rule);
        if (rule.tp + rule.fn == 0 || rule.tp + rule.fp == 0)
        {
            continue;
        }
        {
            const double sensitivity = (double) rule.tp / (double) (rule.tp + rule.fn);
            const double predictivity = (double) rule.tp / (double) (rule.tp + rule.fp);
            const double value = (sensitivity < predictivity) ? sensitivity : predictivity;

            if (value > best_score)
            {
                best_score = value;
                best = t;
            }
        }
    }
    *score = best_score;
    return best;
}

/** @brief Напечатать метрики правила. */
static void
rule_print(FILE *out, const char *title, const rule_t *rule)
{
    fprintf(out, "%s\n", title);
    fprintf(out, "  умерших взяли: %d, умерших пропустили: %d, живых ошибочно взяли: %d\n",
            rule->tp, rule->fn, rule->fp);
    if (rule->tp + rule->fn > 0)
    {
        fprintf(out, "  чувствительность: %.1f %%\n",
                100.0 * (double) rule->tp / (double) (rule->tp + rule->fn));
    }
    if (rule->tp + rule->fp > 0)
    {
        fprintf(out, "  положительная предсказательная ценность: %.1f %%\n",
                100.0 * (double) rule->tp / (double) (rule->tp + rule->fp));
    }
    if (rule->tn + rule->fp > 0)
    {
        fprintf(out, "  специфичность: %.1f %%\n",
                100.0 * (double) rule->tn / (double) (rule->tn + rule->fp));
    }
}

int
main(int argc, char **argv)
{
    const char   *path_states;
    const char   *path_report;
    const char   *path_rows;
    FILE         *file_states;
    FILE         *file_report;
    FILE         *file_rows;
    char          line[MAX_LINE];
    stay_row_t   *rows;
    int           count = 0;
    int           deaths = 0;
    int           deaths2 = 0;
    int           disagree = 0;
    int           with_apache = 0;
    double       *x_sofa;
    double       *x_apache;
    double       *y_death;
    int           band_count[4];
    int           band_deaths[4];
    int           aph_count[APACHE_BANDS];
    int           aph_deaths[APACHE_BANDS];
    int           rule_threshold = 0;
    double        rule_score = 0.0;

    if (argc < 4)
    {
        fprintf(stderr, "usage: check_eicu_sofa <состояния.csv> <отчёт.txt> <строки.csv>\n");
        return 1;
    }
    path_states = argv[1];
    path_report = argv[2];
    path_rows = argv[3];

    rows = calloc(MAX_STAYS, sizeof(stay_row_t));
    x_sofa = calloc(MAX_STAYS, sizeof(double));
    x_apache = calloc(MAX_STAYS, sizeof(double));
    y_death = calloc(MAX_STAYS, sizeof(double));
    if (rows == NULL || x_sofa == NULL || x_apache == NULL || y_death == NULL)
    {
        fprintf(stderr, "check_eicu_sofa: не хватило памяти\n");
        return 1;
    }
    memset(band_count, 0, sizeof(band_count));
    memset(band_deaths, 0, sizeof(band_deaths));
    memset(aph_count, 0, sizeof(aph_count));
    memset(aph_deaths, 0, sizeof(aph_deaths));

    file_states = fopen(path_states, "r");
    if (file_states == NULL)
    {
        fprintf(stderr, "check_eicu_sofa: не могу открыть %s\n", path_states);
        return 1;
    }
    if (fgets(line, sizeof(line), file_states) == NULL)
    {
        fprintf(stderr, "check_eicu_sofa: пустой файл состояний\n");
        return 1;
    }
    while (fgets(line, sizeof(line), file_states) != NULL)
    {
        char *fields[MAX_FIELDS];
        int   count_fields = split_csv(line, fields, MAX_FIELDS);
        int   id;
        int   index = -1;

        if (count_fields < 45)
        {
            continue;
        }
        id = atoi(fields[0]);
        for (int i = 0; i < count; ++i)
        {
            if (rows[i].record_id == id)
            {
                index = i;
                break;
            }
        }
        if (index < 0)
        {
            if (count >= MAX_STAYS)
            {
                continue;
            }
            index = count++;
            rows[index].record_id = id;
            rows[index].sofa = -1;
            rows[index].apache = -1;
            rows[index].death = -1;
            rows[index].death2 = -1;
            rows[index].icu_days = -1;
            rows[index].sofa_parts = -1;
        }
        rows[index].sofa = atoi(fields[39]);
        rows[index].sofa_parts = atoi(fields[40]);
        rows[index].apache = atoi(fields[41]);
        rows[index].death = atoi(fields[42]);
        rows[index].death2 = atoi(fields[43]);
        rows[index].icu_days = atoi(fields[44]);
        ++rows[index].days;
    }
    fclose(file_states);

    file_rows = fopen(path_rows, "wb");
    if (file_rows == NULL)
    {
        fprintf(stderr, "check_eicu_sofa: не могу создать %s\n", path_rows);
        return 1;
    }
    fprintf(file_rows, "record_id,our_sofa,our_sofa_parts,apache_iv,in_hospital_death,"
                       "hospital_status_patient,icu_days\n");

    for (int i = 0; i < count; ++i)
    {
        int sofa = rows[i].sofa;
        int bin;

        if (sofa < 0 || rows[i].death < 0)
        {
            continue;
        }
        if (rows[i].death == 1)
        {
            ++deaths;
        }
        if (rows[i].death2 == 1)
        {
            ++deaths2;
        }
        if (rows[i].death >= 0 && rows[i].death2 >= 0 && rows[i].death != rows[i].death2)
        {
            ++disagree;
        }
        if (rows[i].apache >= 0)
        {
            ++with_apache;
        }

        bin = (sofa >= 15) ? 3 : ((sofa >= 10) ? 2 : ((sofa >= 5) ? 1 : 0));
        ++band_count[bin];
        band_deaths[bin] += rows[i].death;

        if (rows[i].apache >= 0)
        {
            bin = (rows[i].apache >= 100) ? 6 : ((rows[i].apache >= 90) ? 5
                                       : ((rows[i].apache >= 80) ? 4
                                       : ((rows[i].apache >= 70) ? 3
                                       : ((rows[i].apache >= 60) ? 2
                                       : ((rows[i].apache >= 50) ? 1 : 0)))));
            ++aph_count[bin];
            aph_deaths[bin] += rows[i].death;
        }

        x_sofa[i] = (double) sofa;
        x_apache[i] = (double) (rows[i].apache >= 0 ? rows[i].apache : 0);
        y_death[i] = (double) rows[i].death;

        fprintf(file_rows, "%d,%d,%d,%d,%d,%d,%d\n", rows[i].record_id, rows[i].sofa,
                rows[i].sofa_parts, rows[i].apache, rows[i].death, rows[i].death2,
                rows[i].icu_days);
    }
    fclose(file_rows);

    file_report = fopen(path_report, "wb");
    if (file_report == NULL)
    {
        fprintf(stderr, "check_eicu_sofa: не могу создать %s\n", path_report);
        return 1;
    }

    fprintf(file_report, "Наш SOFA-6 на настоящих исходах: eICU-CRD Demo v2.0\n");
    fprintf(file_report, "=========================================================\n\n");
    fprintf(file_report, "пребываний с данными: %d\n", count);
    fprintf(file_report, "умерли в больнице (таблица исходов): %d (%.1f %%)\n", deaths,
            (count > 0) ? 100.0 * (double) deaths / (double) count : 0.0);
    fprintf(file_report, "умерли в больнице (таблица пребываний): %d (%.1f %%)\n", deaths2,
            (count > 0) ? 100.0 * (double) deaths2 / (double) count : 0.0);
    fprintf(file_report, "пребываний, где две таблицы дают разный исход: %d\n", disagree);
    fprintf(file_report, "пребываний с баллом APACHE: %d\n\n", with_apache);

    fprintf(file_report, "корреляция Пирсона (наш SOFA, APACHE IV): %.3f\n",
            pearson(x_sofa, x_apache, count));
    fprintf(file_report, "корреляция Пирсона (наш SOFA, смерть): %.3f\n",
            pearson(x_sofa, y_death, count));
    fprintf(file_report, "корреляция Пирсона (APACHE IV, смерть): %.3f\n\n",
            pearson(x_apache, y_death, count));

    fprintf(file_report, "смертность по полосам нашего SOFA:\n");
    for (int i = 0; i < 4; ++i)
    {
        const char *names[4] = {"0-4", "5-9", "10-14", "15 и выше"};

        if (band_count[i] == 0)
        {
            continue;
        }
        fprintf(file_report, "  %-10s пребываний: %-6d умерло: %-5d (%.1f %%)\n", names[i],
                band_count[i], band_deaths[i],
                100.0 * (double) band_deaths[i] / (double) band_count[i]);
    }

    fprintf(file_report, "\nсмертность по полосам APACHE IV (опубликованные границы риска):\n");
    for (int i = 0; i < APACHE_BANDS; ++i)
    {
        static const char *const names[APACHE_BANDS] = {"0-49",  "50-59", "60-69", "70-79",
                                                         "80-89", "90-99", "100 и выше"};

        if (aph_count[i] == 0)
        {
            continue;
        }
        fprintf(file_report, "  %-12s пребываний: %-6d умерло: %-5d (%.1f %%)\n", names[i],
                aph_count[i], aph_deaths[i],
                100.0 * (double) aph_deaths[i] / (double) aph_count[i]);
    }

    {
        rule_t rule;

        rule_apply(rows, count, 0, 2, &rule);
        fprintf(file_report, "\n");
        rule_print(file_report, "наше правило сепсиса: SOFA >= 2", &rule);
    }
    {
        rule_t rule;
        double score = 0.0;
        const int threshold = best_threshold(rows, count, 0, 25, &score);

        rule_apply(rows, count, 0, threshold, &rule);
        fprintf(file_report, "\n");
        fprintf(file_report, "лучший порог нашего SOFA: %d (min(чувствительность, +P) = %.3f)\n",
                threshold, score);
        rule_print(file_report, "наш SOFA с этим порогом", &rule);
    }
    {
        rule_t rule;
        double score = 0.0;
        const int threshold = best_threshold(rows, count, 1, 190, &score);

        rule_apply(rows, count, 1, threshold, &rule);
        fprintf(file_report, "\n");
        fprintf(file_report, "лучший порог APACHE IV: %d (min(чувствительность, +P) = %.3f)\n",
                threshold, score);
        rule_print(file_report, "APACHE IV с этим порогом", &rule);
    }
    rule_threshold = 0;
    rule_score = 0.0;
    (void) rule_threshold;
    (void) rule_score;

    fprintf(file_report,
            "\nоговорки: смертность в демо-наборе мала (%.1f %%), поэтому числа о "
            "смертности шумные; смерть в больнице не равна сепсису; APACHE IV есть не у "
            "всех пребываний (%d из %d); две таблицы набора дают разный исход у %d "
            "пребываний.\n",
            (count > 0) ? 100.0 * (double) deaths / (double) count : 0.0, with_apache, count,
            disagree);
    fclose(file_report);

    fprintf(stderr, "check_eicu_sofa: пребываний=%d, умерло=%d, отчёт=%s\n", count, deaths,
            path_report);
    return 0;
}
