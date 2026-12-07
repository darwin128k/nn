/* resp_rr2.c - частота дыхания по трём ремням набора Alsagri (Sci Data 2026).
 *
 * usage: resp_rr2 <каталог с CSV участников> <out.csv>
 *
 * Вход: CSV, выгруженные xlsx_rows: ID, PZT, RIP, Force, Task, Label.
 * Выход: по участнику и задаче - частота дыхания по каждому ремню и по трём
 *        независимым оценщикам, плюс разброс между ремнями.
 *
 * Метод - порт авторского (Befor_And_After_PreprocessData.mlx и
 * Cross_corelation.mlx набора "Respiratory Dataset from Three Different
 * Wearable Belt Sensors", Zenodo 23023871):
 *   detrend (линейный) -> butter(2, 0.1-1.0 Гц) -> filtfilt -> сглаживание
 *   Савицкого-Голэя (0.7 с, порядок 3) -> гейты активности rms < 0.05 или
 *   range < 0.2 -> окна 30 с с перекрытием 50 %.
 *
 * Частоту внутри окна считают три независимых способа, чтобы не верить
 * одному: пик спектра (DFT с параболической интерполяцией), максимум
 * нормированной автокорреляции и подсчёт пересечений нуля. Если ремни
 * сходятся между собой, дыхание видно по-настоящему; если расходятся -
 * это артефакт, а не дыхание.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Частота дискретизации, Гц. */
#define FS 10.0

/** @brief Окно анализа, с. */
#define WINDOW_SEC 30

/** @brief Шаг окон, с (50 % перекрытия). */
#define STEP_SEC 15

/** @brief Нижняя частота полосы, Гц. */
#define BAND_LOW 0.1

/** @brief Верхняя частота полосы, Гц. */
#define BAND_HIGH 1.0

/** @brief Нижняя частота поиска дыхания, Гц (7,8 /мин). */
#define RR_SEARCH_LOW 0.13

/** @brief Верхняя частота поиска дыхания, Гц (33 /мин). */
#define RR_SEARCH_HIGH 0.55

/** @brief Гейт активности: минимальный RMS отфильтрованного сигнала. */
#define GATE_RMS 0.05

/** @brief Гейт активности: минимальный размах отфильтрованного сигнала. */
#define GATE_RANGE 0.2

/** @brief Максимум строк в файле участника. */
#define MAX_ROWS 40000

/** @brief Максимум окон на отрезок. */
#define MAX_WINDOWS 256

/** @brief Число точек частотной сетки для оценки по спектру. */
#define FFT_GRID 451

/** @brief Число пи. */
#define PI 3.14159265358979323846

/** @brief Ширина окна сглаживания Савицкого-Голэя, отсчётов. */
#define SG_HALF 3

/** @brief Порядок полинома Савицкого-Голэя. */
#define SG_ORDER 3

struct biquad
{
    double b0;
    double b1;
    double b2;
    double a1;
    double a2;
    double x1;
    double x2;
    double y1;
    double y2;
};

static void
biquad_init(struct biquad *f, double b0, double b1, double b2, double a1, double a2)
{
    f->b0 = b0;
    f->b1 = b1;
    f->b2 = b2;
    f->a1 = a1;
    f->a2 = a2;
    f->x1 = 0.0;
    f->x2 = 0.0;
    f->y1 = 0.0;
    f->y2 = 0.0;
}

static double
biquad_step(struct biquad *f, double x)
{
    const double y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;

    f->x2 = f->x1;
    f->x1 = x;
    f->y2 = f->y1;
    f->y1 = y;
    return y;
}

/**
 * @brief Отклик секции на одной частоте (для нормировки усиления).
 */
static void
section_response(const struct biquad *f, double omega, double *re, double *im)
{
    const double cw = cos(omega);
    const double sw = sin(omega);
    const double c2w = cos(2.0 * omega);
    const double s2w = sin(2.0 * omega);
    const double num_re = f->b0 + f->b1 * cw + f->b2 * c2w;
    const double num_im = -(f->b1 * sw + f->b2 * s2w);
    const double den_re = 1.0 + f->a1 * cw + f->a2 * c2w;
    const double den_im = -(f->a1 * sw + f->a2 * s2w);
    const double den = den_re * den_re + den_im * den_im;

    *re = (num_re * den_re + num_im * den_im) / den;
    *im = (num_im * den_re - num_re * den_im) / den;
}

/**
 * @brief Проектирование полосового Баттерворта 2-го порядка (butter(2, bandpass)).
 *
 * Аналоговый прототип 2-го порядка имеет полюса -1/sqrt(2) +- j/sqrt(2).
 * Переход нижних частот в полосу даёт 4 полюса, затем билинейное
 * преобразование с предварительной перегонкой частот. Нули - на частоте
 * геометрического среднего. Усиление нормируется к единице в этой точке,
 * как это делает MATLAB.
 */
static int
butter_bandpass(double fs, double f_low, double f_high, struct biquad *sections)
{
    const double wl = 2.0 * fs * tan(PI * f_low / fs);
    const double wh = 2.0 * fs * tan(PI * f_high / fs);
    const double w0 = sqrt(wl * wh);
    const double bw = wh - wl;
    const double c = 2.0 * fs;
    double       pre[4];
    double       pim[4];
    int          count = 0;

    /* Прототип 2-го порядка Баттерворта: s^2 + sqrt(2)*s + 1.
     * Переход в полосу даёт полином s^4 + sqrt(2)*bw*s^3 + (bw^2 + 2*w0^2)*s^2
     * + sqrt(2)*bw*w0^2*s + w0^4, который раскладывается на два квадратных
     * множителя s^2 + a*s + w0^2 с коэффициентами
     * a = (bw/2)*(sqrt(2) +- j*sqrt(2)). */
    {
        const double ar[2] = {0.5 * bw * 1.41421356237309504880, 0.5 * bw * 1.41421356237309504880};
        const double ai[2] = {0.5 * bw * 1.41421356237309504880, -0.5 * bw * 1.41421356237309504880};

        for (int k = 0; k < 2; ++k)
        {
            const double dr = ar[k] * ar[k] - ai[k] * ai[k] - 4.0 * w0 * w0;
            const double di = 2.0 * ar[k] * ai[k];
            const double mag = sqrt(dr * dr + di * di);
            const double sr = sqrt(0.5 * (mag + dr));
            const double si = (di >= 0.0) ? sqrt(0.5 * (mag - dr)) : -sqrt(0.5 * (mag - dr));

            for (int r = 0; r < 2; ++r)
            {
                const double re = 0.5 * (-ar[k] + ((r == 0) ? sr : -sr));
                const double im = 0.5 * (-ai[k] + ((r == 0) ? si : -si));
                const double nr = c + re;
                const double ni = im;
                const double drr = c - re;
                const double dii = -im;
                const double den = drr * drr + dii * dii;

                pre[count] = (nr * drr + ni * dii) / den;
                pim[count] = (ni * drr - nr * dii) / den;
                ++count;
            }
        }
    }
    /* Нули полосового фильтра: пара в нуле частот (s = 0), то есть
     * в цифровом виде (1 - z^-1)^2. Нулей на центральной частоте у
     * Баттерворта нет: максимум дают полюса. */
    const double zero_re = 1.0;
    const double zero_im = 0.0;

    /* Сопрягаем полюса в пары и собираем две секции. */
    int used[4] = {0, 0, 0, 0};
    int section = 0;

    for (int i = 0; i < 4; ++i)
    {
        if (used[i] != 0)
        {
            continue;
        }
        for (int j = 0; j < 4; ++j)
        {
            if ((j != i) && (used[j] == 0) && (fabs(pre[j] - pre[i]) < 1e-9) && (fabs(pim[j] + pim[i]) < 1e-9))
            {
                const double pole_abs = pre[i] * pre[i] + pim[i] * pim[i];
                const double zero_abs = zero_re * zero_re + zero_im * zero_im;

                biquad_init(&sections[section], 1.0, -2.0 * zero_re, zero_abs, -2.0 * pre[i], pole_abs);
                if (section == 1)
                {
                    /* Нули делятся между секциями: во второй их нет. */
                    sections[section].b1 = 0.0;
                    sections[section].b2 = 0.0;
                }
                used[i] = 1;
                used[j] = 1;
                ++section;
                break;
            }
        }
    }
    if (section != 2)
    {
        return 0;
    }

    /* Нормировка усиления к единице на геометрическом среднем. */
    {
        const double omega = 2.0 * PI * sqrt(f_low * f_high) / fs;
        double       re = 1.0;
        double       im = 0.0;

        for (int s = 0; s < 2; ++s)
        {
            double part_re;
            double part_im;
            double new_re;

            section_response(&sections[s], omega, &part_re, &part_im);
            new_re = re * part_re - im * part_im;
            im = re * part_im + im * part_re;
            re = new_re;
        }
        const double mag = sqrt(re * re + im * im);

        if (mag > 1e-12)
        {
            sections[0].b0 /= mag;
            sections[0].b1 /= mag;
            sections[0].b2 /= mag;
        }
    }
    if (getenv("RESP_DEBUG") != NULL)
    {
        for (int k = 0; k < 4; ++k)
        {
            fprintf(stderr, "pole %d: %.12f %+.12fj\n", k, pre[k], pim[k]);
        }
        for (int s = 0; s < 2; ++s)
        {
            fprintf(stderr, "section %d: b=%.9f %.9f %.9f a=%.9f %.9f\n", s, sections[s].b0, sections[s].b1,
                    sections[s].b2, sections[s].a1, sections[s].a2);
        }
    }
    return 2;
}

/**
 * @brief Применение секций последовательно (одним проходом).
 */
static void
apply_sections(const struct biquad *sections, int count, const double *in, double *out, int n)
{
    memcpy(out, in, sizeof(double) * (size_t) n);

    for (int s = 0; s < count; ++s)
    {
        struct biquad state = sections[s];

        for (int i = 0; i < n; ++i)
        {
            out[i] = biquad_step(&state, out[i]);
        }
    }
}

/**
 * @brief Нулевая фаза (filtfilt): прямой проход и обратный проход.
 */
static void
filtfilt(const struct biquad *sections, int count, double *signal, int n, double *scratch)
{
    apply_sections(sections, count, signal, scratch, n);
    for (int i = 0; i < n; ++i)
    {
        signal[i] = scratch[n - 1 - i];
    }
    apply_sections(sections, count, signal, scratch, n);
    for (int i = 0; i < n; ++i)
    {
        signal[i] = scratch[n - 1 - i];
    }
}

/**
 * @brief Снятие линейного тренда (как MATLAB detrend).
 */
static void
detrend_linear(double *signal, int n)
{
    double sum_x = 0.0;
    double sum_y = 0.0;
    double sum_xx = 0.0;
    double sum_xy = 0.0;

    for (int i = 0; i < n; ++i)
    {
        const double x = (double) i;

        sum_x += x;
        sum_y += signal[i];
        sum_xx += x * x;
        sum_xy += x * signal[i];
    }
    const double den = (double) n * sum_xx - sum_x * sum_x;

    if (fabs(den) < 1e-12)
    {
        return;
    }
    const double slope = ((double) n * sum_xy - sum_x * sum_y) / den;
    const double intercept = (sum_y - slope * sum_x) / (double) n;

    for (int i = 0; i < n; ++i)
    {
        signal[i] -= intercept + slope * (double) i;
    }
}

/**
 * @brief Решение системы (4x4) методом Гаусса.
 */
static int
solve4(double m[4][5], double *out)
{
    for (int col = 0; col < 4; ++col)
    {
        int    pivot = col;
        double best = fabs(m[col][col]);

        for (int row = col + 1; row < 4; ++row)
        {
            if (fabs(m[row][col]) > best)
            {
                best = fabs(m[row][col]);
                pivot = row;
            }
        }
        if (best < 1e-12)
        {
            return 0;
        }
        if (pivot != col)
        {
            for (int k = 0; k < 5; ++k)
            {
                const double tmp = m[col][k];

                m[col][k] = m[pivot][k];
                m[pivot][k] = tmp;
            }
        }
        for (int row = col + 1; row < 4; ++row)
        {
            const double factor = m[row][col] / m[col][col];

            for (int k = col; k < 5; ++k)
            {
                m[row][k] -= factor * m[col][k];
            }
        }
    }
    for (int row = 3; row >= 0; --row)
    {
        double sum = m[row][4];

        for (int k = row + 1; k < 4; ++k)
        {
            sum -= m[row][k] * out[k];
        }
        out[row] = sum / m[row][row];
    }
    return 1;
}

/**
 * @brief Коэффициенты сглаживания Савицкого-Голэя (окно 2*half+1, порядок order).
 */
static int
savgol_coefficients(int half, int order, double *coef)
{
    const int count = 2 * half + 1;
    double    m[4][5];
    double    u[4];

    for (int i = 0; i < 4; ++i)
    {
        for (int j = 0; j < 5; ++j)
        {
            m[i][j] = 0.0;
        }
    }
    (void) order;
    for (int t = -half; t <= half; ++t)
    {
        double basis[4];

        basis[0] = 1.0;
        basis[1] = (double) t;
        basis[2] = (double) (t * t);
        basis[3] = (double) (t * t * t);
        for (int i = 0; i < 4; ++i)
        {
            for (int j = 0; j < 4; ++j)
            {
                m[i][j] += basis[i] * basis[j];
            }
        }
    }
    /* Решаем S * u = e0: u - вектор, дающий значение в центре окна. */
    for (int i = 0; i < 4; ++i)
    {
        m[i][4] = (i == 0) ? 1.0 : 0.0;
    }
    if (solve4(m, u) == 0)
    {
        return 0;
    }
    for (int k = 0; k < count; ++k)
    {
        const int t = k - half;
        double    basis[4];

        basis[0] = 1.0;
        basis[1] = (double) t;
        basis[2] = (double) (t * t);
        basis[3] = (double) (t * t * t);
        coef[k] = 0.0;
        for (int i = 0; i < 4; ++i)
        {
            coef[k] += u[i] * basis[i];
        }
    }
    return 1;
}

/**
 * @brief Сглаживание Савицкого-Голэя с отражением краёв.
 */
static void
savgol(const double *in, double *out, int n, const double *coef, int half)
{
    for (int i = 0; i < n; ++i)
    {
        double sum = 0.0;

        for (int k = -half; k <= half; ++k)
        {
            int index = i + k;

            if (index < 0)
            {
                index = -index - 1;
            }
            if (index >= n)
            {
                index = 2 * n - index - 1;
            }
            if ((index < 0) || (index >= n))
            {
                index = i;
            }
            sum += coef[k + half] * in[index];
        }
        out[i] = sum;
    }
}

/**
 * @brief RMS и размах отрезка.
 */
static void
signal_stats(const double *signal, int n, double *rms, double *range)
{
    double sum = 0.0;
    double low = signal[0];
    double high = signal[0];

    for (int i = 0; i < n; ++i)
    {
        sum += signal[i];
        if (signal[i] < low)
        {
            low = signal[i];
        }
        if (signal[i] > high)
        {
            high = signal[i];
        }
    }
    const double mean = sum / (double) n;
    double       acc = 0.0;

    for (int i = 0; i < n; ++i)
    {
        const double d = signal[i] - mean;

        acc += d * d;
    }
    *rms = sqrt(acc / (double) n);
    *range = high - low;
}

/**
 * @brief Частота узла сетки, Гц.
 */
static double
grid_freq(int index);

/**
 * @brief Пять наибольших пиков спектра в окне.
 */
struct peaks
{
    double freq[5];
    double rel[5];
};

/**
 * @brief Пики спектра в окне: DFT по сетке частот, локальные максимумы,
 *        параболическая интерполяция по трём соседним точкам.
 */
static void
spectral_peaks(const double *window, int n, const double *grid_cos, const double *grid_sin, struct peaks *out)
{
    static double mag[FFT_GRID];
    double        best[5];
    int           best_index[5];

    for (int k = 0; k < FFT_GRID; ++k)
    {
        double re = 0.0;
        double im = 0.0;

        for (int i = 0; i < n; ++i)
        {
            re += window[i] * grid_cos[(size_t) k * (size_t) n + (size_t) i];
            im += window[i] * grid_sin[(size_t) k * (size_t) n + (size_t) i];
        }
        mag[k] = sqrt(re * re + im * im);
    }
    for (int i = 0; i < 5; ++i)
    {
        best[i] = -1.0;
        best_index[i] = -1;
    }
    for (int k = 1; k < FFT_GRID - 1; ++k)
    {
        if ((mag[k] <= mag[k - 1]) || (mag[k] <= mag[k + 1]))
        {
            continue;
        }
        for (int slot = 0; slot < 5; ++slot)
        {
            if (mag[k] > best[slot])
            {
                for (int move = 4; move > slot; --move)
                {
                    best[move] = best[move - 1];
                    best_index[move] = best_index[move - 1];
                }
                best[slot] = mag[k];
                best_index[slot] = k;
                break;
            }
        }
    }
    const double top = (best[0] > 0.0) ? best[0] : 1.0;

    for (int slot = 0; slot < 5; ++slot)
    {
        const int k = best_index[slot];

        if (k < 0)
        {
            out->freq[slot] = 0.0;
            out->rel[slot] = 0.0;
            continue;
        }
        double freq = grid_freq(k);

        if ((k > 0) && (k < FFT_GRID - 1))
        {
            const double left = log10(mag[k - 1] + 1e-30);
            const double mid = log10(mag[k] + 1e-30);
            const double right = log10(mag[k + 1] + 1e-30);
            const double den = (left - 2.0 * mid + right);

            if (fabs(den) > 1e-18)
            {
                const double shift = 0.5 * (left - right) / den;
                const double step = (BAND_HIGH - BAND_LOW) / (double) (FFT_GRID - 1);

                freq += shift * step;
            }
        }
        out->freq[slot] = freq;
        out->rel[slot] = mag[k] / top;
    }
}

/**
 * @brief Выбор пика дыхания: самый высокий из пиков в физиологическом диапазоне.
 */
static double
pick_peak(const struct peaks *pk)
{
    int    best = -1;
    double best_rel = -1.0;

    for (int slot = 0; slot < 5; ++slot)
    {
        if ((pk->freq[slot] >= RR_SEARCH_LOW) && (pk->freq[slot] <= RR_SEARCH_HIGH) && (pk->rel[slot] > best_rel))
        {
            best_rel = pk->rel[slot];
            best = slot;
        }
    }
    if (best < 0)
    {
        best = 0;
    }
    return pk->freq[best];
}

/**
 * @brief Частота узла сетки, Гц.
 */
static double
grid_freq(int index)
{
    const double step = (BAND_HIGH - BAND_LOW) / (double) (FFT_GRID - 1);

    return BAND_LOW + step * (double) index;
}

/**
 * @brief Частота по максимуму нормированной автокорреляции.
 */
static double
autocorr_rr(const double *window, int n)
{
    const int lag_min = (int) (FS / RR_SEARCH_HIGH);
    const int lag_max = (int) (FS / RR_SEARCH_LOW);
    double       mean = 0.0;
    double       best = -1e30;
    int          best_lag = lag_min;
    double       values[512];

    for (int i = 0; i < n; ++i)
    {
        mean += window[i];
    }
    mean /= (double) n;

    for (int lag = lag_min; lag <= lag_max && lag < n; ++lag)
    {
        double sum = 0.0;

        for (int i = 0; i + lag < n; ++i)
        {
            sum += (window[i] - mean) * (window[i + lag] - mean);
        }
        const double r = sum / (double) (n - lag);

        values[lag] = r;
        if (r > best)
        {
            best = r;
            best_lag = lag;
        }
    }
    if (best_lag > lag_min && best_lag < lag_max)
    {
        const double left = values[best_lag - 1];
        const double mid = values[best_lag];
        const double right = values[best_lag + 1];
        const double den = (left - 2.0 * mid + right);

        if (fabs(den) > 1e-18)
        {
            const double shift = 0.5 * (left - right) / den;

            return 60.0 * FS / (double) best_lag / (1.0 + shift);
        }
    }
    return 60.0 * FS / (double) best_lag;
}

/**
 * @brief Частота по пересечениям нуля (сигнал без среднего).
 */
static double
zerocross_rr(const double *window, int n)
{
    double mean = 0.0;
    int    crossings = 0;

    for (int i = 0; i < n; ++i)
    {
        mean += window[i];
    }
    mean /= (double) n;
    for (int i = 1; i < n; ++i)
    {
        const double a = window[i - 1] - mean;
        const double b = window[i] - mean;

        if (((a < 0.0) && (b >= 0.0)) || ((a >= 0.0) && (b < 0.0)))
        {
            ++crossings;
        }
    }
    return (double) crossings * FS * 60.0 / (2.0 * (double) n);
}

static double
median_of(const double *values, int count)
{
    double sorted[MAX_WINDOWS];

    if (count <= 0)
    {
        return 0.0;
    }
    if (count > MAX_WINDOWS)
    {
        count = MAX_WINDOWS;
    }
    memcpy(sorted, values, sizeof(double) * (size_t) count);
    for (int i = 1; i < count; ++i)
    {
        const double value = sorted[i];
        int          at = i;

        while ((at > 0) && (sorted[at - 1] > value))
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
    return 0.5 * (sorted[count / 2 - 1] + sorted[count / 2]);
}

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

static void
unquote(char *value)
{
    const size_t len = strlen(value);

    if ((len >= 2U) && (value[0] == '"') && (value[len - 1U] == '"'))
    {
        memmove(value, value + 1, len - 2U);
        value[len - 2U] = 0;
    }
}

int
main(int argc, char **argv)
{
    char  path[1024];
    char  line[1024];
    FILE *dir_list;
    FILE *out;
    FILE *peaks_out;
    char  names[256][64];
    int   name_count = 0;
    static const char *belt_names[3] = {"rip", "pzt", "force"};
    struct biquad sections[2];
    double        sg_coef[2 * SG_HALF + 1];
    double       *grid_cos;
    double       *grid_sin;

    if (argc < 2)
    {
        fprintf(stderr, "usage: resp_rr2 <каталог CSV> <out.csv> | resp_rr2 check\n");
        return 1;
    }
    if (strcmp(argv[1], "check") == 0)
    {
        /* Самопроверка фильтра: |H(f)| в полосе и за её краями. */
        struct biquad probe[2];

        if (butter_bandpass(FS, BAND_LOW, BAND_HIGH, probe) != 2)
        {
            fprintf(stderr, "resp_rr2: не удалось спроектировать фильтр\n");
            return 1;
        }
        const double probe_freq[] = {0.02, 0.05, 0.1, 0.15, 0.3162, 0.5, 0.8, 1.0, 1.5, 3.0};

        for (size_t k = 0; k < sizeof(probe_freq) / sizeof(probe_freq[0]); ++k)
        {
            const double omega = 2.0 * PI * probe_freq[k] / FS;
            double       re = 1.0;
            double       im = 0.0;

            for (int s = 0; s < 2; ++s)
            {
                double part_re;
                double part_im;
                double new_re;

                section_response(&probe[s], omega, &part_re, &part_im);
                new_re = re * part_re - im * part_im;
                im = re * part_im + im * part_re;
                re = new_re;
            }
            fprintf(stdout, "f=%.4f Гц  |H|=%.4f  (%.2f дБ)\n", probe_freq[k], sqrt(re * re + im * im),
                    20.0 * log10(sqrt(re * re + im * im) + 1e-30));
        }
        return 0;
    }
    if (butter_bandpass(FS, BAND_LOW, BAND_HIGH, sections) != 2)
    {
        fprintf(stderr, "resp_rr2: не удалось спроектировать фильтр\n");
        return 1;
    }
    if (savgol_coefficients(SG_HALF, SG_ORDER, sg_coef) == 0)
    {
        fprintf(stderr, "resp_rr2: не удалось посчитать коэффициенты сглаживания\n");
        return 1;
    }

    /* Сетка частот для оценки по спектру: cos/sin заранее. */
    grid_cos = (double *) malloc(sizeof(double) * (size_t) FFT_GRID * (size_t) (WINDOW_SEC * (int) FS));
    grid_sin = (double *) malloc(sizeof(double) * (size_t) FFT_GRID * (size_t) (WINDOW_SEC * (int) FS));
    if ((grid_cos == NULL) || (grid_sin == NULL))
    {
        fprintf(stderr, "resp_rr2: нет памяти под сетку частот\n");
        return 1;
    }
    for (int k = 0; k < FFT_GRID; ++k)
    {
        const double w = 2.0 * PI * grid_freq(k) / FS;

        for (int i = 0; i < WINDOW_SEC * (int) FS; ++i)
        {
            grid_cos[(size_t) k * (size_t) (WINDOW_SEC * (int) FS) + (size_t) i] = cos(w * (double) i);
            grid_sin[(size_t) k * (size_t) (WINDOW_SEC * (int) FS) + (size_t) i] = sin(w * (double) i);
        }
    }

    snprintf(path, sizeof(path), "%s/list.txt", argv[1]);
    dir_list = fopen(path, "rb");
    if (dir_list == NULL)
    {
        fprintf(stderr, "resp_rr2: нет списка %s\n", path);
        return 1;
    }
    while ((fgets(line, sizeof(line), dir_list) != NULL) && (name_count < 256))
    {
        size_t len = strlen(line);

        while ((len > 0U) && ((line[len - 1U] == '\n') || (line[len - 1U] == '\r')))
        {
            line[--len] = 0;
        }
        if (len > 0U)
        {
            snprintf(names[name_count], sizeof(names[0]), "%s", line);
            ++name_count;
        }
    }
    fclose(dir_list);

    out = fopen(argv[2], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "resp_rr2: не могу создать %s\n", argv[2]);
        return 1;
    }
    {
        static char peaks_path[1200];

        if (argc >= 4)
        {
            snprintf(peaks_path, sizeof(peaks_path), "%s", argv[3]);
        }
        else
        {
            snprintf(peaks_path, sizeof(peaks_path), "%s.peaks", argv[2]);
        }
        peaks_out = fopen(peaks_path, "wb");
        if (peaks_out == NULL)
        {
            fprintf(stderr, "resp_rr2: не могу создать %s\n", peaks_path);
            return 1;
        }
        fprintf(peaks_out, "participant,task,belt,window,p1,p2,p3,p4,p5,r1,r2,r3,r4,r5\n");
    }
    fprintf(out, "participant,task,rows,windows,rr_rip_fft,rr_pzt_fft,rr_force_fft,"
                 "rr_rip_acf,rr_pzt_acf,rr_force_acf,rr_rip_zc,spread_fft\n");

    for (int f = 0; f < name_count; ++f)
    {
        static double rip[MAX_ROWS];
        static double pzt[MAX_ROWS];
        static double force[MAX_ROWS];
        static char   task[MAX_ROWS][32];
        static char   id[64];
        int           count = 0;

        snprintf(path, sizeof(path), "%s/%s", argv[1], names[f]);
        {
            FILE *in = fopen(path, "rb");

            if (in == NULL)
            {
                continue;
            }
            if (fgets(line, sizeof(line), in) != NULL)
            {
                /* шапка */
            }
            while ((fgets(line, sizeof(line), in) != NULL) && (count < MAX_ROWS))
            {
                char *fields[8];
                int   n = split_line(line, fields, 8);

                if (n < 5)
                {
                    continue;
                }
                if (count == 0)
                {
                    unquote(fields[0]);
                    snprintf(id, sizeof(id), "%s", fields[0]);
                }
                unquote(fields[4]);
                snprintf(task[count], sizeof(task[0]), "%s", fields[4]);
                rip[count] = atof(fields[2]);
                pzt[count] = atof(fields[1]);
                force[count] = atof(fields[3]);
                ++count;
            }
            fclose(in);
        }
        if (count <= 0)
        {
            continue;
        }

        /* Данные идут подряд по задачам, поэтому режем файл на отрезки. */
        for (int i = 0; i < count;)
        {
            int j = i;

            while ((j < count) && (strcmp(task[j], task[i]) == 0))
            {
                ++j;
            }

            {
                static double filtered[MAX_ROWS];
                static double scratch[MAX_ROWS];
                static double smoothed[MAX_ROWS];
                double       rr_fft[3][MAX_WINDOWS];
                double       rr_acf[3][MAX_WINDOWS];
                double       rr_zc[3][MAX_WINDOWS];
                int          n_rr[3];
                const int    win = WINDOW_SEC * (int) FS;
                const int    step = STEP_SEC * (int) FS;
                int          windows = 0;
                double       median_fft[3];
                double       median_acf[3];
                double       median_zc[3];

                for (int s = 0; s < 3; ++s)
                {
                    n_rr[s] = 0;
                }

                for (int s = 0; s < 3; ++s)
                {
                    const double *source = (s == 0) ? rip : ((s == 1) ? pzt : force);
                    double        rms;
                    double        range;

                    for (int k = i; k < j; ++k)
                    {
                        filtered[k] = source[k];
                    }
                    detrend_linear(&filtered[i], j - i);
                    filtfilt(sections, 2, &filtered[i], j - i, scratch);
                    savgol(&filtered[i], &smoothed[i], j - i, sg_coef, SG_HALF);
                    signal_stats(&smoothed[i], j - i, &rms, &range);
                    if ((rms < GATE_RMS) || (range < GATE_RANGE))
                    {
                        continue;
                    }
                    for (int start = i; (start + win) <= j; start += step)
                    {
                        double window[512];
                        double mean = 0.0;

                        for (int k = 0; k < win; ++k)
                        {
                            window[k] = smoothed[start + k];
                            mean += window[k];
                        }
                        mean /= (double) win;
                        for (int k = 0; k < win; ++k)
                        {
                            window[k] -= mean;
                        }
                        if (n_rr[s] < MAX_WINDOWS)
                        {
                            struct peaks pk;

                            spectral_peaks(window, win, grid_cos, grid_sin, &pk);
                            rr_fft[s][n_rr[s]] = 60.0 * pick_peak(&pk);
                            rr_acf[s][n_rr[s]] = autocorr_rr(window, win);
                            rr_zc[s][n_rr[s]] = zerocross_rr(window, win);
                            fprintf(peaks_out, "%s,%s,%s,%d,%.4f,%.4f,%.4f,%.4f,%.4f,%.3f,%.3f,%.3f,%.3f,%.3f\n",
                                    id, task[i], belt_names[s], n_rr[s], pk.freq[0], pk.freq[1], pk.freq[2], pk.freq[3],
                                    pk.freq[4], pk.rel[0], pk.rel[1], pk.rel[2], pk.rel[3], pk.rel[4]);
                            ++n_rr[s];
                        }
                    }
                    if (s == 0)
                    {
                        windows = n_rr[0];
                    }
                }

                for (int s = 0; s < 3; ++s)
                {
                    median_fft[s] = median_of(rr_fft[s], n_rr[s]);
                    median_acf[s] = median_of(rr_acf[s], n_rr[s]);
                    median_zc[s] = median_of(rr_zc[s], n_rr[s]);
                }
                const double spread = fmax(fmax(median_fft[0], median_fft[1]), median_fft[2])
                                      - fmin(fmin(median_fft[0], median_fft[1]), median_fft[2]);

                fprintf(out, "%s,%s,%d,%d,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n", id, task[i], j - i,
                        windows, median_fft[0], median_fft[1], median_fft[2], median_acf[0], median_acf[1],
                        median_acf[2], median_zc[0], spread);
            }
            i = j;
        }
    }
    fclose(out);
    free(grid_cos);
    free(grid_sin);
    return 0;
}
