/**
 * @file train_day_model.c
 * @brief Обучение выученного «дня организма» по таблице дневных состояний.
 *
 * Вход — CSV с дневными состояниями, который сам себя описывает: колонки
 * `caseid`, `day`, `age`, `male` и пары «показатель / m_показатель» (значение
 * и флаг «измерено в этот день»). Такую таблицу делают два сборщика:
 * build_day_states (VitalDB) и build_sepsis_states (Sepsis-2019).
 *
 * Что учим: состояние дня D → сдвиг за следующие сутки. Потери — MSE, но
 * только по тем показателям, которые завтра действительно измерили: у «завтра»
 * бывает пусто, и выдумывать там нечего.
 *
 * Главная проверка — не «маленькая ли ошибка», а победа над тривиальным
 * предсказанием «завтра равно сегодня». Если сеть не бьёт его, динамики нет
 * и модель в eva не нужна.
 *
 * Разбиение — по пациенту: 80 % случаев в обучение, 20 % в проверку.
 *
 * Запуск:
 *   train_day_model <states.csv> <weights.c> <report.csv> <delta|absolute>
 *                  [--only=hb,wbc,...] [--prefix=eva_body_day_learned]
 *                  [--hidden=16] [--epochs=60] [--lr=0.01]
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn.h"

#define MAX_ROWS 400000
#define MAX_COLS 64
#define MAX_NAMES 64

typedef struct row
{
    int    case_id;
    int    day;
    double value[MAX_NAMES];
    int    measured[MAX_NAMES];
    int    have[MAX_NAMES];
    int    age;
    int    male;
    int    window_lo; /**< Первый день пребывания (по --window). */
    int    window_hi; /**< Последний день пребывания. */
} row_t;

typedef struct sample
{
    float x[MAX_NAMES * 2 + 2];
    float y[MAX_NAMES];
    int   target_mask[MAX_NAMES];
    int   case_id;
} sample_t;

static row_t    *g_rows;
static int       g_row_count;
static sample_t *g_samples;
static int       g_sample_count;

static char g_header[MAX_COLS][64];
static int  g_col_count;
static int  g_indicator[MAX_NAMES]; /* индексы колонок-значений */
static int  g_indicator_count;
static int  g_mask[MAX_NAMES];      /* индексы колонок-масок */
static int  g_col_case = -1;
static int  g_col_day  = -1;
static int  g_col_age  = -1;
static int  g_col_male = -1;
static int  g_col_adm  = -1;
static int  g_col_dis  = -1;
static int  g_use_window;

static long floor_div_day(long seconds)
{
    long day = seconds / 86400;

    if (seconds < 0 && seconds % 86400 != 0)
    {
        day -= 1;
    }
    return day;
}

static void split_line(char *line, char **parts, int max)
{
    int count = 0;
    char *p   = line;

    while (p && *p && count < max)
    {
        parts[count++] = p;
        char *comma = strchr(p, ',');
        if (comma)
        {
            *comma = '\0';
            p      = comma + 1;
        }
        else
        {
            p = NULL;
        }
    }
    while (count < max)
    {
        parts[count++] = NULL;
    }
}

static int find_column(const char *name)
{
    for (int i = 0; i < g_col_count; ++i)
    {
        if (strcmp(g_header[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

static void read_header(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "train_day_model: no file %s\n", path);
        exit(1);
    }

    char line[8192];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }
    fclose(f);

    g_col_count = 0;
    char *p     = line;
    while (p && *p && g_col_count < MAX_COLS)
    {
        char *comma = strchr(p, ',');
        if (comma)
        {
            *comma = '\0';
        }
        snprintf(g_header[g_col_count], sizeof(g_header[0]), "%s", p);
        {
            /* Последняя колонка приходит с переводом строки — обрезаем. */
            char *end = g_header[g_col_count] + strlen(g_header[g_col_count]);
            while (end > g_header[g_col_count] &&
                   (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' '))
            {
                *--end = '\0';
            }
        }
        g_col_count++;
        p = comma ? comma + 1 : NULL;
    }

    g_col_case = find_column("caseid");
    g_col_day  = find_column("day");
    g_col_age  = find_column("age");
    g_col_male = find_column("male");
    g_col_adm  = find_column("adm");
    g_col_dis  = find_column("dis");

    for (int i = 0; i < g_col_count; ++i)
    {
        if (g_header[i][0] == 'm' && g_header[i][1] == '_')
        {
            char value_name[64];

            snprintf(value_name, sizeof(value_name), "%s", g_header[i] + 2);
            const int value_col = find_column(value_name);
            if (value_col >= 0 && g_indicator_count < MAX_NAMES)
            {
                g_indicator[g_indicator_count] = value_col;
                g_mask[g_indicator_count]      = i;
                g_indicator_count++;
            }
        }
    }
}

/* Оставляет только перечисленные показатели (--only). */
static void filter_indicators(const char *list)
{
    char copy[512];

    snprintf(copy, sizeof(copy), "%s", list);
    char *token = strtok(copy, ",");
    int   kept[MAX_NAMES];
    int   count = 0;

    while (token)
    {
        for (int i = 0; i < g_indicator_count; ++i)
        {
            if (strcmp(g_header[g_indicator[i]], token) == 0)
            {
                kept[count++] = i;
                break;
            }
        }
        token = strtok(NULL, ",");
    }
    if (count == 0)
    {
        fprintf(stderr, "train_day_model: --only matched nothing\n");
        exit(1);
    }

    /* Списываем во временные массивы: иначе перезапись испортит те самые
     * элементы, которые ещё не прочитаны. */
    int kept_indicator[MAX_NAMES];
    int kept_mask[MAX_NAMES];
    for (int i = 0; i < count; ++i)
    {
        kept_indicator[i] = g_indicator[kept[i]];
        kept_mask[i]      = g_mask[kept[i]];
    }
    for (int i = 0; i < count; ++i)
    {
        g_indicator[i] = kept_indicator[i];
        g_mask[i]      = kept_mask[i];
    }
    g_indicator_count = count;
}

static void read_states(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "train_day_model: no file %s\n", path);
        exit(1);
    }

    g_rows = (row_t *) malloc(sizeof(row_t) * MAX_ROWS);
    if (!g_rows)
    {
        exit(1);
    }

    char  *parts[MAX_COLS];
    char   line[8192];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }
    /* Шапка уже разобрана: раскладка показателей задана до чтения строк. */

    while (fgets(line, sizeof(line), f) && g_row_count < MAX_ROWS)
    {
        row_t *r = &g_rows[g_row_count];
        memset(r, 0, sizeof(*r));
        split_line(line, parts, MAX_COLS);

        r->case_id = (g_col_case >= 0 && parts[g_col_case]) ? atoi(parts[g_col_case]) : 0;
        r->day     = (g_col_day >= 0 && parts[g_col_day]) ? atoi(parts[g_col_day]) : 0;
        r->age     = (g_col_age >= 0 && parts[g_col_age]) ? atoi(parts[g_col_age]) : 0;
        r->male    = (g_col_male >= 0 && parts[g_col_male]) ? atoi(parts[g_col_male]) : 0;

        if (g_use_window && g_col_adm >= 0 && g_col_dis >= 0 && parts[g_col_adm] && parts[g_col_dis])
        {
            r->window_lo = (int) floor_div_day(atol(parts[g_col_adm]));
            r->window_hi = (int) floor_div_day(atol(parts[g_col_dis]));
        }

        for (int i = 0; i < g_indicator_count; ++i)
        {
            const int vc = g_indicator[i];
            const int mc = g_mask[i];

            if (parts[vc] && parts[vc][0] != 'n')
            {
                r->value[i]    = atof(parts[vc]);
                r->have[i]     = 1;
                r->measured[i] = (parts[mc] && parts[mc][0] == '1') ? 1 : 0;
            }
        }
        g_row_count++;
    }
    fclose(f);
}

/* Собираем пары «сегодня → завтра» (только строго следующий день). */
static void build_samples(void)
{
    g_samples = (sample_t *) malloc(sizeof(sample_t) * MAX_ROWS);
    if (!g_samples)
    {
        exit(1);
    }

    int i = 0;
    while (i < g_row_count)
    {
        int j = i;
        while (j < g_row_count && g_rows[j].case_id == g_rows[i].case_id)
        {
            j++;
        }
        for (int k = i; k + 1 < j; ++k)
        {
            const row_t *today = &g_rows[k];
            const row_t *next  = &g_rows[k + 1];

            if (next->day != today->day + 1)
            {
                continue;
            }
            if (g_use_window && (today->day < today->window_lo || next->day > today->window_hi))
            {
                continue;
            }

            sample_t *s = &g_samples[g_sample_count];
            memset(s, 0, sizeof(*s));
            s->case_id = today->case_id;

            for (int m = 0; m < g_indicator_count; ++m)
            {
                s->x[m] = (float) (today->measured[m] ? today->value[m] : 0.0);
                s->x[g_indicator_count + m] = (float) today->measured[m];
                s->y[m] = (float) next->value[m];
                /* Цель — сдвиг за сутки. Его определить можно, только если
                 * измерены и сегодня, и завтра: иначе «сегодня» неизвестно,
                 * и целью становится всё значение завтра. */
                s->target_mask[m] = (next->measured[m] && today->measured[m]) ? 1 : 0;
            }
            s->x[g_indicator_count * 2]     = (float) today->age / 100.0f;
            s->x[g_indicator_count * 2 + 1] = (float) today->male;

            g_sample_count++;
        }
        i = j;
    }
}

static uint64_t rng_next(uint64_t *state)
{
    uint64_t x = *state;

    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *state = x;
    return x;
}

int main(int argc, char **argv)
{
    if (argc < 5)
    {
        fprintf(stderr, "usage: train_day_model <states.csv> <weights.c> <report.csv> "
                        "<delta|absolute> [--only=..] [--prefix=..] [--hidden=N] [--epochs=N] "
                        "[--lr=X]\n");
        return 1;
    }

    const char *states_path = argv[1];
    const char *weights_path = argv[2];
    const char *report_path  = argv[3];
    int         delta_mode   = (strcmp(argv[4], "absolute") == 0) ? 0 : 1;
    const char *only_list    = NULL;
    const char *prefix       = "eva_body_day_learned";
    const char *header_path  = "eva/body/day/learned/weights";
    int         hidden       = 16;
    int         epochs       = 60;
    double      lr0          = 0.01;

    for (int i = 5; i < argc; ++i)
    {
        if (strncmp(argv[i], "--only=", 7) == 0)
        {
            only_list = argv[i] + 7;
        }
        else if (strncmp(argv[i], "--prefix=", 9) == 0)
        {
            prefix = argv[i] + 9;
        }
        else if (strncmp(argv[i], "--hidden=", 9) == 0)
        {
            hidden = atoi(argv[i] + 9);
        }
        else if (strncmp(argv[i], "--epochs=", 9) == 0)
        {
            epochs = atoi(argv[i] + 9);
        }
        else if (strncmp(argv[i], "--lr=", 5) == 0)
        {
            lr0 = atof(argv[i] + 5);
        }
        else if (strcmp(argv[i], "--window") == 0)
        {
            g_use_window = 1;
        }
        else if (strncmp(argv[i], "--header=", 9) == 0)
        {
            header_path = argv[i] + 9;
        }
    }

    read_header(states_path);
    if (only_list)
    {
        filter_indicators(only_list);
    }
    read_states(states_path);
    build_samples();

    const int in_count  = g_indicator_count * 2 + 2;
    const int out_count = g_indicator_count;

    printf("train_day_model: rows=%d, pairs=%d, indicators=%d, mode=%s\n", g_row_count,
           g_sample_count, out_count, delta_mode ? "delta" : "absolute");
    for (int i = 0; i < out_count; ++i)
    {
        printf("  %s\n", g_header[g_indicator[i]]);
    }

    /* Разбиение по пациенту: 80 % в обучение, 20 % в проверку. */
    int    *case_ids = (int *) malloc(sizeof(int) * (size_t) g_sample_count);
    int     case_count = 0;
    uint64_t seed = 0x5eedda7a5eed01u;
    for (int s = 0; s < g_sample_count; ++s)
    {
        int known = 0;
        for (int c = 0; c < case_count; ++c)
        {
            if (case_ids[c] == g_samples[s].case_id)
            {
                known = 1;
                break;
            }
        }
        if (!known)
        {
            case_ids[case_count++] = g_samples[s].case_id;
        }
    }
    for (int c = case_count - 1; c > 0; --c)
    {
        const int j     = (int) (rng_next(&seed) % (uint64_t) (c + 1));
        const int swap = case_ids[c];

        case_ids[c] = case_ids[j];
        case_ids[j] = swap;
    }
    const int train_cases = (int) ((double) case_count * 0.8);

    int *is_train = (int *) calloc((size_t) g_sample_count, sizeof(int));
    int  train_n  = 0;
    for (int s = 0; s < g_sample_count; ++s)
    {
        int rank = -1;
        for (int c = 0; c < case_count; ++c)
        {
            if (case_ids[c] == g_samples[s].case_id)
            {
                rank = c;
                break;
            }
        }
        is_train[s] = (rank >= 0 && rank < train_cases) ? 1 : 0;
        train_n += is_train[s];
    }
    printf("train_day_model: cases=%d (train %d / valid %d), pairs: train=%d valid=%d\n", case_count,
           train_cases, case_count - train_cases, train_n, g_sample_count - train_n);

    /* Нормировка — только по обучающей части и только по измеренным
     * значениям: пропуск не должен попадать в среднее и разброс. */
    double mean[MAX_NAMES], sd[MAX_NAMES];
    int    counted[MAX_NAMES];
    for (int i = 0; i < out_count; ++i)
    {
        mean[i] = 0.0;
        sd[i]   = 0.0;
        counted[i] = 0;
    }
    for (int s = 0; s < g_sample_count; ++s)
    {
        if (!is_train[s])
        {
            continue;
        }
        for (int i = 0; i < out_count; ++i)
        {
            if (g_samples[s].x[out_count + i] > 0.5f)
            {
                mean[i] += (double) g_samples[s].x[i];
                counted[i]++;
            }
        }
    }
    for (int i = 0; i < out_count; ++i)
    {
        mean[i] /= (double) (counted[i] ? counted[i] : 1);
    }
    for (int s = 0; s < g_sample_count; ++s)
    {
        if (!is_train[s])
        {
            continue;
        }
        for (int i = 0; i < out_count; ++i)
        {
            if (g_samples[s].x[out_count + i] <= 0.5f)
            {
                continue;
            }
            const double d = (double) g_samples[s].x[i] - mean[i];
            sd[i] += d * d;
        }
    }
    for (int i = 0; i < out_count; ++i)
    {
        sd[i] = sqrt(sd[i] / (double) (counted[i] ? counted[i] : 1));
        if (sd[i] < 1e-9)
        {
            sd[i] = 1.0;
        }
        printf("  norm %-12s mean=%10.4f sd=%10.4f (измеренных значений %d)\n",
               g_header[g_indicator[i]], mean[i], sd[i], counted[i]);
    }

    /* Нормируем значения и цели; цель — сдвиг или абсолютное значение. */
    for (int s = 0; s < g_sample_count; ++s)
    {
        for (int i = 0; i < out_count; ++i)
        {
            /* Неизмеренного показателя у сети нет: вместо значения — среднее,
             * в нормализованном виде это ноль. Так же поступает и eva. */
            const int    measured = (g_samples[s].x[out_count + i] > 0.5f) ? 1 : 0;
            const double raw      = measured ? (double) g_samples[s].x[i] : mean[i];

            g_samples[s].x[i] = (float) ((raw - mean[i]) / sd[i]);
            if (g_samples[s].target_mask[i])
            {
                g_samples[s].y[i] = (float) ((g_samples[s].y[i] - mean[i]) / sd[i]);
            }
            else
            {
                g_samples[s].y[i] = g_samples[s].x[i];
            }
        }
        if (delta_mode)
        {
            for (int i = 0; i < out_count; ++i)
            {
                if (g_samples[s].target_mask[i])
                {
                    g_samples[s].y[i] -= g_samples[s].x[i];
                }
                else
                {
                    g_samples[s].y[i] = 0.0f;
                }
            }
        }
    }

    const int sizes[4] = {in_count, hidden, hidden, out_count};
    nn_net_t  net;
    if (!nn_init(&net, sizes, 0x5eed0000d00du, nn_loss_mse, 0.0, 0))
    {
        fprintf(stderr, "train_day_model: net init failed\n");
        return 1;
    }

    uint64_t order_seed = 0x1234abcd5678ef01u;
    float   *x      = (float *) malloc(sizeof(float) * in_count);
    float   *tgt    = (float *) malloc(sizeof(float) * out_count);
    int     *order  = (int *) malloc(sizeof(int) * (size_t) train_n);
    const int batch = 64;

    /* Индексы именно обучающих образцов: в общей таблице лежат и проверочные. */
    int *train_idx = (int *) malloc(sizeof(int) * (size_t) (train_n ? train_n : 1));
    int  ti        = 0;
    for (int s = 0; s < g_sample_count; ++s)
    {
        if (is_train[s])
        {
            train_idx[ti++] = s;
        }
    }

    double   best_valid = 1e30;
    int      best_epoch = 0;
    float   *best_w = (float *) malloc(sizeof(float) * (size_t) (hidden * in_count + hidden * hidden +
                                                             out_count * hidden));
    float   *best_b = (float *) malloc(sizeof(float) * (size_t) (hidden + hidden + out_count));

    for (int epoch = 0; epoch < epochs; ++epoch)
    {
        for (int i = 0; i < train_n; ++i)
        {
            order[i] = train_idx[i];
        }
        for (int i = train_n - 1; i > 0; --i)
        {
            const int j = (int) (rng_next(&order_seed) % (uint64_t) (i + 1));
            const int swap = order[i];

            order[i] = order[j];
            order[j] = swap;
        }

        const double lr = lr0 * (1.0 - 0.5 * (double) epoch / (double) epochs);
        int         step = epoch * (train_n / batch + 1) + 1;

        for (int start = 0; start < train_n; start += batch)
        {
            const int end = (start + batch < train_n) ? start + batch : train_n;
            nn_zero_grad(&net);

            for (int k = start; k < end; ++k)
            {
                const sample_t *s = &g_samples[order[k]];

                for (int i = 0; i < in_count; ++i)
                {
                    x[i] = s->x[i];
                }
                nn_forward(&net, x);
                for (int i = 0; i < out_count; ++i)
                {
                    /* Неизмеренная цель даёт нулевой вклад в градиент. */
                    tgt[i] = s->target_mask[i] ? s->y[i] : net.o[i];
                }
                nn_backward(&net, x, tgt);
            }
            nn_step(&net, lr, step);
            step++;
        }

        double sum   = 0.0;
        double count = 0.0;
        for (int s = 0; s < g_sample_count; ++s)
        {
            if (is_train[s])
            {
                continue;
            }
            const sample_t *sm = &g_samples[s];

            for (int i = 0; i < in_count; ++i)
            {
                x[i] = sm->x[i];
            }
            nn_forward(&net, x);
            for (int m = 0; m < out_count; ++m)
            {
                if (!sm->target_mask[m])
                {
                    continue;
                }
                const double d = (double) net.o[m] - (double) sm->y[m];

                sum += d * d;
                count += 1.0;
            }
        }
        const double valid = (count > 0.0) ? sum / count : 0.0;
        if (valid < best_valid)
        {
            best_valid = valid;
            best_epoch = epoch;
            memcpy(best_w, net.l1.w, sizeof(float) * (size_t) (hidden * in_count));
            memcpy(best_w + hidden * in_count, net.l2.w,
                   sizeof(float) * (size_t) (hidden * hidden));
            memcpy(best_w + hidden * in_count + hidden * hidden, net.l3.w,
                   sizeof(float) * (size_t) (out_count * hidden));
            memcpy(best_b, net.l1.b, sizeof(float) * (size_t) hidden);
            memcpy(best_b + hidden, net.l2.b, sizeof(float) * (size_t) hidden);
            memcpy(best_b + hidden * 2, net.l3.b, sizeof(float) * (size_t) out_count);
        }
        if (epoch % 10 == 0 || epoch == epochs - 1)
        {
            printf("  epoch %2d: valid MSE (norm) = %.5f\n", epoch, valid);
        }
    }
    printf("train_day_model: best epoch %d, valid MSE (norm) = %.5f\n", best_epoch, best_valid);

    memcpy(net.l1.w, best_w, sizeof(float) * (size_t) (hidden * in_count));
    memcpy(net.l2.w, best_w + hidden * in_count, sizeof(float) * (size_t) (hidden * hidden));
    memcpy(net.l3.w, best_w + hidden * in_count + hidden * hidden,
           sizeof(float) * (size_t) (out_count * hidden));
    memcpy(net.l1.b, best_b, sizeof(float) * (size_t) hidden);
    memcpy(net.l2.b, best_b + hidden, sizeof(float) * (size_t) hidden);
    memcpy(net.l3.b, best_b + hidden * 2, sizeof(float) * (size_t) out_count);

    /* Отчёт: сеть против тривиального «завтра равно сегодня», в настоящих единицах. */
    FILE *rep = fopen(report_path, "wb");
    if (!rep)
    {
        fprintf(stderr, "train_day_model: cannot write %s\n", report_path);
        return 1;
    }
    fprintf(rep, "indicator,n_valid,rmse_model,rmse_baseline,r2_model,sd_target\n");

    for (int m = 0; m < out_count; ++m)
    {
        double se_model = 0.0, se_base = 0.0, se_tot = 0.0;
        double mean_target = 0.0;
        int    n = 0;
        for (int s = 0; s < g_sample_count; ++s)
        {
            if (is_train[s] || !g_samples[s].target_mask[m])
            {
                continue;
            }
            const sample_t *sm = &g_samples[s];

            for (int i = 0; i < in_count; ++i)
            {
                x[i] = sm->x[i];
            }
            nn_forward(&net, x);
            const double today_value = (double) sm->x[m] * sd[m] + mean[m];
            double       pred;
            double       truth;
            if (delta_mode)
            {
                pred  = today_value + (double) net.o[m] * sd[m];
                truth = today_value + (double) sm->y[m] * sd[m];
            }
            else
            {
                pred  = (double) net.o[m] * sd[m] + mean[m];
                truth = (double) sm->y[m] * sd[m] + mean[m];
            }
            const double base = today_value;

            se_model += (pred - truth) * (pred - truth);
            se_base  += (base - truth) * (base - truth);
            mean_target += truth;
            n++;
        }
        mean_target = n ? mean_target / (double) n : 0.0;
        for (int s = 0; s < g_sample_count; ++s)
        {
            if (is_train[s] || !g_samples[s].target_mask[m])
            {
                continue;
            }
            const sample_t *sm = &g_samples[s];
            const double    today_value = (double) sm->x[m] * sd[m] + mean[m];
            const double truth = delta_mode ? (today_value + (double) sm->y[m] * sd[m])
                                            : ((double) sm->y[m] * sd[m] + mean[m]);

            se_tot += (truth - mean_target) * (truth - mean_target);
        }
        const double rmse_model = n ? sqrt(se_model / (double) n) : 0.0;
        const double rmse_base  = n ? sqrt(se_base / (double) n) : 0.0;
        const double r2         = (se_tot > 0.0) ? (1.0 - se_model / se_tot) : 0.0;
        const double sd_target  = n ? sqrt(se_tot / (double) n) : 0.0;

        fprintf(rep, "%s,%d,%.4f,%.4f,%.4f,%.4f\n", g_header[g_indicator[m]], n, rmse_model,
                rmse_base, r2, sd_target);
        printf("  %-12s n=%6d  rmse model=%9.4f  baseline=%9.4f  R2=%6.3f\n",
               g_header[g_indicator[m]], n, rmse_model, rmse_base, r2);
    }
    fclose(rep);

    /* Веса — в виде C-файла: в eva едут данные, а не правила. */
    FILE *w = fopen(weights_path, "wb");
    if (!w)
    {
        fprintf(stderr, "train_day_model: cannot write %s\n", weights_path);
        return 1;
    }
    /* Имена макросов размеров — от префикса символов: eva_body_day_learned_vitals
     * → EVA_BODY_DAY_LEARNED_VITALS. */
    char macro[128];
    {
        size_t len = strlen(prefix);
        if (len >= sizeof(macro))
        {
            len = sizeof(macro) - 1;
        }
        for (size_t i = 0U; i < len; ++i)
        {
            macro[i] = (char) ((prefix[i] >= 'a' && prefix[i] <= 'z') ? prefix[i] - 32 :
                                                                             prefix[i]);
        }
        macro[len] = '\0';
    }
    fprintf(w, "/* Сгенерировано nn/tools/train_day_model.c — веса выученного дня организма.\n");
    fprintf(w, "   Переобучи и перегенерируй: руками файл не правится. */\n\n");
    fprintf(w, "#include <%s.h>\n\n", header_path);
    fprintf(w, "const float %s_mean[%s_OUT] = {", prefix, macro);
    for (int i = 0; i < out_count; ++i)
    {
        fprintf(w, "%.9gf%s", mean[i], (i < out_count - 1) ? ", " : "");
    }
    fprintf(w, "};\n\n");
    fprintf(w, "const float %s_sd[%s_OUT] = {", prefix, macro);
    for (int i = 0; i < out_count; ++i)
    {
        fprintf(w, "%.9gf%s", sd[i], (i < out_count - 1) ? ", " : "");
    }
    fprintf(w, "};\n\n");
    fprintf(w, "const float %s_w1[%s_HIDDEN * %s_IN] = {", prefix, macro, macro);
    for (int i = 0; i < hidden * in_count; ++i)
    {
        fprintf(w, "%.9gf%s", net.l1.w[i], (i + 1 < hidden * in_count) ? ", " : "");
    }
    fprintf(w, "};\n\n");
    fprintf(w, "const float %s_b1[%s_HIDDEN] = {", prefix, macro);
    for (int i = 0; i < hidden; ++i)
    {
        fprintf(w, "%.9gf%s", net.l1.b[i], (i < hidden - 1) ? ", " : "");
    }
    fprintf(w, "};\n\n");
    fprintf(w, "const float %s_w2[%s_HIDDEN * %s_HIDDEN] = {", prefix, macro, macro);
    for (int i = 0; i < hidden * hidden; ++i)
    {
        fprintf(w, "%.9gf%s", net.l2.w[i], (i + 1 < hidden * hidden) ? ", " : "");
    }
    fprintf(w, "};\n\n");
    fprintf(w, "const float %s_b2[%s_HIDDEN] = {", prefix, macro);
    for (int i = 0; i < hidden; ++i)
    {
        fprintf(w, "%.9gf%s", net.l2.b[i], (i < hidden - 1) ? ", " : "");
    }
    fprintf(w, "};\n\n");
    fprintf(w, "const float %s_w3[%s_OUT * %s_HIDDEN] = {", prefix, macro, macro);
    for (int i = 0; i < out_count * hidden; ++i)
    {
        fprintf(w, "%.9gf%s", net.l3.w[i], (i + 1 < out_count * hidden) ? ", " : "");
    }
    fprintf(w, "};\n\n");
    fprintf(w, "const float %s_b3[%s_OUT] = {", prefix, macro);
    for (int i = 0; i < out_count; ++i)
    {
        fprintf(w, "%.9gf%s", net.l3.b[i], (i < out_count - 1) ? ", " : "");
    }
    fprintf(w, "};\n");
    fclose(w);

    /* Проба: предсказанный сдвиг для здорового и для больного состояния.
     * Состояния и сдвиги пишутся в CSV — их сверяет check_eva_day: eva
     * обязана считать то же самое, что выучено здесь. Проба есть и для модели
     * крови (пять показателей VitalDB), и для модели витальных (шесть
     * показателей Sepsis). */
    {
        const char *probe_names[5] = {"hb", "wbc", "plt", "gluc", "cr"};
        int        probe_ok        = (out_count == 5);

        for (int i = 0; probe_ok && i < 5; ++i)
        {
            probe_ok = (strcmp(g_header[g_indicator[i]], probe_names[i]) == 0);
        }
        if (probe_ok)
        {
            const char *states_path =
                (argc > 9) ? argv[9] : "H:/Projects/nn/out/day_probe_states.csv";
            const char *drifts_path =
                (argc > 10) ? argv[10] : "H:/Projects/nn/out/day_probe_drift.csv";
            struct
            {
                const char *label;
                int         age;
                int         male;
                double      value[5];
            } probes[6] = {
                {"healthy_m_25", 25, 1, {145.0, 6.5, 250.0, 5.0, 85.0}},
                {"healthy_f_40", 40, 0, {135.0, 6.0, 250.0, 4.8, 75.0}},
                {"elderly_m_75", 75, 1, {130.0, 6.0, 200.0, 6.0, 90.0}},
                {"anemia", 60, 1, {80.0, 6.0, 250.0, 5.0, 85.0}},
                {"leukocytosis", 60, 1, {130.0, 16.0, 250.0, 5.0, 85.0}},
                {"renal_failure", 60, 1, {130.0, 6.0, 250.0, 5.0, 250.0}},
            };
            FILE *sf = fopen(states_path, "wb");
            FILE *df = fopen(drifts_path, "wb");
            if (!sf || !df)
            {
                fprintf(stderr, "train_day_model: cannot write probe csv\n");
            }
            else
            {
                fprintf(sf, "name,age,male,hgb,wbc,plt,gluc,crea\n");
                fprintf(df, "name,d_hgb,d_wbc,d_plt,d_gluc,d_crea\n");
                printf("train_day_model: проба — предсказанный сдвиг за день:\n");
                for (int p = 0; p < 6; ++p)
                {
                    for (int i = 0; i < in_count; ++i)
                    {
                        x[i] = 0.0f;
                    }
                    for (int m = 0; m < 5; ++m)
                    {
                        x[m]     = (float) ((probes[p].value[m] - mean[m]) / sd[m]);
                        x[5 + m] = 1.0f;
                    }
                    x[out_count * 2]     = (float) probes[p].age / 100.0f;
                    x[out_count * 2 + 1] = (float) probes[p].male;
                    nn_forward(&net, x);

                    fprintf(sf, "%s,%d,%d,%.6f,%.6f,%.6f,%.6f,%.6f\n", probes[p].label,
                            probes[p].age, probes[p].male, probes[p].value[0], probes[p].value[1],
                            probes[p].value[2], probes[p].value[3], probes[p].value[4]);
                    fprintf(df, "%s,%.6f,%.6f,%.6f,%.6f,%.6f\n", probes[p].label,
                            (double) net.o[0] * sd[0], (double) net.o[1] * sd[1],
                            (double) net.o[2] * sd[2], (double) net.o[3] * sd[3],
                            (double) net.o[4] * sd[4]);
                    printf("  %-16s", probes[p].label);
                    for (int m = 0; m < 5; ++m)
                    {
                        printf(" %+.3f", (double) net.o[m] * sd[m]);
                    }
                    printf("\n");
                }
                fclose(sf);
                fclose(df);
                printf("train_day_model: probe written to %s\n", states_path);
            }
        }

        /* Проба витальных: пульс, давление, дыхание, насыщение, температура. */
        const char *vital_names[6] = {"HR", "SBP", "DBP", "Resp", "O2Sat", "Temp"};
        int        vital_ok        = (out_count == 6);

        for (int i = 0; vital_ok && i < 6; ++i)
        {
            vital_ok = (strcmp(g_header[g_indicator[i]], vital_names[i]) == 0);
        }
        if (vital_ok)
        {
            const char *states_path =
                (argc > 10) ? argv[10] : "H:/Projects/nn/out/day_probe_states_vitals.csv";
            const char *drifts_path =
                (argc > 11) ? argv[11] : "H:/Projects/nn/out/day_probe_drift_vitals.csv";
            struct
            {
                const char *label;
                int         age;
                int         male;
                double      value[6];
            } probes[6] = {
                {"healthy_m_25", 25, 1, {65.0, 120.0, 78.0, 14.0, 0.98, 36.6}},
                {"healthy_f_40", 40, 0, {70.0, 115.0, 74.0, 15.0, 0.98, 36.5}},
                {"elderly_m_75", 75, 1, {72.0, 140.0, 82.0, 16.0, 0.97, 36.6}},
                {"tachycardia", 60, 1, {130.0, 150.0, 90.0, 24.0, 0.95, 38.5}},
                {"hypotension", 60, 1, {110.0, 85.0, 50.0, 22.0, 0.92, 35.5}},
                {"hypoxia", 60, 1, {105.0, 110.0, 60.0, 26.0, 0.88, 37.2}},
            };
            FILE *sf = fopen(states_path, "wb");
            FILE *df = fopen(drifts_path, "wb");
            if (!sf || !df)
            {
                fprintf(stderr, "train_day_model: cannot write vitals probe csv\n");
            }
            else
            {
                fprintf(sf, "name,age,male,HR,SBP,DBP,Resp,O2Sat,Temp\n");
                fprintf(df, "name,d_HR,d_SBP,d_DBP,d_Resp,d_O2Sat,d_Temp\n");
                printf("train_day_model: проба витальных — предсказанный сдвиг за день:\n");
                for (int p = 0; p < 6; ++p)
                {
                    for (int i = 0; i < in_count; ++i)
                    {
                        x[i] = 0.0f;
                    }
                    for (int m = 0; m < 6; ++m)
                    {
                        x[m]     = (float) ((probes[p].value[m] - mean[m]) / sd[m]);
                        x[6 + m] = 1.0f;
                    }
                    x[out_count * 2]     = (float) probes[p].age / 100.0f;
                    x[out_count * 2 + 1] = (float) probes[p].male;
                    nn_forward(&net, x);

                    fprintf(sf, "%s,%d,%d,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n", probes[p].label,
                            probes[p].age, probes[p].male, probes[p].value[0], probes[p].value[1],
                            probes[p].value[2], probes[p].value[3], probes[p].value[4],
                            probes[p].value[5]);
                    fprintf(df, "%s,%.6f,%.6f,%.6f,%.6f,%.6f,%.6f\n", probes[p].label,
                            (double) net.o[0] * sd[0], (double) net.o[1] * sd[1],
                            (double) net.o[2] * sd[2], (double) net.o[3] * sd[3],
                            (double) net.o[4] * sd[4], (double) net.o[5] * sd[5]);
                    printf("  %-16s", probes[p].label);
                    for (int m = 0; m < 6; ++m)
                    {
                        printf(" %+.3f", (double) net.o[m] * sd[m]);
                    }
                    printf("\n");
                }
                fclose(sf);
                fclose(df);
                printf("train_day_model: vitals probe written to %s\n", states_path);
            }
        }
    }

    printf("train_day_model: weights written to %s\n", weights_path);
    nn_free(&net);
    free(train_idx);
    free(is_train);
    free(case_ids);
    free(g_samples);
    free(g_rows);
    return 0;
}
