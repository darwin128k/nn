/* check_hapin_pediatric.c — опубликованные педиатрические границы против
 * настоящих детей.
 *
 * usage: check_hapin_pediatric <children.csv> <bounds.csv> <reference.csv> [site] [verdict.csv]
 *
 * Вход — выгрузка визитов (out/hapin_children.csv, её делает
 * emit_hapin_children.c из формы ребёнка набора HAPIN), измеренные границы по
 * месяцам (out/hapin_child_bounds.csv, их делает emit_hapin_child_bounds.c) и
 * эталонная таблица публикаций (data/published/published_reference.csv).
 *
 * Кто за что отвечает: измеренные границы считает emit_hapin_child_bounds.c и
 * больше их никто не считает; здесь только счёт здоровых детей и сравнение.
 *
 * Вопрос: сколько здоровых детей опубликованные границы помечают как
 * отклонение? Пока границы взяты из публикаций, такой счёт невозможен: своего
 * пула детей не было. Теперь он есть — набор HAPIN (открытый, без заявки).
 *
 * Второй вопрос, который решается здесь же: какую границу eva должна взять
 * для ребёнка — опубликованную или измеренную. Ответ пишется в verdict.csv,
 * его читает генератор дневной нормы eva (emit_eva_day_norms).
 *
 * Что делаем:
 *   1. Берём визиты здоровья ребёнка (c31) без признаков болезни (c31_illness_None).
 *   2. Отбрасываем заведомо негодные значения: счёт дыхания вне 5..150 /мин,
 *      насыщение вне 70..100 % или отсутствующее. Считаем, сколько таких.
 *   3. Находим для возраста ребёнка опубликованную полосу (из эталонной таблицы
 *      публикаций — того же файла, из которого делаются границы слоя eva) и
 *      сравниваем: дыхание и насыщение внутри полосы или нет.
 *
 * Высота над уровнем моря: сайты HAPIN — Индия (уровень моря), Гватемала,
 * Руанда, Перу (Пуно, около 3800 м). Насыщение падает с высотой на несколько
 * процентов, поэтому для нормы, которую мы строим на уровне моря, берётся
 * сайт Индия; остальные сайты считаются отдельно и печатаются как сверка
 * (сайт задаётся третьим аргументом, по умолчанию India).
 *
 * Дыхание считается как среднее двух счётов по 60 с — это уже в минутах.
 * Насыщение — среднее трёх замеров (60, 90, 120 с), как в статье, по которой
 * опубликованы границы.
 *
 * ПОЛОСА ГОДА И ВЕРДИКТ.
 *
 * Полоса года — это 12 месяцев, и берётся она так же, как в eva: год накрывают
 * все строки, попадающие в него, и из них берётся самая широкая. Для измеренных
 * границ это объединение месячных 2,5-х и 97,5-х процентилей: год не один
 * процентиль, а полоса месяцев. Объединённый пул года как граница не годится:
 * год в eva — это полоса, а не точка.
 *
 * Вердикт по каждой полосе года: опубликованная граница заменяется измеренной
 * только там, где измеренная помечает меньше здоровых детей. Иначе публикация
 * шире и ошибается реже — оставляем её. Правило одно для обоих показателей, и
 * оно считается, а не назначается: числа в verdict.csv — это и есть доказательство.
 *
 * Формат verdict.csv: source,indicator,age_min_years,age_max_years,
 * published_lower,published_upper,published_out_pct,measured_lower,
 * measured_upper,measured_out_pct,take,note. take — measured или published.
 * Доли в процентах, насыщение в процентах, дыхание в /мин.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Максимум полос в эталонной таблице. */
#define MAX_BANDS 64

/** @brief Максимум детей в отчёте (строк на полосу считаем, не храним). */
#define MAX_CHILDREN 200000

/** @brief Минимально правдоподобная частота дыхания, /мин. */
#define RR_MIN 5.0

/** @brief Максимально правдоподобная частота дыхания, /мин. */
#define RR_MAX 150.0

/** @brief Минимально правдоподобное насыщение, %. */
#define SPO2_MIN 70.0

/** @brief Число полос дыхания и насыщения в отчёте. */
#define BAND_COUNT 24

/**
 * @brief Одна полоса из эталонной таблицы публикаций.
 */
typedef struct
{
    char   source[64];
    int    indicator;  /**< 0 - дыхание, 1 - насыщение. */
    int    age_min;    /**< Младший возраст, месяцев. */
    int    age_max;    /**< Старший возраст, месяцев (не включая). */
    double lower;
    double upper;
} band_t;

/**
 * @brief Число месяцев в полосе года.
 */
#define MONTHS_IN_YEAR 12

/**
 * @brief Накопленные числа по одной полосе.
 */
typedef struct
{
    int    n;
    int    rr_below;
    int    rr_above;
    int    spo2_below;
    int    spo2_above;
    double rr_sum;
    double rr_min;
    double rr_max;
    double spo2_sum;
    double spo2_min;
    double spo2_max;
} stat_t;

/**
 * @brief Добавить значение в набор полосы.
 *
 * @param values Набор.
 * @param count Число значений.
 * @param value Значение.
 */
void push_value(double **values, int *count, double value)
{
    if ((*count % 256) == 0)
    {
        *values = realloc(*values, sizeof(double) * (size_t) (*count + 256));
    }

    if (*values == NULL)
    {
        return;
    }

    (*values)[*count] = value;
    *count += 1;
}

/**
 * @brief Разделить строку по запятой.
 *
 * @param line Строка.
 * @param cells Куда класть значения.
 * @param max Максимум полей.
 * @return Число полей.
 */
int split_csv(char *line, char **cells, int max)
{
    int   count = 0;
    char *cursor = line;

    cells[count++] = line;

    while (*cursor != '\0')
    {
        if (*cursor == ',')
        {
            *cursor = '\0';
            if (count >= max)
            {
                return -1;
            }

            cells[count++] = cursor + 1;
        }

        cursor += 1;
    }

    return count;
}

/**
 * @brief Снять кавычки и хвостовые пробелы.
 *
 * @param value Значение.
 * @return Значение без кавычек.
 */
char *clean(char *value)
{
    size_t length = strlen(value);

    if (length >= 2U && value[0] == '"' && value[length - 1U] == '"')
    {
        value[length - 1U] = '\0';
        value += 1;
    }

    while (length > 0U && (value[length - 1U] == ' ' || value[length - 1U] == '\r'))
    {
        value[--length] = '\0';
    }

    return value;
}

/**
 * @brief Прочитать эталонную таблицу публикаций.
 *
 * @param path Путь.
 * @param bands Полосы.
 * @return Число полос.
 */
int read_bands(const char *path, band_t *bands)
{
    FILE *file = fopen(path, "rb");
    char  line[4096];
    char *cells[32];
    int   count = 0;
    int   header = 1;

    if (file == NULL)
    {
        fprintf(stderr, "check_hapin_pediatric: не открылся %s\n", path);
        return 0;
    }

    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        int cols;

        if (header == 1)
        {
            header = 0;
            continue;
        }

        cols = split_csv(line, cells, 32);
        if (cols < 10)
        {
            continue;
        }

        /* Модельные строки (kind = model) — это регрессия среднего, а не полоса:
         * у них нет готовых границ, и в сравнении они не участвуют. */
        if (strcmp(clean(cells[4]), "band") != 0)
        {
            continue;
        }

        snprintf(bands[count].source, sizeof(bands[count].source), "%s", clean(cells[0]));
        bands[count].indicator = (strcmp(clean(cells[1]), "rr") == 0) ? 0 : 1;
        bands[count].age_min = atoi(clean(cells[2]));
        bands[count].age_max = atoi(clean(cells[3]));
        bands[count].lower = atof(clean(cells[5]));
        bands[count].upper = atof(clean(cells[6]));

        if (bands[count].upper <= 0.0)
        {
            /* Верхней границы у публикации насыщения нет: предел шкалы. */
            bands[count].upper = 100.0;
        }

        count += 1;

        if (count >= MAX_BANDS)
        {
            break;
        }
    }

    fclose(file);

    return count;
}

/**
 * @brief Найти полосу для возраста: самая широкая из подходящих.
 *
 * @param bands Полосы.
 * @param count Число полос.
 * @param indicator Показатель.
 * @param age_months Возраст в месяцах.
 * @param lower Нижняя граница.
 * @param upper Верхняя граница.
 * @return 1 - полоса нашлась.
 */
int find_band(const band_t *bands, int count, int indicator, double age_months, double *lower,
              double *upper)
{
    int    i;
    int    found = 0;
    double low = 0.0;
    double high = 0.0;

    for (i = 0; i < count; ++i)
    {
        const band_t *band = &bands[i];

        if (band->indicator != indicator)
        {
            continue;
        }

        if (age_months < (double) band->age_min || age_months >= (double) band->age_max)
        {
            continue;
        }

        if (found == 0)
        {
            low = band->lower;
            high = band->upper;
            found = 1;
            continue;
        }

        if (band->lower < low)
        {
            low = band->lower;
        }

        if (band->upper > high)
        {
            high = band->upper;
        }
    }

    if (found == 0)
    {
        return 0;
    }

    *lower = low;
    *upper = high;

    return 1;
}

/**
 * @brief Найти полосу для года жизни: самая широкая из строк, которые год
 * накрывают.
 *
 * Так же, как в emit_eva_published_norms: год накрывают все строки, чей
 * возрастной отрезок в него попадает, и из них берётся самая широкая полоса.
 *
 * @param bands Полосы.
 * @param count Число полос.
 * @param indicator Показатель.
 * @param year Год жизни.
 * @param lower Нижняя граница.
 * @param upper Верхняя граница.
 * @return 1 - полоса нашлась.
 */
int find_band_year(const band_t *bands, int count, int indicator, int year, double *lower,
                   double *upper)
{
    int    i;
    int    found = 0;
    double low = 0.0;
    double high = 0.0;
    const int year_min = year * 12;
    const int year_max = year_min + 12;

    for (i = 0; i < count; ++i)
    {
        const band_t *band = &bands[i];

        if (band->indicator != indicator)
        {
            continue;
        }

        if (band->age_max <= year_min || band->age_min >= year_max)
        {
            continue;
        }

        if (found == 0)
        {
            low = band->lower;
            high = band->upper;
            found = 1;
            continue;
        }

        if (band->lower < low)
        {
            low = band->lower;
        }

        if (band->upper > high)
        {
            high = band->upper;
        }
    }

    if (found == 0)
    {
        return 0;
    }

    *lower = low;
    *upper = high;

    return 1;
}

/**
 * @brief Измеренная граница месяца: нижняя и верхняя.
 */
typedef struct
{
    int    present;
    double lower;
    double upper;
} measured_t;

/**
 * @brief Прочитать измеренные границы месяцев из файла границ HAPIN.
 *
 * Файл сделан emit_hapin_child_bounds.c и лежит в том же формате, что и
 * эталонная таблица публикаций: source,indicator,age_min_months,
 * age_max_months,kind,lower,upper.
 *
 * @param path Путь к файлу.
 * @param rr Границы дыхания по месяцам.
 * @param spo2 Границы насыщения по месяцам.
 * @return 1, если файл прочитан; иначе 0.
 */
int read_measured_bounds(const char *path, measured_t *rr, measured_t *spo2)
{
    FILE *file = fopen(path, "rb");
    char  line[4096];
    char *cells[32];
    int   header = 1;

    if (file == NULL)
    {
        fprintf(stderr, "check_hapin_pediatric: не открылся %s\n", path);
        return 0;
    }

    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        int cols;
        int month;
        int indicator;

        if (header == 1)
        {
            header = 0;
            continue;
        }

        cols = split_csv(line, cells, 32);
        if (cols < 7)
        {
            continue;
        }

        if (strcmp(clean(cells[4]), "band") != 0)
        {
            continue;
        }

        month = atoi(clean(cells[2]));
        if (month < 0 || month >= BAND_COUNT)
        {
            continue;
        }

        indicator = (strcmp(clean(cells[1]), "rr") == 0) ? 0 : 1;

        {
            measured_t *slot = (indicator == 0) ? &rr[month] : &spo2[month];

            slot->present = 1;
            slot->lower   = atof(clean(cells[5]));
            slot->upper   = atof(clean(cells[6]));
        }
    }

    fclose(file);

    return 1;
}

/**
 * @brief Полоса года одного показателя: обе границы и доли здоровых вне них.
 */
typedef struct
{
    int    n;
    double published_lower;
    double published_upper;
    int    published_out;
    double measured_lower;
    double measured_upper;
    int    measured_out;
    int    month_first;
    int    month_last;
} year_t;

/**
 * @brief Посчитать полосу года для одного показателя.
 *
 * Измеренная граница года — объединение месячных границ тех месяцев, где
 * детей есть: год накрывает все строки, из них берётся самая широкая.
 * Опубликованная граница года — так же, из эталонной таблицы.
 *
 * @param bands Опубликованные полосы.
 * @param band_count Число опубликованных полос.
 * @param indicator Показатель: 0 - дыхание, 1 - насыщение.
 * @param values Значения детей по месяцам.
 * @param counts Число значений по месяцам.
 * @param measured Измеренные границы по месяцам.
 * @param year Год жизни.
 * @param out Куда записать результат.
 * @return 1, если в году есть дети; иначе 0.
 */
int year_band(const band_t *bands, int band_count, int indicator, double **values, const int *counts,
              const measured_t *measured, int year, year_t *out)
{
    int    month;
    int    started = 0;

    memset(out, 0, sizeof *out);

    for (month = year * MONTHS_IN_YEAR; month < year * MONTHS_IN_YEAR + MONTHS_IN_YEAR; ++month)
    {
        if (measured[month].present == 0)
        {
            continue;
        }

        if (started == 0)
        {
            out->measured_lower = measured[month].lower;
            out->measured_upper = measured[month].upper;
            out->month_first    = month;
            out->month_last     = month;
            started             = 1;
        }
        else
        {
            if (measured[month].lower < out->measured_lower)
            {
                out->measured_lower = measured[month].lower;
            }
            if (measured[month].upper > out->measured_upper)
            {
                out->measured_upper = measured[month].upper;
            }
            if (month < out->month_first)
            {
                out->month_first = month;
            }
            if (month > out->month_last)
            {
                out->month_last = month;
            }
        }

        out->n += counts[month];
    }

    if (out->n == 0)
    {
        return 0;
    }

    if (find_band_year(bands, band_count, indicator, year, &out->published_lower,
                       &out->published_upper) == 0)
    {
        out->published_lower = 0.0;
        out->published_upper = 0.0;
    }

    for (month = year * MONTHS_IN_YEAR; month < year * MONTHS_IN_YEAR + MONTHS_IN_YEAR; ++month)
    {
        int k;

        for (k = 0; k < counts[month]; ++k)
        {
            const double value = values[month][k];

            if (out->published_lower > 0.0
                && (value < out->published_lower || value > out->published_upper))
            {
                out->published_out += 1;
            }
            if (value < out->measured_lower || value > out->measured_upper)
            {
                out->measured_out += 1;
            }
        }
    }

    return 1;
}

/**
 * @brief Основной разбор.
 *
 * @param argc Число аргументов.
 * @param argv Аргументы.
 * @return Код возврата.
 */
int main(int argc, char **argv)
{
    band_t bands[MAX_BANDS];
    stat_t rr_stats[BAND_COUNT];
    stat_t spo2_stats[BAND_COUNT];
    measured_t measured_rr[BAND_COUNT];
    measured_t measured_spo2[BAND_COUNT];
    FILE  *file = NULL;
    char   line[4096];
    char  *cells[32];
    int    band_count;
    int    header = 1;
    int    i;
    int    total = 0;
    double *rr_values[BAND_COUNT];
    double *spo2_values[BAND_COUNT];
    int    rr_value_count[BAND_COUNT];
    int    spo2_value_count[BAND_COUNT];
    int    bad_rr = 0;
    int    no_rr = 0;
    int    bad_spo2 = 0;
    int    no_band_rr = 0;
    int    no_band_spo2 = 0;
    int    rr_out = 0;
    int    spo2_out = 0;
    const char *site = (argc > 4) ? argv[4] : "India";

    if (argc < 4)
    {
        fprintf(stderr,
                "usage: check_hapin_pediatric <children.csv> <bounds.csv> <reference.csv> [site] [verdict.csv]\n");
        return 1;
    }

    memset(rr_stats, 0, sizeof(rr_stats));
    memset(rr_value_count, 0, sizeof(rr_value_count));
    memset(spo2_value_count, 0, sizeof(spo2_value_count));
    memset(spo2_stats, 0, sizeof(spo2_stats));
    memset(measured_rr, 0, sizeof(measured_rr));
    memset(measured_spo2, 0, sizeof(measured_spo2));

    if (read_measured_bounds(argv[2], measured_rr, measured_spo2) == 0)
    {
        return 1;
    }

    band_count = read_bands(argv[3], bands);
    if (band_count == 0)
    {
        fprintf(stderr, "check_hapin_pediatric: пустая таблица публикаций\n");
        return 1;
    }

    file = fopen(argv[1], "rb");
    if (file == NULL)
    {
        fprintf(stderr, "check_hapin_pediatric: не открылся %s\n", argv[1]);
        return 1;
    }

    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        double age = 0.0;
        double rr1 = 0.0;
        double rr2 = 0.0;
        double oxy[3];
        double rr = 0.0;
        double spo2 = 0.0;
        double low = 0.0;
        double high = 0.0;
        int    cols;
        int    band_index;

        if (header == 1)
        {
            header = 0;
            continue;
        }

        cols = split_csv(line, cells, 32);
        if (cols < 17)
        {
            continue;
        }

        if (strcmp(clean(cells[0]), site) != 0)
        {
            continue;
        }

        if (strcmp(clean(cells[2]), "health") != 0)
        {
            continue;
        }

        if (atoi(clean(cells[12])) != 1)
        {
            continue;
        }

        age = atof(clean(cells[3]));
        rr1 = atof(clean(cells[5]));
        rr2 = atof(clean(cells[6]));
        oxy[0] = atof(clean(cells[8]));
        oxy[1] = atof(clean(cells[9]));
        oxy[2] = atof(clean(cells[10]));

        if (age <= 0.0)
        {
            continue;
        }

        /* Отсутствующий счёт — это не «неправдоподобное», а просто нет данных:
         * считаем отдельно. Неправдоподобное (вне 5..150 /мин) — ошибка или
         * код, это считаем отдельно и тоже не берём. */
        if (rr1 < 0.5 && rr2 < 0.5)
        {
            no_rr += 1;
            continue;
        }

        if (rr1 >= 0.5 && (rr1 < RR_MIN || rr1 > RR_MAX))
        {
            bad_rr += 1;
            continue;
        }

        if (rr2 >= 0.5 && (rr2 < RR_MIN || rr2 > RR_MAX))
        {
            bad_rr += 1;
            continue;
        }

        if (rr1 < 0.5)
        {
            rr1 = rr2;
        }

        if (rr2 < 0.5)
        {
            rr2 = rr1;
        }

        if (oxy[0] < SPO2_MIN || oxy[1] < SPO2_MIN || oxy[2] < SPO2_MIN || oxy[0] > 100.0
            || oxy[1] > 100.0 || oxy[2] > 100.0)
        {
            bad_spo2 += 1;
            continue;
        }

        rr = (rr1 + rr2) / 2.0;
        spo2 = (oxy[0] + oxy[1] + oxy[2]) / 3.0;

        band_index = (int) age;
        if (band_index < 0 || band_index >= BAND_COUNT)
        {
            continue;
        }

        total += 1;

        push_value(&rr_values[band_index], &rr_value_count[band_index], rr);
        push_value(&spo2_values[band_index], &spo2_value_count[band_index], spo2);

        if (find_band(bands, band_count, 0, age, &low, &high) == 1)
        {
            rr_stats[band_index].n += 1;
            rr_stats[band_index].rr_sum += rr;

            if (rr_stats[band_index].n == 1)
            {
                rr_stats[band_index].rr_min = rr;
                rr_stats[band_index].rr_max = rr;
            } else
            {
                if (rr < rr_stats[band_index].rr_min)
                {
                    rr_stats[band_index].rr_min = rr;
                }

                if (rr > rr_stats[band_index].rr_max)
                {
                    rr_stats[band_index].rr_max = rr;
                }
            }

            if (rr < low)
            {
                rr_stats[band_index].rr_below += 1;
            }

            if (rr > high)
            {
                rr_stats[band_index].rr_above += 1;
            }
        } else
        {
            no_band_rr += 1;
        }

        if (find_band(bands, band_count, 1, age, &low, &high) == 1)
        {
            spo2_stats[band_index].n += 1;
            spo2_stats[band_index].spo2_sum += spo2;

            if (spo2_stats[band_index].n == 1)
            {
                spo2_stats[band_index].spo2_min = spo2;
                spo2_stats[band_index].spo2_max = spo2;
            } else
            {
                if (spo2 < spo2_stats[band_index].spo2_min)
                {
                    spo2_stats[band_index].spo2_min = spo2;
                }

                if (spo2 > spo2_stats[band_index].spo2_max)
                {
                    spo2_stats[band_index].spo2_max = spo2;
                }
            }

            if (spo2 < low)
            {
                spo2_stats[band_index].spo2_below += 1;
            }

            if (spo2 > high)
            {
                spo2_stats[band_index].spo2_above += 1;
            }
        } else
        {
            no_band_spo2 += 1;
        }
    }

    fclose(file);

    printf("сайт: %s\n", site);
    printf("детей взято: %d\n", total);
    printf("отброшено: дыхание вне правдоподобного %d, дыхания нет вовсе %d, насыщение вне "
           "правдоподобного %d\n",
           bad_rr, no_rr, bad_spo2);
    printf("без опубликованной полосы: дыхание %d, насыщение %d\n", no_band_rr, no_band_spo2);
    printf("\nдыхание по месяцам возраста (границы — из публикаций):\n");
    printf("мес |   n | ЧДД ср  мин..макс | ниже | выше | %% вне\n");

    for (i = 0; i < BAND_COUNT; ++i)
    {
        double low = 0.0;
        double high = 0.0;
        int    out;

        if (rr_stats[i].n == 0)
        {
            continue;
        }

        if (find_band(bands, band_count, 0, (double) i, &low, &high) == 0)
        {
            continue;
        }

        out = rr_stats[i].rr_below + rr_stats[i].rr_above;
        rr_out += out;

        printf("%3d | %4d | %6.1f %4.1f..%4.1f | %4d | %4d | %5.1f %% (полоса %4.1f..%4.1f)\n", i,
               rr_stats[i].n, rr_stats[i].rr_sum / (double) rr_stats[i].n, rr_stats[i].rr_min,
               rr_stats[i].rr_max, rr_stats[i].rr_below, rr_stats[i].rr_above,
               100.0 * (double) out / (double) rr_stats[i].n, low, high);
    }

    printf("\nнасыщение по месяцам возраста:\n");
    printf("мес |   n | SpO2 ср  мин..макс | ниже | выше | %% вне\n");

    for (i = 0; i < BAND_COUNT; ++i)
    {
        double low = 0.0;
        double high = 0.0;
        int    out;

        if (spo2_stats[i].n == 0)
        {
            continue;
        }

        if (find_band(bands, band_count, 1, (double) i, &low, &high) == 0)
        {
            continue;
        }

        out = spo2_stats[i].spo2_below + spo2_stats[i].spo2_above;
        spo2_out += out;

        printf("%3d | %4d | %6.2f %4.1f..%4.1f | %4d | %4d | %5.1f %% (граница %5.1f)\n", i,
               spo2_stats[i].n, spo2_stats[i].spo2_sum / (double) spo2_stats[i].n,
               spo2_stats[i].spo2_min,
               spo2_stats[i].spo2_max, spo2_stats[i].spo2_below, spo2_stats[i].spo2_above,
               100.0 * (double) out / (double) spo2_stats[i].n, low);
    }

    printf("\nитого: дыхания вне полосы %d, насыщения вне полосы %d\n", rr_out, spo2_out);

    printf("\nпо полосам года жизни (так сравнивает eva: год накрывают все строки,\n"
           "из них берётся самая широкая):\n");
    printf("год |    n | вид | опубликовано | %% вне | измерено | %% вне\n");

    {
        FILE       *verdict = NULL;
        const char *verdict_path = (argc > 5) ? argv[5] : NULL;
        int         indicator;

        if (verdict_path != NULL)
        {
            verdict = fopen(verdict_path, "wb");

            if (verdict == NULL)
            {
                fprintf(stderr, "check_hapin_pediatric: не открылся %s на запись\n", verdict_path);
                return 1;
            }

            fprintf(verdict,
                    "source,indicator,age_min_years,age_max_years,month_min,month_max,"
                    "published_lower,published_upper,published_out_pct,measured_lower,"
                    "measured_upper,measured_out_pct,take,note\n");
        }

        for (i = 0; i < BAND_COUNT / MONTHS_IN_YEAR; ++i)
        {
            for (indicator = 0; indicator < 2; ++indicator)
            {
                year_t band;
                double **values = (indicator == 0) ? rr_values : spo2_values;
                const int *counts = (indicator == 0) ? rr_value_count : spo2_value_count;
                const measured_t *measured = (indicator == 0) ? measured_rr : measured_spo2;
                const char *name = (indicator == 0) ? "ЧДД" : "SpO2";

                if (year_band(bands, band_count, indicator, values, counts, measured, i, &band) == 0)
                {
                    continue;
                }

                printf("%3d | %4d | %-4s | %6.2f..%6.2f | %5.1f %% | %6.2f..%6.2f | %5.1f %%\n", i,
                       band.n, name, band.published_lower, band.published_upper,
                       100.0 * (double) band.published_out / (double) band.n, band.measured_lower,
                       band.measured_upper, 100.0 * (double) band.measured_out / (double) band.n);

                if (verdict == NULL)
                {
                    continue;
                }

                fprintf(verdict, "hapin2026,%s,%d,%d,%d,%d,%.4f,%.4f,%.1f,%.4f,%.4f,%.1f,%s,",
                        (indicator == 0) ? "rr" : "spo2", i, i, band.month_first, band.month_last,
                        band.published_lower, band.published_upper,
                        100.0 * (double) band.published_out / (double) band.n, band.measured_lower,
                        band.measured_upper, 100.0 * (double) band.measured_out / (double) band.n,
                        (band.measured_out < band.published_out) ? "measured" : "published");
                fprintf(verdict, "измерено; %s; n=%d; месяцы %d-%d\n", site, band.n,
                        band.month_first, band.month_last);
            }
        }

        if (verdict != NULL)
        {
            fclose(verdict);
        }
    }

    printf("\nизмеренные границы пула (2,5 %% и 97,5 %%), %s:\n", site);
    printf("мес |   n | ЧДД 2,5..97,5 | SpO2 2,5..97,5\n");

    for (i = 0; i < BAND_COUNT; ++i)
    {
        if (measured_rr[i].present == 0 || measured_spo2[i].present == 0)
        {
            continue;
        }

        printf("%3d | %4d | %5.1f..%5.1f | %5.1f..%5.1f\n", i, rr_value_count[i], measured_rr[i].lower,
               measured_rr[i].upper, measured_spo2[i].lower, measured_spo2[i].upper);
    }

    return 0;
}
