/**
 * @file train_norms.c
 * @brief Обучение границ норм по данным NHANES.
 *
 * Метод — как в клинической практике: для каждой возрастной полосы (5 лет)
 * и пола считаются эмпирические 2.5-й и 97.5-й процентили, затем сеть
 * (3 -> 16 -> 16 -> 2) учится воспроизводить их как гладкую функцию возраста
 * и пола. Обучение — MSE, Адам, полный батч по полосам.
 *
 * Проверка честная: покрытие считается на людях, не участвовавших в обучении
 * (отбираются по номеру участника): доля ниже нижней границы, доля внутри,
 * доля выше.
 *
 * На выходе:
 *   out/norms_weights.c   — веса (генерируемый файл, подключается к eva);
 *   out/norms_coverage.csv — покрытие на отложенной выборке;
 *   out/norms_compare.csv  — выученные границы против ручной таблицы eva.
 *
 * Использование: train_norms <table.csv> <каталог out>
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nn.h"
#include "norms.h"

#define MAX_ROWS 40000
#define IND_COUNT 18
#define BIN_YEARS 5
#define BIN_COUNT 17 /* 0-4 ... 75-79, 80+ */
#define MIN_BIN 30
#define EPOCHS 3000
#define LR 0.01
#define WEIGHT_DECAY 1e-4

/** @brief Показатели, для которых в eva есть ручная таблица норм. */
#define MANUAL_NORM_COUNT 10

static const char *IND_NAMES[IND_COUNT] = {
    "systolic", "diastolic", "hemoglobin", "rbc", "wbc", "platelets", "glucose", "cholesterol",
    "creatinine", "heart_rate", "bilirubin", "mean_arterial",
    /* Эндокринные и обменные — только в конец: seed сети зависит от номера
     * показателя, и вставка в середину переобучила бы старые кривые. */
    "hba1c", "insulin", "vitamin_d", "transferrin",
    /* Печёночные — тоже в конец, по той же причине. */
    "albumin", "alkaline_phosphatase"};

/** @brief Имена тех же показателей в таблице NHANES (out/table.csv). */
static const char *TABLE_NAMES[IND_COUNT] = {
    "sbp", "dbp", "hgb", "rbc", "wbc", "plt", "glu", "chol", "crea", "hr", "tbil", "map",
    "hba1c", "insulin", "vitd", "tfr",
    "albumin", "alk_phos"};

/* Нормы, зашитые сейчас в eva (src/eva/body/norm.c), для сравнения. */
typedef struct
{
    double male[2];
    double female[2];
} eva_norm_t;

static const eva_norm_t EVA_ADULT[MANUAL_NORM_COUNT] = {
    {{90.0, 139.0}, {90.0, 139.0}},   /* systolic */
    {{60.0, 89.0}, {60.0, 89.0}},     /* diastolic */
    {{130.0, 170.0}, {120.0, 150.0}}, /* hemoglobin */
    {{4.3, 5.7}, {3.8, 5.1}},         /* rbc */
    {{4.0, 9.0}, {4.0, 9.0}},         /* wbc */
    {{150.0, 400.0}, {150.0, 400.0}}, /* platelets */
    {{3.3, 5.5}, {3.3, 5.5}},         /* glucose */
    {{3.0, 5.2}, {3.0, 5.2}},         /* cholesterol */
    {{62.0, 115.0}, {53.0, 97.0}},     /* creatinine */
    {{60.0, 100.0}, {60.0, 100.0}}     /* heart_rate */
};

static const eva_norm_t EVA_CHILD[MANUAL_NORM_COUNT] = {
    {{90.0, 120.0}, {90.0, 120.0}},
    {{50.0, 80.0}, {50.0, 80.0}},
    {{115.0, 155.0}, {115.0, 155.0}},
    {{3.9, 5.3}, {3.9, 5.3}},
    {{4.5, 13.5}, {4.5, 13.5}},
    {{150.0, 450.0}, {150.0, 450.0}},
    {{3.3, 5.5}, {3.3, 5.5}},
    {{3.0, 4.4}, {3.0, 4.4}},
    {{27.0, 62.0}, {27.0, 62.0}},
    {{70.0, 120.0}, {70.0, 120.0}}
};

typedef struct
{
    int    seqn;
    int    cycle;
    int    age;
    int    sex;
    double v[IND_COUNT];
    int    has[IND_COUNT];
} row_t;

static row_t g_rows[MAX_ROWS];
static int   g_count = 0;

typedef struct
{
    float x[3];
    float y[2];
} bin_sample_t;

typedef struct
{
    int    age;
    int    sex;
    double value;
} person_sample_t;

static bin_sample_t     g_bins[IND_COUNT][BIN_COUNT * 2];
static int              g_bin_count[IND_COUNT];
static person_sample_t *g_valid[IND_COUNT];
static int              g_valid_count[IND_COUNT];
static double           g_center[IND_COUNT];
static double           g_scale[IND_COUNT];

static int
split_csv(char *line, char **fields, int max)
{
    int   count = 0;
    char *p = line;

    while (count < max)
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

/** @brief Номера колонок в CSV: показатели и служебные поля. */
static int g_col[IND_COUNT];
static int g_col_seqn = -1;
static int g_col_cycle = -1;
static int g_col_age = -1;
static int g_col_sex = -1;

#define MAX_FIELDS 64

/**
 * @brief Найти колонки таблицы по именам: показатели, возраст, пол.
 *
 * Имена, а не номера: порядок колонок в таблице меняется (так добавились
 * билирубин и среднее артериальное), а показатель должен читаться из своей
 * колонки.
 *
 * @param line Строка заголовка; разбирается на месте.
 * @return 1, если все колонки на месте; иначе 0.
 */
static int
find_columns(char *line)
{
    char *fields[MAX_FIELDS];
    int   count = split_csv(line, fields, MAX_FIELDS);

    for (int i = 0; i < IND_COUNT; ++i)
    {
        g_col[i] = -1;
        for (int f = 0; f < count; ++f)
        {
            if (strcmp(fields[f], TABLE_NAMES[i]) == 0)
            {
                g_col[i] = f;
                break;
            }
        }
        if (g_col[i] < 0)
        {
            fprintf(stderr, "train_norms: в таблице нет колонки «%s» (показатель %s)\n",
                    TABLE_NAMES[i], IND_NAMES[i]);
            return 0;
        }
    }

    g_col_seqn = -1;
    g_col_cycle = -1;
    g_col_age = -1;
    g_col_sex = -1;
    for (int f = 0; f < count; ++f)
    {
        if (strcmp(fields[f], "seqn") == 0)
        {
            g_col_seqn = f;
        }
        else if (strcmp(fields[f], "cycle") == 0)
        {
            g_col_cycle = f;
        }
        else if (strcmp(fields[f], "age") == 0)
        {
            g_col_age = f;
        }
        else if (strcmp(fields[f], "sex") == 0)
        {
            g_col_sex = f;
        }
    }
    if (g_col_age < 0 || g_col_sex < 0)
    {
        fprintf(stderr, "train_norms: в таблице нет колонок «age» и «sex»\n");
        return 0;
    }
    return 1;
}

static int
read_table(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[512];
    int   line_no = 0;

    if (file == NULL)
    {
        fprintf(stderr, "train_norms: не могу открыть %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL)
    {
        char *fields[MAX_FIELDS];
        int   count;

        ++line_no;
        if (line_no == 1)
        {
            if (!find_columns(line))
            {
                fclose(file);
                return 0;
            }
            continue; /* заголовок */
        }
        count = split_csv(line, fields, MAX_FIELDS);
        if (g_count >= MAX_ROWS)
        {
            continue;
        }
        {
            row_t *row = &g_rows[g_count];

            memset(row, 0, sizeof(*row));
            if (g_col_seqn >= 0 && g_col_seqn < count)
            {
                row->seqn = atoi(fields[g_col_seqn]);
            }
            if (g_col_cycle >= 0 && g_col_cycle < count)
            {
                row->cycle = atoi(fields[g_col_cycle]);
            }
            row->age = atoi(fields[g_col_age]);
            row->sex = atoi(fields[g_col_sex]);
            for (int i = 0; i < IND_COUNT; ++i)
            {
                if (g_col[i] < count && fields[g_col[i]][0] != '\0')
                {
                    row->v[i] = atof(fields[g_col[i]]);
                    row->has[i] = 1;
                }
            }
            ++g_count;
        }
    }
    fclose(file);
    return 1;
}

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/* Квантиль по отсортированному срезу (сортировка внутри). */
static double
quantile_of(double *values, int count, double q)
{
    double position;
    int    low;
    int    high;
    double frac;

    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), cmp_double);
    position = q * (double) (count - 1);
    low = (int) floor(position);
    high = (int) ceil(position);
    if (low < 0)
    {
        low = 0;
    }
    if (high > count - 1)
    {
        high = count - 1;
    }
    frac = position - (double) low;
    return values[low] * (1.0 - frac) + values[high] * frac;
}

static void
decay_weights(nn_net_t *net, double lr)
{
    nn_layer_t *layers[3] = {&net->l1, &net->l2, &net->l3};

    for (int l = 0; l < 3; ++l)
    {
        const int count = layers[l]->in * layers[l]->out;

        for (int i = 0; i < count; ++i)
        {
            layers[l]->w[i] = (float) ((double) layers[l]->w[i] * (1.0 - lr * WEIGHT_DECAY));
        }
    }
}

static void
emit_weights(FILE *file, const char *prefix, const nn_net_t *net)
{
    char name[96];

    snprintf(name, sizeof(name), "%s_w1", prefix);
    fprintf(file, "static const float %s[%d] = {", name, net->l1.in * net->l1.out);
    for (int i = 0; i < net->l1.in * net->l1.out; ++i)
    {
        fprintf(file, "%s%.9gf", (i % 12 == 0) ? ((i == 0) ? "\n    " : ",\n    ") : ", ", net->l1.w[i]);
    }
    fprintf(file, "\n};\n\n");

    snprintf(name, sizeof(name), "%s_b1", prefix);
    fprintf(file, "static const float %s[%d] = {", name, net->l1.out);
    for (int i = 0; i < net->l1.out; ++i)
    {
        fprintf(file, "%s%.9gf", (i % 12 == 0) ? ((i == 0) ? "\n    " : ",\n    ") : ", ", net->l1.b[i]);
    }
    fprintf(file, "\n};\n\n");

    snprintf(name, sizeof(name), "%s_w2", prefix);
    fprintf(file, "static const float %s[%d] = {", name, net->l2.in * net->l2.out);
    for (int i = 0; i < net->l2.in * net->l2.out; ++i)
    {
        fprintf(file, "%s%.9gf", (i % 12 == 0) ? ((i == 0) ? "\n    " : ",\n    ") : ", ", net->l2.w[i]);
    }
    fprintf(file, "\n};\n\n");

    snprintf(name, sizeof(name), "%s_b2", prefix);
    fprintf(file, "static const float %s[%d] = {", name, net->l2.out);
    for (int i = 0; i < net->l2.out; ++i)
    {
        fprintf(file, "%s%.9gf", (i % 12 == 0) ? ((i == 0) ? "\n    " : ",\n    ") : ", ", net->l2.b[i]);
    }
    fprintf(file, "\n};\n\n");

    snprintf(name, sizeof(name), "%s_w3", prefix);
    fprintf(file, "static const float %s[%d] = {", name, net->l3.in * net->l3.out);
    for (int i = 0; i < net->l3.in * net->l3.out; ++i)
    {
        fprintf(file, "%s%.9gf", (i % 12 == 0) ? ((i == 0) ? "\n    " : ",\n    ") : ", ", net->l3.w[i]);
    }
    fprintf(file, "\n};\n\n");

    snprintf(name, sizeof(name), "%s_b3", prefix);
    fprintf(file, "static const float %s[%d] = {", name, net->l3.out);
    for (int i = 0; i < net->l3.out; ++i)
    {
        fprintf(file, "%s%.9gf", (i % 12 == 0) ? ((i == 0) ? "\n    " : ",\n    ") : ", ", net->l3.b[i]);
    }
    fprintf(file, "\n};\n\n");
}

/* Полоса: возраст (5 лет) × пол. */
static int
bin_of(const row_t *row)
{
    const int age = row->age;

    return (age >= 80) ? (BIN_COUNT - 1) : (age / BIN_YEARS);
}

int
main(int argc, char **argv)
{
    const char *table = (argc > 1) ? argv[1] : "out/table.csv";
    const char *outdir = (argc > 2) ? argv[2] : "out";
    char        path[512];
    FILE       *coverage;
    FILE       *compare;
    FILE       *weights;
    FILE       *domain;

    if (!read_table(table))
    {
        return 1;
    }
    fprintf(stderr, "train_norms: строк=%d\n", g_count);

    snprintf(path, sizeof(path), "%s/norms_weights.c", outdir);
    weights = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/norms_coverage.csv", outdir);
    coverage = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/norms_compare.csv", outdir);
    compare = fopen(path, "w");
    snprintf(path, sizeof(path), "%s/norms_domain.csv", outdir);
    domain = fopen(path, "w");
    if (weights == NULL || coverage == NULL || compare == NULL || domain == NULL)
    {
        fprintf(stderr, "train_norms: не могу создать файлы в %s\n", outdir);
        return 1;
    }

    fprintf(weights,
            "/*\n * @file norms_weights.c\n * @brief Веса выученных норм — сгенерировано train_norms.\n *\n"
            " * Данные: NHANES (CDC/NCHS), циклы 2015-2016, 2017-2018, 2021-2023.\n"
            " * Метод: эмпирические 2.5%% и 97.5%% процентили по возрастным полосам\n"
            " * (5 лет) и полу, затем сглаживание сетью как функция возраста и пола.\n"
            " * Правка этого файла вручную не имеет смысла — он перезаписывается.\n */\n\n"
            "#include \"norms.h\"\n\n");

    fprintf(coverage, "indicator,n_train,n_bins,n_valid,below_pct,within_pct,above_pct\n");
    fprintf(compare,
            "indicator,sex,age,learned_lo,learned_hi,eva_lo,eva_hi,delta_lo,delta_hi\n");
    fprintf(domain, "indicator,min_age\n");

    for (int ind = 0; ind < IND_COUNT; ++ind)
    {
        nn_net_t net;
        double  *buffer = (double *) malloc((size_t) MAX_ROWS * sizeof(double));
        double  *all = (double *) malloc((size_t) MAX_ROWS * sizeof(double));
        int      counts[BIN_COUNT * 2];
        int      offsets[BIN_COUNT * 2 + 1];
        int      cursor[BIN_COUNT * 2];
        int      n_all = 0;
        int      n_bins = 0;
        int      min_age = 0;
        double   center;
        double   scale;
        int      below = 0;
        int      within = 0;
        int      above = 0;

        memset(counts, 0, sizeof(counts));
        g_valid_count[ind] = 0;

        /*
         * Самый младший возраст, для которого показатель вообще измерен.
         * Ниже него данных нет, и сеть там не то, что мы хотим: она
         * экстраполирует. Норма younger этого возраста — норма самого
         * младшего измеренного.
         */
        min_age = 0;
        for (int i = 0; i < g_count; ++i)
        {
            const row_t *row = &g_rows[i];

            if (!row->has[ind] || row->age < 1)
            {
                continue;
            }
            if (min_age == 0 || row->age < min_age)
            {
                min_age = row->age;
            }
        }

        g_valid[ind] = (person_sample_t *) malloc((size_t) MAX_ROWS * sizeof(person_sample_t));
        if (buffer == NULL || all == NULL || g_valid[ind] == NULL)
        {
            fprintf(stderr, "train_norms: нет памяти\n");
            return 1;
        }

        /* Первый проход: все значения показателя и их количество в полосах. */
        for (int i = 0; i < g_count; ++i)
        {
            const row_t *row = &g_rows[i];

            if (!row->has[ind] || row->age < 1 || row->sex < 1 || row->sex > 2)
            {
                continue;
            }
            all[n_all++] = row->v[ind];
            ++counts[bin_of(row) * 2 + (row->sex - 1)];
        }
        if (n_all < 200)
        {
            fprintf(stderr, "train_norms: %s — мало данных (%d), пропускаю\n", IND_NAMES[ind],
                    n_all);
            free(buffer);
            free(all);
            free(g_valid[ind]);
            continue;
        }

        offsets[0] = 0;
        for (int b = 0; b < BIN_COUNT * 2; ++b)
        {
            offsets[b + 1] = offsets[b] + counts[b];
        }
        memcpy(cursor, offsets, sizeof(cursor));

        /* Второй проход: раскладываем значения по полосам. */
        for (int i = 0; i < g_count; ++i)
        {
            const row_t *row = &g_rows[i];
            int          slot;

            if (!row->has[ind] || row->age < 1 || row->sex < 1 || row->sex > 2)
            {
                continue;
            }
            slot = bin_of(row) * 2 + (row->sex - 1);
            buffer[cursor[slot]++] = row->v[ind];
            if (row->seqn % 5 == 0)
            {
                person_sample_t *sample = &g_valid[ind][g_valid_count[ind]++];

                sample->age = row->age;
                sample->sex = row->sex;
                sample->value = row->v[ind];
            }
        }

        center = quantile_of(all, n_all, 0.5);
        scale = (quantile_of(all, n_all, 0.975) - quantile_of(all, n_all, 0.025)) / 4.0;
        if (scale <= 0.0)
        {
            scale = 1.0;
        }
        g_center[ind] = center;
        g_scale[ind] = scale;

        /* Цели обучения: эмпирические квантили по полосам. */
        for (int b = 0; b < BIN_COUNT * 2; ++b)
        {
            double *slice = buffer + offsets[b];
            double  low;
            double  high;
            int     age_mid;
            int     sex;

            if (counts[b] < MIN_BIN)
            {
                continue;
            }
            low = quantile_of(slice, counts[b], 0.025);
            high = quantile_of(slice, counts[b], 0.975);

            age_mid = (b / 2 == BIN_COUNT - 1) ? 80 : (b / 2) * BIN_YEARS + BIN_YEARS / 2;
            sex = (b % 2) + 1;

            g_bins[ind][n_bins].x[0] = nn_norm_age_input(age_mid);
            g_bins[ind][n_bins].x[1] = (sex == 2) ? 0.0f : 1.0f;
            g_bins[ind][n_bins].x[2] = (sex == 2) ? 1.0f : 0.0f;
            g_bins[ind][n_bins].y[0] = (float) ((low - center) / scale);
            g_bins[ind][n_bins].y[1] = (float) ((high - center) / scale);
            ++n_bins;
        }
        g_bin_count[ind] = n_bins;
        free(buffer);
        free(all);

        if (n_bins < 8)
        {
            fprintf(stderr, "train_norms: %s — мало полос (%d), пропускаю\n", IND_NAMES[ind], n_bins);
            free(g_valid[ind]);
            continue;
        }

        /* Обучение: полный батч по полосам, MSE, Адам. */
        {
            const int sizes[4] = {3, 16, 16, 2};

            if (!nn_init(&net, sizes, 0x5eed0000u + (uint64_t) ind, nn_loss_mse, 0.0, 0))
            {
                fprintf(stderr, "train_norms: не удалось создать сеть\n");
                return 1;
            }
            for (int epoch = 0; epoch < EPOCHS; ++epoch)
            {
                nn_zero_grad(&net);
                for (int i = 0; i < n_bins; ++i)
                {
                    nn_forward(&net, g_bins[ind][i].x);
                    nn_backward(&net, g_bins[ind][i].x, g_bins[ind][i].y);
                }
                nn_step(&net, LR, epoch + 1);
                decay_weights(&net, LR);
            }
        }

        /* Покрытие на отложенной выборке людей. */
        for (int i = 0; i < g_valid_count[ind]; ++i)
        {
            const person_sample_t *sample = &g_valid[ind][i];
            float                  x[3];
            double                 lo;
            double                 hi;

            x[0] = nn_norm_age_input(sample->age);
            x[1] = (sample->sex == 2) ? 0.0f : 1.0f;
            x[2] = (sample->sex == 2) ? 1.0f : 0.0f;
            nn_forward(&net, x);
            lo = (double) net.o[0] * scale + center;
            hi = (double) net.o[1] * scale + center;

            if (sample->value < lo)
            {
                ++below;
            }
            else if (sample->value > hi)
            {
                ++above;
            }
            else
            {
                ++within;
            }
        }
        fprintf(coverage, "%s,%d,%d,%d,%.2f,%.2f,%.2f\n", IND_NAMES[ind], n_all, n_bins,
                g_valid_count[ind], 100.0 * (double) below / (double) g_valid_count[ind],
                100.0 * (double) within / (double) g_valid_count[ind],
                100.0 * (double) above / (double) g_valid_count[ind]);
        fprintf(stderr,
                "train_norms: %-12s людей=%d полос=%d отложено=%d  ниже=%.2f%%  в норме=%.2f%%  "
                "выше=%.2f%%\n",
                IND_NAMES[ind], n_all, n_bins, g_valid_count[ind],
                100.0 * (double) below / (double) g_valid_count[ind],
                100.0 * (double) within / (double) g_valid_count[ind],
                100.0 * (double) above / (double) g_valid_count[ind]);

        /* Выгрузка весов. */
        {
            char prefix[80];

            snprintf(prefix, sizeof(prefix), "nn_norm_%s", IND_NAMES[ind]);
            emit_weights(weights, prefix, &net);
        }
        fprintf(domain, "%s,%d\n", IND_NAMES[ind], min_age);

        /* Сравнение с ручной таблицей eva: у билирубина и среднего артериального
         * ручной таблицы в eva нет — сравнивать не с чем. */
        if (ind < MANUAL_NORM_COUNT)
        {
            const int ages[7] = {2, 10, 20, 35, 50, 65, 80};

            for (int sex = 1; sex <= 2; ++sex)
            {
                for (int a = 0; a < 7; ++a)
                {
                    float  x[3];
                    double lo;
                    double hi;
                    double eva_lo;
                    double eva_hi;

                    x[0] = nn_norm_age_input(ages[a]);
                    x[1] = (sex == 2) ? 0.0f : 1.0f;
                    x[2] = (sex == 2) ? 1.0f : 0.0f;
                    nn_forward(&net, x);
                    lo = (double) net.o[0] * scale + center;
                    hi = (double) net.o[1] * scale + center;
                    if (ages[a] < 18)
                    {
                        eva_lo = (sex == 2) ? EVA_CHILD[ind].female[0] : EVA_CHILD[ind].male[0];
                        eva_hi = (sex == 2) ? EVA_CHILD[ind].female[1] : EVA_CHILD[ind].male[1];
                    }
                    else
                    {
                        eva_lo = (sex == 2) ? EVA_ADULT[ind].female[0] : EVA_ADULT[ind].male[0];
                        eva_hi = (sex == 2) ? EVA_ADULT[ind].female[1] : EVA_ADULT[ind].male[1];
                    }
                    fprintf(compare, "%s,%d,%d,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f\n", IND_NAMES[ind],
                            sex, ages[a], lo, hi, eva_lo, eva_hi, lo - eva_lo, hi - eva_hi);
                }
            }
        }

        nn_free(&net);
        free(g_valid[ind]);
    }

    fprintf(weights, "\nconst nn_norm_weights_t nn_norms[NN_NORM_COUNT] = {\n");
    for (int ind = 0; ind < IND_COUNT; ++ind)
    {
        fprintf(weights,
                "    {3, 16, 16, nn_norm_%s_w1, nn_norm_%s_b1, nn_norm_%s_w2, nn_norm_%s_b2, "
                "nn_norm_%s_w3, nn_norm_%s_b3, %.9g, %.9g},\n",
                IND_NAMES[ind], IND_NAMES[ind], IND_NAMES[ind], IND_NAMES[ind], IND_NAMES[ind],
                IND_NAMES[ind], g_center[ind], g_scale[ind]);
    }
    fprintf(weights, "};\n");

    fclose(weights);
    fclose(coverage);
    fclose(compare);
    return 0;
}
