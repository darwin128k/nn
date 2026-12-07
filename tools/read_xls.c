/* read_xls.c — прочитать таблицу Excel (старый формат .xls, BIFF8) в CSV.
 *
 * usage: read_xls <file.xls> <out.csv>
 *
 * Формат .xls — это контейнер OLE2, внутри которого лежит поток «Workbook» с
 * записями BIFF. Читать такие таблицы нужно для описания участников набора
 * Sleep-EDF (ST-subjects.xls): в них указано, какая ночь была после
 * плацебо, а какая — после темазепама.
 *
 * Читаются: имена листов (BOUNDSHEET), общая таблица строк (SST с
 * продолжениями), ячейки-строки (LABELSST), числа (NUMBER, RK, MULRK,
 * FORMULA с сохранённым значением). Формулы не вычисляются: берётся
 * сохранённое значение.
 *
 * На выходе — CSV: sheet,name,row,col,type,value.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR_SIZE 512
#define DIR_ENTRY 128
#define MAX_STRINGS 4096
#define MAX_SHEETS 16
#define MAX_TEXT 512
#define MAX_FAT 4096

/** @brief Поток OLE2: байты и длина. */
typedef struct
{
    unsigned char *data;
    long          size;
} stream_t;

/** @brief Одна строка общей таблицы строк (SST). */
typedef struct
{
    char text[MAX_TEXT];
} sstring_t;

static sstring_t g_strings[MAX_STRINGS];
static int       g_string_count = 0;

/**
 * @brief Сектор файла по номеру.
 * @return 1, если сектор прочитан.
 */
static int
read_sector(FILE *file, long sector, unsigned char *out)
{
    const long offset = (sector + 1) * SECTOR_SIZE;

    if (sector < 0)
    {
        return 0;
    }
    if (fseek(file, offset, SEEK_SET) != 0)
    {
        return 0;
    }
    return fread(out, 1, SECTOR_SIZE, file) == SECTOR_SIZE;
}

/**
 * @brief Собрать поток по цепочке FAT.
 * @return 1, если поток собран целиком.
 */
static int
read_fat_stream(FILE *file, const unsigned long *fat, int fat_count, long start, long size,
                stream_t *out)
{
    unsigned char *buffer;
    long           filled = 0;
    long           sector = start;

    buffer = (unsigned char *) malloc((size_t) (size > 0 ? size : 1));
    if (buffer == NULL)
    {
        return 0;
    }
    while (filled < size && sector >= 0 && sector < fat_count)
    {
        unsigned char chunk[SECTOR_SIZE];

        if (!read_sector(file, sector, chunk))
        {
            break;
        }
        {
            const long take = (size - filled < SECTOR_SIZE) ? (size - filled) : SECTOR_SIZE;

            memcpy(buffer + filled, chunk, (size_t) take);
            filled += take;
        }
        sector = (long) fat[sector];
    }
    out->data = buffer;
    out->size = filled;
    return filled == size;
}

/**
 * @brief Прочитать поток «Workbook» из OLE2-файла.
 * @return 1, если поток найден и прочитан.
 */
static int
read_workbook(const char *path, stream_t *out)
{
    FILE          *file;
    unsigned char  header[SECTOR_SIZE];
    unsigned long  difat[256];
    int            difat_count = 0;
    unsigned long  fat[MAX_FAT];
    int            fat_count = 0;
    long           dir_start;
    unsigned char *directory = NULL;
    long           directory_size = 0;
    int            found = 0;

    file = fopen(path, "rb");
    if (file == NULL)
    {
        return 0;
    }
    if (fread(header, 1, SECTOR_SIZE, file) != SECTOR_SIZE)
    {
        fclose(file);
        return 0;
    }
    if (header[0] != 0xD0U || header[1] != 0xCFU)
    {
        fclose(file);
        return 0;
    }

    /* Список секторов FAT: первые 109 в шапке, дальше — через DIFAT. */
    for (int i = 0; i < 109 && difat_count < 256; ++i)
    {
        const long value = (long) (header[76 + 4 * i] | (header[77 + 4 * i] << 8)
                                   | (header[78 + 4 * i] << 16) | (header[79 + 4 * i] << 24));

        if (value < 0)
        {
            break;
        }
        difat[difat_count++] = (unsigned long) value;
    }
    {
        long next = (long) (header[68] | (header[69] << 8) | (header[70] << 16) | (header[71] << 24));

        while (next >= 0 && difat_count < 256)
        {
            unsigned char block[SECTOR_SIZE];

            if (!read_sector(file, next, block))
            {
                break;
            }
            for (int i = 0; i < 127 && difat_count < 256; ++i)
            {
                const long value = (long) (block[4 * i] | (block[4 * i + 1] << 8)
                                           | (block[4 * i + 2] << 16) | (block[4 * i + 3] << 24));

                if (value < 0)
                {
                    break;
                }
                difat[difat_count++] = (unsigned long) value;
            }
            next = (long) (block[508] | (block[509] << 8) | (block[510] << 16) | (block[511] << 24));
        }
    }

    /* Содержимое FAT: цепочка секторов, по 128 записей в каждом. */
    for (int i = 0; i < difat_count && fat_count < MAX_FAT; ++i)
    {
        unsigned char block[SECTOR_SIZE];

        if (!read_sector(file, (long) difat[i], block))
        {
            continue;
        }
        for (int j = 0; j < 128 && fat_count < MAX_FAT; ++j)
        {
            const long value = (long) (block[4 * j] | (block[4 * j + 1] << 8)
                                       | (block[4 * j + 2] << 16) | (block[4 * j + 3] << 24));

            fat[fat_count++] = (value < 0) ? (unsigned long) ~0UL : (unsigned long) value;
        }
    }

    dir_start = (long) (header[48] | (header[49] << 8) | (header[50] << 16) | (header[51] << 24));
    {
        long current = dir_start;

        while (current >= 0 && current < fat_count && directory_size < 1024L * 1024L)
        {
            unsigned char *grown =
                (unsigned char *) realloc(directory, (size_t) (directory_size + SECTOR_SIZE));

            if (grown == NULL)
            {
                break;
            }
            directory = grown;
            if (!read_sector(file, current, directory + directory_size))
            {
                break;
            }
            directory_size += SECTOR_SIZE;
            current = (long) fat[current];
        }
    }
    if (directory == NULL)
    {
        fclose(file);
        return 0;
    }

    for (long offset = 0; offset + DIR_ENTRY <= directory_size; offset += DIR_ENTRY)
    {
        const unsigned char *entry = directory + offset;
        int                   name_length = (int) (entry[64] | (entry[65] << 8));
        char                  name[64];

        if (name_length < 2 || name_length > 64)
        {
            continue;
        }
        {
            int n = 0;

            for (int i = 0; i < name_length - 2 && n < 63; i += 2)
            {
                const int c = (int) (entry[i] | (entry[i + 1] << 8));

                name[n++] = (char) (c < 256 ? c : '?');
            }
            name[n] = 0;
        }
        if (strcmp(name, "Workbook") != 0 && strcmp(name, "Book") != 0)
        {
            continue;
        }
        {
            const long start = (long) (entry[116] | (entry[117] << 8) | (entry[118] << 16)
                                       | (entry[119] << 24));
            const long size = (long) (entry[120] | (entry[121] << 8) | (entry[122] << 16)
                                     | (entry[123] << 24));

            found = read_fat_stream(file, fat, fat_count, start, size, out);
        }
        break;
    }
    free(directory);
    fclose(file);
    return found;
}

/**
 * @brief Разобрать общую таблицу строк (SST) с продолжениями.
 *
 * @param data Данные записи SST.
 * @param size Длина записи SST.
 * @param continuations Продолжения: каждое — указатель и длина.
 * @param continuation_count Сколько продолжений.
 */
static void
parse_sst(const unsigned char *data, long size, const unsigned char **continuations,
          const long *continuation_lengths, int continuation_count)
{
    long   at          = 0;
    long   unique      = 0;
    int    part        = 0;
    long   part_at     = 0;
    int    in_part     = 0;

    if (size < 8)
    {
        return;
    }
    unique = (long) (data[4] | (data[5] << 8) | (data[6] << 16) | (data[7] << 24));
    at     = 8;

    while ((unique > 0) && (g_string_count < MAX_STRINGS))
    {
        unsigned char flags;
        int           chars;
        int           wide;
        char          text[MAX_TEXT];
        int           n = 0;

        if (!in_part)
        {
            if (part >= continuation_count + 1)
            {
                break;
            }
            if (part == 0)
            {
                part_at = at;
            }
            else
            {
                part_at = 0;
            }
            in_part = 1;
        }
        {
            const unsigned char *buffer = (part == 0) ? data : continuations[part - 1];
            const long           length = (part == 0) ? size : continuation_lengths[part - 1];

            if (part_at + 3 > length)
            {
                break;
            }
            chars = (int) (buffer[part_at] | (buffer[part_at + 1] << 8));
            flags = buffer[part_at + 2];
            part_at += 3;
            wide  = (flags & 0x01U) ? 1 : 0;
            if (flags & 0x08U)
            {
                part_at += 2; /* число заходов форматированного текста */
            }
            if (flags & 0x04U)
            {
                part_at += 4; /* размер расширенных данных */
            }
            while (chars > 0)
            {
                if (part_at >= length)
                {
                    /* строка не влезла: переходим к продолжению */
                    ++part;
                    in_part = 0;
                    if (part > continuation_count)
                    {
                        break;
                    }
                    {
                        const unsigned char *buffer2 = continuations[part - 1];
                        const long           length2 = continuation_lengths[part - 1];

                        if (length2 < 1)
                        {
                            break;
                        }
                        /* в продолжении сжатие может поменяться */
                        wide    = (buffer2[0] & 0x01U) ? 1 : 0;
                        part_at = 1;
                    }
                    continue;
                }
                if (wide)
                {
                    if (part_at + 2 > length)
                    {
                        break;
                    }
                    if (n < MAX_TEXT - 1)
                    {
                        text[n++] = (char) (buffer[part_at] | (buffer[part_at + 1] << 8));
                    }
                    part_at += 2;
                }
                else
                {
                    if (n < MAX_TEXT - 1)
                    {
                        text[n++] = (char) buffer[part_at];
                    }
                    part_at += 1;
                }
                --chars;
            }
            text[n] = 0;
        }
        memcpy(g_strings[g_string_count].text, text, sizeof text);
        ++g_string_count;
        --unique;
        in_part = 0;
        if (part == 0)
        {
            at = part_at;
        }
    }
}

/**
 * @brief Значение из записи RK.
 *
 * Младший бит — целое ли число, второй — делить ли на 100, остальные 30 бит —
 * либо знаковое целое, либо старшие биты double.
 */
static double
rk_value(int raw)
{
    if ((raw & 0x02) != 0)
    {
        int integer = raw >> 2;

        if ((raw & 0x01) != 0)
        {
            integer /= 100;
        }
        return (double) integer;
    }
    {
        /* Старшие 30 бит RK — старшие 30 бит double: младшие 34 бита
         *double обнуляются. */
        unsigned long long bits =
            ((unsigned long long) (unsigned int) (raw & 0xFFFFFFFCU)) << 32;
        double value;

        memcpy(&value, &bits, sizeof value);
        return value;
    }
}

int
main(int argc, char **argv)
{
    stream_t       workbook;
    FILE          *out;
    const char    *path_in;
    const char    *path_out;
    char           sheet_names[MAX_SHEETS][64];
    long           sheet_offsets[MAX_SHEETS];
    int            sheet_count = 0;
    const unsigned char *continuations[64];
    long           continuation_lengths[64];
    int            continuation_count = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: read_xls <file.xls> <out.csv>\n");
        return 1;
    }
    path_in  = argv[1];
    path_out = argv[2];

    if (!read_workbook(path_in, &workbook))
    {
        fprintf(stderr, "read_xls: не читается %s\n", path_in);
        return 1;
    }

    /* Первый проход: имена листов и общая таблица строк. */
    {
        long at = 0;

        while (at + 4 <= workbook.size)
        {
            const int type = (int) (workbook.data[at] | (workbook.data[at + 1] << 8));
            const long length = (long) (workbook.data[at + 2] | (workbook.data[at + 3] << 8));
            const unsigned char *body = workbook.data + at + 4;

            if (at + 4 + length > workbook.size)
            {
                break;
            }
            if (type == 0x0085 && sheet_count < MAX_SHEETS && length >= 8)
            {
                /* Имя листа: короткая строка — длина в байтах и признак 16-битных
                 * символов, затем сами символы. */
                const unsigned char *name = body + 6;
                const int           name_length = (int) name[0];
                const int           wide = (name[1] & 0x01) ? 1 : 0;
                int                 n = 0;

                for (int i = 0; i < name_length && n < 63; ++i)
                {
                    const int c = wide ? (int) (name[2 + 2 * i] | (name[3 + 2 * i] << 8))
                                       : (int) name[2 + i];

                    sheet_names[sheet_count][n++] = (char) (c < 256 ? c : '?');
                }
                sheet_names[sheet_count][n] = 0;
                sheet_offsets[sheet_count] = (long) (body[0] | (body[1] << 8) | (body[2] << 16)
                                                    | (body[3] << 24));
                ++sheet_count;
            }
            if (type == 0x00FC)
            {
                /* Собираем продолжения записи SST. */
                long next = at + 4 + length;

                continuation_count = 0;
                while (next + 4 <= workbook.size && continuation_count < 64)
                {
                    const int next_type = (int) (workbook.data[next] | (workbook.data[next + 1] << 8));
                    const long next_length =
                        (long) (workbook.data[next + 2] | (workbook.data[next + 3] << 8));

                    if (next_type != 0x003C)
                    {
                        break;
                    }
                    continuations[continuation_count]     = workbook.data + next + 4;
                    continuation_lengths[continuation_count] = next_length;
                    ++continuation_count;
                    next += 4 + next_length;
                }
                parse_sst(body, length, continuations, continuation_lengths, continuation_count);
            }
            at += 4 + length;
        }
    }

    out = fopen(path_out, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "read_xls: не могу создать %s\n", path_out);
        return 1;
    }
    fprintf(out, "sheet,row,col,type,value\n");

    /* Второй проход: ячейки по листам. */
    for (int sheet = 0; sheet < sheet_count; ++sheet)
    {
        long at = sheet_offsets[sheet];

        while (at + 4 <= workbook.size)
        {
            const int type = (int) (workbook.data[at] | (workbook.data[at + 1] << 8));
            const long length = (long) (workbook.data[at + 2] | (workbook.data[at + 3] << 8));
            const unsigned char *body = workbook.data + at + 4;

            if (at + 4 + length > workbook.size)
            {
                break;
            }
            if (argc > 3)
            {
                fprintf(stderr, "sheet %d at %ld type 0x%04X length %ld\n", sheet, at, type, length);
            }
            if (type == 0x000A)
            {
                break; /* конец листа */
            }
            if (type == 0x00FD && length >= 10)
            {
                const int row = (int) (body[0] | (body[1] << 8));
                const int col = (int) (body[2] | (body[3] << 8));
                const int index = (int) (body[6] | (body[7] << 8) | (body[8] << 16)
                                           | (body[9] << 24));

                if (index >= 0 && index < g_string_count)
                {
                    fprintf(out, "%s,%d,%d,text,\"%s\"\n", sheet_names[sheet], row, col,
                            g_strings[index].text);
                }
            }
            else if (type == 0x0203 && length >= 14)
            {
                const int row = (int) (body[0] | (body[1] << 8));
                const int col = (int) (body[2] | (body[3] << 8));
                double    value;

                memcpy(&value, body + 6, sizeof value);
                fprintf(out, "%s,%d,%d,number,%.10g\n", sheet_names[sheet], row, col, value);
            }
            else if (type == 0x027E && length >= 10)
            {
                const int row = (int) (body[0] | (body[1] << 8));
                const int col = (int) (body[2] | (body[3] << 8));
                const int raw = (int) (body[6] | (body[7] << 8) | (body[8] << 16) | (body[9] << 24));

                fprintf(out, "%s,%d,%d,number,%.10g\n", sheet_names[sheet], row, col,
                        rk_value(raw));
            }
            else if (type == 0x00BD && length >= 6)
            {
                /* MULRK: ряд чисел подряд, у каждого свой RK. */
                const int row       = (int) (body[0] | (body[1] << 8));
                const int col_first = (int) (body[2] | (body[3] << 8));
                const int count     = (length - 6) / 6;

                for (int i = 0; i < count; ++i)
                {
                    const int raw = (int) (body[6 + 6 * i] | (body[7 + 6 * i] << 8)
                                           | (body[8 + 6 * i] << 16) | (body[9 + 6 * i] << 24));

                    fprintf(out, "%s,%d,%d,number,%.10g\n", sheet_names[sheet], row,
                            col_first + i, rk_value(raw));
                }
            }
            else if (type == 0x0006 && length >= 20)
            {
                const int row = (int) (body[0] | (body[1] << 8));
                const int col = (int) (body[2] | (body[3] << 8));
                double    value;

                memcpy(&value, body + 6, sizeof value);
                fprintf(out, "%s,%d,%d,number,%.10g\n", sheet_names[sheet], row, col, value);
            }
            at += 4 + length;
        }
    }
    fclose(out);
    fprintf(stderr, "read_xls: листов %d, строк %d\n", sheet_count, g_string_count);
    return 0;
}
