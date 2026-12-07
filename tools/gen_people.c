/**
 * @file gen_people.c
 * @brief Генератор человека: показатели по (пол, возраст, рост, вес) из данных.
 *
 * Идея: у каждого реального человека в NHANES есть набор показателей, и эти
 * показатели связаны между собой так, как у живых людей (гемоглобин и
 * эритроциты идут вместе, давление с холестерином — тоже). Чтобы не выдумывать
 * эти связи заново, берём доноров: на ближайших по (возраст, рост, вес) людей
 * того же пола и переносим их показатели целиком. Остаточные корреляции при
 * этом сохраняются по построению — общий скрытый фактор это сам донор.
 *
 * Проверка честная: доноры и запросы разведены по номеру участника
 * (каждый пятый — запрос), поэтому «сосед» никогда не совпадает с самим
 * человеком. Сравниваются средние, разброс, корреляции и покрытие нормой.
 *
 * Использование: gen_people <table.csv> <out/people.csv>
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/norms.h"

/** @brief Показатели в порядке таблицы: sbp, dbp, hgb, rbc, wbc, plt, glu, chol, crea. */
#define IND_COUNT 9
#define MAX_PEOPLE 40000
#define NEIGHBOURS 32

static const char *IND_NAMES[IND_COUNT] = {"sbp", "dbp", "hgb", "rbc", "wbc",
                                           "plt", "glu", "chol", "crea"};

typedef struct
{
    int    seqn;
    int    age;
    int    sex;
    double height;
    double weight;
    double v[IND_COUNT];
    int    has[IND_COUNT];
} person_t;

static person_t g_people[MAX_PEOPLE];
static int      g_count;

typedef struct
{
    double d;
    int    index;
} neighbour_t;

/* Собственный генератор: xorshift64*, как в ядре сети. */
static uint64_t g_state = 0x9E3779B97F4A7C15ull;

static double
rng_next(void)
{
    g_state ^= g_state >> 12;
    g_state ^= g_state << 25;
    g_state ^= g_state >> 27;
    return (double) ((g_state * 2685821657736338717ull) >> 11) / 9007199254740992.0;
}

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

static int
read_table(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[512];

    if (file == NULL)
    {
        fprintf(stderr, "gen_people: не могу открыть %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL && g_count < MAX_PEOPLE)
    {
        char     *fields[16];
        int       count;
        person_t *p = &g_people[g_count];

        count = split_csv(line, fields, 16);
        if (count < 16)
        {
            continue;
        }
        memset(p, 0, sizeof(*p));
        p->seqn = atoi(fields[0]);
        p->age = atoi(fields[2]);
        p->sex = atoi(fields[3]);
        if (fields[4][0] != '\0')
        {
            p->height = atof(fields[4]);
        }
        if (fields[5][0] != '\0')
        {
            p->weight = atof(fields[5]);
        }
        for (int i = 0; i < IND_COUNT; ++i)
        {
            if (fields[7 + i][0] != '\0')
            {
                p->v[i] = atof(fields[7 + i]);
                p->has[i] = 1;
            }
        }
        ++g_count;
    }
    fclose(file);
    return 1;
}

/** @brief Полный ли человек: все девять показателей, антропометрия, пол и возраст. */
static int
is_complete(const person_t *p)
{
    if (p->age < 1 || p->sex < 1 || p->sex > 2)
    {
        return 0;
    }
    if (p->height <= 0.0 || p->weight <= 0.0)
    {
        return 0;
    }
    for (int i = 0; i < IND_COUNT; ++i)
    {
        if (!p->has[i])
        {
            return 0;
        }
    }
    return 1;
}

static double
distance_to(const person_t *q, const person_t *d)
{
    const double da = ((double) q->age - (double) d->age) / 10.0;
    const double dh = (q->height - d->height) / 20.0;
    const double dw = (q->weight - d->weight) / 20.0;

    /* Квадрат евклидова расстояния: порядок соседей тот же, а корень не
     * нужен — в eva считать его нечем (кирпич lh за опцией MATH_FPU). */
    return da * da + dh * dh + dw * dw;
}

/** @brief Найти k ближайших доноров того же пола. */
static int
find_neighbours(const person_t *q, const int *donors, int donor_count, neighbour_t *out)
{
    int found = 0;

    for (int i = 0; i < donor_count; ++i)
    {
        const person_t *d = &g_people[donors[i]];
        double          dist;

        if (d->sex != q->sex)
        {
            continue;
        }
        dist = distance_to(q, d);
        if (found < NEIGHBOURS)
        {
            int j = found++;

            while (j > 0 && out[j - 1].d > dist)
            {
                out[j] = out[j - 1];
                --j;
            }
            out[j].d = dist;
            out[j].index = donors[i];
        }
        else if (dist < out[NEIGHBOURS - 1].d)
        {
            int j = NEIGHBOURS - 1;

            while (j > 0 && out[j - 1].d > dist)
            {
                out[j] = out[j - 1];
                --j;
            }
            out[j].d = dist;
            out[j].index = donors[i];
        }
    }
    return found;
}

/** @brief Выбрать донора из соседей: чем ближе, тем вероятнее. */
static int
pick_neighbour(const neighbour_t *near, int count)
{
    double total = 0.0;
    double roll;

    for (int i = 0; i < count; ++i)
    {
        total += 1.0 / (near[i].d + 0.05);
    }
    roll = rng_next() * total;
    for (int i = 0; i < count; ++i)
    {
        roll -= 1.0 / (near[i].d + 0.05);
        if (roll <= 0.0)
        {
            return near[i].index;
        }
    }
    return near[count - 1].index;
}

static double
mean_of(const double *values, int count)
{
    double sum = 0.0;

    for (int i = 0; i < count; ++i)
    {
        sum += values[i];
    }
    return (count > 0) ? sum / (double) count : 0.0;
}

static double
sd_of(const double *values, int count, double mean)
{
    double sum = 0.0;

    for (int i = 0; i < count; ++i)
    {
        const double d = values[i] - mean;

        sum += d * d;
    }
    return (count > 0) ? sqrt(sum / (double) count) : 0.0;
}

/** @brief Пирсонова корреляция двух рядов. */
static double
correlation(const double *a, const double *b, int count)
{
    const double ma = mean_of(a, count);
    const double mb = mean_of(b, count);
    double       num = 0.0;
    double       da = 0.0;
    double       db = 0.0;

    for (int i = 0; i < count; ++i)
    {
        num += (a[i] - ma) * (b[i] - mb);
        da += (a[i] - ma) * (a[i] - ma);
        db += (b[i] - mb) * (b[i] - mb);
    }
    if (da <= 0.0 || db <= 0.0)
    {
        return 0.0;
    }
    return num / sqrt(da * db);
}

int
main(int argc, char **argv)
{
    const char  *path_table = (argc > 1) ? argv[1] : "out/table.csv";
    const char  *path_out = (argc > 2) ? argv[2] : "out/people.csv";
    const int    repeat = (argc > 3) ? atoi(argv[3]) : 1;
    FILE        *file;
    int          donors[MAX_PEOPLE];
    int          donor_count = 0;
    int          g_query_index[MAX_PEOPLE];
    int          queries = 0;
    double      *gen[IND_COUNT];
    double      *ref[IND_COUNT];
    int          inside_gen = 0;
    int          inside_real = 0;

    if (!read_table(path_table))
    {
        return 1;
    }
    for (int i = 0; i < IND_COUNT; ++i)
    {
        gen[i] = (double *) malloc((size_t) MAX_PEOPLE * sizeof(double));
        ref[i] = (double *) malloc((size_t) MAX_PEOPLE * sizeof(double));
        if (gen[i] == NULL || ref[i] == NULL)
        {
            fprintf(stderr, "gen_people: нет памяти\n");
            return 1;
        }
    }

    /* Доноры и запросы разведены по номеру участника. */
    for (int i = 0; i < g_count; ++i)
    {
        if (is_complete(&g_people[i]) && (g_people[i].seqn % 5) != 0)
        {
            donors[donor_count++] = i;
        }
    }
    fprintf(stderr, "gen_people: людей=%d, доноров=%d\n", g_count, donor_count);
    for (int i = 0; i < donor_count; ++i)
    {
        for (int k = 0; k < IND_COUNT; ++k)
        {
            ref[k][i] = g_people[donors[i]].v[k];
        }
    }

    file = fopen(path_out, "w");
    if (file == NULL)
    {
        fprintf(stderr, "gen_people: не могу создать %s\n", path_out);
        return 1;
    }
    {
        int *picks = (int *) calloc((size_t) g_count, sizeof(int));

        if (picks == NULL)
        {
            fprintf(stderr, "gen_people: нет памяти\n");
            return 1;
        }
        fprintf(file, "seqn,sex,age,height,weight");
        for (int i = 0; i < IND_COUNT; ++i)
        {
            fprintf(file, ",gen_%s,real_%s", IND_NAMES[i], IND_NAMES[i]);
        }
        fprintf(file, "\n");

        for (int i = 0; i < g_count; ++i)
        {
            const person_t *q = &g_people[i];
            neighbour_t     near[NEIGHBOURS];
            int             count;
            int             pick;
            const person_t *d;

            if (!is_complete(q) || (q->seqn % 5) != 0)
            {
                continue;
            }
            count = find_neighbours(q, donors, donor_count, near);
            if (count == 0)
            {
                continue;
            }
            for (int r = 0; r < repeat; ++r)
            {
                pick = pick_neighbour(near, count);
                d = &g_people[pick];
                ++picks[pick];

                fprintf(file, "%d,%d,%d,%.4f,%.4f", q->seqn, q->sex, q->age, q->height, q->weight);
                for (int k = 0; k < IND_COUNT; ++k)
                {
                    fprintf(file, ",%.4f,%.4f", d->v[k], q->v[k]);
                    gen[k][queries] = d->v[k];
                }
                fprintf(file, "\n");
                g_query_index[queries] = i;
                ++queries;
            }
        }
        fclose(file);

        /* Диагностика: один донор может выпадать много раз, а тяжёлый хвост
         * (лейкоцитоз, почечная недостаточность) от этого раздувается. */
        {
            int top_index = -1;
            int top_count = 0;
            int over_30 = 0;

            for (int i = 0; i < g_count; ++i)
            {
                if (picks[i] > top_count)
                {
                    top_count = picks[i];
                    top_index = i;
                }
            }
            for (int i = 0; i < queries; ++i)
            {
                if (gen[4][i] > 30.0)
                {
                    ++over_30;
                }
            }
            fprintf(stderr, "gen_people: самый частый донор выбран %d раз (seqn %d, wbc %.1f), "
                            "у сгенерированных wbc > 30: %d из %d\n",
                    top_count, (top_index >= 0) ? g_people[top_index].seqn : 0,
                    (top_index >= 0) ? g_people[top_index].v[4] : 0.0, over_30, queries);
        }
        free(picks);
    }
    fprintf(stderr, "gen_people: сгенерировано %d человек → %s\n", queries, path_out);

    /* Средние и разброс: эталон — реальные люди (доноры), а не запросы.
     * Запросы — это те же люди, но из другой выборки, и в ней просто реже
     * встречаются редкие случаи (лейкоцитоз, почечная недостаточность):
     * сравнивать генерацию с ними означало бы сравнивать шум. */
    fprintf(stderr, "\n%-8s %18s %18s %10s %8s\n", "показатель", "среднее (реал/генера)",
            "разброс (реал/генера)", "ошибка", "sd- отношение");
    for (int k = 0; k < IND_COUNT; ++k)
    {
        const double mr = mean_of(ref[k], donor_count);
        const double mg = mean_of(gen[k], queries);
        const double sr = sd_of(ref[k], donor_count, mr);
        const double sg = sd_of(gen[k], queries, mg);
        const double err = fabs(mr - mg);

        fprintf(stderr, "%-8s %8.3f/%-8.3f %8.3f/%-8.3f %8.3f %10.3f\n", IND_NAMES[k], mr, mg, sr, sg,
                err, (sr > 0.0) ? sg / sr : 0.0);
    }

    /* Корреляции: настоящие против сгенерированных. */
    fprintf(stderr, "\nкорреляции (реал → генерация), максимальная ошибка по 36 парам:\n");
    {
        double worst = 0.0;
        char   worst_name[64] = "";

        for (int a = 0; a < IND_COUNT; ++a)
        {
            for (int b = a + 1; b < IND_COUNT; ++b)
            {
                const double cr = correlation(ref[a], ref[b], donor_count);
                const double cg = correlation(gen[a], gen[b], queries);
                const double err = fabs(cr - cg);

                if (err > worst)
                {
                    worst = err;
                    snprintf(worst_name, sizeof(worst_name), "%s-%s", IND_NAMES[a], IND_NAMES[b]);
                }
            }
        }
        fprintf(stderr, "  худшая пара: %s, ошибка %.4f\n", worst_name, worst);
    }

    /* Покрытие нормой: у реальных людей и у сгенерированных, каждое по своему
     * возрасту и полу. */
    fprintf(stderr, "\nпокрытие нормой (по своему возрасту и полу):\n");
    for (int k = 0; k < IND_COUNT; ++k)
    {
        inside_gen = 0;
        inside_real = 0;
        for (int i = 0; i < donor_count; ++i)
        {
            float       lo = 0.0f;
            float       hi = 0.0f;
            const int   index = donors[i];

            nn_norms_get(k, g_people[index].sex, (float) g_people[index].age, &lo, &hi);
            if (ref[k][i] >= (double) lo && ref[k][i] <= (double) hi)
            {
                ++inside_real;
            }
        }
        for (int i = 0; i < queries; ++i)
        {
            float     lo = 0.0f;
            float     hi = 0.0f;
            const int index = g_query_index[i];

            nn_norms_get(k, g_people[index].sex, (float) g_people[index].age, &lo, &hi);
            if (gen[k][i] >= (double) lo && gen[k][i] <= (double) hi)
            {
                ++inside_gen;
            }
        }
        fprintf(stderr, "  %-8s в норме: реал %.1f%%, генерация %.1f%%\n", IND_NAMES[k],
                100.0 * (double) inside_real / (double) donor_count,
                100.0 * (double) inside_gen / (double) queries);
    }

    for (int k = 0; k < IND_COUNT; ++k)
    {
        free(gen[k]);
        free(ref[k]);
    }
    return 0;
}
