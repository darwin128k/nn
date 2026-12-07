/* sleep_calibration.c — проверка калибровки температуры в Sleep-EDF.
 *
 * usage: sleep_calibration <file.edf> [...]
 *
 * Для каждой записи печатает: масштаб из шапки, среднее по ночи при этом
 * масштабе и при стандартном масштабе Sleep-EDF (цифровое -3234..3144 ->
 * 34..40 °C), а также профиль по часам ночи при стандартном масштабе.
 *
 * Нужно, чтобы решить: брать ли масштаб из шапки (у части записей он записан
 * неверно и даёт 14 °C) или стандартный.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64
#define HOURS 32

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

static double
scale_of(const signal_t *s, double digital, int standard)
{
    if (standard == 1)
    {
        /* Физический диапазон 34..40, цифровой из шапки. */
        const double span = (double) (s->dig_max - s->dig_min);

        if (span == 0.0)
        {
            return 34.0;
        }
        return 34.0 + (digital - (double) s->dig_min) * 6.0 / span;
    }
    if (standard == 2)
    {
        /* Физический диапазон 34..40, цифровой -3234..3144 (как в эталоне). */
        return 34.0 + (digital + 3234.0) * 6.0 / 6378.0;
    }
    {
        const double span = (double) (s->dig_max - s->dig_min);

        if (span == 0.0)
        {
            return s->phys_min;
        }
        return s->phys_min + (digital - (double) s->dig_min) * (s->phys_max - s->phys_min) / span;
    }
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
        double     sum_header = 0.0;
        double     sum_standard = 0.0;
        double     sum_standard2 = 0.0;
        long       count = 0;
        int        dig_min = 32767;
        int        dig_max = -32768;
        double     hourly_sum2[HOURS];
        int        hourly_count2[HOURS];
        double     hourly_sum[HOURS];
        int        hourly_count[HOURS];
        int        records_per_hour = 120;

        if (f == NULL)
        {
            fprintf(stderr, "sleep_calibration: не могу открыть %s\n", argv[a]);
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
            hourly_sum[h] = 0.0;
            hourly_count[h] = 0;
            hourly_sum2[h] = 0.0;
            hourly_count2[h] = 0;
        }
        for (int r = 0; r < n_records; ++r)
        {
            const int hour = r / records_per_hour;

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

                if ((int) raw < dig_min)
                {
                    dig_min = raw;
                }
                if ((int) raw > dig_max)
                {
                    dig_max = raw;
                }
                sum_header += scale_of(&signals[index], (double) raw, 0);
                sum_standard += scale_of(&signals[index], (double) raw, 1);
                sum_standard2 += scale_of(&signals[index], (double) raw, 2);
                hourly_sum[hour] += scale_of(&signals[index], (double) raw, 1);
                hourly_sum2[hour] += scale_of(&signals[index], (double) raw, 2);
                hourly_count[hour]++;
                hourly_count2[hour]++;
                count++;
            }
        }
        printf("%s\n  header %.2f..%.2f dig %d..%d | data dig %d..%d (span %d)\n"
               "  mean: header %.2f | 34-40/dig %.2f | 34-40/fixed %.2f\n  profile dig:",
               argv[a], signals[index].phys_min, signals[index].phys_max, signals[index].dig_min,
               signals[index].dig_max, dig_min, dig_max, dig_max - dig_min,
               (count > 0) ? sum_header / (double) count : 0.0,
               (count > 0) ? sum_standard / (double) count : 0.0,
               (count > 0) ? sum_standard2 / (double) count : 0.0);
        for (int h = 0; h < HOURS && h * records_per_hour < n_records; ++h)
        {
            if (hourly_count[h] > 0)
            {
                printf(" %.2f", hourly_sum[h] / (double) hourly_count[h]);
            }
        }
        printf("\n  profile fixed:");
        for (int h = 0; h < HOURS && h * records_per_hour < n_records; ++h)
        {
            if (hourly_count2[h] > 0)
            {
                printf(" %.2f", hourly_sum2[h] / (double) hourly_count2[h]);
            }
        }
        printf("\n");
        free(offsets);
        free(record);
        free(block);
        fclose(f);
    }
    return 0;
}
