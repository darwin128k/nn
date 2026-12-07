/*
 * sleep_spo2.c - ночное насыщение крови кислородом из полисоннографии Sleep-EDF.
 *
 * usage: sleep_spo2 <out.csv> <file.edf> [...]
 *
 * В записи Sleep-EDF канал насыщения назван "SaO2" (или "SpO2"). Берём его
 * значения за всю ночь и отдельно за ночное окно 01:00-04:59 - так же, как
 * в Apple Heart & Movement Study, где ночное насыщение определено именно этим
 * окном, чтобы числа можно было сравнивать.
 *
 * На выходе CSV: файл, возраст, пол, число замеров за ночь, медиана и среднее
 * за всю ночь, то же самое по окну 01:00-04:59.
 *
 * Шкала сигнала берётся из шапки EDF, как в build_sleep_states. Значения, у которых
 * нет физического смысла (вне 50-100 % при дыхании воздухом), считаются
 * непригодными и не идут в статистику: так чинится испорченный масштаб в шапке.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIGNALS 32
#define FIELD_SIZE 256
#define MAX_VALUES 200000

/*
 * Правдоподобное насыщение: воздух, комнатный воздух, живой человек.
 */
#define SPO2_PLAUSIBLE_MIN 50.0
#define SPO2_PLAUSIBLE_MAX 100.0

typedef struct
{
    char   label[17];
    double phys_min;
    double phys_max;
    int    dig_min;
    int    dig_max;
    int    samples;
} signal_t;

static void
trim(char *s)
{
    size_t n = strlen(s);

    while ((n > 0U) && ((s[n - 1U] == ' ') || (s[n - 1U] == '\t')))
    {
        s[--n] = 0;
    }
}

static void
copy_field(char *dst, const char *bytes, int len)
{
    int n = (len < 16) ? len : 16;

    memcpy(dst, bytes, (size_t) n);
    dst[n] = 0;
    trim(dst);
}

static int
parse_int(const char *bytes, int len)
{
    char buf[64];
    int  n = (len < 63) ? len : 63;

    memcpy(buf, bytes, (size_t) n);
    buf[n] = 0;
    return atoi(buf);
}

static double
parse_double(const char *bytes, int len)
{
    char buf[64];
    int  n = (len < 63) ? len : 63;

    memcpy(buf, bytes, (size_t) n);
    buf[n] = 0;
    return atof(buf);
}

static int
read_header(FILE *f, signal_t *signals, int *n_signals, char *patient, int *start_hour,
            double *record_seconds, int *n_records)
{
    char header[FIELD_SIZE];
    int  n;

    if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
    {
        return 0;
    }
    copy_field(patient, header + 8, 80);
    *start_hour = (header[176] - '0') * 10 + (header[177] - '0');
    if ((*start_hour < 0) || (*start_hour > 23))
    {
        *start_hour = 0;
    }
    *record_seconds = parse_double(header + 244, 8);
    *n_records     = parse_int(header + 236, 8);
    n              = parse_int(header + 252, 4);
    if ((n <= 0) || (n > MAX_SIGNALS))
    {
        return 0;
    }

    {
        char *block = (char *) malloc((size_t) n * FIELD_SIZE);

        if (block == NULL)
        {
            return 0;
        }
        if (fread(block, 1, (size_t) n * FIELD_SIZE, f) != (size_t) n * FIELD_SIZE)
        {
            free(block);
            return 0;
        }
        {
            const int off_label    = 0;
            const int off_transd  = n * 16;
            const int off_unit    = off_transd + n * 80;
            const int off_physmin = off_unit + n * 8;
            const int off_physmax = off_physmin + n * 8;
            const int off_digmin  = off_physmax + n * 8;
            const int off_digmax  = off_digmin + n * 8;
            const int off_prefilt = off_digmax + n * 8;
            const int off_samples = off_prefilt + n * 80;

            for (int i = 0; i < n; ++i)
            {
                signal_t *s = &signals[i];

                copy_field(s->label, block + off_label + 16 * i, 16);
                s->phys_min = parse_double(block + off_physmin + 8 * i, 8);
                s->phys_max = parse_double(block + off_physmax + 8 * i, 8);
                s->dig_min  = parse_int(block + off_digmin + 8 * i, 8);
                s->dig_max  = parse_int(block + off_digmax + 8 * i, 8);
                s->samples  = parse_int(block + off_samples + 8 * i, 8);
            }
        }
        free(block);
    }
    *n_signals = n;
    return 1;
}

static double
to_physical(const signal_t *s, int digital)
{
    const double span = (double) (s->dig_max - s->dig_min);

    if (span == 0.0)
    {
        return s->phys_min;
    }
    return s->phys_min + ((double) digital - (double) s->dig_min) * (s->phys_max - s->phys_min) / span;
}

static int
find_signal(const signal_t *signals, int n, const char *needle)
{
    for (int i = 0; i < n; ++i)
    {
        if (strstr(signals[i].label, needle) != NULL)
        {
            return i;
        }
    }
    return -1;
}

static const char *
base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *back  = strrchr(path, '\\');

    if ((back != NULL) && ((slash == NULL) || (back > slash)))
    {
        slash = back;
    }
    return (slash != NULL) ? slash + 1 : path;
}

static void
parse_patient(const char *patient, int *age, int *male)
{
    const char *p = strstr(patient, "Female");
    const char *q;
    int         a = 0;

    *male = 1;
    if (p != NULL)
    {
        *male = 0;
    }
    p = strchr(patient, '_');
    if (p != NULL)
    {
        q = strpbrk(p, "0123456789");
        if (q != NULL)
        {
            a = atoi(q);
        }
    }
    *age = a;
}

static int
compare_double(const void *a, const void *b)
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
 * @brief Медиана и среднее по массиву значений.
 */
static void
stats(double *values, int count, double *median_out, double *mean_out)
{
    double sum = 0.0;

    *median_out = 0.0;
    *mean_out   = 0.0;
    if (count <= 0)
    {
        return;
    }
    for (int i = 0; i < count; ++i)
    {
        sum += values[i];
    }
    *mean_out = sum / (double) count;
    qsort(values, (size_t) count, sizeof(double), compare_double);
    if ((count % 2) == 1)
    {
        *median_out = values[count / 2];
    }
    else
    {
        *median_out = 0.5 * (values[count / 2 - 1] + values[count / 2]);
    }
}

int
main(int argc, char **argv)
{
    const char *outp;
    FILE       *out;

    if (argc < 3)
    {
        fprintf(stderr, "usage: sleep_spo2 <out.csv> <file.edf> [...]\n");
        return 1;
    }
    outp = argv[1];
    out  = fopen(outp, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "sleep_spo2: не могу открыть %s на запись\n", outp);
        return 1;
    }
    fprintf(out, "file,age,male,nights,n_all,median_all,mean_all,n_window,median_window,mean_window\n");

    for (int a = 2; a < argc; ++a)
    {
        FILE      *f = fopen(argv[a], "rb");
        signal_t  signals[MAX_SIGNALS];
        int        n_signals = 0;
        char       patient[96];
        double     record_seconds = 0.0;
        int        n_records = 0;
        int        start_hour = 0;
        int        spo2_index = -1;
        int       *offsets;
        short     *record;
        int        record_samples;
        double    *all;
        double    *window;
        int        all_n = 0;
        int        window_n = 0;
        int        age = 0;
        int        male = 1;
        double     median_all = 0.0;
        double     mean_all = 0.0;
        double     median_window = 0.0;
        double     mean_window = 0.0;

        if (f == NULL)
        {
            fprintf(stderr, "sleep_spo2: не могу открыть %s\n", argv[a]);
            continue;
        }
        if (!read_header(f, signals, &n_signals, patient, &start_hour, &record_seconds, &n_records))
        {
            fprintf(stderr, "sleep_spo2: %s — нечитаемая шапка\n", argv[a]);
            fclose(f);
            continue;
        }
        spo2_index = find_signal(signals, n_signals, "SaO2");
        if (spo2_index < 0)
        {
            spo2_index = find_signal(signals, n_signals, "SpO2");
        }
        if (spo2_index < 0)
        {
            fprintf(stderr, "sleep_spo2: %s — нет канала насыщения, каналы:", argv[a]);
            for (int i = 0; i < n_signals; ++i)
            {
                fprintf(stderr, " [%s]", signals[i].label);
            }
            fprintf(stderr, "\n");
            fclose(f);
            continue;
        }
        parse_patient(patient, &age, &male);

        record_samples = 0;
        for (int i = 0; i < n_signals; ++i)
        {
            record_samples += signals[i].samples;
        }
        offsets = (int *) malloc((size_t) n_signals * sizeof(int));
        record  = (short *) malloc((size_t) record_samples * sizeof(short));
        all     = (double *) malloc((size_t) MAX_VALUES * sizeof(double));
        window  = (double *) malloc((size_t) MAX_VALUES * sizeof(double));
        if ((offsets == NULL) || (record == NULL) || (all == NULL) || (window == NULL))
        {
            free(offsets);
            free(record);
            free(all);
            free(window);
            fclose(f);
            continue;
        }
        {
            int at = 0;

            for (int i = 0; i < n_signals; ++i)
            {
                offsets[i] = at;
                at += signals[i].samples;
            }
        }

        for (int r = 0; r < n_records; ++r)
        {
            double seconds = (double) r * record_seconds;
            int    hour    = (start_hour + (int) (seconds / 3600.0)) % 24;

            if (fread(record, 1, (size_t) record_samples * sizeof(short), f) !=
                (size_t) record_samples * sizeof(short))
            {
                break;
            }
            for (int i = 0; i < signals[spo2_index].samples; ++i)
            {
                const short raw   = record[offsets[spo2_index] + i];
                const double value = to_physical(&signals[spo2_index], raw);

                if ((value < SPO2_PLAUSIBLE_MIN) || (value > SPO2_PLAUSIBLE_MAX))
                {
                    continue;
                }
                if (all_n < MAX_VALUES)
                {
                    all[all_n++] = value;
                }
                if (((hour >= 1) && (hour < 5)) && (window_n < MAX_VALUES))
                {
                    window[window_n++] = value;
                }
            }
        }

        stats(all, all_n, &median_all, &mean_all);
        stats(window, window_n, &median_window, &mean_window);
        fprintf(out, "%s,%d,%d,%d,%d,%.4f,%.4f,%d,%.4f,%.4f\n", base_name(argv[a]), age, male,
                n_records, all_n, median_all, mean_all, window_n, median_window, mean_window);

        free(offsets);
        free(record);
        free(all);
        free(window);
        fclose(f);
    }

    fclose(out);
    return 0;
}
