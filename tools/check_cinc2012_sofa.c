/**
 * @file check_cinc2012_sofa.c
 * @brief Сверка нашего счёта SOFA с официальным SOFA набора CinC Challenge 2012.
 *
 * Зачем: в исходах набора (Outcomes-a.txt) для каждой койки уже посчитан SOFA
 * (Ferreira et al., JAMA 2001) — это независимая опубликованная величина. Наш
 * счёт (nn/src/sofa.h) проверяется против неё на тысячах коек сразу.
 *
 * Что сравнивается:
 *
 *   - наш балл за день 0 (первые сутки), день 1 (вторые) и худший из двух;
 *   - официальный SOFA — одно число на койку.
 *
 * Расхождение здесь ожидаемо и объяснимо, и именно поэтому оно измеряется, а не
 * прячется: официальный балл считан организаторами по полной записи пациента в
 * MIMIC-II (все лаборатории за пребывание), а в наборе от нас остались только
 * первые 48 часов, часть показателей и никаких вазопрессоров. Поэтому наш балл
 * не может быть выше официального: компонента «сердечно-сосудистая система» выше
 * одного балла не набирает, а почки по диурезу считаются только там, где диурез
 * есть. Проверяем это утверждение числами, а не словами.
 *
 * Второй вариант почек (только креатинин, без диуреза) считается отдельно:
 * сумма диуреза за сутки зависит от того, как часто его измеряли, и если
 * измерений мало, сумма занижена. Какой вариант ближе к официальному SOFA —
 * показывают числа.
 *
 * Использование: check_cinc2012_sofa <состояния.csv> <отчёт.txt> <строки.csv> [<исходы.txt> ...]
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINE 4096
#define MAX_RECORDS 20000
#define MAX_FIELDS 64

/** @brief Исход одной койки: SOFA организаторов и прочее. */
typedef struct
{
    int record_id;
    int saps;
    int sofa;
    int length_of_stay;
    int death;
} outcome_t;

/** @brief Наш счёт по койке: баллы по дням и их производные. */
typedef struct
{
    int record_id;
    int total[2];       /**< балл SOFA за день 0 и день 1 */
    int total_creat[2]; /**< то же, почки только по креатинину */
    int parts[2];       /**< число посчитанных компонентов */
    int has[2];         /**< есть ли строка этого дня */
    int window_total;   /**< SOFA по окну 48 ч: худший балл каждого компонента */
    int window_parts;   /**< число посчитанных компонентов в окне */
    int window_creat;   /**< то же, почки только по креатинину */
    int rows;
} ours_t;

static int
split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *p = line;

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

/** @brief Сравнение по RecordID. */
static int
cmp_outcome(const void *a, const void *b)
{
    const outcome_t *x = a;
    const outcome_t *y = b;

    if (x->record_id < y->record_id)
    {
        return -1;
    }
    if (x->record_id > y->record_id)
    {
        return 1;
    }
    return 0;
}

/** @brief Поиск исхода по RecordID (массив отсортирован). */
static const outcome_t *
find_outcome(const outcome_t *items, int count, int record_id)
{
    int low = 0;
    int high = count - 1;

    while (low <= high)
    {
        const int mid = (low + high) / 2;

        if (items[mid].record_id == record_id)
        {
            return &items[mid];
        }
        if (items[mid].record_id < record_id)
        {
            low = mid + 1;
        }
        else
        {
            high = mid - 1;
        }
    }
    return NULL;
}

/** @brief Сводка одного варианта сравнения. */
typedef struct
{
    int    count;     /**< сколько коек участвовало */
    double sum_ours;
    double sum_official;
    double sum_diff;
    int    exact;     /**< совпало баллов */
    int    within1;
    int    within2;
    int    within3;
    int    ours_higher;
    double *x;        /**< наши баллы (для корреляции) */
    double *y;        /**< официальные баллы (для корреляции) */
    int    n;         /**< сколько значений в x и y */
} cmp_t;

static void
cmp_add(cmp_t *cmp, double ours, double official)
{
    const double diff = ours - official;

    ++cmp->count;
    cmp->sum_ours += ours;
    cmp->sum_official += official;
    cmp->sum_diff += diff;
    if (diff == 0.0)
    {
        ++cmp->exact;
    }
    if (diff >= -1.0 && diff <= 1.0)
    {
        ++cmp->within1;
    }
    if (diff >= -2.0 && diff <= 2.0)
    {
        ++cmp->within2;
    }
    if (diff >= -3.0 && diff <= 3.0)
    {
        ++cmp->within3;
    }
    if (diff > 0.0)
    {
        ++cmp->ours_higher;
    }
    if (cmp->x != NULL && cmp->y != NULL)
    {
        cmp->x[cmp->n] = ours;
        cmp->y[cmp->n] = official;
        ++cmp->n;
    }
}

/** @brief Печать сводки по варианту. */
static void
cmp_print(FILE *out, const char *title, const cmp_t *cmp)
{
    const double n = (cmp->count > 0) ? (double) cmp->count : 1.0;

    fprintf(out, "%s\n", title);
    fprintf(out, "  коек: %d\n", cmp->count);
    fprintf(out, "  средний наш балл: %.2f\n", cmp->sum_ours / n);
    fprintf(out, "  средний официальный: %.2f\n", cmp->sum_official / n);
    fprintf(out, "  среднее расхождение (наш минус официальный): %.2f\n", cmp->sum_diff / n);
    fprintf(out, "  наш балл выше официального: %d коек (%.1f %%)\n", cmp->ours_higher,
            100.0 * (double) cmp->ours_higher / n);
    fprintf(out, "  совпало точно: %d (%.1f %%); расхождение не больше 1: %d (%.1f %%); "
                 "не больше 2: %d (%.1f %%); не больше 3: %d (%.1f %%)\n",
            cmp->exact, 100.0 * (double) cmp->exact / n, cmp->within1,
            100.0 * (double) cmp->within1 / n, cmp->within2, 100.0 * (double) cmp->within2 / n,
            cmp->within3, 100.0 * (double) cmp->within3 / n);
}

/** @brief Корреляция Пирсона между нашим баллом и официальным. */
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

/**
 * @brief Прочитать файл исходов и добавить его записи в общий список.
 *
 * @param path Путь к файлу исходов.
 * @param outcomes Массив, куда кладутся записи.
 * @param count Число прочитанных записей (на входе и на выходе).
 * @return 0, если файл прочитан; -1, если нет.
 */
static int
load_outcomes(const char *path, outcome_t *outcomes, int *count)
{
    FILE *file = fopen(path, "r");
    char  line[MAX_LINE];

    if (file == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: не могу открыть %s\n", path);
        return -1;
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: пустой файл исходов %s\n", path);
        fclose(file);
        return -1;
    }
    while (fgets(line, sizeof(line), file) != NULL)
    {
        char *fields[8];
        int   count_fields = split_csv(line, fields, 8);

        if (count_fields < 3)
        {
            continue;
        }
        if (*count >= MAX_RECORDS)
        {
            break;
        }
        outcomes[*count].record_id = atoi(fields[0]);
        outcomes[*count].saps = atoi(fields[1]);
        outcomes[*count].sofa = atoi(fields[2]);
        outcomes[*count].length_of_stay = (count_fields > 3) ? atoi(fields[3]) : -1;
        outcomes[*count].death = (count_fields > 5) ? atoi(fields[5]) : -1;
        ++(*count);
    }
    fclose(file);
    return 0;
}

int
main(int argc, char **argv)
{
    const char *path_states;
    const char *path_report;
    const char *path_rows;
    FILE       *file_states;
    FILE       *file_report;
    FILE       *file_rows;
    char        line[MAX_LINE];
    outcome_t  *outcomes;
    ours_t     *ours;
    int         outcomes_count = 0;
    int         ours_count = 0;
    cmp_t       cmp_d0;
    cmp_t       cmp_d1;
    cmp_t       cmp_max;
    cmp_t       cmp_max_creat;
    cmp_t       cmp_window;
    cmp_t       cmp_window_creat;
    double     *x_window;
    double     *y_window;
    double     *x_window_creat;
    double     *y_window_creat;
    double     *x_max;
    double     *x_creat;
    double     *y_official;
    double     *x_d0;
    double     *y_d0;
    double     *x_d1;
    double     *y_d1;
    int         diff_hist[21];
    int         bin_count[4];
    double       bin_official[4];
    double       bin_ours[4];
    double       bin_ours_d0[4];
    double       bin_ours_creat[4];
    int         sepsis_tp = 0;
    int         sepsis_fp = 0;
    int         sepsis_tn = 0;
    int         sepsis_fn = 0;
    int         parts_hist[8];
    int         rows_written = 0;
    int         unmatched = 0;

    if (argc < 5)
    {
        fprintf(stderr,
                "usage: check_cinc2012_sofa <состояния.csv> <отчёт.txt> <строки.csv> "
                "[<исходы.txt> ...]\n");
        return 1;
    }
    path_states = argv[1];
    path_report = argv[2];
    path_rows = argv[3];

    memset(&cmp_d0, 0, sizeof(cmp_d0));
    memset(&cmp_d1, 0, sizeof(cmp_d1));
    memset(&cmp_max, 0, sizeof(cmp_max));
    memset(&cmp_max_creat, 0, sizeof(cmp_max_creat));
    memset(&cmp_window, 0, sizeof(cmp_window));
    memset(&cmp_window_creat, 0, sizeof(cmp_window_creat));
    memset(parts_hist, 0, sizeof(parts_hist));

    /* Исходы: RecordID,SAPS-I,SOFA,Length_of_stay,Survival,In-hospital_death */
    outcomes = calloc(MAX_RECORDS, sizeof(outcome_t));
    if (outcomes == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: не хватило памяти\n");
        return 1;
    }
    /* Исходы: RecordID,SAPS-I,SOFA,Length_of_stay,Survival,In-hospital_death.
     * Файлов может быть несколько: у каждого набора свой. */
    outcomes = calloc(MAX_RECORDS, sizeof(outcome_t));
    if (outcomes == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: не хватило памяти\n");
        return 1;
    }
    for (int i = 4; i < argc; ++i)
    {
        if (load_outcomes(argv[i], outcomes, &outcomes_count) != 0)
        {
            return 1;
        }
    }
    if (outcomes_count == 0)
    {
        fprintf(stderr, "check_cinc2012_sofa: ни одного файла исходов\n");
        return 1;
    }
    qsort(outcomes, (size_t) outcomes_count, sizeof(outcome_t), cmp_outcome);

    /* Состояния: своя строка на день пребывания. */
    ours = calloc(MAX_RECORDS, sizeof(ours_t));
    x_max = calloc(MAX_RECORDS, sizeof(double));
    x_creat = calloc(MAX_RECORDS, sizeof(double));
    y_official = calloc(MAX_RECORDS, sizeof(double));
    x_d0 = calloc(MAX_RECORDS, sizeof(double));
    y_d0 = calloc(MAX_RECORDS, sizeof(double));
    x_d1 = calloc(MAX_RECORDS, sizeof(double));
    y_d1 = calloc(MAX_RECORDS, sizeof(double));
    x_window = calloc(MAX_RECORDS, sizeof(double));
    y_window = calloc(MAX_RECORDS, sizeof(double));
    x_window_creat = calloc(MAX_RECORDS, sizeof(double));
    y_window_creat = calloc(MAX_RECORDS, sizeof(double));
    if (ours == NULL || x_max == NULL || x_creat == NULL || y_official == NULL || x_d0 == NULL
        || y_d0 == NULL || x_d1 == NULL || y_d1 == NULL || x_window == NULL || y_window == NULL
        || x_window_creat == NULL || y_window_creat == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: не хватило памяти\n");
        return 1;
    }
    memset(diff_hist, 0, sizeof(diff_hist));
    memset(bin_count, 0, sizeof(bin_count));
    memset(bin_official, 0, sizeof(bin_official));
    memset(bin_ours, 0, sizeof(bin_ours));
    memset(bin_ours_d0, 0, sizeof(bin_ours_d0));
    memset(bin_ours_creat, 0, sizeof(bin_ours_creat));
    cmp_d0.x = x_d0;
    cmp_d0.y = y_d0;
    cmp_d1.x = x_d1;
    cmp_d1.y = y_d1;
    cmp_max.x = x_max;
    cmp_max.y = y_official;
    cmp_max_creat.x = x_creat;
    cmp_max_creat.y = y_official;
    cmp_window.x = x_window;
    cmp_window.y = y_window;
    cmp_window_creat.x = x_window_creat;
    cmp_window_creat.y = y_window_creat;
    file_states = fopen(path_states, "r");
    if (file_states == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: не могу открыть %s\n", path_states);
        return 1;
    }
    if (fgets(line, sizeof(line), file_states) == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: пустой файл состояний\n");
        return 1;
    }
    while (fgets(line, sizeof(line), file_states) != NULL)
    {
        char *fields[MAX_FIELDS];
        int   count = split_csv(line, fields, MAX_FIELDS);
        int   record_id;
        int   day;
        int   slot;
        ours_t *entry = NULL;

        if (count < 41)
        {
            continue;
        }
        record_id = atoi(fields[0]);
        day = atoi(fields[1]);

        for (int i = 0; i < ours_count; ++i)
        {
            if (ours[i].record_id == record_id)
            {
                entry = &ours[i];
                break;
            }
        }
        if (entry == NULL)
        {
            if (ours_count >= MAX_RECORDS)
            {
                continue;
            }
            entry = &ours[ours_count++];
            entry->record_id = record_id;
            entry->total[0] = -1;
            entry->total[1] = -1;
            entry->total_creat[0] = -1;
            entry->total_creat[1] = -1;
            entry->parts[0] = -1;
            entry->parts[1] = -1;
            entry->window_total = -1;
            entry->window_parts = -1;
            entry->window_creat = -1;
        }
        slot = (day >= 0 && day < 2) ? day : 1;
        entry->total[slot] = atoi(fields[39]);
        entry->total_creat[slot] = atoi(fields[41]);
        entry->parts[slot] = atoi(fields[40]);
        entry->has[slot] = 1;
        if (count > 46)
        {
            entry->window_total = atoi(fields[43]);
            entry->window_parts = atoi(fields[44]);
            entry->window_creat = atoi(fields[45]);
        }
        ++entry->rows;
    }
    fclose(file_states);

    /* Сводка. */
    file_rows = fopen(path_rows, "wb");
    if (file_rows == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: не могу создать %s\n", path_rows);
        return 1;
    }
    fprintf(file_rows, "record_id,official,ours_day0,ours_day1,ours_max,ours_max_creat,"
                       "parts_day0,parts_day1,length_of_stay,in_hospital_death,diff_max,"
                       "ours_window,ours_window_creat,diff_window\n");

    for (int i = 0; i < ours_count; ++i)
    {
        const outcome_t *outcome = find_outcome(outcomes, outcomes_count, ours[i].record_id);
        int   max_total;
        int   max_creat;
        int   parts_best;
        int   d0;
        int   d1;

        if (outcome == NULL)
        {
            ++unmatched;
            continue;
        }
        d0 = ours[i].has[0] ? ours[i].total[0] : -1;
        d1 = ours[i].has[1] ? ours[i].total[1] : -1;
        if (d0 < 0 && d1 < 0)
        {
            continue;
        }
        max_total = (d0 < 0) ? d1 : ((d1 < 0) ? d0 : ((d0 > d1) ? d0 : d1));
        parts_best = (ours[i].parts[0] > ours[i].parts[1]) ? ours[i].parts[0] : ours[i].parts[1];
        if (parts_best < 0)
        {
            parts_best = 0;
        }
        if (parts_best >= 0 && parts_best <= 7)
        {
            ++parts_hist[parts_best];
        }
        {
            const int c0 = ours[i].has[0] ? ours[i].total_creat[0] : -1;
            const int c1 = ours[i].has[1] ? ours[i].total_creat[1] : -1;

            max_creat = (c0 < 0) ? c1 : ((c1 < 0) ? c0 : ((c0 > c1) ? c0 : c1));
            if (max_creat < 0)
            {
                max_creat = max_total;
            }
        }

        cmp_add(&cmp_d0, (double) d0, (double) outcome->sofa);
        if (d1 >= 0)
        {
            cmp_add(&cmp_d1, (double) d1, (double) outcome->sofa);
        }
        cmp_add(&cmp_max, (double) max_total, (double) outcome->sofa);
        cmp_add(&cmp_max_creat, (double) max_creat, (double) outcome->sofa);
        if (ours[i].window_total >= 0)
        {
            cmp_add(&cmp_window, (double) ours[i].window_total, (double) outcome->sofa);
        }
        if (ours[i].window_creat >= 0)
        {
            cmp_add(&cmp_window_creat, (double) ours[i].window_creat, (double) outcome->sofa);
        }

        fprintf(file_rows, "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n", ours[i].record_id,
                outcome->sofa, d0, d1, max_total, max_creat, ours[i].parts[0], ours[i].parts[1],
                outcome->length_of_stay, outcome->death, max_total - outcome->sofa,
                ours[i].window_total, ours[i].window_creat,
                ours[i].window_total - outcome->sofa);
        ++rows_written;

        /* Распределение расхождения: где мы отстаём и где переоцениваем. */
        {
            const int diff = max_total - outcome->sofa;
            int       bucket = diff + 10;

            if (bucket < 0)
            {
                bucket = 0;
            }
            if (bucket > 20)
            {
                bucket = 20;
            }
            ++diff_hist[bucket];
        }
        /* Полосы официального балла: в какой из них расходимся сильнее. */
        {
            int bin = 0;

            if (outcome->sofa >= 15)
            {
                bin = 3;
            }
            else if (outcome->sofa >= 10)
            {
                bin = 2;
            }
            else if (outcome->sofa >= 5)
            {
                bin = 1;
            }
            ++bin_count[bin];
            bin_official[bin] += (double) outcome->sofa;
            bin_ours[bin] += (double) max_total;
            bin_ours_d0[bin] += (double) d0;
            bin_ours_creat[bin] += (double) max_creat;
        }
        /* Правило сепсиса eva: SOFA ≥ 2. */
        if (outcome->sofa >= 2)
        {
            if (max_total >= 2)
            {
                ++sepsis_tp;
            }
            else
            {
                ++sepsis_fn;
            }
        }
        else
        {
            if (max_total >= 2)
            {
                ++sepsis_fp;
            }
            else
            {
                ++sepsis_tn;
            }
        }
    }
    fclose(file_rows);

    file_report = fopen(path_report, "wb");
    if (file_report == NULL)
    {
        fprintf(stderr, "check_cinc2012_sofa: не могу создать %s\n", path_report);
        return 1;
    }
    fprintf(file_report, "Сверка SOFA: наш счёт против официального SOFA набора CinC 2012\n");
    fprintf(file_report, "=========================================================\n\n");
    fprintf(file_report, "коек в наборе: %d, строк состояний: %d, без исхода: %d\n", ours_count,
            rows_written, unmatched);
    fprintf(file_report, "официальный SOFA посчитан организаторами по полной записи пациента;\n");
    fprintf(file_report, "у нас только первые 48 часов и часть показателей, вазопрессоров нет.\n\n");

    cmp_print(file_report, "Наш балл за день 0 против официального:", &cmp_d0);
    fprintf(file_report, "\n");
    cmp_print(file_report, "Наш балл за день 1 против официального:", &cmp_d1);
    fprintf(file_report, "\n");
    cmp_print(file_report, "Наш худший балл за 48 часов против официального:", &cmp_max);
    fprintf(file_report, "\n");
    cmp_print(file_report, "То же, но почки только по креатинину (без диуреза):", &cmp_max_creat);
    fprintf(file_report, "\n");
    cmp_print(file_report, "SOFA по окну 48 часов (худший балл каждого компонента):",
              &cmp_window);
    fprintf(file_report, "\n");
    cmp_print(file_report, "То же по окну, но почки только по креатинину:", &cmp_window_creat);
    fprintf(file_report, "\n");

    fprintf(file_report, "корреляция Пирсона с официальным баллом:\n");
    fprintf(file_report, "  день 0: %.3f\n", pearson(cmp_d0.x, cmp_d0.y, cmp_d0.n));
    fprintf(file_report, "  день 1: %.3f\n", pearson(cmp_d1.x, cmp_d1.y, cmp_d1.n));
    fprintf(file_report, "  худший за 48 часов: %.3f\n", pearson(cmp_max.x, cmp_max.y, cmp_max.n));
    fprintf(file_report, "  худший за 48 часов без диуреза: %.3f\n",
            pearson(cmp_max_creat.x, cmp_max_creat.y, cmp_max_creat.n));
    fprintf(file_report, "  окно 48 часов: %.3f\n", pearson(cmp_window.x, cmp_window.y, cmp_window.n));
    fprintf(file_report, "  окно 48 часов без диуреза: %.3f\n",
            pearson(cmp_window_creat.x, cmp_window_creat.y, cmp_window_creat.n));

    fprintf(file_report, "\nраспределение расхождения (наш худший балл минус официальный):\n");
    for (int i = 0; i <= 20; ++i)
    {
        const int diff = i - 10;

        if (diff_hist[i] == 0)
        {
            continue;
        }
        fprintf(file_report, "  %+3d: %5d (%.1f %%)\n", diff, diff_hist[i],
                100.0 * (double) diff_hist[i] / (double) rows_written);
    }

    fprintf(file_report, "\nполосы официального балла (среднее по каждой полосе):\n");
    for (int i = 0; i < 4; ++i)
    {
        const char *names[4] = {"0-4", "5-9", "10-14", "15 и выше"};

        if (bin_count[i] == 0)
        {
            continue;
        }
        fprintf(file_report, "  %-10s коек: %-6d официальный: %.2f  наш: %.2f  разница: %.2f  "
                             "день 0: %.2f  без диуреза: %.2f\n",
                names[i], bin_count[i], bin_official[i] / (double) bin_count[i],
                bin_ours[i] / (double) bin_count[i],
                (bin_ours[i] - bin_official[i]) / (double) bin_count[i],
                bin_ours_d0[i] / (double) bin_count[i],
                bin_ours_creat[i] / (double) bin_count[i]);
    }

    fprintf(file_report, "\nправило сепсиса (SOFA >= 2) против официального балла:\n");
    fprintf(file_report, "  угадали: %d; наш балл >= 2, официальный < 2: %d; наш балл < 2, "
                         "официальный >= 2: %d; угадали отсутствие: %d\n",
            sepsis_tp, sepsis_fp, sepsis_fn, sepsis_tn);
    if ((sepsis_tp + sepsis_fn) > 0)
    {
        fprintf(file_report, "  чувствительность: %.1f %%; специфичность: %.1f %%\n",
                100.0 * (double) sepsis_tp / (double) (sepsis_tp + sepsis_fn),
                100.0 * (double) sepsis_tn / (double) (sepsis_tn + sepsis_fp));
    }

    fprintf(file_report, "\nчисло посчитанных компонентов (из 6), лучший день койки:\n");
    for (int i = 0; i <= 6; ++i)
    {
        fprintf(file_report, "  %d компонентов: %d коек\n", i, parts_hist[i]);
    }
    fclose(file_report);

    fprintf(stderr, "check_cinc2012_sofa: коек=%d, строк=%d, отчёт=%s\n", ours_count, rows_written,
            path_report);
    return 0;
}
