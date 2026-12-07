/**
 * @file check_eva_child_norm.c
 * @brief Сверка: границы eva против настоящих детей из набора HAPIN.
 *
 * usage: check_eva_child_norm <children.csv> [site]
 *
 * Вопрос: работают ли числа, которые лежат в дереве eva, на настоящих детях?
 * Инструмент спрашивает у eva дневную норму показателя для возраста ребёнка
 * (в годах, как в eva) и считает, сколько здоровых детей из набора в неё
 * попадает и сколько помечается как отклонение.
 *
 * Это проверка дерева, а не проверка пула: границы сверки (check_hapin_pediatric)
 * считаются из измерений напрямую, а здесь берутся те границы, которые видит
 * eva. Расхождение означает, что в дерево попала не та полоса.
 *
 * Отбор детей тот же, что и в сверке: визит здоровья без признаков болезни,
 * значения правдоподобны, сайт по умолчанию Индия (уровень моря).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <eva/body/norm/day.h>
#include <eva/body/norm/range.h>
#include <eva/body/sex.h>

/** @brief Максимум детей. */
#define MAX_CHILDREN 200000

/** @brief Максимум возрастных полос (годов жизни). */
#define MAX_YEARS 24

/** @brief Минимально правдоподобная частота дыхания, /мин. */
#define RR_MIN 5.0

/** @brief Максимально правдоподобная частота дыхания, /мин. */
#define RR_MAX 150.0

/** @brief Минимально правдоподобное насыщение, %. */
#define SPO2_MIN 70.0

/**
 * @brief Счётчик одной полосы года.
 */
typedef struct
{
    int n;
    int rr_out;
    int spo2_out;
} band_t;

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
 * @brief Основной разбор.
 *
 * @param argc Число аргументов.
 * @param argv Аргументы.
 * @return Код возврата.
 */
int main(int argc, char **argv)
{
    FILE      *file = NULL;
    char       line[4096];
    char      *cells[32];
    band_t     bands[MAX_YEARS];
    int        header = 1;
    int        i;
    int        total = 0;
    const char *site = (argc > 2) ? argv[2] : "India";

    if (argc < 2)
    {
        fprintf(stderr, "usage: check_eva_child_norm <children.csv> [site]\n");
        return 1;
    }

    memset(bands, 0, sizeof(bands));

    file = fopen(argv[1], "rb");
    if (file == NULL)
    {
        fprintf(stderr, "check_eva_child_norm: не открылся %s\n", argv[1]);
        return 1;
    }

    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        double   age = 0.0;
        double   rr1 = 0.0;
        double   rr2 = 0.0;
        double   oxy[3];
        double   rr = 0.0;
        double   spo2 = 0.0;
        int      cols;
        int      year;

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

        if (strcmp(clean(cells[0]), site) != 0 || strcmp(clean(cells[2]), "health") != 0)
        {
            continue;
        }

        /* c31_illness_None: ребёнок без признаков болезни. */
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

        if ((rr1 >= 0.5 && (rr1 < RR_MIN || rr1 > RR_MAX))
            || (rr2 >= 0.5 && (rr2 < RR_MIN || rr2 > RR_MAX)))
        {
            continue;
        }

        if (oxy[0] < SPO2_MIN || oxy[1] < SPO2_MIN || oxy[2] < SPO2_MIN || oxy[0] > 100.0
            || oxy[1] > 100.0 || oxy[2] > 100.0)
        {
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

        rr   = (rr1 + rr2) / 2.0;
        spo2 = (oxy[0] + oxy[1] + oxy[2]) / 3.0;

        /* Возраст в годах, как в eva: целое число полных лет. */
        year = (int) (age / 12.0);
        if (year < 0 || year >= MAX_YEARS)
        {
            continue;
        }

        total += 1;
        bands[year].n += 1;

        {
            eva_body_norm_range_t range;

            eva_body_norm_day_get_range(&range, eva_body_indicator_respiratory_rate,
                                        eva_body_sex_male, (lh_u16_t) year);
            if ((rr < eva_body_norm_range_get_first(&range))
                || (rr > eva_body_norm_range_get_second(&range)))
            {
                bands[year].rr_out += 1;
            }

            eva_body_norm_day_get_range(&range, eva_body_indicator_spo2, eva_body_sex_male,
                                        (lh_u16_t) year);
            /* В eva насыщение - доля, в данных - проценты. */
            if ((spo2 / 100.0 < eva_body_norm_range_get_first(&range))
                || (spo2 / 100.0 > eva_body_norm_range_get_second(&range)))
            {
                bands[year].spo2_out += 1;
            }
        }
    }

    fclose(file);

    printf("сайт: %s, детей взято: %d\n", site, total);
    printf("норма берётся из дерева eva (eva_body_norm_day_get_range)\n");
    printf("год |    n | граница ЧДД | %% вне | граница SpO2 | %% вне\n");

    for (i = 0; i < MAX_YEARS; ++i)
    {
        eva_body_norm_range_t rr_range;
        eva_body_norm_range_t spo2_range;

        if (bands[i].n == 0)
        {
            continue;
        }

        eva_body_norm_day_get_range(&rr_range, eva_body_indicator_respiratory_rate,
                                    eva_body_sex_male, (lh_u16_t) i);
        eva_body_norm_day_get_range(&spo2_range, eva_body_indicator_spo2, eva_body_sex_male,
                                    (lh_u16_t) i);

        printf("%3d | %4d | %6.2f..%6.2f | %5.1f %% | %6.4f..%6.4f | %5.1f %%\n", i, bands[i].n,
               eva_body_norm_range_get_first(&rr_range), eva_body_norm_range_get_second(&rr_range),
               100.0 * (double) bands[i].rr_out / (double) bands[i].n,
               eva_body_norm_range_get_first(&spo2_range),
               eva_body_norm_range_get_second(&spo2_range),
               100.0 * (double) bands[i].spo2_out / (double) bands[i].n);
    }

    return 0;
}
