/*
 * wb_csv.h - запись CSV по правилам RFC 4180.
 *
 * Общий заголовок инструментов nn, которые ходят по данным Всемирного банка.
 * Имена стран и регионов содержат запятые ("Bahamas, The", "Middle East,
 * North Africa"), а имена агрегатов - ещё и скобки: без кавычек строка
 * распадается на лишние поля, и страна теряет доходную группу.
 *
 * Значения в файлах World Bank не содержат ни запятых, ни кавычек, поэтому
 * в правилах писателя только один особый случай - запятая.
 *
 * Чтения здесь нет: CSV читает кирпич lh/core/csv (lh/core/csv.h).
 */

#ifndef NN_TOOLS_WB_CSV_H
#define NN_TOOLS_WB_CSV_H

#include <stdio.h>

/**
 * @brief Записать поле CSV.
 *
 * Поле с запятой или кавычкой оборачивается в кавычки, внутренняя кавычка
 * удваивается.
 *
 * @param file Открытый файл.
 * @param text Поле.
 */
static inline void
wb_csv_write_field(FILE *file, const char *text)
{
    int needs_quotes = 0;

    for (const char *p = text; *p != 0; ++p)
    {
        if (*p == ',' || *p == '"' || *p == '\n' || *p == '\r')
        {
            needs_quotes = 1;
            break;
        }
    }
    if (!needs_quotes)
    {
        fputs(text, file);
        return;
    }
    fputc('"', file);
    for (const char *p = text; *p != 0; ++p)
    {
        if (*p == '"')
        {
            fputc('"', file);
        }
        fputc(*p, file);
    }
    fputc('"', file);
}

#endif /* NN_TOOLS_WB_CSV_H */
