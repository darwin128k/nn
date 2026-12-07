/* build_sleep_stages.c — стадии сна из файлов гипнограмм Sleep-EDF.
 *
 * usage: build_sleep_stages <summary.csv> <epochs.csv> <file.edf> [...]
 *        build_sleep_stages <summary.csv> <epochs.csv> @<list.txt>
 *
 * Список файлов можно дать файлом через @: имя каждого файла на своей строке.
 * Так список не попадает в длину командной строки.
 *
 * Файлы гипнограмм (ST*JP-Hypnogram.edf, SC*EC-Hypnogram.edf) — это EDF+ с
 * одним сигналом "EDF Annotations", в котором лежит разметка стадий сна.
 * Запись аннотации (TAL) устроена так:
 *
 *   +<onset>[\x15<duration>]\x14<annotation>[\x14<annotation>...]\x00
 *
 * Плюс, момент начала в секундах от начала записи, необязательная
 * длительность через \x15, разделитель \x14, текст, конец записи нулём.
 *
 * Тексты в Sleep-EDF: "Sleep stage W", "Sleep stage 1" ... "Sleep stage 4",
 * "Sleep stage R", "Sleep stage ?", а также "Movement time".
 *
 * На выходе два файла:
 *   summary.csv — по человеку: сколько секунд в каждой стадии, эффективность
 *                 сна, задержка засыпания;
 *   epochs.csv  — по эпохе: файл, момент начала, длительность, код стадии.
 *
 * Коды стадии: 0 — неизвестна, 1 — бодрствование, 2 — REM, 3 — N1, 4 — N2,
 * 5 — N3, 6 — N4, 7 — движение.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64
#define MAX_EPOCHS 4096
#define MAX_LABEL 128
#define MAX_PATHS 4096

/** @brief Одна эпоха: отрезок ночи с одной стадией сна. */
typedef struct
{
    double onset;
    double duration;
    int    stage;
    char   text[48];
} epoch_t;

/** @brief Сводка по одному человеку. */
typedef struct
{
    double stage_seconds[8];
    double first_sleep_onset;
    double last_sleep_end;
    double first_onset;
    double last_end;
    int    epochs;
    int    has_sleep;
} person_t;

/** @brief Стадия сна по тексту аннотации. */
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
    if (strstr(text, "Movement") != NULL)
    {
        return 7;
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

/** @brief Скопировать поле шапки, обрезав пробелы. */
static void
copy_field(char *dst, const char *bytes, int len)
{
    int n = (len < 63) ? len : 63;

    memcpy(dst, bytes, (size_t) n);
    dst[n] = 0;
    while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t'))
    {
        dst[--n] = 0;
    }
}

/** @brief Возраст и пол из строки пациента: "X F X Female_33yr". */
static void
parse_patient(const char *patient, int *age, int *male)
{
    const char *p;
    const char *q;

    *male = 1;
    if (strstr(patient, "Female") != NULL)
    {
        *male = 0;
    }
    *age = 0;
    p    = strchr(patient, '_');
    if (p != NULL)
    {
        q = strpbrk(p, "0123456789");
        if (q != NULL)
        {
            *age = atoi(q);
        }
    }
}

/**
 * @brief Разобрать поток байт аннотаций в эпохи.
 *
 * Запись аннотации: плюс, момент начала, необязательная длительность, затем
 * один или несколько текстов через \x14, конец — нулём.
 */
static int
parse_annotations(const unsigned char *bytes, long length, epoch_t *epochs, int max_epochs)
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
        /* Момент начала: цифры и точка. */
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
        /* Необязательная длительность. */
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
        /* Разделитель перед текстом. */
        if (at < length && bytes[at] == 0x14)
        {
            ++at;
        }
        /* Тексты: их может быть несколько, они разделены \x14, запись кончается
         * нулём. */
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
            if (count < max_epochs && text[0] != 0)
            {
                epochs[count].onset    = onset;
                epochs[count].duration = has_duration ? duration : 0.0;
                epochs[count].stage    = stage_of(text);
                snprintf(epochs[count].text, sizeof epochs[count].text, "%s", text);
                ++count;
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
            /* Ноль: запись кончилась. */
            ++at;
            break;
        }
    }
    return count;
}

int
main(int argc, char **argv)
{
    const char *path_summary;
    const char *path_epochs;
    FILE       *file_summary;
    FILE       *file_epochs;
    char      **paths = NULL;
    int         path_count = 0;
    epoch_t    *epochs;

    if (argc < 4)
    {
        fprintf(stderr, "usage: build_sleep_stages <summary.csv> <epochs.csv> <file.edf> [...]\n");
        return 1;
    }
    path_summary = argv[1];
    path_epochs  = argv[2];

    epochs = (epoch_t *) malloc(sizeof(epoch_t) * (size_t) MAX_EPOCHS);
    paths  = (char **) malloc(sizeof(char *) * (size_t) MAX_PATHS);
    if (epochs == NULL || paths == NULL)
    {
        free(epochs);
        free(paths);
        return 1;
    }

    if (argv[3][0] == '@')
    {
        char line[1024];
        FILE *file_list = fopen(argv[3] + 1, "r");

        if (file_list == NULL)
        {
            fprintf(stderr, "build_sleep_stages: не могу открыть список %s\n", argv[3] + 1);
            free(paths);
            free(epochs);
            return 1;
        }
        while (fgets(line, sizeof(line), file_list) != NULL)
        {
            size_t n = strlen(line);

            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            {
                line[--n] = 0;
            }
            if (n == 0 || path_count >= MAX_PATHS)
            {
                continue;
            }
            {
                char *copy = (char *) malloc(n + 1);

                if (copy == NULL)
                {
                    break;
                }
                memcpy(copy, line, n + 1);
                paths[path_count++] = copy;
            }
        }
        fclose(file_list);
    }
    else
    {
        for (int a = 3; a < argc && path_count < MAX_PATHS; ++a)
        {
            paths[path_count++] = argv[a];
        }
    }

    file_summary = fopen(path_summary, "wb");
    file_epochs  = fopen(path_epochs, "wb");
    if (file_summary == NULL || file_epochs == NULL)
    {
        fprintf(stderr, "build_sleep_stages: не могу создать файлы\n");
        free(epochs);
        return 1;
    }
    fprintf(file_summary,
            "file,age,male,epochs,sleep_s,wake_s,rem_s,n1_s,n2_s,n3_s,n4_s,unknown_s,movement_s,"
            "first_sleep_onset_s,last_sleep_end_s,latency_s,efficiency_pct,total_span_s,"
            "onset_clock_h,end_clock_h,start_hour\n");
    fprintf(file_epochs, "file,onset_s,duration_s,stage,text\n");

    for (int a = 0; a < path_count; ++a)
    {
        FILE          *f = fopen(paths[a], "rb");
        unsigned char *buffer;
        long           size;
        long           data_offset;
        long           data_length;
        char           patient[96];
        int            n_signals;
        int            n_records;
        int            samples;
        int            age = 0;
        int            male = 1;
        int            start_hour = 0;
        int            count;
        person_t       person;
        const char    *name = base_name(paths[a]);

        if (f == NULL)
        {
            fprintf(stderr, "build_sleep_stages: не могу открыть %s\n", paths[a]);
            continue;
        }
        if (fseek(f, 0, SEEK_END) != 0)
        {
            fclose(f);
            continue;
        }
        size = ftell(f);
        if (size <= FIELD_SIZE)
        {
            fclose(f);
            continue;
        }
        rewind(f);
        buffer = (unsigned char *) malloc((size_t) size);
        if (buffer == NULL)
        {
            fclose(f);
            free(epochs);
            return 1;
        }
        if (fread(buffer, 1, (size_t) size, f) != (size_t) size)
        {
            free(buffer);
            fclose(f);
            continue;
        }
        fclose(f);

        copy_field(patient, (const char *) buffer + 8, 80);
        {
            char starttime[16];

            copy_field(starttime, (const char *) buffer + 176, 8);
            {
                const int hour = atoi(starttime);

                start_hour = (hour >= 0 && hour <= 23) ? hour : 0;
            }
        }
        n_signals = atoi((const char *) buffer + 252);
        n_records = atoi((const char *) buffer + 236);
        if (n_signals <= 0 || n_signals > MAX_SIGNALS || n_records <= 0)
        {
            free(buffer);
            continue;
        }
        data_offset = (long) FIELD_SIZE * (1 + n_signals);
        if (data_offset >= size)
        {
            free(buffer);
            continue;
        }
        /* Число отсчётов сигнала: в EDF шапка идёт поколоночно, столбец
         * отсчётов — последний. */
        samples = 0;
        {
            const long off_samples =
                (long) FIELD_SIZE + (long) n_signals * (16 + 80 + 8 + 8 + 8 + 8 + 8 + 80);
            char        nsamp[16];

            if (off_samples + 8 > size)
            {
                free(buffer);
                continue;
            }
            memcpy(nsamp, buffer + off_samples, 8);
            nsamp[8] = 0;
            samples  = atoi(nsamp);
        }
        if (samples <= 0)
        {
            free(buffer);
            continue;
        }
        /* Данные: n_records записей, в каждой по samples отсчётов на сигнал,
         * по два байта на отсчёт. */
        data_length = (long) n_records * (long) samples * 2L;
        if (data_offset + data_length > size)
        {
            data_length = size - data_offset;
        }
        count = parse_annotations(buffer + data_offset, data_length, epochs, MAX_EPOCHS);
        if (count <= 0)
        {
            free(buffer);
            continue;
        }
        /* Длительность эпохи: если её нет, эпоха кончается там, где начинается
         * следующая. */
        for (int i = 0; i < count; ++i)
        {
            if (epochs[i].duration <= 0.0)
            {
                epochs[i].duration = (i + 1 < count) ? (epochs[i + 1].onset - epochs[i].onset)
                                                    : 0.0;
            }
        }
        memset(&person, 0, sizeof(person));
        person.first_sleep_onset = -1.0;
        person.last_sleep_end    = -1.0;
        person.first_onset       = epochs[0].onset;
        for (int i = 0; i < count; ++i)
        {
            const double end = epochs[i].onset + epochs[i].duration;
            const int    stage = epochs[i].stage;

            if (end > person.last_end)
            {
                person.last_end = end;
            }
            if (stage >= 0 && stage < 8)
            {
                person.stage_seconds[stage] += epochs[i].duration;
            }
            /* Сон — всё, кроме бодрствования, движения и неизвестного. */
            if (stage >= 2 && stage <= 6)
            {
                if (person.first_sleep_onset < 0.0)
                {
                    person.first_sleep_onset = epochs[i].onset;
                }
                person.last_sleep_end = end;
                person.has_sleep = 1;
            }
            fprintf(file_epochs, "%s,%.2f,%.2f,%d,%s\n", name, epochs[i].onset, epochs[i].duration,
                    stage, epochs[i].text);
        }
        parse_patient(patient, &age, &male);
        {
            const double sleep_s = person.stage_seconds[2] + person.stage_seconds[3]
                                   + person.stage_seconds[4] + person.stage_seconds[5]
                                   + person.stage_seconds[6];
            const double span_s = person.last_end - person.first_onset;
            const double latency_s =
                (person.has_sleep && person.first_sleep_onset >= 0.0)
                    ? (person.first_sleep_onset - person.first_onset)
                    : 0.0;
            const double efficiency = (span_s > 0.0) ? (100.0 * sleep_s / span_s) : 0.0;
            /* Час засыпания и пробуждения в часах суток: момент из аннотаций
             * отсчитывается от начала записи, а начало записи в EDF задано
             * своим часом. */
            const double onset_clock =
                (person.first_sleep_onset >= 0.0)
                    ? (double) ((start_hour * 3600.0 + person.first_sleep_onset) / 3600.0)
                    : -1.0;
            const double end_clock =
                (person.last_sleep_end >= 0.0)
                    ? (double) ((start_hour * 3600.0 + person.last_sleep_end) / 3600.0)
                    : -1.0;

            fprintf(file_summary,
                    "%s,%d,%d,%d,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.2f,%.2f,%.2f,%.2f,"
                    "%.2f,%.2f,%.2f,%d\n",
                    name, age, male, count, sleep_s, person.stage_seconds[1],
                    person.stage_seconds[2], person.stage_seconds[3], person.stage_seconds[4],
                    person.stage_seconds[5], person.stage_seconds[6], person.stage_seconds[0],
                    person.stage_seconds[7], person.first_sleep_onset, person.last_sleep_end,
                    latency_s, efficiency, span_s, onset_clock, end_clock, start_hour);
        }
        free(buffer);
    }
    fclose(file_summary);
    fclose(file_epochs);
    free(epochs);
    return 0;
}
