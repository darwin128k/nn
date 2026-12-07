/* build_sleep_states.c — состояния спящих людей из полисоннографии Sleep-EDF.
 *
 * usage: build_sleep_states <out.csv> <file.edf> [...]
 *
 * Читает записи Sleep-EDF (Sleep Cassette): у каждого человека в EDF есть
 * канал oro-nasal дыхания и ректальная температура. Из них собираются
 * состояния по часовым отрезкам ночи:
 *
 *   file, age, male, start, record, hours, clock_hour, temperature, respiratory_rate
 *
 * clock_hour — час суток, в который начинается окно: запись Sleep Cassette
 * начинается в 14:50–17:00 и длится 22–24 часа, поэтому часы суток у окон
 * считаются от времени начала записи из шапки EDF. По нему выбирается ночное
 * окно 23–05 ч, в котором человек спит.
 *
 * Температура — среднее по отрезку (°C, как в EDF: ректальная). Частота дыхания
 * считается по пересечениям нуля ороназального потока вокруг среднего потока
 * отрезка: вдох и выдох дают два пересечения, значит один цикл вдох-выдох —
 * это полпериода дыхания. Считается по часу: на получасовом окне пересечения
 * слишком шумны.
 *
 * Формат EDF: 256 байт общей шапки, затем по 256 байт на сигнал, затем записи
 * данных из int16 (little-endian). В файлах Sleep-EDF поля шапки идут
 * поколоночно (сначала все названия, потом все датчики и так далее), поэтому
 * читатель умеет оба порядка.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIGNALS 32
#define FIELD_SIZE 256
#define RECORDS_PER_HOUR 120 /* 30 секунд на запись */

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

    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t'))
    {
        s[--n] = 0;
    }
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

static void
copy_field(char *dst, const char *bytes, int len)
{
    int n = (len < 16) ? len : 16;

    memcpy(dst, bytes, (size_t) n);
    dst[n] = 0;
    trim(dst);
}

static int
read_header(FILE *f, signal_t *signals, int *n_signals, char *patient, int patient_len,
            char *startdate, int date_len, int *start_hour, double *record_seconds,
            int *n_records)
{
    char header[FIELD_SIZE];
    int  n;

    if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
    {
        return 0;
    }
    copy_field(patient, header + 8, 80);
    (void) patient_len;
    copy_field(startdate, header + 168, 8);
    (void) date_len;
    /* Время начала записи: "hh.mm.ss" в байтах 176..183. */
    *start_hour = (header[176] - '0') * 10 + (header[177] - '0');
    if (*start_hour < 0 || *start_hour > 23)
    {
        *start_hour = 0;
    }
    *record_seconds = parse_double(header + 244, 8);
    *n_records     = parse_int(header + 236, 8);
    n              = parse_int(header + 252, 4);
    if (n <= 0 || n > MAX_SIGNALS)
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

        /* Поколоночный порядок: названия всех сигналов подряд, потом датчики,
         * потом единицы, и так далее. */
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

/* Имя файла без пути: путь может быть и windows, и posix. */
static const char *
base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *back  = strrchr(path, '\\');

    if (back != NULL && (slash == NULL || back > slash))
    {
        slash = back;
    }
    return (slash != NULL) ? slash + 1 : path;
}

/* Возраст и пол из идентификатора пациента: "X F X Female_33yr". */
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

/*
 * Масштаб температуры.
 *
 * В шапке EDF масштаб записан у всех записей, но у 31 записи из 51 он
 * испорчен: физический диапазон стоит 0–30 °C или 1–73 °C, а цифровой —
 * -32768..32767 (весь int16) вместо реального диапазона сигнала. Пересчёт по
 * такой шапке даёт 14 °C — температуру, которой у живого человека не бывает.
 *
 * Что делать с такими записями: ничего. Реальный цифровой диапазон сигнала
 * неизвестен, а температура без него не восстанавливается — восстановить её
 * можно только выдумав. Поэтому температура берётся только там, где масштаб
 * из шапки сам даёт правдоподобные значения (среднее за ночь 34–39 °C), а у
 * остальных она неизвестна.
 *
 * Частота дыхания от масштаба не зависит: нужен только знак потока. Поэтому
 * дыхание есть у всех записей.
 */
#define SLEEP_TEMP_PLAUSIBLE_MIN 34.0
#define SLEEP_TEMP_PLAUSIBLE_MAX 39.0

/** @brief Перевести цифровое значение температуры в градусы по шапке. */
static double
temperature_physical(const signal_t *s, int digital)
{
    const double span = (double) (s->dig_max - s->dig_min);

    if (span == 0.0)
    {
        return s->phys_min;
    }
    return s->phys_min + ((double) digital - (double) s->dig_min)
                             * (s->phys_max - s->phys_min) / span;
}

int
main(int argc, char **argv)
{
    const char *outp;
    FILE       *out;

    if (argc < 3)
    {
        fprintf(stderr, "usage: build_sleep_states <out.csv> <file.edf> [...]\n");
        return 1;
    }
    outp = argv[1];
    out  = fopen(outp, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "build_sleep_states: не могу открыть %s на запись\n", outp);
        return 1;
    }
    fprintf(out, "file,age,male,start,record,hours,clock_hour,temperature,respiratory_rate\n");

    for (int a = 2; a < argc; ++a)
    {
        FILE      *f = fopen(argv[a], "rb");
        signal_t  signals[MAX_SIGNALS];
        int        n_signals = 0;
        char       patient[96];
        char       startdate[16];
        double     record_seconds = 0.0;
        int        n_records = 0;
        int        start_hour = 0;
        int        temp_index;
        int        flow_index;
        int       *offsets;
        short     *record;
        int        record_samples;
        int        age = 0;
        int        male = 1;
        const char *name;
        int        records_per_hour = RECORDS_PER_HOUR;
        double     temperature_sum = 0.0;
        int        temperature_count = 0;
        long       total_crossings = 0;
        int        window = 0;

        if (f == NULL)
        {
            fprintf(stderr, "build_sleep_states: не могу открыть %s\n", argv[a]);
            continue;
        }
        if (!read_header(f, signals, &n_signals, patient, (int) sizeof patient, startdate,
                         (int) sizeof startdate, &start_hour, &record_seconds, &n_records))
        {
            fprintf(stderr, "build_sleep_states: %s — нечитаемая шапка\n", argv[a]);
            fclose(f);
            continue;
        }
        temp_index = find_signal(signals, n_signals, "Temp rectal");
        flow_index = find_signal(signals, n_signals, "Resp oro-nasal");
        if (temp_index < 0 || flow_index < 0)
        {
            fprintf(stderr, "build_sleep_states: %s — нет каналов температуры или дыхания\n",
                    argv[a]);
            fclose(f);
            continue;
        }
        parse_patient(patient, &age, &male);
        name = base_name(argv[a]);

        if (record_seconds > 0.0)
        {
            records_per_hour = (int) (3600.0 / record_seconds);
        }
        if (records_per_hour < 1)
        {
            records_per_hour = 1;
        }

        record_samples = 0;
        for (int i = 0; i < n_signals; ++i)
        {
            record_samples += signals[i].samples;
        }
        offsets = (int *) malloc((size_t) n_signals * sizeof(int));
        record  = (short *) malloc((size_t) record_samples * sizeof(short));
        if (offsets == NULL || record == NULL)
        {
            free(offsets);
            free(record);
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
            double temperature = 0.0;
            int    temp_n = 0;
            double flow_sum = 0.0;
            int    flow_n = 0;

            if (fread(record, 1, (size_t) record_samples * sizeof(short), f) !=
                (size_t) record_samples * sizeof(short))
            {
                break;
            }
            for (int i = 0; i < signals[temp_index].samples; ++i)
            {
                const short raw = record[offsets[temp_index] + i];

                temperature += temperature_physical(&signals[temp_index], raw);
                temp_n++;
            }
            for (int i = 0; i < signals[flow_index].samples; ++i)
            {
                const short raw = record[offsets[flow_index] + i];

                flow_sum += to_physical(&signals[flow_index], raw);
                flow_n++;
            }
            /* Пересечения нуля считаем вокруг среднего потока записи: у канала
             * своя базовая линия, пересечения абсолютного нуля шумят. */
            {
                const double flow_mean = (flow_n > 0) ? flow_sum / (double) flow_n : 0.0;
                int         previous_sign = 0;

                for (int i = 0; i < signals[flow_index].samples; ++i)
                {
                    const short raw = record[offsets[flow_index] + i];
                    const double value = to_physical(&signals[flow_index], raw) - flow_mean;
                    const int    sign = (value >= 0.0) ? 1 : -1;

                    if (previous_sign != 0 && sign != previous_sign)
                    {
                        total_crossings++;
                    }
                    previous_sign = sign;
                }
            }
            if (temp_n > 0)
            {
                temperature_sum += temperature / (double) temp_n;
                temperature_count++;
            }

            if (((r + 1) % records_per_hour) == 0 || r + 1 == n_records)
            {
                const int    records_in_window = (r + 1) % records_per_hour;
                const int    window_records =
                    (records_in_window == 0) ? records_per_hour : records_in_window;
                const double window_seconds = (double) window_records * record_seconds;
                double       temperature_mean =
                    (temperature_count > 0) ? temperature_sum / (double) temperature_count : 0.0;
                /* Два пересечения — один цикл вдох-выдох. */
                double respiratory =
                    (total_crossings > 0 && window_seconds > 0.0)
                        ? (double) total_crossings * 60.0 / (2.0 * window_seconds)
                        : 0.0;
                int    hour;

                ++window;
                /* Невозможное для живого человека — не измерение. */
                if (respiratory < 4.0 || respiratory > 40.0)
                {
                    respiratory = 0.0;
                }
                /* Масштаб температуры в шапке у части записей испорчен, и
                 * правдоподобной температуры из них не получается. */
                if (temperature_mean < SLEEP_TEMP_PLAUSIBLE_MIN
                    || temperature_mean > SLEEP_TEMP_PLAUSIBLE_MAX)
                {
                    temperature_mean = 0.0;
                }
                hour = window;
                /* Час суток окна: окно идёт от времени начала записи. */
                {
                    const int clock_hour = (start_hour + window - 1) % 24;

                    fprintf(out, "%s,%d,%d,%s,%d,%.4f,%d,%.4f,%.2f\n", name, age, male, startdate,
                            hour, window_seconds / 3600.0, clock_hour, temperature_mean,
                            respiratory);
                }
                temperature_sum = 0.0;
                temperature_count = 0;
                total_crossings = 0;
            }
        }
        free(offsets);
        free(record);
        fclose(f);
    }
    fclose(out);
    return 0;
}
