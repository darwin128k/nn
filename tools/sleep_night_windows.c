/* sleep_night_windows.c — доля сна в каждом часовом окне записи Sleep-EDF.
 *
 * usage: sleep_night_windows <sleep_states.csv> <hyp_list.txt> <out.csv>
 *
 * На входе:
 *   sleep_states.csv — почасовые окна ночи из build_sleep_states: файл, возраст,
 *                      пол, начало, номер окна, часов, час суток, температура,
 *                      частота дыхания;
 *   hyp_list.txt     — список файлов гипнограмм (по одному в строке).
 *
 * На выходе — те же окна плюс доля сна в каждом: сколько секунд окна человек
 * спал по гипнограмме.
 *
 * Зачем: нынешняя ночная норма берёт окно часов суток 23-05 и считает его ночью.
 * Но человек засыпает не в 23:00 и встаёт не в 05:00 — по гипнограмме это видно.
 * Окно 23-05 у половины людей содержит бодрствование и обрезает сон.
 *
 * Время: и окна, и эпохи гипнограммы отсчитываются от начала записи, поэтому
 * окно i — это секунды [(i-1) * 3600, i * 3600).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64
#define MAX_EPOCHS 4096
#define MAX_LABEL 128
#define MAX_WINDOWS 4096
#define MAX_INTERVALS 4096

/** @brief Окно записи: как в sleep_states.csv. */
typedef struct
{
    char   file[64];
    int    age;
    int    male;
    int    window;
    int    clock_hour;
    double temperature;
    double respiratory;
    double window_seconds;
    double sleep_seconds;
} window_t;

/** @brief Отрезок сна: границы в секундах от начала записи. */
typedef struct
{
    double from;
    double to;
} interval_t;

static window_t g_windows[MAX_WINDOWS];
static int      g_window_count = 0;

/** @brief Стадия сна по тексту аннотации: 1 — бодрствование, 2…6 — сон. */
static int
stage_of(const char *text)
{
    if (strstr(text, "Sleep stage W") != NULL)
    {
        return 1;
    }
    if (strstr(text, "Sleep stage R") != NULL)
    {
        return 2;
    }
    if (strstr(text, "Sleep stage 1") != NULL)
    {
        return 3;
    }
    if (strstr(text, "Sleep stage 2") != NULL)
    {
        return 4;
    }
    if (strstr(text, "Sleep stage 3") != NULL)
    {
        return 5;
    }
    if (strstr(text, "Sleep stage 4") != NULL)
    {
        return 6;
    }
    return 0;
}

/** @brief Имя файла без пути: путь может быть и windows, и posix. */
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

/**
 * @brief Разобрать поток байт аннотаций в отрезки сна.
 *
 * Запись аннотации: плюс, момент начала, необязательная длительность, разделитель,
 * один или несколько текстов, конец — нулём.
 */
static int
parse_annotations(const unsigned char *bytes, long length, interval_t *intervals, int max_intervals)
{
    long at = 0;
    int  count = 0;

    while (at < length)
    {
        char   text[MAX_LABEL];
        double onset = 0.0;
        double duration = 0.0;
        int    has_duration = 0;
        int    n;

        if (bytes[at] != '+')
        {
            ++at;
            continue;
        }
        ++at;
        n = 0;
        while (at < length && ((bytes[at] >= '0' && bytes[at] <= '9') || bytes[at] == '.'))
        {
            if (n < MAX_LABEL - 1)
            {
                text[n++] = (char) bytes[at];
            }
            ++at;
        }
        text[n] = 0;
        onset   = atof(text);
        if (at < length && bytes[at] == 0x15)
        {
            ++at;
            n = 0;
            while (at < length && bytes[at] != 0x14 && bytes[at] != 0x00)
            {
                if (n < MAX_LABEL - 1)
                {
                    text[n++] = (char) bytes[at];
                }
                ++at;
            }
            text[n]      = 0;
            duration     = atof(text);
            has_duration = 1;
        }
        if (at < length && bytes[at] == 0x14)
        {
            ++at;
        }
        for (;;)
        {
            n = 0;
            while (at < length && bytes[at] != 0x14 && bytes[at] != 0x00)
            {
                if (n < MAX_LABEL - 1)
                {
                    text[n++] = (char) bytes[at];
                }
                ++at;
            }
            text[n] = 0;
            {
                const int stage = stage_of(text);

                if (stage >= 2 && stage <= 6 && count < max_intervals)
                {
                    double length_s = duration;

                    if (!has_duration)
                    {
                        length_s = 0.0;
                    }
                    intervals[count].from = onset;
                    intervals[count].to   = onset + length_s;
                    ++count;
                }
            }
            if (at >= length)
            {
                break;
            }
            if (bytes[at] == 0x14)
            {
                ++at;
                continue;
            }
            ++at;
            break;
        }
    }
    return count;
}

/**
 * @brief Сколько секунд интервала попадает в окно.
 * @param from Начало окна, секунды от начала записи.
 * @param to   Конец окна, секунды от начала записи.
 * @return Сумма пересечений отрезков сна с окном.
 */
static double
sleep_seconds_in(double from, double to, const interval_t *intervals, int count)
{
    double total = 0.0;

    for (int i = 0; i < count; ++i)
    {
        const double start = (intervals[i].from > from) ? intervals[i].from : from;
        const double end   = (intervals[i].to < to) ? intervals[i].to : to;

        if (end > start)
        {
            total += end - start;
        }
    }
    return total;
}

/**
 * @brief Прочитать гипнограмму и собрать отрезки сна.
 * @return 1, если файл прочитан; 0, если нет.
 */
static int
read_hypnogram(const char *path, interval_t *intervals, int max_intervals, int *out_count)
{
    FILE          *f = fopen(path, "rb");
    unsigned char *buffer;
    long           size;
    long           data_offset;
    long           data_length;
    int            n_signals;
    int            n_records;
    int            samples;
    int            count;

    *out_count = 0;
    if (f == NULL)
    {
        return 0;
    }
    if (fseek(f, 0, SEEK_END) != 0)
    {
        fclose(f);
        return 0;
    }
    size = ftell(f);
    if (size <= FIELD_SIZE)
    {
        fclose(f);
        return 0;
    }
    rewind(f);
    buffer = (unsigned char *) malloc((size_t) size);
    if (buffer == NULL)
    {
        fclose(f);
        return 0;
    }
    if (fread(buffer, 1, (size_t) size, f) != (size_t) size)
    {
        free(buffer);
        fclose(f);
        return 0;
    }
    fclose(f);

    n_signals = atoi((const char *) buffer + 252);
    n_records = atoi((const char *) buffer + 236);
    if (n_signals <= 0 || n_signals > MAX_SIGNALS || n_records <= 0)
    {
        free(buffer);
        return 0;
    }
    data_offset = (long) FIELD_SIZE * (1 + n_signals);
    if (data_offset >= size)
    {
        free(buffer);
        return 0;
    }
    samples = 0;
    {
        const long off_samples =
            (long) FIELD_SIZE + (long) n_signals * (16 + 80 + 8 + 8 + 8 + 8 + 8 + 80);
        char        nsamp[16];

        if (off_samples + 8 > size)
        {
            free(buffer);
            return 0;
        }
        memcpy(nsamp, buffer + off_samples, 8);
        nsamp[8] = 0;
        samples  = atoi(nsamp);
    }
    if (samples <= 0)
    {
        free(buffer);
        return 0;
    }
    data_length = (long) n_records * (long) samples * 2L;
    if (data_offset + data_length > size)
    {
        data_length = size - data_offset;
    }
    count = parse_annotations(buffer + data_offset, data_length, intervals, max_intervals);
    free(buffer);
    *out_count = count;
    return 1;
}

/**
 * @brief Ключ сопоставления PSG и гипнограммы: первые семь символов имени.
 *
 * В Sleep-EDF имя PSG и имя гипнограммы различаются последним символом
 * (SC4001E0-PSG.edf и SC4001EC-Hypnogram.edf), а человек и ночь одни.
 * Семь символов — это и есть запись: SC4001E.
 */
static void
person_key(const char *file, char *key, int size)
{
    int n = 0;

    while (file[n] != 0 && n < 7 && n < size - 1)
    {
        key[n] = file[n];
        ++n;
    }
    key[n] = 0;
}

int
main(int argc, char **argv)
{
    const char *path_states;
    const char *path_list;
    const char *path_out;
    FILE       *states;
    FILE       *file_out;
    FILE       *file_list;
    char        line[512];
    char        current[64];
    interval_t  intervals[MAX_INTERVALS];

    if (argc < 4)
    {
        fprintf(stderr, "usage: sleep_night_windows <sleep_states.csv> <hyp_list.txt> <out.csv>\n");
        return 1;
    }
    path_states = argv[1];
    path_list   = argv[2];
    path_out    = argv[3];

    states = fopen(path_states, "r");
    if (states == NULL)
    {
        fprintf(stderr, "sleep_night_windows: не могу открыть %s\n", path_states);
        return 1;
    }
    if (fgets(line, sizeof(line), states) == NULL)
    {
        fclose(states);
        return 1;
    }
    current[0] = 0;
    while (fgets(line, sizeof(line), states) != NULL)
    {
        char   file[64];
        int    age = 0;
        int    male = 0;
        char   start[16];
        int    record = 0;
        double hours = 0.0;
        int    clock_hour = 0;
        double temperature = 0.0;
        double respiratory = 0.0;
        int    fields;
        window_t *window;

        fields = sscanf(line, "%63[^,],%d,%d,%15[^,],%d,%lf,%d,%lf,%lf", file, &age, &male, start,
                        &record, &hours, &clock_hour, &temperature, &respiratory);
        if (fields < 9)
        {
            continue;
        }
        if (g_window_count >= MAX_WINDOWS)
        {
            continue;
        }
        window      = &g_windows[g_window_count++];
        memcpy(window->file, file, sizeof window->file);
        window->age  = age;
        window->male = male;
        window->window = record;
        window->clock_hour = clock_hour;
        window->temperature = temperature;
        window->respiratory = respiratory;
        window->window_seconds = hours * 3600.0;
        window->sleep_seconds = 0.0;
        (void) current;
    }
    fclose(states);

    /* Гипнограммы: по каждому человеку — свои отрезки сна. */
    {
        char hyp_key[64];

        file_list = fopen(path_list, "r");
        if (file_list == NULL)
        {
            fprintf(stderr, "sleep_night_windows: не могу открыть список %s\n", path_list);
            return 1;
        }
        while (fgets(line, sizeof(line), file_list) != NULL)
        {
            size_t n = strlen(line);
            int    count = 0;

            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            {
                line[--n] = 0;
            }
            if (n == 0)
            {
                continue;
            }
            if (!read_hypnogram(line, intervals, MAX_INTERVALS, &count))
            {
                fprintf(stderr, "sleep_night_windows: не читается %s\n", line);
                continue;
            }
            person_key(base_name(line), hyp_key, (int) sizeof hyp_key);
            /* Ключ PSG: имя до "-PSG.edf" совпадает с ключом гипнограммы до
             * "-Hypnogram.edf" у того же человека. */
            for (int i = 0; i < g_window_count; ++i)
            {
                char   psg_key[64];
                double from;
                double to;

                person_key(g_windows[i].file, psg_key, (int) sizeof psg_key);
                if (strcmp(psg_key, hyp_key) != 0)
                {
                    continue;
                }
                from = (double) (g_windows[i].window - 1) * 3600.0;
                to   = from + g_windows[i].window_seconds;
                g_windows[i].sleep_seconds +=
                    sleep_seconds_in(from, to, intervals, count);
            }
        }
        fclose(file_list);
    }

    file_out = fopen(path_out, "wb");
    if (file_out == NULL)
    {
        fprintf(stderr, "sleep_night_windows: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(file_out, "file,age,male,window,clock_hour,temperature,respiratory_rate,"
                      "window_seconds,sleep_seconds,sleep_fraction\n");
    for (int i = 0; i < g_window_count; ++i)
    {
        const window_t *window = &g_windows[i];
        const double    fraction =
            (window->window_seconds > 0.0) ? (window->sleep_seconds / window->window_seconds) : 0.0;

        fprintf(file_out, "%s,%d,%d,%d,%d,%.4f,%.2f,%.1f,%.1f,%.6f\n", window->file, window->age,
                window->male, window->window, window->clock_hour, window->temperature,
                window->respiratory, window->window_seconds, window->sleep_seconds, fraction);
    }
    fclose(file_out);
    return 0;
}
