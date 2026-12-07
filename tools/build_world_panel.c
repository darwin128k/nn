/* build_world_panel.c — сводная панель стран и полнота показателей по годам.
 *
 * usage: build_world_panel <countries.csv> <indicator.csv>... <out_panel.csv> <out_report.csv>
 *
 * На входе:
 *   countries.csv — iso3,name,region,income,capital,latitude,longitude (из
 *                   read_wb_json countries). Агрегаты отбрасываются: у них
 *                   регион "Aggregates", и страны это не они;
 *   indicator.csv — iso3,date,value (из read_wb_json panel).
 *
 * На выходе:
 *   panel.csv  — по строке страна и год: iso3,name,region,income,<10 показателей>;
 *   report.csv — по строке показатель и год: сколько стран имеют значение,
 *                сколько стран без значения.
 *
 * Зачем год и страна рядом: у разных стран данные за разные годы (крупные
 * страны перестают публиковать раньше мелких), и год измерения — часть
 * значения. Показывать это надо, а не прятать.
 *
 * CSV читает кирпич lh/core/csv, пишет поля - wb_csv.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/csv.h>

#include "wb_csv.h"

#define MAX_COUNTRIES 512
#define MAX_INDICATORS 16
#define MAX_TEXT 128
#define FIRST_YEAR 1990
#define LAST_YEAR 2025
#define YEAR_COUNT (LAST_YEAR - FIRST_YEAR + 1)

/** @brief Страна из справочника. */
typedef struct
{
    char iso3[16];
    char name[MAX_TEXT];
    char region[MAX_TEXT];
    char income[MAX_TEXT];
    char capital[MAX_TEXT];
    char latitude[32];
    char longitude[32];
} country_t;

static country_t g_countries[MAX_COUNTRIES];
static int        g_country_count = 0;

/**
 * @brief Значения по странам, годам и показателям. */
static double g_values[MAX_COUNTRIES][YEAR_COUNT][MAX_INDICATORS];

/**
 * @brief Есть ли значение: отдельно от самого значения.
 *
 * Ноль — законное измерение (инфляция 0 %, койки 0 у бедной страны), и по
 * одному значению его не отличить от «данных нет».
 */
static char g_has[MAX_COUNTRIES][YEAR_COUNT][MAX_INDICATORS];

/**
 * @brief Имя показателя по номеру.
 *
 * Собственные буферы, а не указатели на локальные переменные: указатель на
 * локальный буфер живёт до конца функции, и все строки отчёта получили бы
 * имя последнего показателя.
 */
static char g_indicator_names[MAX_INDICATORS][MAX_TEXT];

/**
 * @brief Найти страну по коду.
 *
 * @param iso3 Код страны.
 * @return Номер страны или -1.
 */
static int
find_country(const char *iso3)
{
    for (int i = 0; i < g_country_count; ++i)
    {
        if (strcmp(g_countries[i].iso3, iso3) == 0)
        {
            return i;
        }
    }
    return -1;
}

/**
 * @brief Прочитать файл целиком.
 *
 * Запись CSV может занимать несколько строк, поэтому текст читается целиком,
 * а не построчно.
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
        fprintf(stderr, "build_world_panel: не могу открыть %s\n", path);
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
 * Кирпич останавливается на первой ошибке разбора; строка теряется целиком,
 * как её терял прежний разбор.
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
 * @brief Следующая запись файла; строка с браком пропускается.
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
        skip_bad_record(parser);
    }
    return lh_bool_true;
}

/**
 * @brief Скопировать значение поля в буфер.
 *
 * Кавычки снимает кирпич, удвоенная кавычка раскрывается; слишком длинное
 * значение обрезается по размеру буфера.
 *
 * @param field Поле.
 * @param trim Убирать ли пробелы по краям.
 * @param out Буфер.
 * @param size Размер буфера.
 */
static void
field_text(const lh_csv_field_t *field, lh_bool_t trim, char *out, size_t size)
{
    lh_str_view_t  text = lh_csv_field_get_text(field);
    lh_csv_field_t value;
    lh_usize_t     written = 0U;
    size_t         length;

    if (trim)
    {
        lh_str_view_trim(&text);
    }
    out[0] = 0;
    if (size < 2U)
    {
        return;
    }
    value = lh_csv_field_make(text, lh_csv_field_is_quoted(field));
    if (lh_csv_field_needs_unescape(&value)
        && lh_csv_field_try_unescape(&value, out, (lh_usize_t) (size - 1U), &written))
    {
        out[written] = 0;
        return;
    }
    length = (size_t) lh_str_view_get_size(&text);
    if (length > size - 1U)
    {
        length = size - 1U;
    }
    memcpy(out, lh_str_view_get_data(&text), length);
    out[length] = 0;
}

/**
 * @brief Прочитать справочник стран.
 *
 * @param path Файл справочника.
 * @return 0, если прочитан; 1, если нет.
 */
static int
read_countries(const char *path)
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
        return 1;
    }
    lh_str_view_init_by_size(&text, buffer, (lh_usize_t) size);
    lh_str_view_skip_bom(&text);
    lh_csv_parser_init(&parser, text);
    /* Первая строка - заголовок: имена колонок. */
    if (!lh_csv_parser_next(&parser, &record) && lh_csv_parser_has_error(&parser))
    {
        skip_bad_record(&parser);
    }
    while (next_record(&parser, &record))
    {
        char       fields[7][MAX_TEXT];
        lh_usize_t count = lh_csv_record_get_field_count(&record);

        if (count < 7U || g_country_count >= MAX_COUNTRIES)
        {
            continue;
        }
        for (int i = 0; i < 7; ++i)
        {
            lh_csv_field_t field;

            fields[i][0] = 0;
            if (lh_csv_record_try_get_field(&record, (lh_usize_t) i, &field))
            {
                field_text(&field, lh_bool_true, fields[i], sizeof fields[i]);
            }
        }
        if (fields[0][0] == 0 || fields[2][0] == 0)
        {
            continue;
        }
        if (strcmp(fields[2], "Aggregates") == 0)
        {
            continue;
        }
        country_t *country = &g_countries[g_country_count];

        snprintf(country->iso3, sizeof country->iso3, "%.15s", fields[0]);
        snprintf(country->name, sizeof country->name, "%s", fields[1]);
        snprintf(country->region, sizeof country->region, "%s", fields[2]);
        snprintf(country->income, sizeof country->income, "%s", fields[3]);
        snprintf(country->capital, sizeof country->capital, "%s", fields[4]);
        snprintf(country->latitude, sizeof country->latitude, "%.31s", fields[5]);
        snprintf(country->longitude, sizeof country->longitude, "%.31s", fields[6]);
        ++g_country_count;
    }
    free(buffer);
    return 0;
}

/**
 * @brief Прочитать панель одного показателя в таблицу значений.
 *
 * @param path Файл панели.
 * @param indicator Номер показателя.
 * @return 0, если прочитан; 1, если нет.
 */
static int
read_panel(const char *path, int indicator)
{
    long            size = 0;
    char           *buffer = read_text(path, &size);
    lh_str_view_t   text;
    lh_csv_parser_t parser;
    lh_csv_record_t record;
    int             rows = 0;

    if (buffer == NULL)
    {
        return 1;
    }
    if (size == 0)
    {
        free(buffer);
        return 1;
    }
    lh_str_view_init_by_size(&text, buffer, (lh_usize_t) size);
    lh_str_view_skip_bom(&text);
    lh_csv_parser_init(&parser, text);
    /* Первая строка - заголовок: имена колонок. */
    if (!lh_csv_parser_next(&parser, &record) && lh_csv_parser_has_error(&parser))
    {
        skip_bad_record(&parser);
    }
    while (next_record(&parser, &record))
    {
        char           iso3[16];
        char           date[16];
        char           value[64];
        lh_csv_field_t field;
        lh_str_view_t  number;
        int            year;
        int            index;
        double         parsed;

        iso3[0] = 0;
        date[0] = 0;
        value[0] = 0;
        if (lh_csv_record_get_field_count(&record) < 3U)
        {
            continue;
        }
        /* Пустое значение - не значение: данных за год нет. */
        if (!lh_csv_record_try_get_field(&record, 2U, &field))
        {
            continue;
        }
        number = lh_csv_field_get_text(&field);
        lh_str_view_trim(&number);
        if (lh_str_view_is_empty(&number))
        {
            continue;
        }
        if (lh_csv_record_try_get_field(&record, 0U, &field))
        {
            field_text(&field, lh_bool_false, iso3, sizeof iso3);
        }
        if (lh_csv_record_try_get_field(&record, 1U, &field))
        {
            field_text(&field, lh_bool_false, date, sizeof date);
        }
        if (lh_csv_record_try_get_field(&record, 2U, &field))
        {
            field_text(&field, lh_bool_false, value, sizeof value);
        }
        if (iso3[0] == 0 || date[0] == 0)
        {
            continue;
        }
        year = atoi(date);
        if (year < FIRST_YEAR || year > LAST_YEAR)
        {
            continue;
        }
        index = find_country(iso3);
        if (index < 0)
        {
            continue;
        }
        parsed = atof(value);
        g_values[index][year - FIRST_YEAR][indicator] = parsed;
        g_has[index][year - FIRST_YEAR][indicator] = 1;
        ++rows;
    }
    free(buffer);
    fprintf(stderr, "build_world_panel: %s — значений %d\n", path, rows);
    return 0;
}

int
main(int argc, char **argv)
{
    const char *path_countries;
    const char *path_panel;
    const char *path_report;
    FILE       *panel;
    FILE       *report;
    int         indicator_count;

    if (argc < 5)
    {
        fprintf(stderr,
                "usage: build_world_panel <countries.csv> <indicator.csv>... <panel.csv> "
                "<report.csv>\n");
        return 1;
    }
    path_countries = argv[1];
    path_panel     = argv[argc - 2];
    path_report    = argv[argc - 1];
    indicator_count = argc - 4;
    if (indicator_count > MAX_INDICATORS)
    {
        fprintf(stderr, "build_world_panel: слишком много показателей\n");
        return 1;
    }
    for (int i = 0; i < MAX_COUNTRIES; ++i)
    {
        for (int y = 0; y < YEAR_COUNT; ++y)
        {
            for (int ind = 0; ind < MAX_INDICATORS; ++ind)
            {
                g_values[i][y][ind] = 0.0;
            }
        }
    }
    if (read_countries(path_countries) != 0)
    {
        return 1;
    }
    fprintf(stderr, "build_world_panel: стран %d\n", g_country_count);

    {
        char regions[MAX_COUNTRIES][MAX_TEXT];
        int  region_count = 0;

        for (int c = 0; c < g_country_count; ++c)
        {
            int known = 0;

            for (int r = 0; r < region_count; ++r)
            {
                if (strcmp(regions[r], g_countries[c].region) == 0)
                {
                    known = 1;
                    break;
                }
            }
            if (!known)
            {
                snprintf(regions[region_count], MAX_TEXT, "%s", g_countries[c].region);
                ++region_count;
            }
        }
        fprintf(stderr, "build_world_panel: регионов %d:", region_count);
        for (int r = 0; r < region_count; ++r)
        {
            fprintf(stderr, " [%s]", regions[r]);
        }
        fprintf(stderr, "\n");
    }

    for (int i = 0; i < indicator_count; ++i)
    {
        const char *base = argv[2 + i];
        const char *slash = strrchr(base, '/');
        const char *back = strrchr(base, '\\');
        size_t      length;

        if (back != NULL && (slash == NULL || back > slash))
        {
            slash = back;
        }
        base = (slash != NULL) ? slash + 1 : base;
        length = strlen(base);
        if (length > 3 && strncmp(base, "wb_", 3) == 0)
        {
            base += 3;
            length -= 3;
        }
        if (length > 4 && strcmp(base + length - 4, ".csv") == 0)
        {
            length -= 4;
        }
        snprintf(g_indicator_names[i], sizeof g_indicator_names[0], "%.*s", (int) length, base);
        for (int j = 0; j < i; ++j)
        {
            if (strcmp(g_indicator_names[i], g_indicator_names[j]) == 0)
            {
                fprintf(stderr, "build_world_panel: показатель %s повторяется\n",
                        g_indicator_names[i]);
                return 1;
            }
        }
        if (read_panel(argv[2 + i], i) != 0)
        {
            return 1;
        }
    }

    panel = fopen(path_panel, "wb");
    if (panel == NULL)
    {
        fprintf(stderr, "build_world_panel: не могу создать %s\n", path_panel);
        return 1;
    }
    fprintf(panel, "iso3,name,region,income,year");
    for (int i = 0; i < indicator_count; ++i)
    {
        fprintf(panel, ",%s", g_indicator_names[i]);
    }
    fprintf(panel, "\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        for (int y = 0; y < YEAR_COUNT; ++y)
        {
            fprintf(panel, "%s,", g_countries[c].iso3);
            wb_csv_write_field(panel, g_countries[c].name);
            fputc(',', panel);
            wb_csv_write_field(panel, g_countries[c].region);
            fputc(',', panel);
            wb_csv_write_field(panel, g_countries[c].income);
            fprintf(panel, ",%d", FIRST_YEAR + y);
            for (int i = 0; i < indicator_count; ++i)
            {
                if (g_has[c][y][i])
                {
                    fprintf(panel, ",%.12g", g_values[c][y][i]);
                }
                else
                {
                    fprintf(panel, ",");
                }
            }
            fprintf(panel, "\n");
        }
    }
    fclose(panel);

    report = fopen(path_report, "wb");
    if (report == NULL)
    {
        fprintf(stderr, "build_world_panel: не могу создать %s\n", path_report);
        return 1;
    }
    fprintf(report, "indicator,year,countries_with_value,countries_total\n");
    for (int i = 0; i < indicator_count; ++i)
    {
        for (int y = 0; y < YEAR_COUNT; ++y)
        {
            int with = 0;

            for (int c = 0; c < g_country_count; ++c)
            {
                if (g_has[c][y][i])
                {
                    ++with;
                }
            }
            fprintf(report, "%s,%d,%d,%d\n", g_indicator_names[i], FIRST_YEAR + y, with,
                    g_country_count);
        }
    }
    fclose(report);
    return 0;
}
