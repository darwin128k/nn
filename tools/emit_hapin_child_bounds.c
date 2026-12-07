/* emit_hapin_child_bounds.c — границы ребёнка из измерений HAPIN.
 *
 * usage: emit_hapin_child_bounds <children.csv> <out.csv> [site]
 *
 * Вход — out/hapin_children.csv (его делает emit_hapin_children.c из формы
 * ребёнка набора HAPIN). Выход — строки границ по месяцам возраста, в том же
 * формате, что и эталонная таблица публикаций: source,indicator,
 * age_min_months,age_max_months,kind,lower,upper. Дальше с ними работает тот
 * же код объединения в полосы года, что и с публикациями.
 *
 * Правила отбора (и почему такие):
 *   - визит здоровья (c31), а не визит по болезни: больной ребёнок в норму
 *     здоровых не идёт;
 *   - c31_illness_None = 1: ребёнок без признаков болезни (кашель, учащённое
 *     или затруднённое дыхание, диарея) — так отбирало испытание;
 *   - сайт уровня моря (по умолчанию Индия): с высотой насыщение падает на
 *     несколько процентов (Перу, около 3800 м, даёт среднее 90,6 % против
 *     98,6 % в Индии), а норма у нас уровня моря;
 *   - дыхание: оба счёта по 60 с присутствуют и правдоподобны (5..150 /мин),
 *     берётся их среднее — это уже в минутах;
 *   - насыщение: все три замера (60, 90, 120 с) присутствуют и правдоподобны
 *     (70..100 %), берётся их среднее — так же, как в статье, по которой
 *     опубликованы границы.
 *
 * Границы месяца — эмпирические 2,5-й и 97,5-й процентили. Это то же правило,
 * что у взрослых 18-64 лет, где нижняя граница насыщения — 2,5-й процентиль
 * 55 здоровых людей. Верхняя граница насыщения — единица: выше 100 %
 * насыщения не бывает.
 *
 * Что из этого получается (сайт Индия, 2 990 детей):
 *   год 0 (0-11 мес): публикация даёт 93,5 %, измерение 94,4 % — публикация
 *     шире, то есть ошибается реже: 0,6 % против 0,9 % здоровых детей;
 *   год 1 (12-23 мес): публикация даёт 96,5 %, измерение 96,0 % — вот здесь
 *     публикация ломается: 7,9 % здоровых детей помечаются гипоксичными
 *     против 2,1 % по измерению.
 * Именно поэтому год 1 и берётся из измерений.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Максимум детей в пуле. */
#define MAX_CHILDREN 200000

/** @brief Максимум месяцев возраста. */
#define MAX_MONTH 24

/** @brief Минимально правдоподобная частота дыхания, /мин. */
#define RR_MIN 5.0

/** @brief Максимально правдоподобная частота дыхания, /мин. */
#define RR_MAX 150.0

/** @brief Минимально правдоподобное насыщение, %. */
#define SPO2_MIN 70.0

/**
 * @brief Один ребёнок: возраст и измерения.
 */
typedef struct
{
    double age;
    double rr;
    double spo2;
} child_t;

/**
 * @brief Сравнение двух чисел для сортировки.
 *
 * @param a Первое.
 * @param b Второе.
 * @return Результат сравнения.
 */
int cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/**
 * @brief Квантиль по сортированному срезу (сортировка внутри).
 *
 * Правило то же, что в emit_eva_day_norms и emit_eva_sleep_norms: позиция
 * q · (n − 1) и линейная интерполяция между соседями.
 *
 * @param values Значения.
 * @param count Число значений.
 * @param q Квантиль.
 * @return Значение квантиля.
 */
double quantile_of(double *values, int count, double q)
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

    return values[low] + frac * (values[high] - values[low]);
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
    FILE    *file = NULL;
    FILE    *out = NULL;
    char     line[4096];
    char    *cells[32];
    child_t *children = NULL;
    double  *rr_month[MAX_MONTH];
    double  *spo2_month[MAX_MONTH];
    int      rr_count[MAX_MONTH];
    int      spo2_count[MAX_MONTH];
    int      child_count = 0;
    int      header = 1;
    int      i;
    int      total = 0;
    int      no_rr = 0;
    int      bad_rr = 0;
    int      bad_spo2 = 0;
    const char *site = (argc > 3) ? argv[3] : "India";

    if (argc < 3)
    {
        fprintf(stderr, "usage: emit_hapin_child_bounds <children.csv> <out.csv> [site]\n");
        return 1;
    }

    memset(rr_count, 0, sizeof(rr_count));
    memset(spo2_count, 0, sizeof(spo2_count));
    memset(rr_month, 0, sizeof(rr_month));
    memset(spo2_month, 0, sizeof(spo2_month));
    children = malloc(sizeof(child_t) * MAX_CHILDREN);

    if (children == NULL)
    {
        fprintf(stderr, "emit_hapin_child_bounds: не хватило памяти\n");
        return 1;
    }

    file = fopen(argv[1], "rb");
    if (file == NULL)
    {
        fprintf(stderr, "emit_hapin_child_bounds: не открылся %s\n", argv[1]);
        return 1;
    }

    out = fopen(argv[2], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "emit_hapin_child_bounds: не открылся %s на запись\n", argv[2]);
        fclose(file);
        return 1;
    }

    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        double age = 0.0;
        double rr1 = 0.0;
        double rr2 = 0.0;
        double oxy[3];
        int    cols;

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

        if (rr1 < 0.5 && rr2 < 0.5)
        {
            no_rr += 1;
            continue;
        }

        if ((rr1 >= 0.5 && (rr1 < RR_MIN || rr1 > RR_MAX))
            || (rr2 >= 0.5 && (rr2 < RR_MIN || rr2 > RR_MAX)))
        {
            bad_rr += 1;
            continue;
        }

        if (oxy[0] < SPO2_MIN || oxy[1] < SPO2_MIN || oxy[2] < SPO2_MIN || oxy[0] > 100.0
            || oxy[1] > 100.0 || oxy[2] > 100.0)
        {
            bad_spo2 += 1;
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

        if (child_count >= MAX_CHILDREN)
        {
            break;
        }

        children[child_count].age = age;
        children[child_count].rr = (rr1 + rr2) / 2.0;
        children[child_count].spo2 = (oxy[0] + oxy[1] + oxy[2]) / 3.0;
        child_count += 1;
    }

    fclose(file);

    for (i = 0; i < child_count; ++i)
    {
        const int month = (int) children[i].age;

        if (month < 0 || month >= MAX_MONTH)
        {
            continue;
        }

        rr_month[month] = realloc(rr_month[month], sizeof(double) * (size_t) (rr_count[month] + 1));
        spo2_month[month] =
            realloc(spo2_month[month], sizeof(double) * (size_t) (spo2_count[month] + 1));

        if (rr_month[month] == NULL || spo2_month[month] == NULL)
        {
            fprintf(stderr, "emit_hapin_child_bounds: не хватило памяти\n");
            return 1;
        }

        rr_month[month][rr_count[month]] = children[i].rr;
        rr_count[month] += 1;
        spo2_month[month][spo2_count[month]] = children[i].spo2;
        spo2_count[month] += 1;
        total += 1;
    }

    fprintf(out, "source,indicator,age_min_months,age_max_months,kind,lower,upper,constant,slope,see,note\n");

    for (i = 0; i < MAX_MONTH; ++i)
    {
        double rr_lo = 0.0;
        double rr_hi = 0.0;
        double spo2_lo = 0.0;

        if (spo2_count[i] == 0)
        {
            continue;
        }

        rr_lo = quantile_of(rr_month[i], rr_count[i], 0.025);
        rr_hi = quantile_of(rr_month[i], rr_count[i], 0.975);
        spo2_lo = quantile_of(spo2_month[i], spo2_count[i], 0.025);

        fprintf(out, "hapin2026,spo2,%d,%d,band,%.4f,%.4f,,,,,измерено; %s; n=%d\n", i, i + 1,
                spo2_lo, 100.0, site, spo2_count[i]);
        fprintf(out, "hapin2026,rr,%d,%d,band,%.4f,%.4f,,,,,измерено; %s; n=%d\n", i, i + 1, rr_lo, rr_hi,
                site, rr_count[i]);

        printf("мес %2d: n=%4d | ЧДД %.1f..%.1f | SpO2 2,5 %% = %.1f\n", i, spo2_count[i], rr_lo, rr_hi,
               spo2_lo);
    }

    fclose(out);

    printf("сайт: %s, детей взято: %d\n", site, total);
    printf("отброшено: дыхания нет вовсе %d, дыхание вне правдоподобного %d, насыщение вне "
           "правдоподобного %d\n",
           no_rr, bad_rr, bad_spo2);

    return 0;
}
