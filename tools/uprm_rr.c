/* uprm_rr.c - дневная частота дыхания из IMU набора UPRM.
 *
 * usage: uprm_rr <people.csv> <каталог IMU> <out.csv> [diag]
 *
 * people.csv - демография (Participant ID, Gender, Age) из SubjectsInfo.xlsx,
 *              её пишет xlsx_rows.
 * out.csv    - по участнику: возраст, пол, число окон, ЧДД (медиана по всем
 *              окнам и по окнам покоя), движение в покое и найденный сдвиг
 *              меток активности.
 * out.csv.labels - свод по меткам активности: сколько окон, медиана ЧДД,
 *              медиана ЧСС и медиана движения.
 *
 * Откуда ЧДД: у каждого участника на груди акселерометр 50 Гц. Дыхание
 * двигает грудную клетку, поэтому модуль ускорения (|a|) колеблется с
 * частотой дыхания. Сигнал пропускается через полосовой Баттерворт 0,1-0,5 Гц
 * (вперёд и назад, чтобы фаза не гуляла), а частота внутри окна 30 с ищется
 * автокорреляцией: так сигнал устойчив при ходьбе и езде на велосипеде, где
 * амплитуда ускорения в разы больше дыхательной.
 *
 * Проверка выравнивания меток: в BiomarkersSubjectNN.csv вместе с меткой
 * активности лежит ЧСС. Сидя ЧСС и ЧДД низкие, на велосипеде высокие, поэтому
 * если метки встали на свои места, то в своде по меткам ЧСС и ЧДД идут
 * вместе.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Частота дискретизации IMU, Гц. */
#define FS 50.0

/** @brief Длина окна, с (в HealthRing окна по 30 с). */
#define WINDOW_SEC 30

/** @brief Нижняя частота полосы, Гц. */
#define BAND_LOW 0.1

/** @brief Верхняя частота полосы, Гц. */
#define BAND_HIGH 0.5

/** @brief Первые секунды записи, где фильтр ещё не устоялся. */
#define WARMUP_SEC 15

/** @brief Максимум секунд в записи. */
#define MAX_SEC 4000

/** @brief Максимум окон на участника. */
#define MAX_WINDOWS 200

/** @brief Максимум строк в демографии. */
#define MAX_PEOPLE 200

/** @brief Максимальный сдвиг выравнивания меток, с. */
#define MAX_SHIFT 300

/** @brief Максимум отсчётов в одной записи (50 Гц на 80 минут). */
#define MAX_SAMPLES 250000

/** @brief Скользящее среднее за 1 с (тяжесть и медленный дрейф). */
#define MA_SHORT 50

/** @brief Максимум разных меток активности. */
#define MAX_LABELS 32

/** @brief Число пи. */
#define PI 3.14159265358979323846

struct person
{
    int id;
    int male;
    int age;
};

struct win
{
    int   start_sec;
    int   label;
    float rr;
    float rr_peaks;
    float rr_spectrum;
    float hr;
    float quality;
    float amplitude;
    float motion;
};

/** @brief Биквад по схеме RBJ: полосовой фильтр. */
struct biquad
{
    float b0;
    float b1;
    float b2;
    float a1;
    float a2;
    float x1;
    float x2;
    float y1;
    float y2;
};

static struct person g_people[MAX_PEOPLE];
static int             g_people_count;
static float           g_raw[MAX_SAMPLES];
static float           g_lp[MAX_SAMPLES];
static float           g_vert[MAX_SAMPLES];
static float           g_bp[MAX_SAMPLES];

/** @brief Все окна всех участников: свод по меткам активности. */
static struct win g_all[MAX_WINDOWS * MAX_PEOPLE];
static int        g_all_count;

/** @brief Режим диагностики: печать пиков автокорреляции по окнам. */
static int g_diag;
static int g_diag_start;

static void
biquad_init(struct biquad *f, float f0, float bw)
{
    const float w0 = 2.0f * (float) PI * f0 / (float) FS;
    const float alpha = (float) sin((double) w0) / (2.0 * (double) (f0 / bw));
    const float a0 = 1.0f + alpha;

    f->b0 = alpha / a0;
    f->b1 = 0.0f;
    f->b2 = -alpha / a0;
    f->a1 = (-2.0f * (float) cos((double) w0)) / a0;
    f->a2 = (1.0f - alpha) / a0;
    f->x1 = 0.0f;
    f->x2 = 0.0f;
    f->y1 = 0.0f;
    f->y2 = 0.0f;
}

static float
biquad_step(struct biquad *f, float x)
{
    const float y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;

    f->x2 = f->x1;
    f->x1 = x;
    f->y2 = f->y1;
    f->y1 = y;
    return y;
}

/**
 * @brief Полосовая фильтрация сигнала вперёд и назад (фаза не гуляет).
 */
static void
bandpass(const float *in, float *out, int count)
{
    struct biquad f;

    biquad_init(&f, (float) sqrt((double) BAND_LOW * (double) BAND_HIGH), BAND_HIGH - BAND_LOW);
    for (int i = 0; i < count; ++i)
    {
        out[i] = biquad_step(&f, in[i]);
    }
    biquad_init(&f, (float) sqrt((double) BAND_LOW * (double) BAND_HIGH), BAND_HIGH - BAND_LOW);
    for (int i = count - 1; i >= 0; --i)
    {
        out[i] = biquad_step(&f, out[i]);
    }
}

/**
 * @brief Частота дыхания в окне по пикам: каждый вдох - один пик.
 *
 * Считаются пики с гистерезисом (порог - половина размаха) и защитным
 * интервалом в 1,5 с: чаще 40 вдохов в минуту человек не дышит.
 *
 * @param rr      Частота в 1/мин.
 * @param quality Размах сигнала в окне (насколько выражен дыхательный ритм).
 */
static void
window_rr_peaks(const float *signal, int n, float *rr, float *quality)
{
    const int   refractory = (int) (FS * 1.5);
    float       minimum = signal[0];
    float       maximum = signal[0];
    float       threshold;
    int         peaks = 0;
    int         last_peak = -refractory;
    int         rising = 0;

    for (int i = 1; i < n; ++i)
    {
        if (signal[i] < minimum)
        {
            minimum = signal[i];
        }
        if (signal[i] > maximum)
        {
            maximum = signal[i];
        }
    }
    *quality = maximum - minimum;
    threshold = 0.5f * (maximum + minimum);

    for (int i = 1; i < n; ++i)
    {
        if (!rising && signal[i] > threshold)
        {
            rising = 1;
        }
        else if (rising && signal[i] <= threshold)
        {
            rising = 0;
            if (i - last_peak >= refractory)
            {
                ++peaks;
                last_peak = i;
            }
        }
    }
    *rr = 60.0f * (float) peaks * (float) FS / (float) n;
}

/**
 * @brief Разбор строки CSV на поля (без кавычек и переводов строк).
 * @return Число полей.
 */
static int
split_line(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *cursor = line;

    while (count < max_fields)
    {
        char *comma = strchr(cursor, ',');

        fields[count++] = cursor;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        cursor = comma + 1;
    }
    return count;
}

static int
read_people(const char *path)
{
    char  line[1024];
    FILE *file = fopen(path, "rb");
    int   count = 0;

    if (file == NULL)
    {
        fprintf(stderr, "uprm_rr: не могу открыть %s\n", path);
        return -1;
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL && count < MAX_PEOPLE)
    {
        char *fields[8];
        int   n = split_line(line, fields, 8);
        int   id;

        if (n < 3)
        {
            continue;
        }
        id = atoi(fields[0]);
        if (id <= 0)
        {
            continue;
        }
        g_people[count].id = id;
        g_people[count].male = (fields[1][0] == 'M' || fields[1][0] == 'm') ? 1 : 0;
        g_people[count].age = atoi(fields[2]);
        ++count;
    }
    fclose(file);
    g_people_count = count;
    return count;
}

/**
 * @brief Метки активности и ЧСС участника: по 2 с.
 */
static int
read_labels(const char *path, int *labels, float *hr, int max_labels)
{
    char  line[256];
    FILE *file = fopen(path, "rb");
    int   count = 0;

    if (file == NULL)
    {
        return 0;
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL && count < max_labels)
    {
        char *fields[4];
        int   n = split_line(line, fields, 4);

        if (n < 3)
        {
            continue;
        }
        labels[count] = (int) atof(fields[2]);
        hr[count] = (n >= 2) ? (float) atof(fields[1]) : 0.0f;
        ++count;
    }
    fclose(file);
    return count;
}

/**
 * @brief Разбор одной строки IMU: модуль ускорения на груди и проекция
 *        ускорения на ось тяжести.
 *
 * Кватернион даёт ориентацию датчика, а значит и направление тяжести в его
 * системе координат. Проекция ускорения на это направление — это движение
 * грудной клетки вдоль тела, то есть дыхание.
 *
 * @return 1, если строка разобрана.
 */
static int
parse_row(char *line, float *mag, float *vertical)
{
    char *cursor = line;
    int   field;
    float ax = 0.0f;
    float ay = 0.0f;
    float az = 0.0f;
    float qw = 1.0f;
    float qx = 0.0f;
    float qy = 0.0f;
    float qz = 0.0f;

    for (field = 1; field <= 17; ++field)
    {
        char *comma = strchr(cursor, ',');

        if (comma == NULL)
        {
            return 0;
        }
        if (field <= 6)
        {
            const float value = (float) atof(cursor);

            if (field == 3)
            {
                qw = value;
            }
            else if (field == 4)
            {
                qx = value;
            }
            else if (field == 5)
            {
                qy = value;
            }
            else if (field == 6)
            {
                qz = value;
            }
        }
        else if (field >= 15)
        {
            const float value = (float) atof(cursor);

            if (field == 15)
            {
                ax = value;
            }
            else if (field == 16)
            {
                ay = value;
            }
            else
            {
                az = value;
            }
        }
        cursor = comma + 1;
    }
    *mag = sqrtf(ax * ax + ay * ay + az * az);

    /* Направление тяжести в системе датчика: третий столбец матрицы поворота. */
    {
        const float gx = 2.0f * (qx * qz + qw * qy);
        const float gy = 2.0f * (qy * qz - qw * qx);
        const float gz = 1.0f - 2.0f * (qx * qx + qy * qy);
        const float len = sqrtf(gx * gx + gy * gy + gz * gz);

        if (len > 1e-6f)
        {
            *vertical = (ax * gx + ay * gy + az * gz) / len;
        }
        else
        {
            *vertical = az;
        }
    }
    return 1;
}

/**
 * @brief Частота дыхания в окне по спектру: самый сильный пик в полосе.
 *
 * Перебираются частоты от 0,1 до 0,5 Гц с шагом 0,01 Гц, для каждой считается
 * амплитуда ДПФ. В отличие от подсчёта пиков, метод не зависит от порога и
 * не теряет неглубокие вдохи.
 *
 * @param rr      Частота в 1/мин.
 * @param quality Отношение сильнейшего пика к следующему.
 */
static void
window_rr_spectrum(const float *signal, int n, float *rr, float *quality)
{
    float    best_power = 0.0f;
    float    second_power = 0.0f;
    float    best_freq = 0.25f;
    float    mean = 0.0f;

    for (int i = 0; i < n; ++i)
    {
        mean += signal[i];
    }
    mean /= (float) n;

    for (int step = 0; step <= 40; ++step)
    {
        const float freq = 0.1f + 0.01f * (float) step;
        const float w = 2.0f * (float) PI * freq / (float) FS;
        float       re = 0.0f;
        float       im = 0.0f;

        for (int i = 0; i < n; ++i)
        {
            const float phase = w * (float) i;
            const float value = signal[i] - mean;

            re += value * cosf(phase);
            im += value * sinf(phase);
        }
        {
            const float power = re * re + im * im;

            if (g_diag)
            {
                fprintf(stderr, "спектр %.2f Гц: %.6f\n", (double) freq, (double) power);
            }
            /*
             * Частота ниже 0,2 Гц (12 вдохов в минуту) дыханием быть не
             * может: это нижняя клиническая граница частоты дыхания взрослого.
             * Такой пик в сигнале - это postural sway, раскачка тела, и он
             * затягивает оценку вниз. Поэтому пик ищется только от 0,2 Гц.
             */
            if (freq < 0.2f)
            {
                continue;
            }
            if (power > best_power)
            {
                second_power = best_power;
                best_power = power;
                best_freq = freq;
            }
            else if (power > second_power)
            {
                second_power = power;
            }
        }
    }
    *rr = best_freq * 60.0f;
    *quality = (second_power > 0.0f) ? (best_power / second_power) : 0.0f;
}

/**
 * @brief Частота дыхания в окне: автокорреляция полосового сигнала.
 * @param signal  Полосовой сигнал окна.
 * @param n       Число отсчётов в окне.
 * @param rr      Частота в 1/мин.
 * @param quality Нормированная корреляция на лучшем лаге.
 */
static void
window_rr(const float *signal, int n, float *rr, float *quality)
{
    const int lag_min = (int) (FS * 60.0 / 50.0);
    const int lag_max = (int) (FS * 60.0 / 10.0);
    float     mean = 0.0f;
    float     best = -2.0f;
    int       best_lag = lag_min;
    float     top[5];
    int       top_lag[5];
    int       top_count = 0;

    for (int i = 0; i < n; ++i)
    {
        mean += signal[i];
    }
    mean /= (float) n;

    for (int lag = lag_min; lag <= lag_max; ++lag)
    {
        float sum = 0.0f;
        float energy1 = 0.0f;
        float energy2 = 0.0f;

        for (int i = 0; i + lag < n; ++i)
        {
            const float a = signal[i] - mean;
            const float b = signal[i + lag] - mean;

            sum += a * b;
            energy1 += a * a;
            energy2 += b * b;
        }
        /* Нормировка по энергии самого лага: иначе короткий лаг всегда
         * выигрывает, и частота выходит за физиологические пределы. */
        if (energy1 > 0.0f && energy2 > 0.0f)
        {
            const float r = sum / sqrtf(energy1 * energy2);

            if (r > best)
            {
                best = r;
                best_lag = lag;
            }
            if (g_diag)
            {
                int at = top_count;

                while (at > 0 && top[at - 1] < r)
                {
                    --at;
                }
                if (at < 5)
                {
                    if (top_count < 5)
                    {
                        ++top_count;
                    }
                    for (int i = top_count - 1; i > at; --i)
                    {
                        top[i] = top[i - 1];
                        top_lag[i] = top_lag[i - 1];
                    }
                    top[at] = r;
                    top_lag[at] = lag;
                }
            }
        }
    }
    if (g_diag)
    {
        fprintf(stderr, "окно %d с: rr %.2f, r %.3f, пики:", g_diag_start, 60.0 * FS / best_lag,
                best);
        for (int i = 0; i < top_count; ++i)
        {
            fprintf(stderr, " %.1f/мин(r=%.2f)", 60.0 * FS / (float) top_lag[i], top[i]);
        }
        fprintf(stderr, "\n");
    }
    *rr = 60.0f * FS / (float) best_lag;
    *quality = best;
}

static float
median(const float *values, int count)
{
    float sorted[512];

    if (count <= 0)
    {
        return 0.0f;
    }
    if (count > 512)
    {
        count = 512;
    }
    memcpy(sorted, values, sizeof(float) * (size_t) count);
    for (int i = 1; i < count; ++i)
    {
        const float value = sorted[i];
        int         at = i;

        while (at > 0 && sorted[at - 1] > value)
        {
            sorted[at] = sorted[at - 1];
            --at;
        }
        sorted[at] = value;
    }
    if ((count % 2) == 1)
    {
        return sorted[count / 2];
    }
    return 0.5f * (sorted[count / 2 - 1] + sorted[count / 2]);
}

/**
 * @brief Один участник: чтение IMU, фильтр, окна, метки, сдвиг.
 */
static int
process_person(const struct person *person, const char *dir, struct win *windows, int *window_count,
               float *shift_out)
{
    char          path[512];
    char          line[1024];
    FILE         *file;
    int           labels[MAX_SEC * 2];
    float         hr_samples[MAX_SEC * 2];
    int           label_count;
    int           label_sec[MAX_SEC];
    float         hr_sec[MAX_SEC];
    float         motion[MAX_SEC];
    int           sample = 0;
    int           total = 0;
    int           seconds;
    float         ring_short[MA_SHORT];
    float         sum_short = 0.0f;
    int           index_short = 0;

    memset(ring_short, 0, sizeof(ring_short));
    label_count = 0;
    snprintf(path, sizeof(path), "%s/Subject%02d/BiomarkersSubject%02d.csv", dir, person->id,
             person->id);
    label_count = read_labels(path, labels, hr_samples, MAX_SEC * 2);

    snprintf(path, sizeof(path), "%s/Subject%02d/IMUSubject%02d.csv", dir, person->id, person->id);
    file = fopen(path, "rb");
    if (file == NULL)
    {
        fprintf(stderr, "uprm_rr: нет %s\n", path);
        return -1;
    }
    if (fgets(line, sizeof(line), file) == NULL)
    {
        fclose(file);
        return -1;
    }

    memset(motion, 0, sizeof(motion));
    memset(label_sec, 0, sizeof(label_sec));
    memset(hr_sec, 0, sizeof(hr_sec));

    while (fgets(line, sizeof(line), file) != NULL)
    {
        float mag = 0.0f;
        float vert = 0.0f;

        if (!parse_row(line, &mag, &vert))
        {
            continue;
        }
        if (sample < MAX_SAMPLES)
        {
            g_raw[sample] = mag;
            g_vert[sample] = vert;
            /* Скользящее среднее за 1 с: тяжесть и медленный дрейф. */
            sum_short += mag - ring_short[index_short];
            ring_short[index_short] = mag;
            index_short = (index_short + 1) % MA_SHORT;
            g_lp[sample] = sum_short / (float) MA_SHORT;
        }
        ++sample;
    }
    fclose(file);

    total = sample;
    seconds = total / (int) FS;
    if (seconds > MAX_SEC)
    {
        seconds = MAX_SEC;
    }
    bandpass(g_vert, g_bp, total);

    /* Движение по секундам: уход от тяжести, то есть всякое перемещение. */
    for (int t = 0; t < seconds; ++t)
    {
        float peak = 0.0f;

        for (int i = 0; i < (int) FS; ++i)
        {
            const int at = t * (int) FS + i;
            float     value;

            if (at >= total)
            {
                break;
            }
            value = fabsf(g_raw[at] - g_lp[at]);
            if (value > peak)
            {
                peak = value;
            }
        }
        motion[t] = peak;
    }

    /*
     * Метки активности в биомаркерах идут жёсткой лестницей: сидя 174 с,
     * затем активность по 294 с, снова сидя, и так пять активностей подряд.
     * В IMU время идёт своим счётом, поэтому начало нужно найти: перебираем
     * сдвиг и выбираем тот, при котором движение совпадает с раскладкой фаз
     * (сидя - движение тихое, активность - громкая).
     */
    {
        int   best_shift = 0;
        float best_score = -1e30f;

        for (int shift = 0; shift + label_count * 2 <= seconds; ++shift)
        {
            float score = 0.0f;

            for (int j = 0; j < label_count; ++j)
            {
                const int t0 = shift + j * 2;
                const int t1 = t0 + 2;
                float     sum = 0.0f;

                if (t1 > seconds)
                {
                    break;
                }
                for (int t = t0; t < t1; ++t)
                {
                    sum += motion[t];
                }
                if (labels[j] == 0)
                {
                    score -= sum;
                }
                else
                {
                    score += sum;
                }
            }
            if (score > best_score)
            {
                best_score = score;
                best_shift = shift;
            }
        }
        *shift_out = (float) best_shift;
        for (int t = 0; t < seconds; ++t)
        {
            const int j = (t - best_shift) / 2;

            if (j < 0 || j >= label_count)
            {
                label_sec[t] = -1;
                hr_sec[t] = 0.0f;
            }
            else
            {
                label_sec[t] = labels[j];
                hr_sec[t] = hr_samples[j];
            }
        }
    }

    /* Окна по 30 с. */
    for (int start = 0; start + WINDOW_SEC <= seconds; start += WINDOW_SEC)
    {
        float rr = 0.0f;
        float rr_peaks = 0.0f;
        float rr_spectrum = 0.0f;
        float spectrum_quality = 0.0f;
        float quality = 0.0f;
        float amplitude = 0.0f;
        float sum_motion = 0.0f;
        float hr_values[WINDOW_SEC];
        int   hr_count = 0;

        if (start < WARMUP_SEC)
        {
            continue;
        }
        g_diag_start = start;
        window_rr(&g_bp[start * (int) FS], WINDOW_SEC * (int) FS, &rr, &quality);
        window_rr_peaks(&g_bp[start * (int) FS], WINDOW_SEC * (int) FS, &rr_peaks, &amplitude);
        window_rr_spectrum(&g_bp[start * (int) FS], WINDOW_SEC * (int) FS, &rr_spectrum, &spectrum_quality);
        for (int i = 0; i < WINDOW_SEC; ++i)
        {
            sum_motion += motion[start + i];
            hr_values[hr_count++] = hr_sec[start + i];
        }
        if (window_count != NULL && *window_count < MAX_WINDOWS)
        {
            struct win *w = &windows[*window_count];

            w->start_sec = start;
            w->label = label_sec[start];
            w->rr = rr;
            w->rr_peaks = rr_peaks;
            w->rr_spectrum = rr_spectrum;
            w->hr = median(hr_values, hr_count);
            w->quality = quality;
            w->amplitude = amplitude;
            w->motion = sum_motion / (float) WINDOW_SEC;
            ++(*window_count);
        }
    }
    return 0;
}

int
main(int argc, char **argv)
{
    const char *path_people;
    const char *dir;
    const char *path_out;
    FILE       *out;

    if (argc < 4)
    {
        fprintf(stderr, "usage: uprm_rr <people.csv> <каталог IMU> <out.csv> [diag]\n");
        return 1;
    }
    path_people = argv[1];
    dir = argv[2];
    path_out = argv[3];

    if (argc > 4 && strcmp(argv[4], "diag") == 0)
    {
        g_diag = 1;
    }
    if (read_people(path_people) <= 0)
    {
        fprintf(stderr, "uprm_rr: демография пуста\n");
        return 1;
    }
    out = fopen(path_out, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "uprm_rr: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(out, "participant,age,male,windows,rr_all,rr_sit,motion_sit,shift\n");

    for (int i = 0; i < g_people_count; ++i)
    {
        struct win windows[MAX_WINDOWS];
        int        window_count = 0;
        float      shift = 0.0f;
        float      rr_values[MAX_WINDOWS];
        float      sit_values[MAX_WINDOWS];
        float      motion_sit = 0.0f;
        int        good = 0;
        int        sit_count = 0;

        if (process_person(&g_people[i], dir, windows, &window_count, &shift) != 0)
        {
            continue;
        }
        for (int w = 0; w < window_count; ++w)
        {
            if (windows[w].quality < 0.1f)
            {
                continue;
            }
            rr_values[good++] = windows[w].rr;
            if (windows[w].label == 0)
            {
                sit_values[sit_count++] = windows[w].rr;
                motion_sit += windows[w].motion;
            }
            if (g_all_count < MAX_WINDOWS * MAX_PEOPLE)
            {
                g_all[g_all_count++] = windows[w];
            }
        }
        if (sit_count > 0)
        {
            motion_sit /= (float) sit_count;
        }
        fprintf(out, "%d,%d,%d,%d,%.3f,%.3f,%.4f,%.0f\n", g_people[i].id, g_people[i].age,
                g_people[i].male, window_count, median(rr_values, good), median(sit_values, sit_count),
                motion_sit, shift);
    }
    fclose(out);

    /* Свод по меткам активности: метка 0 - это сидячая фаза протокола. */
    {
        FILE *summary;
        char  label_path[512];

        snprintf(label_path, sizeof(label_path), "%s.labels", path_out);
        summary = fopen(label_path, "wb");
        if (summary != NULL)
        {
            fprintf(summary, "label,windows,rr_median,rr_peaks_median,rr_spectrum_median,hr_median,motion_median\\n");
            for (int label = 0; label < MAX_LABELS; ++label)
            {
                float rr_values[MAX_WINDOWS * MAX_PEOPLE];
                float peak_values[MAX_WINDOWS * MAX_PEOPLE];
                float spectrum_values[MAX_WINDOWS * MAX_PEOPLE];
                float hr_values[MAX_WINDOWS * MAX_PEOPLE];
                float motion_values[MAX_WINDOWS * MAX_PEOPLE];
                int   count = 0;

                for (int i = 0; i < g_all_count; ++i)
                {
                    if (g_all[i].label != label)
                    {
                        continue;
                    }
                    rr_values[count] = g_all[i].rr;
                    peak_values[count] = g_all[i].rr_peaks;
                    spectrum_values[count] = g_all[i].rr_spectrum;
                    hr_values[count] = g_all[i].hr;
                    motion_values[count] = g_all[i].motion;
                    ++count;
                }
                if (count == 0)
                {
                    continue;
                }
                fprintf(summary, "%d,%d,%.3f,%.3f,%.3f,%.1f,%.4f\\n", label, count,
                        median(rr_values, count), median(peak_values, count),
                        median(spectrum_values, count), median(hr_values, count),
                        median(motion_values, count));
            }
            fclose(summary);
        }
    }
    return 0;
}
