/* edf_probe.c — сырые цифровые значения сигнала в EDF.
 *
 * usage: edf_probe <file.edf> <метка сигнала>
 *
 * Печатает по сигналу: диапазон цифровых значений, среднее и пересчёт в
 * физические по полям шапки. Нужен, чтобы понять, что за масштабирование
 * стоит в конкретном файле.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64
#define MAX_SAMPLES 40000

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
copy_field(char *dst, const char *bytes, int len)
{
    int n = (len < 63) ? len : 63;

    memcpy(dst, bytes, (size_t) n);
    dst[n] = 0;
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

int
main(int argc, char **argv)
{
    FILE      *f;
    char       header[FIELD_SIZE];
    char      *block;
    signal_t   signals[MAX_SIGNALS];
    int        n;
    int        n_records;
    double     record_seconds;
    int        index = -1;
    int       *offsets;
    short     *record;
    int        record_samples;
    int        min_digital = 32767;
    int        max_digital = -32768;
    double     sum = 0.0;
    long       count = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: edf_probe <file.edf> <label>\n");
        return 1;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "edf_probe: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
    {
        fclose(f);
        return 1;
    }
    n              = parse_int(header + 252, 4);
    n_records      = parse_int(header + 236, 8);
    record_seconds = parse_double(header + 244, 8);
    if (n <= 0 || n > MAX_SIGNALS)
    {
        fclose(f);
        return 1;
    }
    block = (char *) malloc((size_t) n * FIELD_SIZE);
    if (block == NULL || fread(block, 1, (size_t) n * FIELD_SIZE, f) != (size_t) n * FIELD_SIZE)
    {
        free(block);
        fclose(f);
        return 1;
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
            if (strstr(s->label, argv[2]) != NULL)
            {
                index = i;
            }
        }
    }
    if (index < 0)
    {
        fprintf(stderr, "edf_probe: нет сигнала с меткой %s\n", argv[2]);
        free(block);
        fclose(f);
        return 1;
    }
    record_samples = 0;
    for (int i = 0; i < n; ++i)
    {
        record_samples += signals[i].samples;
    }
    offsets = (int *) malloc((size_t) n * sizeof(int));
    record  = (short *) malloc((size_t) record_samples * sizeof(short));
    {
        int at = 0;

        for (int i = 0; i < n; ++i)
        {
            offsets[i] = at;
            at += signals[i].samples;
        }
    }
    {
        const int limit = (n_records < 60) ? n_records : 60;

        for (int r = 0; r < limit; ++r)
        {
            if (fread(record, 1, (size_t) record_samples * sizeof(short), f) !=
                (size_t) record_samples * sizeof(short))
            {
                break;
            }
            for (int i = 0; i < signals[index].samples; ++i)
            {
                const short raw = record[offsets[index] + i];

                if ((int) raw < min_digital)
                {
                    min_digital = raw;
                }
                if ((int) raw > max_digital)
                {
                    max_digital = raw;
                }
                sum += raw;
                count++;
            }
        }
        /* Второй проход по всей ночи — только для разброса. */
        min_digital = 32767;
        max_digital = -32768;
        sum = 0.0;
        count = 0;
        {
            const int limit2 = (n_records < 120) ? n_records : 120;

            for (int r = 0; r < limit2; ++r)
            {
                if (fread(record, 1, (size_t) record_samples * sizeof(short), f) !=
                    (size_t) record_samples * sizeof(short))
                {
                    break;
                }
                for (int i = 0; i < signals[index].samples; ++i)
                {
                    const short raw = record[offsets[index] + i];

                    if ((int) raw < min_digital)
                    {
                        min_digital = raw;
                    }
                    if ((int) raw > max_digital)
                    {
                        max_digital = raw;
                    }
                    sum += raw;
                    count++;
                }
            }
        }
    }
    {
        const signal_t *s = &signals[index];
        const double    span = (double) (s->dig_max - s->dig_min);
        const double    mean = (count > 0) ? sum / (double) count : 0.0;

        printf("signal %d '%s': digital %d..%d, mean %.1f\n", index, s->label, min_digital,
               max_digital, mean);
        printf("  phys %.4f..%.4f, dig %d..%d\n", s->phys_min, s->phys_max, s->dig_min,
               s->dig_max);
        if (span != 0.0)
        {
            printf("  mean physical by header = %.4f\n",
                   s->phys_min + (mean - (double) s->dig_min) * (s->phys_max - s->phys_min) / span);
        }
    }
    free(offsets);
    free(record);
    free(block);
    fclose(f);
    return 0;
}
