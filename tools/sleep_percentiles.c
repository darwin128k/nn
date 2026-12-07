/* sleep_percentiles.c — процентили цифровых значений канала температуры.
 *
 * usage: sleep_percentiles <file.edf> [...]
 *
 * Печатает по записи: цифровые процентили отсчётов температуры и то, во что
 * они превращаются при разных шкалах. Нужно, чтобы отличить «сигнал с узким
 * диапазоном» от «сигнала, записанного в другой единице».
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64
#define MAX_SAMPLES 200000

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

static int
cmp_short(const void *a, const void *b)
{
    const short sa = *(const short *) a;
    const short sb = *(const short *) b;

    return (sa > sb) - (sa < sb);
}

int
main(int argc, char **argv)
{
    for (int a = 1; a < argc; ++a)
    {
        FILE      *f = fopen(argv[a], "rb");
        char       header[FIELD_SIZE];
        char      *block;
        signal_t   signals[MAX_SIGNALS];
        int        n;
        int        n_records;
        int        index = -1;
        int       *offsets;
        short     *record;
        int        record_samples;
        short     *values;
        long       count = 0;
        long       limit = 0;

        if (f == NULL)
        {
            continue;
        }
        if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
        {
            fclose(f);
            continue;
        }
        n         = parse_int(header + 252, 4);
        n_records = parse_int(header + 236, 8);
        if (n <= 0 || n > MAX_SIGNALS)
        {
            fclose(f);
            continue;
        }
        block = (char *) malloc((size_t) n * FIELD_SIZE);
        if (block == NULL || fread(block, 1, (size_t) n * FIELD_SIZE, f) != (size_t) n * FIELD_SIZE)
        {
            free(block);
            fclose(f);
            continue;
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
                if (strstr(s->label, "Temp rectal") != NULL)
                {
                    index = i;
                }
            }
        }
        if (index < 0)
        {
            free(block);
            fclose(f);
            continue;
        }
        record_samples = 0;
        for (int i = 0; i < n; ++i)
        {
            record_samples += signals[i].samples;
        }
        offsets = (int *) malloc((size_t) n * sizeof(int));
        record  = (short *) malloc((size_t) record_samples * sizeof(short));
        values  = (short *) malloc((size_t) MAX_SAMPLES * sizeof(short));
        {
            int at = 0;

            for (int i = 0; i < n; ++i)
            {
                offsets[i] = at;
                at += signals[i].samples;
            }
        }
        for (int r = 0; r < n_records; ++r)
        {
            if (fread(record, 1, (size_t) record_samples * sizeof(short), f) !=
                (size_t) record_samples * sizeof(short))
            {
                break;
            }
            for (int i = 0; i < signals[index].samples && count < MAX_SAMPLES; ++i)
            {
                values[count++] = record[offsets[index] + i];
            }
        }
        qsort(values, (size_t) count, sizeof(short), cmp_short);
        {
            const int  ps[7] = {0, 1, 5, 50, 95, 99, 100};
            const char *names[7] = {"min", "p1", "p5", "p50", "p95", "p99", "max"};
            const double span = (double) (signals[index].dig_max - signals[index].dig_min);

            printf("%-22s header %.2f..%.2f dig %d..%d\n", argv[a], signals[index].phys_min,
                   signals[index].phys_max, signals[index].dig_min, signals[index].dig_max);
            for (int k = 0; k < 7; ++k)
            {
                const long   at = (long) count * ps[k] / 100;
                const double d = (double) values[at];

                printf("  %-4s dig %8.0f | header %6.2f | fixed %6.2f\n", names[k], d,
                       (span != 0.0) ? signals[index].phys_min
                                      + (d - (double) signals[index].dig_min)
                                            * (signals[index].phys_max - signals[index].phys_min) / span
                                     : 0.0,
                       34.0 + (d + 3234.0) * 6.0 / 6378.0);
            }
        }
        free(offsets);
        free(record);
        free(values);
        free(block);
        fclose(f);
    }
    return 0;
}
