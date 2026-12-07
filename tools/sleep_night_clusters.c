/* sleep_night_clusters.c — ночь как кластер сна: сколько ночей рвётся и насколько.
 *
 * usage: sleep_night_clusters <sleep_stages_epochs.csv> <gap_seconds> <out.csv>
 *
 * На входе — эпохи из build_sleep_stages (file,onset_s,duration_s,stage,text).
 *
 * На выходе — по записи: сколько кластеров сна в записи, какой из них ночь,
 * сколько в нём сна и сколько сна осталось в остальных кластерах (дремота).
 *
 * Кластер — ряд отрезков сна, между которыми пауза не больше порога. Ночь —
 * кластер, в котором лежит последний сон записи: вечерняя дремота в записи
 * Sleep Cassette идёт раньше ночи, а ночь заканчивается последним пробуждением.
 *
 * Порог разрыва — параметр: 600 с (десять минут) режет ночь на части, когда
 * человек встал в туалет и лежит дольше десяти минут.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_EPOCHS 4096
#define MAX_CLUSTERS 64
#define MAX_FILES 512

/** @brief Отрезок сна: начало, конец, стадия. */
typedef struct
{
    double from;
    double to;
    int    stage;
} segment_t;

/** @brief Кластер сна: отрезки подряд, паузы между ними меньше порога. */
typedef struct
{
    double from;
    double to;
    double sleep_s;
} cluster_t;

/** @brief Одна запись: её сон и её кластеры. */
typedef struct
{
    char      file[64];
    segment_t segments[MAX_EPOCHS];
    int       segment_count;
    cluster_t clusters[MAX_CLUSTERS];
    int       cluster_count;
} record_t;

static record_t g_records[MAX_FILES];
static int      g_record_count = 0;

/**
 * @brief Найти запись по имени файла или создать новую.
 *
 * @return Запись; если список полон — ::lh_null.
 */
static record_t *
find_record(const char *file)
{
    for (int i = 0; i < g_record_count; ++i)
    {
        if (strcmp(g_records[i].file, file) == 0)
        {
            return &g_records[i];
        }
    }
    if (g_record_count >= MAX_FILES)
    {
        return NULL;
    }
    {
        record_t *record = &g_records[g_record_count++];

        memset(record, 0, sizeof(*record));
        snprintf(record->file, sizeof(record->file), "%s", file);
        return record;
    }
}

/**
 * @brief Разбить сон на кластеры по порогу разрыва.
 *
 * @param record Запись.
 * @param gap_seconds Пауза, больше которой разрывает ночь.
 * @return Число кластеров.
 */
static int
build_clusters(record_t *record, double gap_seconds)
{
    int    count = 0;
    double end   = 0.0;

    for (int i = 0; i < record->segment_count; ++i)
    {
        const segment_t *segment = &record->segments[i];

        if (count == 0 || segment->from - end > gap_seconds)
        {
            if (count >= MAX_CLUSTERS)
            {
                break;
            }
            ++count;
            record->clusters[count - 1].from    = segment->from;
            record->clusters[count - 1].to      = segment->to;
            record->clusters[count - 1].sleep_s = segment->to - segment->from;
            end = segment->to;
            continue;
        }
        if (segment->to > end)
        {
            end = segment->to;
        }
        record->clusters[count - 1].to      = end;
        record->clusters[count - 1].sleep_s += segment->to - segment->from;
    }
    record->cluster_count = count;
    return count;
}

int
main(int argc, char **argv)
{
    const char *path_epochs;
    const char *path_out;
    double      gap_seconds;
    FILE       *file_epochs;
    FILE       *file_out;
    char        line[1024];

    if (argc < 4)
    {
        fprintf(stderr, "usage: sleep_night_clusters <epochs.csv> <gap_seconds> <out.csv>\n");
        return 1;
    }
    path_epochs  = argv[1];
    gap_seconds  = atof(argv[2]);
    path_out     = argv[3];

    file_epochs = fopen(path_epochs, "r");
    if (file_epochs == NULL)
    {
        fprintf(stderr, "sleep_night_clusters: не могу открыть %s\n", path_epochs);
        return 1;
    }
    if (fgets(line, sizeof(line), file_epochs) == NULL)
    {
        fclose(file_epochs);
        return 1;
    }
    while (fgets(line, sizeof(line), file_epochs) != NULL)
    {
        char   file[64];
        double onset = 0.0;
        double duration = 0.0;
        int    stage = 0;
        char   text[64];
        int    fields;
        record_t *record;

        fields = sscanf(line, "%63[^,],%lf,%lf,%d,%63[^,\n]", file, &onset, &duration, &stage, text);
        if (fields < 4)
        {
            continue;
        }
        if (stage < 2 || stage > 6 || duration <= 0.0)
        {
            continue;
        }
        record = find_record(file);
        if (record == NULL || record->segment_count >= MAX_EPOCHS)
        {
            continue;
        }
        record->segments[record->segment_count].from  = onset;
        record->segments[record->segment_count].to    = onset + duration;
        record->segments[record->segment_count].stage = stage;
        ++record->segment_count;
    }
    fclose(file_epochs);

    file_out = fopen(path_out, "wb");
    if (file_out == NULL)
    {
        fprintf(stderr, "sleep_night_clusters: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(file_out,
            "file,clusters,night_from_s,night_to_s,night_sleep_s,night_span_s,other_sleep_s,"
            "total_sleep_s,longest_sleep_s,longest_from_s,longest_to_s,longest_span_s,"
            "night_is_longest\n");
    for (int i = 0; i < g_record_count; ++i)
    {
        record_t *record = &g_records[i];
        int       count  = build_clusters(record, gap_seconds);
        double    total  = 0.0;
        double    longest = 0.0;
        double    other  = 0.0;
        double    night_sleep = 0.0;
        double    night_from = 0.0;
        double    night_to = 0.0;
        double    longest_from = 0.0;
        double    longest_to = 0.0;

        for (int c = 0; c < count; ++c)
        {
            total += record->clusters[c].sleep_s;
            if (record->clusters[c].sleep_s > longest)
            {
                longest = record->clusters[c].sleep_s;
                longest_from = record->clusters[c].from;
                longest_to = record->clusters[c].to;
            }
        }
        if (count > 0)
        {
            /* Ночь — кластер с последним сном записи: он последний по времени. */
            const int night = count - 1;

            night_sleep = record->clusters[night].sleep_s;
            night_from = record->clusters[night].from;
            night_to   = record->clusters[night].to;
            for (int c = 0; c < count - 1; ++c)
            {
                other += record->clusters[c].sleep_s;
            }
        }
        fprintf(file_out,
                "%s,%d,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%d\n", record->file,
                count, night_from, night_to, night_sleep, night_to - night_from, other, total,
                longest, longest_from, longest_to, longest_to - longest_from,
                (count > 0 && night_sleep >= longest) ? 1 : 0);
    }
    fclose(file_out);
    fprintf(stderr, "sleep_night_clusters: записей %d, порог %.0f с\n", g_record_count, gap_seconds);
    return 0;
}
