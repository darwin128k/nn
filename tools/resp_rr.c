/* resp_rr.c - дневная частота дыхания по ремням набора Alsagri (Sci Data 2026).
 *
 * usage: resp_rr <каталог с CSV участников> <out.csv>
 *
 * Вход: CSV, выгруженные xlsx_rows: ID, PZT, RIP, Force, Task, Label.
 * Выход: по участнику и задаче - медиана частоты дыхания по трём ремням.
 *
 * Откуда частота: ремни меряют расширение грудной клетки, то есть дыхание
 * напрямую. Сигнал пропускается полосой 0,1-0,5 Гц (вперёд и назад), а внутри
 * окна 30 с частота ищется автокорреляцией. Три ремня считаются независимо:
 * если они сходятся, значит дыхание видно, а не артефакт.
 *
 * Задачи: Normal_Breathing (покой), Speech_Breathing (речь), Controlled_Breathing
 * (принудительное дыхание - не берём), Breathing_While_Walking (ходьба),
 * Spirometry_Test (форсированные пробы - не берём).
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Частота дискретизации, Гц. */
#define FS 10.0

/** @brief Окно, с. */
#define WINDOW_SEC 30

/** @brief Максимум строк на файл. */
#define MAX_ROWS 40000

/** @brief Максимум окон. */
#define MAX_WINDOWS 200

/** @brief Максимум разных задач. */
#define MAX_TASKS 16

/** @brief Нижняя частота полосы, Гц. */
#define BAND_LOW 0.15

/** @brief Верхняя частота полосы, Гц. */
#define BAND_HIGH 0.6

struct biquad
{
    float b0;
    float b1;
    float b2;
    float a1;
    float a2;
    float x1;
    float x2;
    float y1;
    float y2;
};

static void
biquad_init(struct biquad *f, float f0, float bw)
{
    const float w0 = 2.0f * (float) 3.14159265358979 * f0 / (float) FS;
    const float alpha = (float) sin((double) w0) / (2.0 * (double) (f0 / bw));
    const float a0 = 1.0f + alpha;

    f->b0 = alpha / a0;
    f->b1 = 0.0f;
    f->b2 = -alpha / a0;
    f->a1 = (-2.0f * (float) cos((double) w0)) / a0;
    f->a2 = (1.0f - alpha) / a0;
    f->x1 = 0.0f;
    f->x2 = 0.0f;
    f->y1 = 0.0f;
    f->y2 = 0.0f;
}

static float
biquad_step(struct biquad *f, float x)
{
    const float y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;

    f->x2 = f->x1;
    f->x1 = x;
    f->y2 = f->y1;
    f->y1 = y;
    return y;
}

/**
 * @brief Частота дыхания в окне по автокорреляции.
 */
static float
window_rr(const float *signal, int n)
{
    const int lag_min = (int) (FS * 60.0 / 40.0);
    const int lag_max = (int) (FS * 60.0 / 8.0);
    float     mean = 0.0f;
    float     best = -2.0f;
    int       best_lag = lag_min;

    for (int i = 0; i < n; ++i)
    {
        mean += signal[i];
    }
    mean /= (float) n;

    for (int lag = lag_min; lag <= lag_max; ++lag)
    {
        float sum = 0.0f;
        float e1 = 0.0f;
        float e2 = 0.0f;

        for (int i = 0; i + lag < n; ++i)
        {
            const float a = signal[i] - mean;
            const float b = signal[i + lag] - mean;

            sum += a * b;
            e1 += a * a;
            e2 += b * b;
        }
        if (e1 > 0.0f && e2 > 0.0f)
        {
            const float r = sum / sqrtf(e1 * e2);

            if (r > best)
            {
                best = r;
                best_lag = lag;
            }
        }
    }
    return 60.0f * FS / (float) best_lag;
}

static float
median(const float *values, int count)
{
    float sorted[MAX_WINDOWS];

    if (count <= 0)
    {
        return 0.0f;
    }
    if (count > MAX_WINDOWS)
    {
        count = MAX_WINDOWS;
    }
    memcpy(sorted, values, sizeof(float) * (size_t) count);
    for (int i = 1; i < count; ++i)
    {
        const float value = sorted[i];
        int         at = i;

        while (at > 0 && sorted[at - 1] > value)
        {
            sorted[at] = sorted[at - 1];
            --at;
        }
        sorted[at] = value;
    }
    if ((count % 2) == 1)
    {
        return sorted[count / 2];
    }
    return 0.5f * (sorted[count / 2 - 1] + sorted[count / 2]);
}

static int
split_line(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *cursor = line;

    while (count < max_fields)
    {
        char *comma = strchr(cursor, ',');

        fields[count++] = cursor;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        cursor = comma + 1;
    }
    return count;
}

/**
 * @brief Снять кавычки с поля CSV.
 */
static void
unquote(char *value)
{
    size_t len = strlen(value);

    if ((len >= 2U) && (value[0] == '"') && (value[len - 1U] == '"'))
    {
        memmove(value, value + 1, len - 2U);
        value[len - 2U] = 0;
    }
}

int
main(int argc, char **argv)
{
    char  path[1024];
    char  line[1024];
    FILE *dir_list;
    FILE *out;
    char  names[256][64];
    int   name_count = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: resp_rr <каталог CSV> <out.csv>\n");
        return 1;
    }
    snprintf(path, sizeof(path), "%s/list.txt", argv[1]);
    dir_list = fopen(path, "rb");
    if (dir_list == NULL)
    {
        fprintf(stderr, "resp_rr: нет списка %s\n", path);
        return 1;
    }
    while ((fgets(line, sizeof(line), dir_list) != NULL) && (name_count < 256))
    {
        size_t len = strlen(line);

        while ((len > 0U) && ((line[len - 1U] == '\n') || (line[len - 1U] == '\r')))
        {
            line[--len] = 0;
        }
        if (len > 0U)
        {
            snprintf(names[name_count], sizeof(names[0]), "%s", line);
            ++name_count;
        }
    }
    fclose(dir_list);

    out = fopen(argv[2], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "resp_rr: не могу создать %s\n", argv[2]);
        return 1;
    }
    fprintf(out, "participant,task,rows,rr_rip,rr_pzt,rr_force\n");

    for (int f = 0; f < name_count; ++f)
    {
        static float rip[MAX_ROWS];
        static float pzt[MAX_ROWS];
        static float force[MAX_ROWS];
        static char  task[MAX_ROWS][32];
        static char  id[64];
        int          count = 0;

        snprintf(path, sizeof(path), "%s/%s", argv[1], names[f]);
        {
            FILE *in = fopen(path, "rb");

            if (in == NULL)
            {
                continue;
            }
            if (fgets(line, sizeof(line), in) != NULL)
            {
                /* шапка */
            }
            while (fgets(line, sizeof(line), in) != NULL && count < MAX_ROWS)
            {
                char *fields[8];
                int   n = split_line(line, fields, 8);

                if (n < 5)
                {
                    continue;
                }
                if (count == 0)
                {
                    unquote(fields[0]);
                    snprintf(id, sizeof(id), "%s", fields[0]);
                }
                unquote(fields[4]);
                snprintf(task[count], sizeof(task[0]), "%s", fields[4]);
                rip[count] = (float) atof(fields[2]);
                pzt[count] = (float) atof(fields[1]);
                force[count] = (float) atof(fields[3]);
                ++count;
            }
            fclose(in);
        }
        if (count <= 0)
        {
            continue;
        }

        /* Данные идут подряд по задачам, поэтому режем файл на отрезки. */
        for (int i = 0; i < count;)
        {
            int   j = i;
            float rr_rip[MAX_WINDOWS];
            float rr_pzt[MAX_WINDOWS];
            float rr_force[MAX_WINDOWS];
            int   n_rip = 0;
            int   n_pzt = 0;
            int   n_force = 0;

            while ((j < count) && (strcmp(task[j], task[i]) == 0))
            {
                ++j;
            }

            for (int s = 0; s < 3; ++s)
            {
                const float *source = (s == 0) ? rip : ((s == 1) ? pzt : force);
                float       *values = (s == 0) ? rr_rip : ((s == 1) ? rr_pzt : rr_force);
                int         *counter = (s == 0) ? &n_rip : ((s == 1) ? &n_pzt : &n_force);
                static float filtered[MAX_ROWS];
                struct biquad biquad;

                biquad_init(&biquad, (float) sqrt((double) BAND_LOW * (double) BAND_HIGH),
                            BAND_HIGH - BAND_LOW);
                for (int k = i; k < j; ++k)
                {
                    filtered[k] = biquad_step(&biquad, source[k]);
                }
                biquad_init(&biquad, (float) sqrt((double) BAND_LOW * (double) BAND_HIGH),
                            BAND_HIGH - BAND_LOW);
                for (int k = j - 1; k >= i; --k)
                {
                    filtered[k] = biquad_step(&biquad, filtered[k]);
                }
                for (int start = i; start + WINDOW_SEC * (int) FS <= j; start += WINDOW_SEC * (int) FS)
                {
                    if (*counter < MAX_WINDOWS)
                    {
                        values[(*counter)++] = window_rr(&filtered[start], WINDOW_SEC * (int) FS);
                    }
                }
            }

            fprintf(out, "%s,%s,%d,%.3f,%.3f,%.3f\n", id, task[i], j - i, median(rr_rip, n_rip),
                    median(rr_pzt, n_pzt), median(rr_force, n_force));
            i = j;
        }
    }
    fclose(out);
    return 0;
}
