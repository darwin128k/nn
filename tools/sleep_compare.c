/* sleep_compare.c — сравнение ночных профилей температуры.
 *
 * usage: sleep_compare <file.edf> [...]
 *
 * Печатает по каждой записи: среднее за ночь и размах часовых средних при
 * двух шкалах:
 *   header  — как записано в шапке;
 *   fixed   — физический диапазон 34–40 °C при фиксированном цифровом
 *             диапазоне -3234..3144 (шкала записей с верной шапкой).
 *
 * Сравнение нужно, чтобы понять, какая шкала правдоподобна для записей с
 * испорченной шапкой: у записей с верной шапкой ночной профиль температуры
 * меняется на градус-полтора, а не на сотые доли.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64
#define HOURS 48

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
    for (int a = 1; a < argc; ++a)
    {
        FILE      *f = fopen(argv[a], "rb");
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
        double     hourly_header[HOURS];
        double     hourly_fixed[HOURS];
        int        hourly_count[HOURS];
        int        records_per_hour = 120;

        if (f == NULL)
        {
            continue;
        }
        if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
        {
            fclose(f);
            continue;
        }
        n              = parse_int(header + 252, 4);
        n_records      = parse_int(header + 236, 8);
        record_seconds = parse_double(header + 244, 8);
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
        if (record_seconds > 0.0)
        {
            records_per_hour = (int) (3600.0 / record_seconds);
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
        for (int h = 0; h < HOURS; ++h)
        {
            hourly_header[h] = 0.0;
            hourly_fixed[h] = 0.0;
            hourly_count[h] = 0;
        }
        for (int r = 0; r < n_records; ++r)
        {
            const int hour = r / records_per_hour;
            const double span = (double) (signals[index].dig_max - signals[index].dig_min);

            if (fread(record, 1, (size_t) record_samples * sizeof(short), f) !=
                (size_t) record_samples * sizeof(short))
            {
                break;
            }
            if (hour >= HOURS)
            {
                continue;
            }
            for (int i = 0; i < signals[index].samples; ++i)
            {
                const short raw = record[offsets[index] + i];
                const double d = (double) raw;

                if (span != 0.0)
                {
                    hourly_header[hour] += signals[index].phys_min
                                          + (d - (double) signals[index].dig_min)
                                                * (signals[index].phys_max - signals[index].phys_min)
                                                / span;
                }
                hourly_fixed[hour] += 34.0 + (d + 3234.0) * 6.0 / 6378.0;
                hourly_count[hour]++;
            }
        }
        {
            double mean_header = 0.0;
            double mean_fixed = 0.0;
            double min_fixed = 1e9;
            double max_fixed = -1e9;
            double min_header = 1e9;
            double max_header = -1e9;
            int    hours = 0;

            for (int h = 0; h < HOURS && h * records_per_hour < n_records; ++h)
            {
                if (hourly_count[h] <= 0)
                {
                    continue;
                }
                hourly_header[h] /= (double) hourly_count[h];
                hourly_fixed[h] /= (double) hourly_count[h];
                mean_header += hourly_header[h];
                mean_fixed += hourly_fixed[h];
                hours++;
                if (hourly_header[h] < min_header)
                {
                    min_header = hourly_header[h];
                }
                if (hourly_header[h] > max_header)
                {
                    max_header = hourly_header[h];
                }
                if (hourly_fixed[h] < min_fixed)
                {
                    min_fixed = hourly_fixed[h];
                }
                if (hourly_fixed[h] > max_fixed)
                {
                    max_fixed = hourly_fixed[h];
                }
            }
            if (hours > 0)
            {
                mean_header /= (double) hours;
                mean_fixed /= (double) hours;
            }
            printf("%-22s header %6.2f (размах %5.2f) | fixed %6.2f (размах %5.2f)\n",
                   strrchr(argv[a], '\\') ? strrchr(argv[a], '\\') + 1 : argv[a], mean_header,
                   max_header - min_header, mean_fixed, max_fixed - min_fixed);
        }
        free(offsets);
        free(record);
        free(block);
        fclose(f);
    }
    return 0;
}
