/* concern_outcomes.c — исходы госпитализаций CONCERN по полосам возраста.
 *
 * usage: concern_outcomes <concern.csv> <out_bands.csv>
 *
 * На входе — concern_deidentified_release_20260724.csv (PhysioNet, CONCERN Early
 * Warning System Trial v1.0.0, доступ по соглашению DUA 1.5.0): одна строка —
 * одна госпитализация, 26 колонок. Возраст в наборе — код полосы (2 = 15–24 …
 * 10 = 90+), исходы — по колонке на событие.
 *
 * На выходе — CSV: по строке на полосу возраста и строка TOTAL. Для каждого
 * исхода — число событий и доля от госпитализаций полосы.
 *
 * Реадмиссия 30 дней в наборе определена только для выписанных живыми, поэтому
 * её доля считается от них, а не от всех госпитализаций; знаменатель вынесен
 * отдельной колонкой, чтобы это было видно, а не спрятано в проценте.
 *
 * Что не молчит: строка с числом полей меньше нужного, код возраста вне списка,
 * значение исхода не 0 и не 1, строка с браком разбора. Такие строки в счёт не
 * входят, а их число печатается в отчёт.
 *
 * CSV читает кирпич lh/core/csv; колонки находятся по имени из заголовка, а не
 * по номеру, поэтому перестановка колонок в наборе счёт не ломает.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/csv.h>

#define BAND_COUNT 9
#define OUTCOME_COUNT 6

/** @brief Полоса возраста набора: код в файле и подпись для отчёта. */
typedef struct
{
    int   code;
    char *label;
} band_t;

static const band_t g_bands[BAND_COUNT] = {
    {2, "15-24"}, {3, "25-34"}, {4, "35-44"}, {5, "45-54"}, {6, "55-64"},
    {7, "65-74"}, {8, "75-84"}, {9, "85-89"}, {10, "90+"}};

/** @brief Имена колонок исходов в заголовке набора. */
static char *const g_outcome_names[OUTCOME_COUNT] = {
    "mortality_ever", "discharged_alive_ever", "sepsis_ever",
    "cpa_ever", "icu_transfer_ever", "readmitted_ever"};

/** @brief Короткие имена исходов для колонок отчёта. */
static char *const g_outcome_titles[OUTCOME_COUNT] = {
    "mortality", "discharged_alive", "sepsis", "cpa", "icu_transfer", "readmitted"};

/** @brief Счётчики одной полосы: госпитализации, события, знаменатель реадмиссии. */
typedef struct
{
    long n;
    long events[OUTCOME_COUNT];
    long readm_den;
} stats_t;

static stats_t g_stats[BAND_COUNT];
static stats_t g_total;

static lh_usize_t g_col_age = 0U;
static lh_usize_t g_col_outcome[OUTCOME_COUNT];
static lh_usize_t g_col_max = 0U;

static long g_rows = 0;
static long g_short_rows = 0;
static long g_bad_age = 0;
static long g_bad_outcome = 0;
static long g_skipped_records = 0;

/**
 * @brief Прочитать файл целиком.
 *
 * Запись CSV может занимать несколько строк, поэтому текст читается целиком, а
 * не построчно.
 *
 * @param path Файл.
 * @param out_size Сколько байт в файле.
 * @return Текст файла с NUL в конце; NULL, если файл не прочитан.
 */
static char *
read_text(const char *path, long *out_size)
{
    FILE *file = fopen(path, "rb");
    char *buffer;
    long  size;

    if (file == NULL)
    {
        fprintf(stderr, "concern_outcomes: не могу открыть %s\n", path);
        return NULL;
    }
    fseek(file, 0, SEEK_END);
    size = ftell(file);
    rewind(file);
    buffer = (char *) malloc((size_t) size + 1U);
    if (buffer == NULL || fread(buffer, 1, (size_t) size, file) != (size_t) size)
    {
        free(buffer);
        fclose(file);
        return NULL;
    }
    fclose(file);
    buffer[size] = 0;
    *out_size = size;
    return buffer;
}

/**
 * @brief Пропустить строку с браком и продолжить разбор со следующей.
 *
 * @param parser Разборщик.
 */
static void
skip_bad_record(lh_csv_parser_t *parser)
{
    lh_csv_reader_t *reader = lh_csv_parser_get_reader_mut(parser);
    lh_str_cursor_t *cursor = lh_csv_reader_get_cursor_mut(reader);

    lh_csv_reader_set_pending(reader, lh_bool_false);
    while (!lh_str_cursor_is_end(cursor) && !lh_csv_reader_is_record_end(reader))
    {
        lh_str_cursor_advance(cursor, 1U);
    }
    lh_csv_reader_skip_record_end(reader);
    lh_csv_reader_set_error(reader, lh_csv_error_none);
}

/**
 * @brief Следующая запись файла; строка с браком считается и пропускается.
 *
 * @param parser Разборщик.
 * @param record Куда положить запись.
 * @return lh_bool_true, если запись есть.
 */
static lh_bool_t
next_record(lh_csv_parser_t *parser, lh_csv_record_t *record)
{
    while (!lh_csv_parser_next(parser, record))
    {
        if (!lh_csv_parser_has_error(parser))
        {
            return lh_bool_false;
        }
        ++g_skipped_records;
        skip_bad_record(parser);
    }
    return lh_bool_true;
}

/**
 * @brief Номер полосы возраста по коду из файла.
 *
 * @param code Код возраста.
 * @return Номер полосы или -1, если такого кода в наборе нет.
 */
static int
band_index(int code)
{
    for (int i = 0; i < BAND_COUNT; ++i)
    {
        if (g_bands[i].code == code)
        {
            return i;
        }
    }
    return -1;
}

/**
 * @brief Прочитать поле как целое из одних цифр.
 *
 * Пустое поле, знак, дробная часть и любое значение длиннее двух цифр — не
 * целое: такие поля в счёт не идут, а считаются браком у вызывающего.
 *
 * @param field Поле.
 * @param out   Куда положить значение.
 * @return 1, если значение прочитано; 0, если нет.
 */
static int
field_int(const lh_csv_field_t *field, int *out)
{
    lh_str_view_t text = lh_csv_field_get_text(field);
    lh_usize_t     size = lh_str_view_get_size(&text);
    const char    *data = lh_str_view_get_data(&text);
    int            value = 0;

    if (size == 0U || size > 2U || lh_csv_field_needs_unescape(field))
    {
        return 0;
    }
    for (lh_usize_t i = 0U; i < size; ++i)
    {
        if (data[i] < '0' || data[i] > '9')
        {
            return 0;
        }
        value = value * 10 + (data[i] - '0');
    }
    *out = value;
    return 1;
}

/**
 * @brief Найти колонку по имени в заголовке.
 *
 * @param header Заголовок.
 * @param name   Имя колонки.
 * @param out    Куда положить номер колонки.
 * @return 0, если колонка найдена; 1, если нет.
 */
static int
find_column(const lh_csv_record_t *header, char *name, lh_usize_t *out)
{
    lh_str_view_t view;
    lh_usize_t    index = 0U;

    lh_str_view_init(&view, name);
    if (!lh_csv_record_try_find_field(header, &view, &index))
    {
        fprintf(stderr, "concern_outcomes: в заголовке нет колонки %s\n", name);
        return 1;
    }
    *out = index;
    return 0;
}

/**
 * @brief Прибавить одну госпитализацию к счётчикам полосы и итога.
 *
 * @param stats Счётчики полосы.
 * @param values Значения исходов этой госпитализации.
 */
static void
accumulate(stats_t *stats, const int *values)
{
    ++stats->n;
    ++g_total.n;
    for (int i = 0; i < OUTCOME_COUNT; ++i)
    {
        if (values[i] == 1)
        {
            ++stats->events[i];
            ++g_total.events[i];
        }
    }
    if (values[1] == 1)
    {
        ++stats->readm_den;
        ++g_total.readm_den;
    }
}

/**
 * @brief Строка отчёта по счётчикам.
 *
 * @param out   Файл отчёта.
 * @param label Подпись полосы.
 * @param stats Счётчики.
 */
static void
write_row(FILE *out, const char *label, const stats_t *stats)
{
    double n = (double) stats->n;
    double den = (double) stats->readm_den;

    fprintf(out, "%s,%ld", label, stats->n);
    for (int i = 0; i < OUTCOME_COUNT - 1; ++i)
    {
        fprintf(out, ",%ld,%.2f", stats->events[i],
                stats->n > 0 ? 100.0 * (double) stats->events[i] / n : 0.0);
    }
    fprintf(out, ",%ld,%ld,%.2f", stats->events[OUTCOME_COUNT - 1], stats->readm_den,
            stats->readm_den > 0
                ? 100.0 * (double) stats->events[OUTCOME_COUNT - 1] / den
                : 0.0);
    fputc('\n', out);
}

/**
 * @brief Записать отчёт по полосам возраста.
 *
 * @param path Файл отчёта.
 * @return 0, если отчёт записан; 1, если нет.
 */
static int
write_report(const char *path)
{
    FILE *out = fopen(path, "wb");

    if (out == NULL)
    {
        fprintf(stderr, "concern_outcomes: не могу создать %s\n", path);
        return 1;
    }
    fprintf(out, "band,n");
    for (int i = 0; i < OUTCOME_COUNT - 1; ++i)
    {
        fprintf(out, ",%s_n,%s_pct", g_outcome_titles[i], g_outcome_titles[i]);
    }
    fprintf(out, ",%s_n,%s_den,%s_pct", g_outcome_titles[OUTCOME_COUNT - 1],
            g_outcome_titles[OUTCOME_COUNT - 1], g_outcome_titles[OUTCOME_COUNT - 1]);
    fputc('\n', out);

    for (int i = 0; i < BAND_COUNT; ++i)
    {
        write_row(out, g_bands[i].label, &g_stats[i]);
    }
    write_row(out, "TOTAL", &g_total);
    fclose(out);
    return 0;
}

/**
 * @brief Прочитать набор и посчитать исходы по полосам возраста.
 *
 * @param path Файл набора.
 * @return 0, если набор прочитан; 1, если нет.
 */
static int
read_dataset(const char *path)
{
    long            size = 0;
    char           *buffer = read_text(path, &size);
    lh_str_view_t   text;
    lh_csv_parser_t parser;
    lh_csv_record_t record;

    if (buffer == NULL)
    {
        return 1;
    }
    if (size == 0)
    {
        free(buffer);
        fprintf(stderr, "concern_outcomes: файл пуст: %s\n", path);
        return 1;
    }
    lh_str_view_init_by_size(&text, buffer, (lh_usize_t) size);
    lh_str_view_skip_bom(&text);
    lh_csv_parser_init(&parser, text);

    /* Первая строка - заголовок: имена колонок. */
    if (!lh_csv_parser_next(&parser, &record))
    {
        free(buffer);
        fprintf(stderr, "concern_outcomes: в файле нет заголовка\n");
        return 1;
    }
    if (find_column(&record, "age", &g_col_age) != 0)
    {
        free(buffer);
        return 1;
    }
    g_col_max = g_col_age;
    for (int i = 0; i < OUTCOME_COUNT; ++i)
    {
        if (find_column(&record, g_outcome_names[i], &g_col_outcome[i]) != 0)
        {
            free(buffer);
            return 1;
        }
        if (g_col_outcome[i] > g_col_max)
        {
            g_col_max = g_col_outcome[i];
        }
    }

    while (next_record(&parser, &record))
    {
        lh_csv_field_t field;
        int            age = 0;
        int            values[OUTCOME_COUNT];
        int            band;
        int            bad = 0;

        ++g_rows;
        if (lh_csv_record_get_field_count(&record) <= g_col_max)
        {
            ++g_short_rows;
            continue;
        }
        if (!lh_csv_record_try_get_field(&record, g_col_age, &field)
            || !field_int(&field, &age))
        {
            ++g_bad_age;
            continue;
        }
        band = band_index(age);
        if (band < 0)
        {
            ++g_bad_age;
            continue;
        }
        for (int i = 0; i < OUTCOME_COUNT; ++i)
        {
            if (!lh_csv_record_try_get_field(&record, g_col_outcome[i], &field)
                || !field_int(&field, &values[i]) || (values[i] != 0 && values[i] != 1))
            {
                bad = 1;
                break;
            }
        }
        if (bad)
        {
            ++g_bad_outcome;
            continue;
        }
        accumulate(&g_stats[band], values);
    }
    free(buffer);
    return 0;
}

int
main(int argc, char **argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: concern_outcomes <concern.csv> <out_bands.csv>\n");
        return 1;
    }
    if (read_dataset(argv[1]) != 0)
    {
        return 1;
    }
    if (write_report(argv[2]) != 0)
    {
        return 1;
    }
    printf("строк=%ld в счёте=%ld пропущено_брака=%ld коротких=%ld возраст_вне_списка=%ld "
           "исход_не_0_1=%ld\n",
           g_rows, g_total.n, g_skipped_records, g_short_rows, g_bad_age, g_bad_outcome);
    for (int i = 0; i < OUTCOME_COUNT; ++i)
    {
        printf("%s=%ld\n", g_outcome_names[i], g_total.events[i]);
    }
    return 0;
}
