/**
 * @file build_sepsis_states.c
 * @brief Дневные состояния из данных PhysioNet/CinC Challenge 2019 (Sepsis).
 *
 * Источник: открытый набор Sepsis-челленджа (PhysioNet, CC BY 4.0, доступ
 * открыт): 20 336 пациентов ОРИТ, строки по часу, 41 колонка. Файлы лежат
 * поштучно (`training_setA/pXXXXXX.psv`), разделитель — вертикальная черта,
 * пропуск — `NaN`.
 *
 * Что даёт этот набор тому, чего нет в VitalDB: суточный ход витальных
 * показателей (пульс, давление, частота дыхания, SpO₂, температура) и метка
 * момента сепсиса. Лабораторные показатели там тоже есть, поэтому таблица
 * дневных состояний получается полной: кровь и витальные рядом.
 *
 * Что делает инструмент:
 *   1. читает почасовые файлы и строит дневные состояния: день — 24 строки,
 *      показатель берётся последним измеренным за день (как в VitalDB);
 *   2. переводит единицы в единицы eva: SpO₂ из процентов в доли, гемоглобин
 *      в г/л, глюкозу в ммоль/л, креатинин в мкмоль/л;
 *   3. пишет CSV: caseid, день, сколько показателей измерено, значения, маска
 *      «измерено сегодня», возраст, пол, длительность пребывания в ОРИТ и час
 *      начала сепсиса и число часов с меткой сепсиса за день: по ним видно,
 *      сколько дней длилась метка.
 */

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define N_IND 13
#define MAX_ROWS 240000
#define MAX_LINE 4096

/* Показатели в порядке вектора состояния eva. */
static const char *const g_indicators[N_IND] = {
    "HR", "SBP", "DBP", "Resp", "O2Sat", "Temp", "Hgb", "WBC", "Platelets", "Glucose",
    "Creatinine", "MAP", "Bilirubin_total",
};
/* Перевод в единицы eva: SpO₂ — доля, Hgb — г/л, глюкоза — ммоль/л,
 * креатинин — мкмоль/л, билирубин — мкмоль/л; остальные совпадают. */
static const double g_scale[N_IND] = {1.0, 1.0, 1.0, 1.0, 0.01, 1.0, 10.0, 1.0, 1.0,
                                       0.05551, 88.4, 1.0, 17.104};

/* Границы правдоподобности в единицах eva. Всё, что вне их, — не показатель
 * больного, а огрех записи монитора: такие значения считаем неизмеренными.
 * Шок (SBP 22), остановка дыхания (Resp 1), тяжёлая гипоксия (SpO₂ 0,21) и
 * переохлаждение (23,6 °C) — настоящие, их границы не отсекают. */
static const double g_plausible_lo[N_IND] = {15.0, 20.0, 10.0, 0.5, 0.20, 25.0,
                                              30.0, 0.5, 10.0, 0.50, 10.0, 10.0, 0.1};
static const double g_plausible_hi[N_IND] = {300.0, 300.0, 150.0, 60.0, 1.0, 45.0,
                                              220.0, 100.0, 1200.0, 40.0, 1500.0, 300.0, 1100.0};

#define IDX_HR 0
#define IDX_SBP 1
#define IDX_DBP 2

static long g_rejected = 0;

typedef struct row
{
    int    case_id;
    int    day;
    double value[N_IND];
    int    measured[N_IND];
    int    have[N_IND];
    int    age;
    int    male;
    int    icu_hours;
    int    sepsis_hour;
    int    sepsis_hours;
} row_t;

static row_t *g_rows;
static int    g_row_count;

static int column_index(const char *header, const char *name)
{
    const char *p = header;
    int         col = 0;

    while (*p)
    {
        const char *end = strchr(p, '|');
        size_t      len = (end != NULL) ? (size_t) (end - p) : strlen(p);

        /* Последняя колонка шапки идёт до конца строки, и перевод строки не
         * часть её имени: без этого SepsisLabel (последняя колонка) никогда
         * не находился, и метка начала сепсиса молча терялась. */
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

static int parse_double(const char *text, double *out)
{
    if (text[0] == 'N' || text[0] == '\0')
    {
        return 0;
    }
    *out = atof(text);
    return 1;
}

/* Пишет накопленное состояние дня в таблицу и готовит следующий день. */
static void flush_day(row_t *rows, int *count, int case_id, int day, const double *value,
                      const int *measured, const int *have, int age, int male, int icu_hours,
                      int sepsis_hour, int sepsis_hours)
{
    int n_measured = 0;
    for (int i = 0; i < N_IND; ++i)
    {
        n_measured += measured[i];
    }
    if (n_measured == 0 || *count >= MAX_ROWS)
    {
        return;
    }

    row_t *r = &rows[(*count)++];
    r->case_id     = case_id;
    r->day         = day;
    r->age         = age;
    r->male        = male;
    r->icu_hours   = icu_hours;
    r->sepsis_hour = sepsis_hour;
    r->sepsis_hours = sepsis_hours;
    for (int i = 0; i < N_IND; ++i)
    {
        r->value[i]    = value[i];
        r->measured[i] = measured[i];
        r->have[i]     = have[i];
    }
}

/* Разбирает один файл пациента и дописывает его дневные состояния. */
static void read_patient(const char *path, int case_id, row_t *rows, int *count)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        return;
    }

    char line[MAX_LINE];
    if (!fgets(line, sizeof(line), f))
    {
        fclose(f);
        return;
    }

    int index[N_IND];
    for (int i = 0; i < N_IND; ++i)
    {
        index[i] = column_index(line, g_indicators[i]);
    }
    const int col_age    = column_index(line, "Age");
    const int col_gender = column_index(line, "Gender");
    const int col_iculos = column_index(line, "ICULOS");
    const int col_sepsis = column_index(line, "SepsisLabel");

    double value[N_IND];
    int    measured[N_IND];
    int    have[N_IND];
    for (int i = 0; i < N_IND; ++i)
    {
        value[i]    = 0.0;
        measured[i] = 0;
        have[i]     = 0;
    }

    int  age = 0;
    int  male = 0;
    int  icu_hours = 0;
    int  sepsis_hour = -1;
    int  day_sepsis_hours = 0;
    int  hour = 0;
    int  day = -1;

    /* Значения текущего часа: сначала собираем все, потом решаем, какие из
     * них правдоподобны (диастолическое сравнивается с систолическим). */
    double hour_value[N_IND];
    int    hour_has[N_IND];

    while (fgets(line, sizeof(line), f))
    {
        hour++;
        const int day_now = (hour - 1) / 24;

        for (int i = 0; i < N_IND; ++i)
        {
            hour_has[i] = 0;
        }

        /* Новый день: состояние прошедшего дня записывается, измерения
         * обнуляются — дальше значение переносится вперёд до нового замера. */
        if (day_now != day)
        {
            if (day >= 0)
            {
                flush_day(rows, count, case_id, day, value, measured, have, age, male, icu_hours,
                          sepsis_hour, day_sepsis_hours);
            }
            day = day_now;
            day_sepsis_hours = 0;
            for (int i = 0; i < N_IND; ++i)
            {
                measured[i] = 0;
            }
        }

        int    col = 0;
        char  *p   = line;
        double parsed = 0.0;
        while (p && *p)
        {
            char *bar = strchr(p, '|');
            if (bar)
            {
                *bar = '\0';
            }
            if (col == col_age)
            {
                age = (int) atof(p);
            }
            else if (col == col_gender)
            {
                male = (atoi(p) == 1) ? 1 : 0;
            }
            else if (col == col_iculos)
            {
                icu_hours = atoi(p);
            }
            else if (col == col_sepsis)
            {
                if (atoi(p) == 1)
                {
                    /* Часы метки за день: по ним видно, сколько дней длилась
                     * сепсис-метка, а по первому такому часу - день начала. */
                    day_sepsis_hours++;
                    if (sepsis_hour < 0)
                    {
                        sepsis_hour = hour;
                    }
                }
            }
            else
            {
                for (int i = 0; i < N_IND; ++i)
                {
                    if (index[i] == col && parse_double(p, &parsed))
                    {
                        hour_value[i] = parsed * g_scale[i];
                        hour_has[i]   = 1;
                    }
                }
            }
            col++;
            p = bar ? bar + 1 : NULL;
        }

        /* Отбраковка: сначала взаимная невозможность (диастолическое не может
         * быть не ниже систолического), затем границы правдоподобности. */
        const int dbp_below_sbp = (hour_has[IDX_SBP] && hour_has[IDX_DBP] &&
                                    hour_value[IDX_DBP] >= hour_value[IDX_SBP]) ? 1 : 0;

        for (int i = 0; i < N_IND; ++i)
        {
            if (!hour_has[i])
            {
                continue;
            }
            if ((i == IDX_DBP && dbp_below_sbp) || hour_value[i] < g_plausible_lo[i] ||
                hour_value[i] > g_plausible_hi[i])
            {
                g_rejected++;
                continue;
            }
            value[i]    = hour_value[i];
            measured[i] = 1;
            have[i]     = 1;
        }

        int n_measured = 0;
        for (int i = 0; i < N_IND; ++i)
        {
            n_measured += measured[i];
        }
        (void) n_measured;
    }
    if (day >= 0)
    {
        flush_day(rows, count, case_id, day, value, measured, have, age, male, icu_hours,
                  sepsis_hour, day_sepsis_hours);
    }
    fclose(f);
}

static int compare_names(const void *a, const void *b)
{
    return strcmp(*(const char *const *) a, *(const char *const *) b);
}

/* Номер пациента из имени файла pXXXXXX.psv. */
static int case_number(const char *name)
{
    int n    = 0;
    int seen = 0;

    for (const char *p = name; *p; ++p)
    {
        if (*p >= '0' && *p <= '9')
        {
            n    = n * 10 + (*p - '0');
            seen = 1;
        }
        else if (seen)
        {
            break;
        }
    }
    return seen ? n : 0;
}

int main(int argc, char **argv)
{
    const char *dir_path = (argc > 1) ? argv[1] : "H:/Projects/nn/data/sepsis/training_setA";
    const char *out_path = (argc > 2) ? argv[2] : "H:/Projects/nn/out/sepsis_day_states.csv";

    DIR *dir = opendir(dir_path);
    if (!dir)
    {
        fprintf(stderr, "build_sepsis_states: cannot open %s\n", dir_path);
        return 1;
    }

    char  **names = NULL;
    size_t count = 0;
    size_t cap   = 0;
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
            if (!names)
            {
                return 1;
            }
        }
        names[count] = (char *) malloc(len + 1);
        memcpy(names[count], entry->d_name, len + 1);
        count++;
    }
    closedir(dir);
    qsort(names, count, sizeof(char *), compare_names);

    g_rows = (row_t *) malloc(sizeof(row_t) * MAX_ROWS);
    if (!g_rows)
    {
        return 1;
    }

    int case_id = 0;
    for (size_t i = 0; i < count; ++i)
    {
        char path[1024];

        snprintf(path, sizeof(path), "%s/%s", dir_path, names[i]);
        /* Номер пациента — из имени файла pXXXXXX.psv: по нему случай
         * можно найти в исходных данных. */
        case_id = case_number(names[i]);
        if (case_id <= 0)
        {
            case_id = (int) i + 1;
        }
        read_patient(path, case_id, g_rows, &g_row_count);
        free(names[i]);
    }
    free(names);

    FILE *out = fopen(out_path, "wb");
    if (!out)
    {
        fprintf(stderr, "build_sepsis_states: cannot write %s\n", out_path);
        return 1;
    }
    fprintf(out, "caseid,day,n_measured");
    for (int i = 0; i < N_IND; ++i)
    {
        fprintf(out, ",%s", g_indicators[i]);
    }
    for (int i = 0; i < N_IND; ++i)
    {
        fprintf(out, ",m_%s", g_indicators[i]);
    }
    fprintf(out, ",age,male,icu_hours,sepsis_hour,sepsis_hours\n");

    long per_measured[N_IND];
    long per_days[N_IND];
    memset(per_measured, 0, sizeof(per_measured));
    memset(per_days, 0, sizeof(per_days));

    int  total_days = 0;
    int  cases_with_days = 0;
    int  cases_with_sepsis = 0;
    int  max_day = 0;
    for (int i = 0; i < g_row_count; ++i)
    {
        const row_t *r = &g_rows[i];

        int n_measured = 0;
        for (int k = 0; k < N_IND; ++k)
        {
            n_measured += r->measured[k];
        }
        fprintf(out, "%d,%d,%d", r->case_id, r->day, n_measured);
        for (int k = 0; k < N_IND; ++k)
        {
            if (r->have[k])
            {
                fprintf(out, ",%.6g", r->value[k]);
            }
            else
            {
                fprintf(out, ",nan");
            }
        }
        for (int k = 0; k < N_IND; ++k)
        {
            fprintf(out, ",%d", r->measured[k]);
        }
        fprintf(out, ",%d,%d,%d,%d,%d\n", r->age, r->male, r->icu_hours, r->sepsis_hour,
                r->sepsis_hours);

        total_days++;
        if (r->day > max_day)
        {
            max_day = r->day;
        }
        if (r->sepsis_hour >= 0)
        {
            cases_with_sepsis++;
        }
        for (int k = 0; k < N_IND; ++k)
        {
            per_days[k]++;
            per_measured[k] += r->measured[k];
        }
    }
    fclose(out);

    printf("build_sepsis_states: файлов=%zu, дней=%d, максимальный день=%d\n", count, total_days,
           max_day);
    printf("build_sepsis_states: отбраковано неправдоподобных значений=%ld\n", g_rejected);
    printf("build_sepsis_states: дней с началом сепсиса=%d\n", cases_with_sepsis);
    printf("build_sepsis_states: покрытие (доля дней, где показатель измерен):\n");
    for (int i = 0; i < N_IND; ++i)
    {
        const double share =
            per_days[i] ? (double) per_measured[i] / (double) per_days[i] : 0.0;
        printf("  %-11s %6.1f%%\n", g_indicators[i], share * 100.0);
    }
    (void) cases_with_days;
    return 0;
}
