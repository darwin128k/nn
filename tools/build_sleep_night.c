/* build_sleep_night.c — ночные дыхание и температура по фактическим эпохам сна.
 *
 * usage: build_sleep_night <psg_list.txt> <hyp_list.txt> <out.csv>
 *
 * На входе:
 *   psg_list.txt — файлы PSG (Sleep Cassette: с каналом oro-nasal и ректальным
 *                  термистором);
 *   hyp_list.txt — файлы гипнограмм: в них разметка стадий сна.
 *
 * На выходе — по человеку две пары чисел: как сейчас (окно часов суток 23-05,
 * окно целиком) и как по факту (только те секунды, когда человек спал, по
 * гипнограмме).
 *
 * Почему это разные числа. Нынешнее ночное окно — 23:00-05:00 по часам суток.
 * Но человек засыпает не в 23:00: в Sleep-EDF запись начинается в 14:50-17:00,
 * а сон у SC4001E0 лежит между 00:43 и 06:43. Окно 23-05 у него включает
 * полтора часа бодрствования и обрезает полтора часа сна. Дыхание и температура
 * в бодрствовании отличаются от сна, поэтому и ночная норма получалась другой.
 *
 * Как считается по факту:
 *   1. из гипнограммы собираются отрезки сна (стадии R, N1, N2, N3, N4);
 *   2. отрезки склеиваются в кластеры (пауза меньше часа — тот же кластер) и
 *      выбирается ночь — кластер с наибольшим количеством сна. Вечерняя
 *      дремота идёт раньше ночи, а ночь заканчивается последним пробуждением;
 *   3. в записи PSG считаются только отсчёты, попавшие в ночь;
 *   4. ночное значение — медиана по часам записи, в которых человек спал не
 *      меньше половины времени. Час, где спали 10 минут, оценку не даёт.
 *
 * Стадии сна считаются отдельно, по той же ночи: сколько секунд человек спал
 * в REM, N1, N2, N3 и N4, сколько всего спал (main_sleep_s) и сколько длился
 * период от засыпания до последнего пробуждения (main_period_s).
 * Это тот же ночной отрезок, по которому посчитаны дыхание и температура,
 * поэтому ночь в дыхании и ночь в стадиях — одна и та же.
 *
 * Частота дыхания — пересечения нуля ороназального потока: вдох и выдох дают
 * два пересечения, значит один цикл — полпериода дыхания.
 *
 * Обе величины печатаются рядом, чтобы сдвиг был виден.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64
#define MAX_EPOCHS 4096
#define MAX_LABEL 128
#define MAX_INTERVALS 4096
#define MAX_HOURS 64
#define MAX_PEOPLE 512

/**
 * @brief Правдоподобная температура тела, °C.
 *
 * У части записей Sleep-EDF масштаб температуры в шапке испорчен: пересчёт по
 * такой шапке даёт 14 °C. Такие значения — не измерение, а мусор, и в норму
 * они не идут.
 */
#define SLEEP_TEMP_PLAUSIBLE_MIN 34.0
#define SLEEP_TEMP_PLAUSIBLE_MAX 39.0

/** @brief Пауза между отрезками сна, больше которой ночь рвётся, с. */
#define NIGHT_GAP_SECONDS 3600.0

/** @brief Доля часа, которую человек должен проспать, чтобы час считался, с. */
#define HOUR_SLEEP_MIN_SECONDS 1800.0

/** @brief Один сигнал EDF: как он записан в шапке. */
typedef struct
{
    char   label[17];
    double phys_min;
    double phys_max;
    int    dig_min;
    int    dig_max;
    int    samples;
} signal_t;

/** @brief Отрезок сна: границы в секундах от начала записи и стадия. */
typedef struct
{
    double from;
    double to;
    int    stage;
} interval_t;

/** @brief Один час записи: числа по нему — старые и новые. */
typedef struct
{
    int    clock_hour;
    double crossings_all;
    double crossings_sleep;
    double sleep_seconds;
    double temperature_all;
    double temperature_all_count;
    double temperature_sleep;
    double temperature_sleep_count;
} hour_t;

/** @brief Человек: всё, что набрано по его записи. */
typedef struct
{
    char   file[64];
    int    age;
    int    male;
    hour_t hours[MAX_HOURS];
    int    hour_count;
} person_t;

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
 * @brief Разобрать поток байт аннотаций в отрезки сна.
 *
 * Запись аннотации: плюс, момент начала, необязательная длительность,
 * разделитель, один или несколько текстов, конец — нулём.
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
                    intervals[count].from  = onset;
                    intervals[count].to    = onset + (has_duration ? duration : 0.0);
                    intervals[count].stage = stage;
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
    *out_count = parse_annotations(buffer + data_offset, data_length, intervals, max_intervals);
    free(buffer);
    return 1;
}

/**
 * @brief Выделить ночь: кластер сна с наибольшим количеством сна.
 *
 * Кластер — ряд отрезков сна, между которыми пауза не больше порога. Ночь —
 * кластер с наибольшим количеством сна: вечерняя дремота в записи Sleep
 * Cassette идёт раньше ночи, а ночь заканчивается последним пробуждением.
 * Утренний короткий сон после долгого подъёма (у SC4232EV это 16 минут) в
 * ночь не входит: кластер с ночью в разы больше.
 *
 * Порог разрыва — час. Человек встаёт ночью в туалет и лежит дольше
 * получаса: ночь после этого продолжается, и резать её нельзя. При пороге в
 * десять минут ночь рвалась у 104 записей из 153, а медиана ночи падала с
 * 6,99 ч до 4,49 ч — это был артефакт порога, а не физиология.
 *
 * @return Число отрезков в ночном кластере.
 */
static int
night_episode(const interval_t *intervals, int count, interval_t *out, int max_out)
{
    int    best_from = 0;
    int    best_to   = 0;
    double best_sleep = -1.0;
    int    at        = 0;

    while (at < count)
    {
        const int from  = at;
        double    end   = intervals[at].to;
        double    sleep = intervals[at].to - intervals[at].from;

        while (at + 1 < count && (intervals[at + 1].from - end) <= NIGHT_GAP_SECONDS)
        {
            ++at;
            sleep += intervals[at].to - intervals[at].from;
            if (intervals[at].to > end)
            {
                end = intervals[at].to;
            }
        }
        if (sleep > best_sleep)
        {
            best_sleep = sleep;
            best_from = from;
            best_to   = at;
        }
        ++at;
    }
    {
        int written = 0;

        for (int i = best_from; i <= best_to && written < max_out; ++i)
        {
            out[written++] = intervals[i];
        }
        return written;
    }
}

/**
 * @brief Спал ли человек в момент @p t.
 *
 * Отрезки сна отсортированы по началу, поэтому указатель можно двигать вперёд.
 */
static int
in_sleep(double t, const interval_t *intervals, int count, int *cursor)
{
    while ((*cursor < count) && (intervals[*cursor].to <= t))
    {
        ++(*cursor);
    }
    if (*cursor >= count)
    {
        return 0;
    }
    return (t >= intervals[*cursor].from) && (t < intervals[*cursor].to);
}

/**
 * @brief Прочитать PSG и набрать числа по часам: старые (окно целиком) и новые
 *        (только главный эпизод сна).
 * @return 1, если запись прочитана; 0, если нет.
 */
static int
read_psg(const char *path, const interval_t *intervals, int interval_count, person_t *person)
{
    FILE     *f = fopen(path, "rb");
    char      header[FIELD_SIZE];
    char      patient[96];
    char     *block;
    signal_t  signals[MAX_SIGNALS];
    int       n_signals;
    int       n_records;
    double    record_seconds;
    int       start_hour;
    int       flow_index;
    int       temp_index;
    int      *offsets;
    short    *record;
    int       record_samples;
    int       age = 0;
    int       male = 1;
    int       cursor = 0;

    if (f == NULL)
    {
        return 0;
    }
    if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
    {
        fclose(f);
        return 0;
    }
    copy_field(patient, header + 8, 80);
    copy_field(person->file, base_name(path), (int) sizeof person->file);
    parse_patient(patient, &age, &male);
    person->age  = age;
    person->male = male;
    start_hour     = (header[176] - '0') * 10 + (header[177] - '0');
    if (start_hour < 0 || start_hour > 23)
    {
        start_hour = 0;
    }
    n_signals      = atoi(header + 252);
    n_records      = atoi(header + 236);
    record_seconds = atof(header + 244);
    if (n_signals <= 0 || n_signals > MAX_SIGNALS || n_records <= 0 || record_seconds <= 0.0)
    {
        fclose(f);
        return 0;
    }
    block = (char *) malloc((size_t) n_signals * FIELD_SIZE);
    if (block == NULL)
    {
        fclose(f);
        return 0;
    }
    if (fread(block, 1, (size_t) n_signals * FIELD_SIZE, f) != (size_t) n_signals * FIELD_SIZE)
    {
        free(block);
        fclose(f);
        return 0;
    }
    {
        const int off_label    = 0;
        const int off_transd  = n_signals * 16;
        const int off_unit    = off_transd + n_signals * 80;
        const int off_physmin = off_unit + n_signals * 8;
        const int off_physmax = off_physmin + n_signals * 8;
        const int off_digmin  = off_physmax + n_signals * 8;
        const int off_digmax  = off_digmin + n_signals * 8;
        const int off_prefilt = off_digmax + n_signals * 8;
        const int off_samples = off_prefilt + n_signals * 80;

        for (int i = 0; i < n_signals; ++i)
        {
            signal_t *s = &signals[i];

            copy_field(s->label, block + off_label + 16 * i, 16);
            s->phys_min = atof(block + off_physmin + 8 * i);
            s->phys_max = atof(block + off_physmax + 8 * i);
            s->dig_min  = atoi(block + off_digmin + 8 * i);
            s->dig_max  = atoi(block + off_digmax + 8 * i);
            s->samples  = atoi(block + off_samples + 8 * i);
        }
    }
    free(block);
    flow_index = -1;
    temp_index = -1;
    for (int i = 0; i < n_signals; ++i)
    {
        if (flow_index < 0 && strstr(signals[i].label, "Resp oro-nasal") != NULL)
        {
            flow_index = i;
        }
        if (temp_index < 0 && strstr(signals[i].label, "Temp rectal") != NULL)
        {
            temp_index = i;
        }
    }
    if (flow_index < 0 || temp_index < 0)
    {
        fclose(f);
        return 0;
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
        return 0;
    }
    {
        int at = 0;

        for (int i = 0; i < n_signals; ++i)
        {
            offsets[i] = at;
            at += signals[i].samples;
        }
    }
    person->hour_count = 0;
    for (int r = 0; r < n_records; ++r)
    {
        double flow_sum = 0.0;
        int    flow_n = 0;
        double flow_mean;
        int    previous_sign = 0;
        int    hour_index;
        hour_t *hour;
        double record_start = (double) r * record_seconds;

        if (fread(record, 1, (size_t) record_samples * sizeof(short), f) !=
            (size_t) record_samples * sizeof(short))
        {
            break;
        }
        for (int i = 0; i < signals[flow_index].samples; ++i)
        {
            const short  raw  = record[offsets[flow_index] + i];
            const double span =
                (double) (signals[flow_index].dig_max - signals[flow_index].dig_min);
            double        value;

            if (span == 0.0)
            {
                value = signals[flow_index].phys_min;
            }
            else
            {
                value = signals[flow_index].phys_min
                        + ((double) raw - (double) signals[flow_index].dig_min)
                              * (signals[flow_index].phys_max - signals[flow_index].phys_min)
                              / span;
            }
            flow_sum += value;
            ++flow_n;
        }
        flow_mean = (flow_n > 0) ? flow_sum / (double) flow_n : 0.0;
        hour_index = (int) (record_start / 3600.0);
        if (hour_index < 0 || hour_index >= MAX_HOURS)
        {
            continue;
        }
        if (person->hour_count <= hour_index)
        {
            person->hour_count = hour_index + 1;
        }
        hour = &person->hours[hour_index];
        hour->clock_hour = (start_hour + hour_index) % 24;
        for (int i = 0; i < signals[flow_index].samples; ++i)
        {
            const short  raw  = record[offsets[flow_index] + i];
            const double span =
                (double) (signals[flow_index].dig_max - signals[flow_index].dig_min);
            double        value;
            double        t;
            int           sign;
            int           asleep;

            if (span == 0.0)
            {
                value = signals[flow_index].phys_min;
            }
            else
            {
                value = signals[flow_index].phys_min
                        + ((double) raw - (double) signals[flow_index].dig_min)
                              * (signals[flow_index].phys_max - signals[flow_index].phys_min)
                              / span;
            }
            t     = record_start
                   + (double) i * record_seconds / (double) signals[flow_index].samples;
            sign  = (value - flow_mean >= 0.0) ? 1 : -1;
            asleep = in_sleep(t, intervals, interval_count, &cursor);
            if (previous_sign != 0 && sign != previous_sign)
            {
                hour->crossings_all += 1.0;
                if (asleep)
                {
                    hour->crossings_sleep += 1.0;
                }
            }
            previous_sign = sign;
            if (asleep)
            {
                hour->sleep_seconds += record_seconds / (double) signals[flow_index].samples;
            }
        }
        for (int i = 0; i < signals[temp_index].samples; ++i)
        {
            const short  raw  = record[offsets[temp_index] + i];
            const double span =
                (double) (signals[temp_index].dig_max - signals[temp_index].dig_min);
            double        value;
            double        t;
            int           asleep;

            if (span == 0.0)
            {
                value = signals[temp_index].phys_min;
            }
            else
            {
                value = signals[temp_index].phys_min
                        + ((double) raw - (double) signals[temp_index].dig_min)
                              * (signals[temp_index].phys_max - signals[temp_index].phys_min)
                              / span;
            }
            t = record_start + (double) i * record_seconds / (double) signals[temp_index].samples;
            hour->temperature_all += value;
            hour->temperature_all_count += 1.0;
            asleep = in_sleep(t, intervals, interval_count, &cursor);
            if (asleep)
            {
                hour->temperature_sleep += value;
                hour->temperature_sleep_count += 1.0;
            }
        }
    }
    free(offsets);
    free(record);
    fclose(f);
    return 1;
}

/** @brief Медиана набора. */
static double
median(double *values, int count)
{
    for (int i = 1; i < count; ++i)
    {
        const double key = values[i];
        int          j   = i - 1;

        while (j >= 0 && values[j] > key)
        {
            values[j + 1] = values[j];
            --j;
        }
        values[j + 1] = key;
    }
    if (count <= 0)
    {
        return 0.0;
    }
    if ((count % 2) == 1)
    {
        return values[count / 2];
    }
    return (values[count / 2 - 1] + values[count / 2]) / 2.0;
}

/** @brief Час ночи по часам суток: 23, 0…5. */
static int
is_night_hour(int clock_hour)
{
    return (clock_hour >= 23) || (clock_hour <= 5);
}

/**
 * @brief Прочитать поле «пациент» из шапки EDF.
 *
 * В Sleep-EDF у трёх записей Sleep Cassette поле пола в шапке PSG перевёрнуто:
 * SC4062E0, SC4231E0 и SC4742E0. Во всех трёх гипнограмма той же ночи пол
 * совпадает с полом второй ночи того же человека, то есть перевёрнуто именно
 * поле в PSG. Поэтому пол и возраст ночи берутся из гипнограммы, а расхождение
 * с шапкой PSG печатается.
 *
 * @return 1, если поле прочитано; 0, если нет.
 */
static int
read_patient(const char *path, char *out, int size)
{
    FILE *f = fopen(path, "rb");
    unsigned char header[88];

    if (f == NULL)
    {
        return 0;
    }
    if (fread(header, 1, sizeof header, f) != sizeof header)
    {
        fclose(f);
        return 0;
    }
    fclose(f);
    copy_field(out, (const char *) header + 8, 80);
    if (size > 0)
    {
        out[size - 1] = 0;
    }
    return 1;
}

/** @brief Гипнограмма одного человека: путь и отрезки сна. */
typedef struct
{
    char        key[64];
    interval_t *intervals;
    int         count;
    int         age;
    int         male;
} sleep_map_t;

int
main(int argc, char **argv)
{
    const char *path_psg;
    const char *path_hyp;
    const char *path_out;
    FILE       *file_out;
    FILE       *file_psg;
    FILE       *file_hyp;
    char        line[1024];
    sleep_map_t map[MAX_PEOPLE];
    int         map_count = 0;

    if (argc < 4)
    {
        fprintf(stderr, "usage: build_sleep_night <psg_list.txt> <hyp_list.txt> <out.csv>\n");
        return 1;
    }
    path_psg = argv[1];
    path_hyp = argv[2];
    path_out = argv[3];

    file_out = fopen(path_out, "wb");
    if (file_out == NULL)
    {
        fprintf(stderr, "build_sleep_night: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(file_out,
            "file,age,male,old_respiratory,new_respiratory,old_temperature,new_temperature,"
            "old_hours,new_hours,sleep_seconds,sleep_onset_clock,sleep_end_clock,"
            "main_sleep_s,main_period_s,main_rem_s,main_n1_s,main_n2_s,main_n3_s,main_n4_s\n");

    file_hyp = fopen(path_hyp, "r");
    if (file_hyp == NULL)
    {
        fprintf(stderr, "build_sleep_night: не могу открыть список %s\n", path_hyp);
        fclose(file_out);
        return 1;
    }
    while (fgets(line, sizeof(line), file_hyp) != NULL)
    {
        size_t n = strlen(line);
        int    count = 0;

        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
        {
            line[--n] = 0;
        }
        if (n == 0 || map_count >= MAX_PEOPLE)
        {
            continue;
        }
        map[map_count].intervals = (interval_t *) malloc(sizeof(interval_t) * MAX_INTERVALS);
        if (map[map_count].intervals == NULL)
        {
            break;
        }
        if (!read_hypnogram(line, map[map_count].intervals, MAX_INTERVALS, &count))
        {
            fprintf(stderr, "build_sleep_night: не читается %s\n", line);
            free(map[map_count].intervals);
            continue;
        }
        map[map_count].count = count;
        {
            int  n2 = 0;
            char key[64];
            char patient[96];

            while (base_name(line)[n2] != 0 && n2 < 7)
            {
                key[n2] = base_name(line)[n2];
                ++n2;
            }
            key[n2] = 0;
            memcpy(map[map_count].key, key, sizeof map[map_count].key);
            map[map_count].age  = 0;
            map[map_count].male = 1;
            if (read_patient(line, patient, (int) sizeof patient))
            {
                parse_patient(patient, &map[map_count].age, &map[map_count].male);
            }
        }
        ++map_count;
    }
    fclose(file_hyp);

    file_psg = fopen(path_psg, "r");
    if (file_psg == NULL)
    {
        fprintf(stderr, "build_sleep_night: не могу открыть список %s\n", path_psg);
        fclose(file_out);
        return 1;
    }
    while (fgets(line, sizeof(line), file_psg) != NULL)
    {
        size_t n = strlen(line);
        person_t person;
        char    psg_key[64];
        double  old_respiratory[MAX_HOURS];
        double  new_respiratory[MAX_HOURS];
        double  old_temperature[MAX_HOURS];
        double  new_temperature[MAX_HOURS];
        int     old_r = 0;
        int     new_r = 0;
        int     old_t = 0;
        int     new_t = 0;
        int     any_sleep_hour = 0;
        const interval_t *found = NULL;
        int     found_count = 0;
        int     found_age = 0;
        int     found_male = 1;

        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
        {
            line[--n] = 0;
        }
        if (n == 0)
        {
            continue;
        }
        memset(&person, 0, sizeof person);
        {
            int n2 = 0;

            while (base_name(line)[n2] != 0 && n2 < 7)
            {
                psg_key[n2] = base_name(line)[n2];
                ++n2;
            }
            psg_key[n2] = 0;
        }
        for (int i = 0; i < map_count; ++i)
        {
            if (strcmp(map[i].key, psg_key) == 0)
            {
                found       = map[i].intervals;
                found_count = map[i].count;
                found_age   = map[i].age;
                found_male  = map[i].male;
                break;
            }
        }
        if (found == NULL)
        {
            fprintf(stderr, "build_sleep_night: нет гипнограммы для %s\n", line);
            continue;
        }
        if (found_count > 0)
        {
            interval_t night_intervals[MAX_INTERVALS];
            const int  night_count =
                night_episode(found, found_count, night_intervals, MAX_INTERVALS);

            found       = night_intervals;
            found_count = night_count;
        }
        if (!read_psg(line, found, found_count, &person))
        {
            continue;
        }
        /* Пол и возраст ночи — из гипнограммы: в трёх файлах PSG поле пола
         * перевёрнуто, и без этого человек попадал бы в чужую ячейку. */
        if (person.male != found_male || person.age != found_age)
        {
            fprintf(stderr,
                    "build_sleep_night: %s — поле пациента PSG (%s, %d лет) расходится "
                    "с гипнограммой (%s, %d лет), взята гипнограмма\n",
                    person.file, person.male ? "муж" : "жен", person.age,
                    found_male ? "муж" : "жен", found_age);
        }
        person.male = found_male;
        person.age  = found_age;
        for (int h = 0; h < person.hour_count; ++h)
        {
            const hour_t *hour = &person.hours[h];
            const double  window_seconds = 3600.0;

            if (is_night_hour(hour->clock_hour))
            {
                if (hour->crossings_all > 0.0)
                {
                    old_respiratory[old_r++] =
                        hour->crossings_all * 60.0 / (2.0 * window_seconds);
                }
                /* Старое окно: температура за все отсчёты часа, а не только за
                 * сон — так считала старая выгрузка. */
                if (hour->temperature_all_count > 0.0)
                {
                    const double value = hour->temperature_all / hour->temperature_all_count;

                    if (value >= SLEEP_TEMP_PLAUSIBLE_MIN && value <= SLEEP_TEMP_PLAUSIBLE_MAX)
                    {
                        old_temperature[old_t++] = value;
                    }
                }
            }
            if (hour->sleep_seconds > 0.0)
            {
                any_sleep_hour = 1;
            }
        }
        for (int h = 0; h < person.hour_count; ++h)
        {
            const hour_t *hour = &person.hours[h];

            /* Новый путь: час, в котором человек спал не меньше половины
             * времени. Час, где спали 10 минут, оценку не даёт. */
            if (hour->sleep_seconds < HOUR_SLEEP_MIN_SECONDS)
            {
                continue;
            }
            if (hour->crossings_sleep > 0.0)
            {
                new_respiratory[new_r++] =
                    hour->crossings_sleep * 60.0 / (2.0 * hour->sleep_seconds);
            }
            if (hour->temperature_sleep_count > 0.0)
            {
                const double value = hour->temperature_sleep / hour->temperature_sleep_count;

                if (value >= SLEEP_TEMP_PLAUSIBLE_MIN && value <= SLEEP_TEMP_PLAUSIBLE_MAX)
                {
                    new_temperature[new_t++] = value;
                }
            }
        }
        (void) any_sleep_hour;
        {
            const double old_r_value = median(old_respiratory, old_r);
            const double new_r_value = median(new_respiratory, new_r);
            const double old_t_value = median(old_temperature, old_t);
            const double new_t_value = median(new_temperature, new_t);
            double       sleep_onset = -1.0;
            double       sleep_end   = -1.0;
            double       sleep_total = 0.0;
            double       stage_seconds[7] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};

            for (int h = 0; h < person.hour_count; ++h)
            {
                sleep_total += person.hours[h].sleep_seconds;
            }
            for (int i = 0; i < found_count; ++i)
            {
                if (found[i].to > found[i].from)
                {
                    if (sleep_onset < 0.0)
                    {
                        sleep_onset = found[i].from;
                    }
                    sleep_end = found[i].to;
                    /* Стадия сна этого отрезка: сколько секунд человек спал
                     * в REM, N1, N2, N3 или N4. */
                    if (found[i].stage >= 2 && found[i].stage <= 6)
                    {
                        stage_seconds[found[i].stage] += found[i].to - found[i].from;
                    }
                }
            }
            {
                const double main_sleep = stage_seconds[2] + stage_seconds[3] + stage_seconds[4]
                                          + stage_seconds[5] + stage_seconds[6];
                const double main_period = (sleep_onset >= 0.0) ? (sleep_end - sleep_onset) : 0.0;

                fprintf(file_out,
                        "%s,%d,%d,%.4f,%.4f,%.4f,%.4f,%d,%d,%.0f,%.2f,%.2f,"
                        "%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f\n",
                        person.file, person.age, person.male, old_r_value, new_r_value, old_t_value,
                        new_t_value, old_r, new_r, sleep_total, sleep_onset, sleep_end, main_sleep,
                        main_period, stage_seconds[2], stage_seconds[3], stage_seconds[4],
                        stage_seconds[5], stage_seconds[6]);
            }
        }
    }
    fclose(file_psg);
    for (int i = 0; i < map_count; ++i)
    {
        free(map[i].intervals);
    }
    fclose(file_out);
    return 0;
}
