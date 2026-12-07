/* read_wb_json.c — разбор JSON World Bank в CSV.
 *
 * usage: read_wb_json panel <indicator.json> <out.csv>
 *        read_wb_json countries <countries.json> <out.csv>
 *
 * На входе — ответы API World Bank Open Data:
 *   panel     — панель одного показателя: [ {метаданные}, [ {запись}, ... ] ].
 *               На выходе CSV: iso3,date,value (value пуст, если данных нет).
 *   countries — справочник стран: [ {метаданные}, [ {страна}, ... ] ].
 *               На выходе CSV: iso3,name,region,income,capital,latitude,longitude.
 *
 * JSON разбирает кирпич lh/core/web/json (RFC 8259): файл читается целиком в
 * память и отдаётся читателю, который строит дерево значений. Своего разбора
 * JSON здесь нет и не должно появиться; ниже — только выборка полей из дерева
 * по именам и запись CSV.
 *
 * Что важно в выборке:
 *   - поле "value" встречается трижды: в метаданных, внутри "indicator" и
 *     внутри "country". Поэтому запись читается по именам полей, а не
 *     поиском подстроки;
 *   - "value" может быть null: данных за год нет, и это не ноль;
 *   - строки приходят уже раскрытыми: escape-последовательности, в том числе
 *     \uXXXX, раскрывает кирпич.
 *
 * Аллокатор — libc malloc/free: своего аллокатора для хоста у lh нет.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/memory/allocator.h>
#include <lh/core/runtime/allocator.h>
#include <lh/core/str.h>
#include <lh/core/str/view.h>
#include <lh/core/web/json.h>

#include "wb_csv.h"

#define MAX_TEXT 256

/* ── аллокатор кирпича ────────────────────────────────────────────────────── */

/** @brief Выделить блок: libc malloc. */
static lh_ptr
wb_alloc(lh_self_ptr self, lh_usize_t size)
{
    (void) self;
    return malloc((size_t) size);
}

/** @brief Освободить блок: libc free. */
static lh_void
wb_free(lh_self_ptr self, lh_ptr ptr)
{
    (void) self;
    free(ptr);
}

/* ── файл и дерево ────────────────────────────────────────────────────────── */

/** @brief Прочитанный файл и построенное из него дерево JSON. */
typedef struct
{
    char              *bytes;
    lh_web_json_node_t root;
} wb_json_t;

/**
 * @brief Освободить дерево и байты файла.
 *
 * @param self Файл с деревом.
 */
static void
wb_json_close(wb_json_t *self)
{
    lh_web_json_node_deinit(&self->root);
    if (self->bytes != NULL)
    {
        free(self->bytes);
        self->bytes = NULL;
    }
}

/**
 * @brief Прочитать файл целиком и построить из него дерево кирпичом.
 *
 * @param self Файл с деревом.
 * @param path Путь к файлу.
 * @return 1 — дерево построено; 0 — файла нет или это не JSON.
 */
static int
wb_json_open(wb_json_t *self, const char *path)
{
    lh_web_json_reader_t reader;
    lh_str_view_t        text;
    FILE                *file   = NULL;
    long                 size   = 0;
    char                *buffer = NULL;

    self->bytes = NULL;
    lh_web_json_node_init(&self->root);

    file = fopen(path, "rb");
    if (file == NULL)
    {
        fprintf(stderr, "read_wb_json: не могу открыть %s\n", path);
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0)
    {
        fclose(file);
        return 0;
    }
    size = ftell(file);
    if (size <= 0)
    {
        fclose(file);
        return 0;
    }
    rewind(file);
    buffer = (char *) malloc((size_t) size + 1U);
    if (buffer == NULL)
    {
        fclose(file);
        return 0;
    }
    if (fread(buffer, 1, (size_t) size, file) != (size_t) size)
    {
        free(buffer);
        fclose(file);
        return 0;
    }
    fclose(file);
    buffer[size] = 0;

    self->bytes = buffer;

    lh_str_view_init_by_size(&text, buffer, (lh_usize_t) size);
    lh_web_json_reader_init(&reader, text);
    if (!lh_web_json_reader_read(&reader, &self->root))
    {
        fprintf(stderr, "read_wb_json: %s — JSON не разобран, позиция %lu\n", path,
                (unsigned long) lh_web_json_reader_get_pos(&reader));
        wb_json_close(self);
        return 0;
    }
    return 1;
}

/**
 * @brief Массив записей: второй элемент корневого массива.
 *
 * @param root Корень дерева.
 * @param path Путь к файлу — только для сообщения об ошибке.
 * @return Массив записей или NULL, если форма файла не та.
 */
static const lh_web_json_node_t *
wb_records(const lh_web_json_node_t *root, const char *path)
{
    const lh_web_json_node_t *records = NULL;

    if (!lh_web_json_node_has_kind(root, lh_web_json_kind_array))
    {
        fprintf(stderr, "read_wb_json: %s не начинается с массива\n", path);
        return NULL;
    }
    records = lh_web_json_node_get_at(root, 1);
    if (records == NULL || !lh_web_json_node_has_kind(records, lh_web_json_kind_array))
    {
        fprintf(stderr, "read_wb_json: %s — нет массива записей\n", path);
        return NULL;
    }
    return records;
}

/* ── поля записи ──────────────────────────────────────────────────────────── */

/**
 * @brief Скопировать строку в буфер с завершающим нулём.
 *
 * Строка длиннее буфера обрезается, как и в прежнем разборе nn.
 *
 * @param view Строка.
 * @param out Буфер.
 * @param cap Размер буфера.
 */
static void
wb_copy(lh_str_view_t view, char *out, size_t cap)
{
    size_t size = (size_t) lh_str_view_get_size(&view);

    if (cap == 0)
    {
        return;
    }
    if (size > cap - 1U)
    {
        size = cap - 1U;
    }
    if (size > 0)
    {
        memcpy(out, lh_str_view_get_data(&view), size);
    }
    out[size] = 0;
}

/**
 * @brief Строковое поле объекта по имени.
 *
 * @param object Объект.
 * @param key Имя поля.
 * @return Строка поля; пустое представление, если поля нет или оно не строка.
 */
static lh_str_view_t
wb_field(const lh_web_json_node_t *object, const char *key)
{
    lh_str_view_t name;
    lh_str_view_t empty;

    lh_str_view_init(&name, key);
    lh_str_view_init_empty(&empty);

    return lh_web_json_node_get_str_or(lh_web_json_node_get_member(object, name), empty);
}

/**
 * @brief Поле "value" вложенного объекта.
 *
 * Так достаётся название региона и уровня дохода: они лежат во вложенном
 * объекте {"id":..., "value":...}.
 *
 * @param object Объект.
 * @param key Имя поля с вложенным объектом.
 * @return Строка "value"; пустое представление, если её нет.
 */
static lh_str_view_t
wb_nested_value(const lh_web_json_node_t *object, const char *key)
{
    lh_str_view_t           name;
    lh_str_view_t           empty;
    const lh_web_json_node_t *member = NULL;

    lh_str_view_init(&name, key);
    lh_str_view_init_empty(&empty);

    member = lh_web_json_node_get_member(object, name);
    if (member == NULL || !lh_web_json_node_has_kind(member, lh_web_json_kind_object))
    {
        return empty;
    }
    return wb_field(member, "value");
}

/**
 * @brief Число из узла, записанного как число JSON.
 *
 * Кирпич держит число в том виде, в каком оно было написано, и уже проверил
 * грамматику; здесь текст переводится в double.
 *
 * @param node Узел-число.
 * @param out Куда положить число.
 * @return 1 — число прочитано; 0 — нет.
 */
static int
wb_number(const lh_web_json_node_t *node, double *out)
{
    const lh_str_t *text  = lh_web_json_node_get_text(node);
    const char     *begin = lh_str_get_data(text);
    char           *stop  = NULL;

    *out = strtod(begin, &stop);
    return (stop != begin) ? 1 : 0;
}

/* ── режимы ───────────────────────────────────────────────────────────────── */

/**
 * @brief Разобрать панель показателя.
 *
 * @param path Файл панели.
 * @param out Файл CSV.
 * @return 0, если всё разобрано; 1, если нет.
 */
static int
wb_panel(const char *path, const char *out)
{
    wb_json_t                     json;
    const lh_web_json_node_t     *records = NULL;
    const lh_web_json_node_t     *record  = NULL;
    FILE                         *csv     = NULL;
    int                           count   = 0;
    lh_str_view_t                 key_value;

    if (!wb_json_open(&json, path))
    {
        return 1;
    }
    records = wb_records(&json.root, path);
    if (records == NULL)
    {
        wb_json_close(&json);
        return 1;
    }
    csv = fopen(out, "wb");
    if (csv == NULL)
    {
        fprintf(stderr, "read_wb_json: не могу создать %s\n", out);
        wb_json_close(&json);
        return 1;
    }
    fprintf(csv, "iso3,date,value\n");

    lh_str_view_init(&key_value, "value");

    for (record = lh_web_json_node_get_first(records); record != NULL;
         record = lh_web_json_node_get_next(records, record))
    {
        char                    iso3[MAX_TEXT];
        char                    date[MAX_TEXT];
        double                  value     = 0.0;
        int                     has_value = 0;
        const lh_web_json_node_t *node    = NULL;

        if (!lh_web_json_node_has_kind(record, lh_web_json_kind_object))
        {
            break;
        }
        wb_copy(wb_field(record, "countryiso3code"), iso3, sizeof iso3);
        wb_copy(wb_field(record, "date"), date, sizeof date);

        node = lh_web_json_node_get_member(record, key_value);
        if (node != NULL && lh_web_json_node_has_kind(node, lh_web_json_kind_number))
        {
            has_value = wb_number(node, &value);
        }
        if (iso3[0] != 0 && date[0] != 0)
        {
            if (has_value)
            {
                fprintf(csv, "%s,%s,%.12g\n", iso3, date, value);
            }
            else
            {
                fprintf(csv, "%s,%s,\n", iso3, date);
            }
            ++count;
        }
    }

    fclose(csv);
    wb_json_close(&json);
    fprintf(stderr, "read_wb_json: %s — записей %d\n", path, count);
    return 0;
}

/**
 * @brief Разобрать справочник стран.
 *
 * @param path Файл справочника.
 * @param out Файл CSV.
 * @return 0, если всё разобрано; 1, если нет.
 */
static int
wb_countries(const char *path, const char *out)
{
    wb_json_t                 json;
    const lh_web_json_node_t *records = NULL;
    const lh_web_json_node_t *record  = NULL;
    FILE                     *csv     = NULL;
    int                       count   = 0;

    if (!wb_json_open(&json, path))
    {
        return 1;
    }
    records = wb_records(&json.root, path);
    if (records == NULL)
    {
        wb_json_close(&json);
        return 1;
    }
    csv = fopen(out, "wb");
    if (csv == NULL)
    {
        fprintf(stderr, "read_wb_json: не могу создать %s\n", out);
        wb_json_close(&json);
        return 1;
    }
    fprintf(csv, "iso3,name,region,income,capital,latitude,longitude\n");

    for (record = lh_web_json_node_get_first(records); record != NULL;
         record = lh_web_json_node_get_next(records, record))
    {
        char iso3[MAX_TEXT];
        char name[MAX_TEXT];
        char region[MAX_TEXT];
        char income[MAX_TEXT];
        char capital[MAX_TEXT];
        char latitude[MAX_TEXT];
        char longitude[MAX_TEXT];

        if (!lh_web_json_node_has_kind(record, lh_web_json_kind_object))
        {
            break;
        }
        wb_copy(wb_field(record, "id"), iso3, sizeof iso3);
        wb_copy(wb_field(record, "name"), name, sizeof name);
        wb_copy(wb_nested_value(record, "region"), region, sizeof region);
        wb_copy(wb_nested_value(record, "incomeLevel"), income, sizeof income);
        wb_copy(wb_field(record, "capitalCity"), capital, sizeof capital);
        wb_copy(wb_field(record, "latitude"), latitude, sizeof latitude);
        wb_copy(wb_field(record, "longitude"), longitude, sizeof longitude);

        if (iso3[0] != 0)
        {
            wb_csv_write_field(csv, iso3);
            fputc(',', csv);
            wb_csv_write_field(csv, name);
            fputc(',', csv);
            wb_csv_write_field(csv, region);
            fputc(',', csv);
            wb_csv_write_field(csv, income);
            fputc(',', csv);
            wb_csv_write_field(csv, capital);
            fputc(',', csv);
            wb_csv_write_field(csv, latitude);
            fputc(',', csv);
            wb_csv_write_field(csv, longitude);
            fputc('\n', csv);
            ++count;
        }
    }

    fclose(csv);
    wb_json_close(&json);
    fprintf(stderr, "read_wb_json: %s — стран %d\n", path, count);
    return 0;
}

int
main(int argc, char **argv)
{
    lh_memory_allocator_init(lh_runtime_allocator_get_mut(), wb_alloc, wb_free);

    if (argc < 4)
    {
        fprintf(stderr, "usage: read_wb_json panel|countries <in.json> <out.csv>\n");
        return 1;
    }
    if (strcmp(argv[1], "panel") == 0)
    {
        return wb_panel(argv[2], argv[3]);
    }
    if (strcmp(argv[1], "countries") == 0)
    {
        return wb_countries(argv[2], argv[3]);
    }
    fprintf(stderr, "read_wb_json: неизвестный режим %s\n", argv[1]);
    return 1;
}
