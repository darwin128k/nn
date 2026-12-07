/* emit_eva_world_country.c - данные слоя мира для eva: страны, регионы, доход,
 * показатели.
 *
 * usage: emit_eva_world_country <countries.csv> <panel.csv>... <out_country.c>
 *                               <out_region.c> <out_income.c> <out_indicator.c>
 *
 * На входе:
 *   countries.csv - справочник стран Всемирного банка (из read_wb_json
 *                   countries): iso3,name,region,income,capital,latitude,longitude.
 *                   Агрегаты отбрасываются: регион "Aggregates".
 *   panel.csv     - панель одного показателя (из read_wb_json panel):
 *                   iso3,date,value. Имя файла задаёт показатель: wb_<код>.csv.
 *
 * На выходе четыре файла - по одному на сущность eva:
 *   out_country.c   - таблица стран: код, имя, столица, регион, доход и десять
 *                     показателей вместе с годом измерения каждого;
 *   out_region.c    - имена семи регионов Всемирного банка;
 *   out_income.c    - имена четырёх доходных групп;
 *   out_indicator.c - коды и масштабы десяти показателей.
 *
 * Что здесь важно:
 *   - год измерения едет вместе со значением: у разных стран данные за разные
 *     годы, и без года значение врёт. Показателей без данных не бывает: год 0
 *     означает "не измерено";
 *   - ноль - законное измерение, поэтому "есть значение" и "значение равно
 *     нулю" - разные вещи;
 *   - ни одно число не выдумывается: если у страны показателя нет, в таблице
 *     стоит ноль и год 0.
 *
 * CSV читает кирпич lh/core/csv, пишет поля - wb_csv.h.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/csv.h>

#include "wb_csv.h"

#define MAX_COUNTRIES 512
#define MAX_TEXT 256
#define INDICATOR_COUNT 10
#define REGION_COUNT 7
#define INCOME_COUNT 4
#define FIRST_YEAR 1990
#define LAST_YEAR 2025

/** @brief Страна вместе с её показателями. */
typedef struct
{
    char   iso3[16];
    char   name[MAX_TEXT];
    char   capital[MAX_TEXT];
    int    region;
    int    income;
    double value[INDICATOR_COUNT];
    int    year[INDICATOR_COUNT];
} country_t;

static country_t g_countries[MAX_COUNTRIES];
static int        g_country_count = 0;

/**
 * @brief Коды показателей Всемирного банка в порядке eva_world_indicator_t.
 *
 * Порядок этот - контракт: значения стран в таблице разложены по нему, и тест
 * в eva прибивает код к номеру.
 */
static const char *const g_codes[INDICATOR_COUNT] = {
    "NY.GDP.PCAP.CD", "SP.POP.TOTL", "FP.CPI.TOTL.ZG",  "SL.UEM.TOTL.ZS",
    "GC.TAX.TOTL.GD.ZS", "SH.XPD.CHEX.PC.CD", "SH.XPD.GHED.PC.CD",
    "SH.XPD.OOPC.CH.ZS", "SH.MED.BEDS.ZS", "SH.MED.PHYS.ZS"
};

/**
 * @brief Масштаб показателя: во сколько раз хранимое значение меньше своей
 *        естественной единицы.
 *
 * Деньги - в центах доллара, проценты - в сотых долях процента, койки и врачи
 * на 1000 - в сотых. Население - в людях, масштаб 1.
 */
static const long g_scales[INDICATOR_COUNT] = { 100, 1, 100, 100, 100, 100, 100, 100, 100, 100 };

/** @brief Имена регионов Всемирного банка в порядке eva_world_region_t. */
static const char *const g_regions[REGION_COUNT] = {
    "East Asia & Pacific", "Europe & Central Asia", "Latin America & Caribbean",
    "Middle East, North Africa, Afghanistan & Pakistan", "North America", "South Asia",
    "Sub-Saharan Africa"
};

/** @brief Имена доходных групп в порядке eva_world_income_t. */
static const char *const g_incomes[INCOME_COUNT] = { "Low income", "Lower middle income",
                                                     "Upper middle income", "High income" };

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
 * @brief Найти индекс по имени в списке.
 *
 * @param names Список имён.
 * @param count Сколько имён в списке.
 * @param name Имя.
 * @return Индекс или -1.
 */
static int
find_name(const char *const *names, int count, const char *name)
{
    for (int i = 0; i < count; ++i)
    {
        if (strcmp(names[i], name) == 0)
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
        fprintf(stderr, "emit_eva_world_country: не могу открыть %s\n", path);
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
        if (fields[0][0] == 0)
        {
            continue;
        }
        if (strlen(fields[0]) != 3)
        {
            fprintf(stderr, "emit_eva_world_country: код страны \"%s\" не из трёх букв\n",
                    fields[0]);
            free(buffer);
            return 1;
        }
        if (strcmp(fields[2], "Aggregates") == 0)
        {
            continue;
        }
        if (find_country(fields[0]) >= 0)
        {
            fprintf(stderr, "emit_eva_world_country: страна %s повторяется\n", fields[0]);
            free(buffer);
            return 1;
        }
        country_t *country = &g_countries[g_country_count];

        snprintf(country->iso3, sizeof country->iso3, "%.15s", fields[0]);
        snprintf(country->name, sizeof country->name, "%s", fields[1]);
        snprintf(country->capital, sizeof country->capital, "%s", fields[4]);
        country->region = find_name(g_regions, REGION_COUNT, fields[2]);
        country->income = find_name(g_incomes, INCOME_COUNT, fields[3]);
        if (country->region < 0)
        {
            fprintf(stderr, "emit_eva_world_country: у страны %s неизвестный регион \"%s\"\n",
                    fields[0], fields[2]);
            free(buffer);
            return 1;
        }
        if (country->income < 0)
        {
            fprintf(stderr, "emit_eva_world_country: у страны %s неизвестная доходная группа "
                            "\"%s\"\n",
                    fields[0], fields[3]);
            free(buffer);
            return 1;
        }
        for (int i = 0; i < INDICATOR_COUNT; ++i)
        {
            country->value[i] = 0.0;
            country->year[i]  = 0;
        }
        ++g_country_count;
    }
    free(buffer);
    return 0;
}

/**
 * @brief Сравнить две страны по коду: порядок таблицы должен быть один и тот же
 *        при любом запуске.
 *
 * @param left Первая страна.
 * @param right Вторая страна.
 * @return <0, <0 или >0 - как strcmp.
 */
static int
compare_country(const void *left, const void *right)
{
    const country_t *a = (const country_t *) left;
    const country_t *b = (const country_t *) right;

    return strcmp(a->iso3, b->iso3);
}

/**
 * @brief Прочитать панель показателя: у каждой страны оставить последний год с
 *        данными.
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

        iso3[0] = 0;
        date[0] = 0;
        value[0] = 0;
        if (lh_csv_record_get_field_count(&record) < 2U)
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
        field_text(&field, lh_bool_false, value, sizeof value);
        if (year > g_countries[index].year[indicator])
        {
            g_countries[index].year[indicator]  = year;
            g_countries[index].value[indicator] = atof(value);
        }
        ++rows;
    }
    free(buffer);
    fprintf(stderr, "emit_eva_world_country: %s — строк %d\n", path, rows);
    return 0;
}

/**
 * @brief Найти показатель по коду из имени файла.
 *
 * @param path Имя файла панели.
 * @return Номер показателя или -1.
 */
static int
indicator_of_file(const char *path)
{
    const char *base = strrchr(path, '/');
    const char *back = strrchr(path, '\\');
    char        code[64];
    size_t      length;

    if (back != NULL && (base == NULL || back > base))
    {
        base = back;
    }
    base = (base != NULL) ? base + 1 : path;
    if (strncmp(base, "wb_", 3) != 0)
    {
        return -1;
    }
    base += 3;
    length = strlen(base);
    if (length > 4 && strcmp(base + length - 4, ".csv") == 0)
    {
        length -= 4;
    }
    if (length >= sizeof code)
    {
        return -1;
    }
    memcpy(code, base, length);
    code[length] = 0;
    for (int i = 0; i < INDICATOR_COUNT; ++i)
    {
        if (strcmp(g_codes[i], code) == 0)
        {
            return i;
        }
    }
    return -1;
}

/**
 * @brief Записать строку в C-литерал: кавычки и слэши экранируются.
 *
 * @param file Открытый файл.
 * @param text Строка.
 */
static void
write_c_string(FILE *file, const char *text)
{
    fputc('"', file);
    for (const char *p = text; *p != 0; ++p)
    {
        if (*p == '"' || *p == '\\')
        {
            fputc('\\', file);
        }
        fputc(*p, file);
    }
    fputc('"', file);
}

/**
 * @brief Отсортировать годы и выбрать средний.
 *
 * @param years Годы.
 * @param count Сколько годов.
 * @return Медиана.
 */
static int
median_year(int *years, int count)
{
    for (int i = 1; i < count; ++i)
    {
        int key = years[i];
        int j   = i - 1;

        while (j >= 0 && years[j] > key)
        {
            years[j + 1] = years[j];
            --j;
        }
        years[j + 1] = key;
    }
    if (count == 0)
    {
        return 0;
    }
    return years[count / 2];
}

/**
 * @brief Написать файл стран.
 *
 * @param path Куда писать.
 * @return 0, если записан; 1, если нет.
 */
static int
write_country(const char *path)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_world_country: не могу создать %s\n", path);
        return 1;
    }
    fprintf(file,
            "/*\n"
            " * @file data.c\n"
            " * @brief Страны мира: кто есть, чем он живёт и когда это измерено.\n"
            " *\n"
            " * Данные: World Bank Open Data (api.worldbank.org), открытый доступ,\n"
            " * без ключа. %d стран, семь регионов, четыре доходные группы,\n"
            " * десять показателей.\n"
            " *\n"
            " * У каждого показателя свой год измерения: у разных стран данные за\n"
            " * разные годы, и без года значение врёт. Год 0 означает \"не\n"
            " * измерено\" - таких значений не выдумывается.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_world_country проекта nn.\n"
            " */\n\n",
            g_country_count);
    fprintf(file, "#include <eva/world/country.h>\n\n");
    fprintf(file, "const lh_usize_t eva_world_country_count = %dU;\n\n", g_country_count);

    fprintf(file, "const char *const eva_world_country_iso3[] = {\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        fprintf(file, "    \"%s\",\n", g_countries[c].iso3);
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const char *const eva_world_country_name[] = {\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        fputs("    ", file);
        write_c_string(file, g_countries[c].name);
        fprintf(file, ",\n");
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const char *const eva_world_country_capital[] = {\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        fputs("    ", file);
        write_c_string(file, g_countries[c].capital);
        fprintf(file, ",\n");
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const lh_u8_t eva_world_country_region[] = {\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        fprintf(file, "    %d,\n", g_countries[c].region);
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const lh_u8_t eva_world_country_income[] = {\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        fprintf(file, "    %d,\n", g_countries[c].income);
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const lh_s64_t eva_world_country_value[][eva_world_indicator_count] = {\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        fputs("    { ", file);
        for (int i = 0; i < INDICATOR_COUNT; ++i)
        {
            long long scaled = 0;

            if (g_countries[c].year[i] != 0)
            {
                scaled = (long long) llround(g_countries[c].value[i] * (double) g_scales[i]);
            }
            fprintf(file, "%lld,", scaled);
        }
        fprintf(file, " },\n");
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const lh_u16_t eva_world_country_value_year[][eva_world_indicator_count] = {\n");
    for (int c = 0; c < g_country_count; ++c)
    {
        fputs("    { ", file);
        for (int i = 0; i < INDICATOR_COUNT; ++i)
        {
            fprintf(file, "%d,", g_countries[c].year[i]);
        }
        fprintf(file, " },\n");
    }
    fprintf(file, "};\n");

    fclose(file);
    return 0;
}

/**
 * @brief Написать файл имён регионов.
 *
 * @param path Куда писать.
 * @return 0, если записан; 1, если нет.
 */
static int
write_region(const char *path)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_world_country: не могу создать %s\n", path);
        return 1;
    }
    fprintf(file,
            "/*\n"
            " * @file data.c\n"
            " * @brief Имена регионов Всемирного банка.\n"
            " *\n"
            " * Семь регионов, в которые Всемирный банк делит страны. Регион - это\n"
            " * его собственное деление, а не географический: \"Middle East, North\n"
            " * Africa, Afghanistan & Pakistan\" - один регион банка, и Афганистан с\n"
            " * Пакистаном входят в него вместе.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_world_country проекта nn.\n"
            " */\n\n");
    fprintf(file, "#include <eva/world/region.h>\n\n");
    fprintf(file, "const char *const eva_world_region_name[] = {\n");
    for (int i = 0; i < REGION_COUNT; ++i)
    {
        fputs("    ", file);
        write_c_string(file, g_regions[i]);
        fprintf(file, ",\n");
    }
    fprintf(file, "};\n");
    fclose(file);
    return 0;
}

/**
 * @brief Написать файл имён доходных групп.
 *
 * @param path Куда писать.
 * @return 0, если записан; 1, если нет.
 */
static int
write_income(const char *path)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_world_country: не могу создать %s\n", path);
        return 1;
    }
    fprintf(file,
            "/*\n"
            " * @file data.c\n"
            " * @brief Имена доходных групп Всемирного банка.\n"
            " *\n"
            " * Четыре группы по доходу на человека: низкий, нижний средний, верхний\n"
            " * средний и высокий. Границы групп банк пересматривает каждый год, и\n"
            " * страна может переехать из группы в группу: группа - это свойство\n"
            " * данных, а не постоянная метка страны.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_world_country проекта nn.\n"
            " */\n\n");
    fprintf(file, "#include <eva/world/income.h>\n\n");
    fprintf(file, "const char *const eva_world_income_name[] = {\n");
    for (int i = 0; i < INCOME_COUNT; ++i)
    {
        fputs("    ", file);
        write_c_string(file, g_incomes[i]);
        fprintf(file, ",\n");
    }
    fprintf(file, "};\n");
    fclose(file);
    return 0;
}

/**
 * @brief Написать файл кодов и масштабов показателей.
 *
 * @param path Куда писать.
 * @return 0, если записан; 1, если нет.
 */
static int
write_indicator(const char *path)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_world_country: не могу создать %s\n", path);
        return 1;
    }
    fprintf(file,
            "/*\n"
            " * @file data.c\n"
            " * @brief Показатели страны: коды Всемирного банка и их масштабы.\n"
            " *\n"
            " * Код показателя - это код Всемирного банка: по нему значение можно\n"
            " * найти в открытых данных и проверить. Масштаб - во сколько раз\n"
            " * хранимое число меньше своей естественной единицы: деньги в центах\n"
            " * доллара, проценты в сотых долях процента, койки и врачи на тысячу\n"
            " * в сотых, население в людях.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_world_country проекта nn.\n"
            " */\n\n");
    fprintf(file, "#include <eva/world/indicator.h>\n\n");
    fprintf(file, "const char *const eva_world_indicator_code[] = {\n");
    for (int i = 0; i < INDICATOR_COUNT; ++i)
    {
        fputs("    ", file);
        write_c_string(file, g_codes[i]);
        fprintf(file, ",\n");
    }
    fprintf(file, "};\n\n");
    fprintf(file, "const lh_u32_t eva_world_indicator_scale[] = {\n");
    for (int i = 0; i < INDICATOR_COUNT; ++i)
    {
        fprintf(file, "    %ld,\n", g_scales[i]);
    }
    fprintf(file, "};\n");
    fclose(file);
    return 0;
}

/**
 * @brief Напечатать отчёт: у скольких стран есть показатель и какого он года.
 *
 * @param indicator Номер показателя.
 */
static void
report_indicator(int indicator)
{
    int years[MAX_COUNTRIES];
    int count = 0;
    int fresh = 0;
    int median;

    for (int c = 0; c < g_country_count; ++c)
    {
        if (g_countries[c].year[indicator] != 0)
        {
            years[count++] = g_countries[c].year[indicator];
        }
    }
    if (count == 0)
    {
        fprintf(stderr, "emit_eva_world_country: %s — данных нет ни у одной страны\n",
                g_codes[indicator]);
        return;
    }
    for (int c = 0; c < g_country_count; ++c)
    {
        if (g_countries[c].year[indicator] >= 2020)
        {
            ++fresh;
        }
    }
    median = median_year(years, count);
    fprintf(stderr, "emit_eva_world_country: %-20s стран %3d, год %d..%d, медиана %d, "
                    "свежих (2020+) %d\n",
            g_codes[indicator], count, years[0], years[count - 1], median, fresh);
}

int
main(int argc, char **argv)
{
    const char *path_countries;
    const char *path_country;
    const char *path_region;
    const char *path_income;
    const char *path_indicator;
    int         panel_count;
    int         filled[INDICATOR_COUNT];

    if (argc < 7)
    {
        fprintf(stderr,
                "usage: emit_eva_world_country <countries.csv> <panel.csv>... <out_country.c> "
                "<out_region.c> <out_income.c> <out_indicator.c>\n");
        return 1;
    }
    path_countries = argv[1];
    path_country   = argv[argc - 4];
    path_region    = argv[argc - 3];
    path_income    = argv[argc - 2];
    path_indicator = argv[argc - 1];
    panel_count    = argc - 6;

    for (int i = 0; i < INDICATOR_COUNT; ++i)
    {
        filled[i] = 0;
    }
    if (read_countries(path_countries) != 0)
    {
        return 1;
    }
    qsort(g_countries, (size_t) g_country_count, sizeof g_countries[0], compare_country);
    fprintf(stderr, "emit_eva_world_country: стран %d\n", g_country_count);

    for (int i = 0; i < panel_count; ++i)
    {
        int indicator = indicator_of_file(argv[2 + i]);

        if (indicator < 0)
        {
            fprintf(stderr, "emit_eva_world_country: %s — не панель показателя\n", argv[2 + i]);
            return 1;
        }
        if (filled[indicator])
        {
            fprintf(stderr, "emit_eva_world_country: показатель %s повторяется\n",
                    g_codes[indicator]);
            return 1;
        }
        filled[indicator] = 1;
        if (read_panel(argv[2 + i], indicator) != 0)
        {
            return 1;
        }
    }
    for (int i = 0; i < INDICATOR_COUNT; ++i)
    {
        if (!filled[i])
        {
            fprintf(stderr, "emit_eva_world_country: показатель %s не задан\n", g_codes[i]);
            return 1;
        }
        report_indicator(i);
    }

    if (write_country(path_country) != 0 || write_region(path_region) != 0
        || write_income(path_income) != 0 || write_indicator(path_indicator) != 0)
    {
        return 1;
    }
    return 0;
}
