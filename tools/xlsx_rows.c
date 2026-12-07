/* xlsx_rows.c — разбор книги Excel (.xlsx) в CSV: общие строки и один лист.
 *
 * usage: xlsx_rows <file.xlsx> [номер листа]
 *
 * Книга Excel — это zip-архив, внутри которого лежат xl/sharedStrings.xml
 * (общие строки) и xl/worksheets/sheetN.xml (лист). Архив читает кирпич
 * lh/core/zip, часть распаковывает lh_zip_inflate_try_entry (с проверкой
 * размеров и CRC-32), XML разбирает lh/core/web/xml, ячейки, строки и общие
 * строки отдаёт lh/core/xlsx. Своего разбора формата здесь нет.
 *
 * На stdout — CSV: одна строка на строку листа, 64 поля через запятую, поля
 * с запятой, кавычкой или переводом строки оборачиваются в кавычки.
 *
 * 64 поля в строке и 63 байта на поле — контракт с потребителями (resp_rr,
 * resp_rr2, resp_pool, uprm_rr, uprm_spo2): они читают CSV по номеру колонки.
 * Ячейка за 64-й колонкой в вывод не попадает: раньше она записывалась в
 * нулевую колонку и затирала её.
 *
 * Аллокатор — libc malloc/free: своего аллокатора для хоста у lh нет.
 */

#include "zip_common.h"

#include <lh/core/memory/allocator.h>
#include <lh/core/runtime/allocator.h>
#include <lh/core/str.h>
#include <lh/core/web/xml/reader.h>
#include <lh/core/xlsx.h>
#include <lh/core/zip/inflate.h>

/** @brief Сколько колонок в строке CSV. */
#define MAX_COL 64
/** @brief Размер буфера поля: 63 байта текста и NUL. */
#define MAX_CELL 64

/* ── аллокатор кирпича ────────────────────────────────────────────────────── */

/** @brief Выделить блок: libc malloc. */
static lh_ptr
xlsx_alloc(lh_self_ptr self, lh_usize_t size)
{
    (void) self;
    return malloc((size_t) size);
}

/** @brief Освободить блок: libc free. */
static lh_void
xlsx_free(lh_self_ptr self, lh_ptr ptr)
{
    (void) self;
    free(ptr);
}

/* ── части книги ─────────────────────────────────────────────────────────── */

/**
 * @brief Распаковать часть книги в буфер.
 *
 * @param entry    Запись архива.
 * @param size_out Сюда ложится размер распакованной части.
 * @return Буфер с распакованной частью; NULL, если памяти нет или часть не
 *         совпала с тем, что архив о ней записал.
 */
static char *
read_part(const lh_zip_entry_t *entry, lh_usize_t *size_out)
{
    lh_usize_t capacity = lh_zip_entry_get_uncompressed_size(entry);
    lh_usize_t written  = 0U;
    lh_byte_t *data     = (lh_byte_t *) malloc(capacity > 0U ? (size_t) capacity : 1U);

    if (data == NULL)
    {
        return NULL;
    }
    if (!lh_zip_inflate_try_entry(entry, data, capacity, &written))
    {
        free(data);
        return NULL;
    }
    *size_out = written;
    return (char *) data;
}

/**
 * @brief Имя записи архива совпадает с ожидаемым.
 *
 * @param name     Имя записи из архива.
 * @param expected Ожидаемое имя части.
 * @return 1, если совпадает; 0, если нет.
 */
static int
part_is(const lh_str_view_t *name, const char *expected)
{
    size_t length = strlen(expected);

    return (lh_str_view_get_size(name) == (lh_usize_t) length)
           && (memcmp(lh_str_view_get_data(name), expected, length) == 0);
}

/* ── вывод ───────────────────────────────────────────────────────────────── */

/**
 * @brief Вывести одну строку листа: 64 поля через запятую.
 *
 * Строка собирается в буфер и пишется одним fwrite: вывод книги A_P_53.xlsx —
 * 3,5 МБ, а обход с печатью занимал 1,2 с из 1,8 с. Поле оборачивается в
 * кавычки, если в нём есть запятая, кавычка или перевод строки; кавычка внутри
 * поля удваивается.
 *
 * @param cells Поля строки.
 */
static void
print_row(char cells[MAX_COL][MAX_CELL])
{
    char        line[MAX_COL * (2 * MAX_CELL + 2) + 2];
    size_t      at = 0U;
    int         i;

    for (i = 0; i < MAX_COL; ++i)
    {
        const char *p;
        int         quote = 0;

        if (i > 0)
        {
            line[at++] = ',';
        }
        for (p = cells[i]; *p != 0; ++p)
        {
            if ((*p == ',') || (*p == '"') || (*p == '\n') || (*p == '\r'))
            {
                quote = 1;
                break;
            }
        }
        if (!quote)
        {
            for (p = cells[i]; *p != 0; ++p)
            {
                line[at++] = *p;
            }
            continue;
        }
        line[at++] = '"';
        for (p = cells[i]; *p != 0; ++p)
        {
            if (*p == '"')
            {
                line[at++] = '"';
            }
            line[at++] = *p;
        }
        line[at++] = '"';
    }
    line[at++] = '\n';
    fwrite(line, 1U, at, stdout);
}

/* ── книга ───────────────────────────────────────────────────────────────── */

/**
 * @brief Прочитать общие строки книги.
 *
 * @param shared     Распакованная часть xl/sharedStrings.xml; может быть NULL.
 * @param shared_size Размер части.
 * @param strings    Таблица общих строк; должна быть инициализирована.
 */
static void
read_shared(const char *shared, lh_usize_t shared_size, lh_xlsx_strings_t *strings)
{
    lh_str_view_t view;

    if (shared == NULL)
    {
        fprintf(stderr, "xlsx_rows: нет xl/sharedStrings.xml\n");
        return;
    }
    lh_str_view_init_by_size(&view, shared, shared_size);
    if (!lh_xlsx_strings_try_read_text(strings, view))
    {
        fprintf(stderr, "xlsx_rows: общие строки не разобраны\n");
    }
}

/**
 * @brief Вывести строки листа в CSV.
 *
 * @param sheet_xml  Распакованная часть листа.
 * @param sheet_size Размер части.
 * @param strings    Таблица общих строк.
 * @return 0 при успехе; 1, если лист не разобран или в нём нет строк.
 */
static int
print_sheet(const char *sheet_xml, lh_usize_t sheet_size, const lh_xlsx_strings_t *strings)
{
    lh_str_view_t            view;
    lh_web_xml_node_t        document;
    lh_web_xml_reader_t      reader;
    lh_xlsx_sheet_t          sheet;
    lh_xlsx_row_t            row;
    lh_xlsx_cell_t           cell;
    const lh_web_xml_node_t *worksheet;
    lh_str_t                 text;

    lh_str_view_init_by_size(&view, sheet_xml, sheet_size);
    lh_web_xml_node_init(&document);
    lh_web_xml_reader_init(&reader, view);
    if (!lh_web_xml_reader_read(&reader, &document))
    {
        fprintf(stderr, "xlsx_rows: лист не разобран\n");
        lh_web_xml_node_deinit(&document);
        return 1;
    }
    worksheet = lh_xlsx_node_find_child(&document, lh_str_view_lit("worksheet"));
    if ((worksheet == NULL) || !lh_xlsx_sheet_try_init_by_worksheet(&sheet, worksheet))
    {
        fprintf(stderr, "xlsx_rows: в листе нет sheetData\n");
        lh_web_xml_node_deinit(&document);
        return 1;
    }

    /* Одна строка на весь лист: lh_str_clear вместо init/deinit на ячейку —
     * на книге A_P_53.xlsx это 187 938 аллокаций. */
    lh_str_init(&text);
    while (lh_xlsx_sheet_next_row(&sheet, &row))
    {
        char cells[MAX_COL][MAX_CELL];
        int  i;

        for (i = 0; i < MAX_COL; ++i)
        {
            cells[i][0] = 0;
        }
        while (lh_xlsx_row_next_cell(&row, &cell))
        {
            lh_usize_t column = 0U;

            if (lh_xlsx_cell_has_ref(&cell)
                && !lh_xlsx_ref_try_get_column(lh_xlsx_cell_get_ref(&cell), &column))
            {
                column = 0U;
            }
            if (column >= (lh_usize_t) MAX_COL)
            {
                continue;
            }
            lh_str_clear(&text);
            if (lh_xlsx_cell_try_append_resolved(&cell, strings, &text))
            {
                lh_usize_t n = lh_str_get_size(&text);

                if (n > (lh_usize_t) MAX_CELL - 1U)
                {
                    n = (lh_usize_t) MAX_CELL - 1U;
                }
                memcpy(cells[column], lh_str_get_data(&text), (size_t) n);
                cells[column][n] = 0;
            }
        }
        print_row(cells);
    }
    lh_str_deinit(&text);

    lh_web_xml_node_deinit(&document);
    return 0;
}

/**
 * @brief Разобрать книгу и вывести лист в CSV.
 *
 * @param path  Файл книги.
 * @param sheet Номер листа (1 — первый).
 * @return 0 при успехе; 1 при любой ошибке.
 */
static int
rows_from_book(const char *path, int sheet)
{
    FILE             *f;
    long              size = 0L;
    char             *buffer;
    lh_memory_view_t  archive;
    lh_zip_t          zip;
    lh_zip_entry_t    entry;
    char              sheet_part[64];
    char             *shared     = NULL;
    lh_usize_t        shared_size = 0U;
    char             *sheet_xml  = NULL;
    lh_usize_t        sheet_size = 0U;
    lh_xlsx_strings_t strings;
    int               result;

    snprintf(sheet_part, sizeof sheet_part, "xl/worksheets/sheet%d.xml", sheet);

    f = nn_zip_open("xlsx_rows", path, &size);
    if (f == NULL)
    {
        return 1;
    }
    buffer = nn_zip_read_all(f, size);
    fclose(f);
    if (buffer == NULL)
    {
        fprintf(stderr, "xlsx_rows: не прочитать %s\n", path);
        return 1;
    }
    lh_memory_view_init(&archive, buffer, (lh_usize_t) size);
    lh_zip_init(&zip, archive);
    if (!lh_zip_try_open_central(&zip))
    {
        fprintf(stderr, "xlsx_rows: в %s нет каталога\n", path);
        free(buffer);
        return 1;
    }
    /* Части распаковываются, пока архив в памяти: запись указывает в него. */
    while (lh_zip_next(&zip, &entry))
    {
        lh_str_view_t name = lh_zip_entry_get_name(&entry);

        if ((shared == NULL) && part_is(&name, "xl/sharedStrings.xml"))
        {
            shared = read_part(&entry, &shared_size);
        }
        else if ((sheet_xml == NULL) && part_is(&name, sheet_part))
        {
            sheet_xml = read_part(&entry, &sheet_size);
        }
    }
    free(buffer);

    lh_xlsx_strings_init(&strings, lh_runtime_allocator_get_mut());
    read_shared(shared, shared_size, &strings);
    free(shared);
    fprintf(stderr, "xlsx_rows: общих строк: %lu\n",
            (unsigned long) lh_xlsx_strings_get_size(&strings));

    if (sheet_xml == NULL)
    {
        fprintf(stderr, "xlsx_rows: нет %s\n", sheet_part);
        lh_xlsx_strings_deinit(&strings);
        return 1;
    }
    result = print_sheet(sheet_xml, sheet_size, &strings);
    free(sheet_xml);
    lh_xlsx_strings_deinit(&strings);
    return result;
}

int
main(int argc, char **argv)
{
    lh_memory_allocator_init(lh_runtime_allocator_get_mut(), xlsx_alloc, xlsx_free);

    if (argc < 2)
    {
        fprintf(stderr, "usage: xlsx_rows <file.xlsx> [номер листа]\n");
        return 1;
    }
    return rows_from_book(argv[1], (argc > 2) ? atoi(argv[2]) : 1);
}
