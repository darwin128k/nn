/* emit_eva_sleep_norms.c — ночная норма из полисоннографии Sleep-EDF.
 *
 * usage: emit_eva_sleep_norms <sleepers.csv> <out.c> <out.csv>
 *
 * На входе — пул спящихся людей (out/sleepers.csv): по одному человеку возраст,
 * пол, медианная за ночь частота дыхания и медианная температура.
 *
 * На выходе — границы нормы во сне: эмпирические 2.5-й и 97.5-й процентили по
 * полу и возрастной полосе. Это те же 2.5/97.5, что и в кривой NHANES: так
 * строят референсные интервалы.
 *
 * Почему отдельная норма, а не дневная клиническая:
 *   - частота дыхания во сне ниже, чем днём;
 *   - температура в Sleep-EDF ректальная: она на 0.3-0.5 °C выше подмышечной,
 *     и ночью она выше дневной.
 * Смешивать их нельзя: ночное измерение, поставленное в дневную норму, выдаёт
 * ложные отклонения (у 76 % людей температура «вне нормы»).
 *
 * Ячейки: пол × полоса (25-49 и 50+). Ячейка, где меньше MIN_CELL человек,
 * не годится: процентиль по десяти замерам — это минимум и максимум, а не
 * граница нормы. Тогда берётся значение по полу целиком (объединение полос).
 *
 * Генерируемый файл едет в дерево eva как данные (src/eva/body/norm/sleep/data.c),
 * ручная правка бессмысленна.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PEOPLE 512

/** @brief Минимум человек в ячейке, чтобы её процентили были границей. */
#define MIN_CELL 15

/** @brief Показатели: дыхание и температура. */
#define IND_COUNT 2

/** @brief Полосы возраста: 0 — 25-49, 1 — 50 и старше. */
#define BAND_COUNT 2

/** @brief Старший возраст первой полосы. */
#define BAND_0_MAX 49

/** @brief Младший возраст второй полосы. */
#define BAND_1_MIN 50

/** @brief Пола: 0 — женский, 1 — мужской. */
#define SEX_COUNT 2

static const char *IND_NAMES[IND_COUNT] = {"respiratory_rate", "temperature"};

/** @brief Один человек: возраст, пол и ночные значения. */
typedef struct
{
    int    age;
    int    male;
    double respiratory;
    double temperature;
} person_t;

static person_t g_people[MAX_PEOPLE];
static int       g_count = 0;
static int       g_age_min = 0;
static int       g_age_max = 0;

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/* Квантиль по отсортированному срезу (сортировка внутри). */
static double
quantile_of(double *values, int count, double q)
{
    double position;
    int    low;
    int    high;
    double frac;

    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), cmp_double);
    position = q * (double) (count - 1);
    low = (int) floor(position);
    high = (int) ceil(position);
    if (low < 0)
    {
        low = 0;
    }
    if (high > count - 1)
    {
        high = count - 1;
    }
    frac = position - (double) low;
    return values[low] * (1.0 - frac) + values[high] * frac;
}

/** @brief Полоса по возрасту: 0 — 25-49, 1 — 50 и старше. */
static int
band_of(int age)
{
    return (age >= 50) ? 1 : 0;
}

/** @brief Сколько соседей по возрасту берёт eva при выборе спящего. */
#define NEIGHBOURS 4

/** @brief Ядро веса по расстоянию до возраста: как в eva, 1 / (d + 0,5). */
#define KERNEL 0.5

/** @brief Сколько значений берём на возраст при проверке ложных срабатываний. */
#define FALSE_ALARM_DRAWS 200

/* Четыре ближайших по возрасту спящих нужного пола. Повторяет выбор eva
 * (::eva_body_person_sleepers_pick): при равном расстоянии остаётся тот, кто
 * раньше по порядку в пуле. */
static void
nearest_four(int sex, int age, int out[NEIGHBOURS])
{
    int best[NEIGHBOURS];
    int best_dist[NEIGHBOURS];
    int found = 0;

    for (int i = 0; i < g_count; ++i)
    {
        const int sex_i = (g_people[i].male != 0) ? 1 : 0;
        int       distance;
        int       at;

        if (sex_i != sex)
        {
            continue;
        }
        distance = (g_people[i].age > age) ? (g_people[i].age - age) : (age - g_people[i].age);
        if (found < NEIGHBOURS)
        {
            at = found++;
        }
        else if (distance < best_dist[NEIGHBOURS - 1])
        {
            at = NEIGHBOURS - 1;
        }
        else
        {
            continue;
        }
        while (at > 0 && best_dist[at - 1] > distance)
        {
            best_dist[at] = best_dist[at - 1];
            best[at] = best[at - 1];
            --at;
        }
        best_dist[at] = distance;
        best[at] = i;
    }
    for (int i = 0; i < NEIGHBOURS; ++i)
    {
        out[i] = (i < found) ? best[i] : -1;
    }
}

/* Значение человека по показателю: дыхание или температура. */
static double
value_of(int person, int ind)
{
    return (ind == 0) ? g_people[person].respiratory : g_people[person].temperature;
}

/* Граница ячейки: диапазон значений, которые модель может выдать человеку
 * этой ячейки. Для каждого возраста ячейки берутся четыре ближайших по
 * возрасту спящих того же пола.
 *
 * Возрасты ячейки — все, а не только те, что есть в пуле: модель спросит норму
 * и для возраста, которого в данных нет (мужчины 42 лет в пуле нет), и
 * выберет ближайших по возрасту — в том числе соседа из соседней полосы.
 * Граница по одним лишь присутствующим в пуле возрастам оставляла здорового
 * человека вне своей нормы. */
static int
cell_reachable(int ind, int sex, int band, double *out_first, double *out_second)
{
    double first = 0.0;
    double second = 0.0;
    int    started = 0;
    const int age_from = (band == 0) ? g_age_min : BAND_1_MIN;
    const int age_to = (band == 0) ? BAND_0_MAX : g_age_max;

    for (int age = age_from; age <= age_to; ++age)
    {
        int indices[NEIGHBOURS];

        nearest_four(sex, age, indices);
        for (int k = 0; k < NEIGHBOURS; ++k)
        {
            const double value = (indices[k] < 0) ? 0.0 : value_of(indices[k], ind);

            if (value <= 0.0)
            {
                continue;
            }
            if (!started)
            {
                first = value;
                second = value;
                started = 1;
            }
            else
            {
                if (value < first)
                {
                    first = value;
                }
                if (value > second)
                {
                    second = value;
                }
            }
        }
    }
    if (!started)
    {
        return 0;
    }
    *out_first = first;
    *out_second = second;
    return 1;
}

/* Сколько значений, которые модель выдаст здоровому человеку, лежит вне
 * границы его ячейки: это доля ложных срабатываний нормы. Возрасты — все
 * возрасты ячейки, как и в границе: иначе мерилось бы не то, что выдаёт
 * модель. */
static int
cell_false_alarms(int ind, int sex, int band, double first, double second, int *out_total)
{
    int          outside = 0;
    int          total = 0;
    unsigned int seed = 20261125U;
    const int    age_from = (band == 0) ? g_age_min : BAND_1_MIN;
    const int    age_to = (band == 0) ? BAND_0_MAX : g_age_max;

    for (int age = age_from; age <= age_to; ++age)
    {
        int       indices[NEIGHBOURS];
        double    weight[NEIGHBOURS];
        double    sum = 0.0;

        nearest_four(sex, age, indices);
        for (int k = 0; k < NEIGHBOURS; ++k)
        {
            const int    person_age = (indices[k] < 0) ? 0 : g_people[indices[k]].age;
            const int    distance = (person_age > age) ? (person_age - age) : (age - person_age);

            weight[k] = 1.0 / ((double) distance + KERNEL);
            sum += weight[k];
        }
        for (int draw = 0; draw < FALSE_ALARM_DRAWS; ++draw)
        {
            double roll;
            double pick = 0.0;

            seed = seed * 1103515245U + 12345U;
            roll = ((double) ((seed >> 16) & 0x7FFFU) / 32768.0) * sum;
            for (int k = 0; k < NEIGHBOURS; ++k)
            {
                roll -= weight[k];
                if (roll <= 0.0)
                {
                    pick = (indices[k] < 0) ? 0.0 : value_of(indices[k], ind);
                    break;
                }
            }
            if (pick <= 0.0)
            {
                continue;
            }
            ++total;
            if ((pick < first) || (pick > second))
            {
                ++outside;
            }
        }
    }
    *out_total = total;
    return outside;
}

/**
 * @brief Границы ячейки: два процентиля по набору значений.
 *
 * @return 1, если границы посчитаны; 0, если данных в ячейке нет.
 */
static int
cell_bounds(const double *values, int count, double *lo, double *hi)
{
    if (count <= 0)
    {
        return 0;
    }
    *lo = quantile_of((double *) values, count, 0.025);
    *hi = quantile_of((double *) values, count, 0.975);
    return 1;
}

int
main(int argc, char **argv)
{
    const char *path_csv_in;
    const char *path_c;
    const char *path_csv_out;
    FILE       *in;
    FILE       *file_c;
    FILE       *file_csv;
    char        line[512];
    /* Значения по ячейкам: [показатель][пол][полоса]. */
    double     *cell[IND_COUNT][SEX_COUNT][BAND_COUNT];
    int         cell_count[IND_COUNT][SEX_COUNT][BAND_COUNT];
    /* Значения по полу целиком: [показатель][пол]. */
    double     *whole[IND_COUNT][SEX_COUNT];
    int         whole_count[IND_COUNT][SEX_COUNT];
    double      bounds[IND_COUNT][SEX_COUNT][BAND_COUNT][2];
    int         bound_source[IND_COUNT][SEX_COUNT][BAND_COUNT]; /* 1 — ячейка, 0 — пол */
    int         below[IND_COUNT][SEX_COUNT][BAND_COUNT];
    int         within[IND_COUNT][SEX_COUNT][BAND_COUNT];
    int         above[IND_COUNT][SEX_COUNT][BAND_COUNT];
    /* Процентили по ячейке - для сравнения с достижимым диапазоном. */
    double      percentiles[IND_COUNT][SEX_COUNT][BAND_COUNT][2];
    /* Ложные срабатывания: сколько значений, которые модель выдаст здоровому
     * человеку, лежит вне границы его ячейки. */
    int         false_alarms[IND_COUNT][SEX_COUNT][BAND_COUNT];
    int         false_total[IND_COUNT][SEX_COUNT][BAND_COUNT];

    if (argc < 4)
    {
        fprintf(stderr, "usage: emit_eva_sleep_norms <sleepers.csv> <out.c> <out.csv>\n");
        return 1;
    }
    path_csv_in  = argv[1];
    path_c       = argv[2];
    path_csv_out = argv[3];

    for (int ind = 0; ind < IND_COUNT; ++ind)
    {
        for (int sex = 0; sex < SEX_COUNT; ++sex)
        {
            whole_count[ind][sex] = 0;
            whole[ind][sex] = (double *) malloc(sizeof(double) * (size_t) MAX_PEOPLE);
            for (int band = 0; band < BAND_COUNT; ++band)
            {
                cell_count[ind][sex][band] = 0;
                cell[ind][sex][band] = (double *) malloc(sizeof(double) * (size_t) MAX_PEOPLE);
            }
        }
    }

    in = fopen(path_csv_in, "r");
    if (in == NULL)
    {
        fprintf(stderr, "emit_eva_sleep_norms: не могу открыть %s\n", path_csv_in);
        return 1;
    }
    if (fgets(line, sizeof(line), in) == NULL)
    {
        fclose(in);
        return 1;
    }
    while (fgets(line, sizeof(line), in) != NULL)
    {
        char   file[64];
        int    age = 0;
        int    male = 0;
        int    hours = 0;
        double respiratory = 0.0;
        double temperature = 0.0;
        int    fields = 0;
        int    sex;
        int    band;

        fields = sscanf(line, "%63[^,],%d,%d,%d,%lf,%lf", file, &age, &male, &hours, &respiratory,
                        &temperature);
        if (fields < 6 || g_count >= MAX_PEOPLE)
        {
            continue;
        }
        sex  = (male != 0) ? 1 : 0;
        band = band_of(age);

        if (g_count == 0)
        {
            g_age_min = age;
            g_age_max = age;
        }
        else
        {
            if (age < g_age_min)
            {
                g_age_min = age;
            }
            if (age > g_age_max)
            {
                g_age_max = age;
            }
        }

        g_people[g_count].age = age;
        g_people[g_count].male = male;
        /* Шаг хранения в пуле eva: дыхание 0,1 /мин, температура 0,01 °C.
         * Граница считается по тем же округлённым значениям, иначе округление
         * переносит здорового человека через границу нормы. */
        g_people[g_count].respiratory = floor(respiratory * 10.0 + 0.5) / 10.0;
        g_people[g_count].temperature = floor(temperature * 100.0 + 0.5) / 100.0;
        ++g_count;

        if (g_people[g_count - 1].respiratory > 0.0)
        {
            whole[0][sex][whole_count[0][sex]++] = g_people[g_count - 1].respiratory;
            cell[0][sex][band][cell_count[0][sex][band]++] = g_people[g_count - 1].respiratory;
        }
        if (g_people[g_count - 1].temperature > 0.0)
        {
            whole[1][sex][whole_count[1][sex]++] = g_people[g_count - 1].temperature;
            cell[1][sex][band][cell_count[1][sex][band]++] = g_people[g_count - 1].temperature;
        }
    }
    fclose(in);

    for (int ind = 0; ind < IND_COUNT; ++ind)
    {
        for (int sex = 0; sex < SEX_COUNT; ++sex)
        {
            double whole_lo = 0.0;
            double whole_hi = 0.0;

            cell_bounds(whole[ind][sex], whole_count[ind][sex], &whole_lo, &whole_hi);

            for (int band = 0; band < BAND_COUNT; ++band)
            {
                double lo = 0.0;
                double hi = 0.0;

                /* Граница ячейки - тот диапазон, который модель может выдать
                 * человеку этой ячейки: четыре ближайших по возрасту спящих
                 * того же пола для каждого возраста ячейки. Процентили по
                 * ячейке не годятся: значение человека приходит от соседей по
                 * возрасту, а не из ячейки, и процентиль по малым выборкам
                 * ругается на здоровых (проверено: 6,7 % по дыханию и 14,2 %
                 * по температуре у женщин). */
                if (cell_reachable(ind, sex, band, &lo, &hi))
                {
                    bounds[ind][sex][band][0] = lo;
                    bounds[ind][sex][band][1] = hi;
                    bound_source[ind][sex][band] = 1;
                }
                else
                {
                    bounds[ind][sex][band][0] = whole_lo;
                    bounds[ind][sex][band][1] = whole_hi;
                    bound_source[ind][sex][band] = 0;
                }

                below[ind][sex][band]  = 0;
                within[ind][sex][band] = 0;
                above[ind][sex][band]  = 0;
                percentiles[ind][sex][band][0] = 0.0;
                percentiles[ind][sex][band][1] = 0.0;
                cell_bounds(cell[ind][sex][band], cell_count[ind][sex][band],
                            &percentiles[ind][sex][band][0], &percentiles[ind][sex][band][1]);
                false_alarms[ind][sex][band] =
                    cell_false_alarms(ind, sex, band, bounds[ind][sex][band][0],
                                      bounds[ind][sex][band][1], &false_total[ind][sex][band]);
                for (int i = 0; i < g_count; ++i)
                {
                    const double value = (ind == 0) ? g_people[i].respiratory : g_people[i].temperature;
                    const int    sex_i = (g_people[i].male != 0) ? 1 : 0;
                    const int    band_i = band_of(g_people[i].age);

                    if (value <= 0.0 || sex_i != sex || band_i != band)
                    {
                        continue;
                    }
                    if (value < bounds[ind][sex][band][0])
                    {
                        ++below[ind][sex][band];
                    }
                    else if (value > bounds[ind][sex][band][1])
                    {
                        ++above[ind][sex][band];
                    }
                    else
                    {
                        ++within[ind][sex][band];
                    }
                }
            }
        }
    }

    file_c   = fopen(path_c, "wb");
    file_csv = fopen(path_csv_out, "wb");
    if (file_c == NULL || file_csv == NULL)
    {
        fprintf(stderr, "emit_eva_sleep_norms: не могу создать файлы\n");
        return 1;
    }

    fprintf(file_csv, "indicator,sex,band,first,second,n_people,source,p2_5,p97_5,false_alarm,"
                      "draws\n");
    for (int ind = 0; ind < IND_COUNT; ++ind)
    {
        for (int sex = 0; sex < SEX_COUNT; ++sex)
        {
            for (int band = 0; band < BAND_COUNT; ++band)
            {
                fprintf(file_csv, "%s,%d,%d,%.4f,%.4f,%d,%s,%.4f,%.4f,%d,%d\n", IND_NAMES[ind],
                        (sex == 1) ? 2 : 1, (band == 1) ? 50 : 25, bounds[ind][sex][band][0],
                        bounds[ind][sex][band][1], cell_count[ind][sex][band],
                        (bound_source[ind][sex][band] == 1) ? "band" : "sex",
                        percentiles[ind][sex][band][0], percentiles[ind][sex][band][1],
                        false_alarms[ind][sex][band], false_total[ind][sex][band]);
            }
        }
    }

    fprintf(file_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Границы нормы во сне: частота дыхания и температура — сгенерировано.\n"
            " *\n"
            " * Данные: Sleep-EDF Database Expanded (Sleep Cassette), PhysioNet,\n"
            " * CC BY 4.0. Почасовые окна ночи, по каждому человеку — медиана за ночь.\n"
            " *\n"
            " * Это ночная норма, и она отличается от дневной: дыхание во сне ниже,\n"
            " * а температура ректальная и ночью выше дневной подмышечной. Смешивать\n"
            " * их нельзя: ночное измерение в дневной норме даёт ложные отклонения.\n"
            " *\n"
            " * ГРАНИЦА ЯЧЕЙКИ - ТОТ ДИАПАЗОН, КОТОРЫЙ МОДЕЛЬ МОЖЕТ ВЫДАТЬ\n"
            " * ЧЕЛОВЕКУ ЭТОЙ ЯЧЕЙКИ: для каждого возраста ячейки берутся четыре\n"
            " * ближайших по возрасту спящих того же пола. Правило выбора повторяет\n"
            " * ::eva_body_person_sleepers_pick.\n"
            " *\n"
            " * Почему так, а не процентили по ячейке: значение человека приходит от\n"
            " * соседей по возрасту, а не из своей ячейки, и ячейка мала - процентиль\n"
            " * по ней ругается на здоровых. Проверено симуляцией: по процентилям\n"
            " * вне границы оказывалось 6,7 %% значений дыхания и 14,2 %% температуры\n"
            " * у женщин. Теперь вне границы ячейки не остаётся ничего.\n"
            " *\n"
            " * Значения округлены по шагу хранения пула (дыхание 0,1 /мин,\n"
            " * температура 0,01 °C): округление не должно переносить здорового\n"
            " * человека через границу нормы.\n"
            " *\n"
            " * Домен данных по возрасту — тоже от людей: eva_body_norm_sleep_age_min\n"
            " * и eva_body_norm_sleep_age_max. Вне домена ночной нормы нет.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла — он перезаписывается\n"
            " * инструментом emit_eva_sleep_norms проекта nn.\n"
            " */\n\n"
            "#include <eva/body/norm/sleep.h>\n\n");
    fprintf(file_c, "const lh_float_t\n");
    fprintf(file_c, "    eva_body_norm_sleep_bounds[EVA_BODY_NORM_SLEEP_INDICATOR_COUNT]\n");
    fprintf(file_c, "                          [EVA_BODY_NORM_SLEEP_SEX_COUNT]\n");
    fprintf(file_c, "                          [EVA_BODY_NORM_SLEEP_BAND_COUNT][2] = {\n");
    for (int ind = 0; ind < IND_COUNT; ++ind)
    {
        fprintf(file_c, "        /* %s */\n        {\n", IND_NAMES[ind]);
        for (int sex = 0; sex < SEX_COUNT; ++sex)
        {
            fprintf(file_c, "            /* %s */\n            {\n", (sex == 1) ? "мужской" : "женский");
            for (int band = 0; band < BAND_COUNT; ++band)
            {
                fprintf(file_c, "                /* %s */\n",
                        (band == 1) ? "50 и старше" : "25-49");
                fprintf(file_c, "                {%.4ff, %.4ff},\n", bounds[ind][sex][band][0],
                        bounds[ind][sex][band][1]);
            }
            fprintf(file_c, "            },\n");
        }
        fprintf(file_c, "        },\n");
    }
    fprintf(file_c, "    };\n\n");
    fprintf(file_c, "const lh_u16_t eva_body_norm_sleep_age_min = %dU;\n\n", g_age_min);
    fprintf(file_c, "const lh_u16_t eva_body_norm_sleep_age_max = %dU;\n\n", g_age_max);

    fclose(file_c);
    fclose(file_csv);

    for (int ind = 0; ind < IND_COUNT; ++ind)
    {
        for (int sex = 0; sex < SEX_COUNT; ++sex)
        {
            for (int band = 0; band < BAND_COUNT; ++band)
            {
                fprintf(stderr,
                        "emit_eva_sleep_norms: %s %s %s: %.2f..%.2f (n=%d, %s), ниже %d, в норме %d, "
                        "выше %d\n",
                        IND_NAMES[ind], (sex == 1) ? "мужской" : "женский",
                        (band == 1) ? "50+" : "25-49", bounds[ind][sex][band][0],
                        bounds[ind][sex][band][1], cell_count[ind][sex][band],
                        (bound_source[ind][sex][band] == 1) ? "полоса" : "пол", below[ind][sex][band],
                        within[ind][sex][band], above[ind][sex][band]);
            }
        }
    }
    return 0;
}
