/**
 * @file zip_common.h
 * @brief Общий код инструментов nn, которые читают zip через кирпич lh/core/zip.
 *
 * Зачем: zip_list и zip_extract читают архив одинаково - сначала по хвосту файла
 * ищется запись EOCD, и только если она есть, архив загружается в память и
 * обходится по центральному каталогу. Правило одно на оба инструмента, иначе
 * обрезанный архив HealthRing на 2,5 ГБ один инструмент отвергал бы сразу, а
 * другой - сначала прочитав его целиком.
 *
 * Формат zip здесь не разбирается: хвост ищет lh_zip_eocd_try_find, записи
 * каталога отдаёт lh_zip_t, данные члена распаковывает lh_zip_inflate_try_entry.
 */

#ifndef NN_ZIP_COMMON_H
#define NN_ZIP_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/memory/view.h>
#include <lh/core/str/view.h>
#include <lh/core/zip.h>
#include <lh/core/zip/eocd.h>
#include <lh/core/zip/format.h>

#ifdef _WIN32
#include <direct.h>
#define nn_zip_make_dir(path) _mkdir(path)
#else
#include <sys/stat.h>
#define nn_zip_make_dir(path) mkdir((path), 0777)
#endif

/** @brief Сколько символов имени записи инструмент готов принять. */
#define NN_ZIP_MAX_NAME 512

/**
 * @brief Прочитать кусок файла в буфер с NUL в конце.
 *
 * @param f      Открытый файл.
 * @param offset Откуда читать.
 * @param length Сколько байт прочитать.
 * @return Буфер с NUL в конце; NULL, если прочитать не удалось.
 */
static inline char *
nn_zip_read_range(FILE *f, long offset, long length)
{
    char *buffer = (char *) malloc((size_t) length + 1U);

    if (buffer == NULL)
    {
        return NULL;
    }
    if (fseek(f, offset, SEEK_SET) != 0 || fread(buffer, 1, (size_t) length, f) != (size_t) length)
    {
        free(buffer);
        return NULL;
    }
    buffer[length] = 0;
    return buffer;
}

/**
 * @brief Открыть архив и узнать его размер.
 *
 * @param tool     Имя инструмента для сообщения.
 * @param path     Файл архива.
 * @param out_size Сюда ложится размер файла в байтах.
 * @return Открытый файл; NULL и сообщение в stderr, если открыть не удалось.
 */
static inline FILE *
nn_zip_open(const char *tool, const char *path, long *out_size)
{
    FILE *f = fopen(path, "rb");

    if (f == NULL)
    {
        fprintf(stderr, "%s: не могу открыть %s\n", tool, path);
        return NULL;
    }
    fseek(f, 0L, SEEK_END);
    *out_size = ftell(f);
    return f;
}

/**
 * @brief Найти запись EOCD по хвосту файла, не читая архив целиком.
 *
 * Хвост - это 22 байта самой записи и до 65535 байт комментария после неё.
 * Архив без записи отвергается сразу: обрезанный архив на 2,5 ГБ не читается
 * целиком только ради того, чтобы сказать «каталога нет».
 *
 * @param f    Открытый архив.
 * @param size Размер архива в байтах.
 * @param out  Сюда ложится запись, если она найдена.
 * @return 1, если запись найдена; 0, если нет или хвост не прочитан.
 */
static inline int
nn_zip_find_eocd(FILE *f, long size, lh_zip_eocd_t *out)
{
    long            tail = (long) (LH_ZIP_EOCD_SIZE + 65535UL);
    char           *buffer;
    lh_memory_view_t view;
    lh_bool_t       found;

    if (size < (long) LH_ZIP_EOCD_SIZE)
    {
        return 0;
    }
    if (tail > size)
    {
        tail = size;
    }
    buffer = nn_zip_read_range(f, size - tail, tail);
    if (buffer == NULL)
    {
        return 0;
    }
    lh_memory_view_init(&view, buffer, (lh_usize_t) tail);
    found = lh_zip_eocd_try_find(&view, out);
    free(buffer);
    return found == lh_bool_true;
}

/**
 * @brief Прочитать архив целиком.
 *
 * @param f    Открытый архив.
 * @param size Размер архива в байтах.
 * @return Буфер с NUL в конце; NULL, если прочитать не удалось.
 */
static inline char *
nn_zip_read_all(FILE *f, long size)
{
    return nn_zip_read_range(f, 0L, size);
}

/**
 * @brief Скопировать имя записи в буфер, обрезав по размеру буфера.
 *
 * @param out  Буфер.
 * @param size Размер буфера.
 * @param name Имя записи из архива.
 */
static inline void
nn_zip_copy_name(char *out, size_t size, lh_str_view_t name)
{
    lh_usize_t length = lh_str_view_get_size(&name);
    size_t     n      = (size_t) length;

    if (n > size - 1U)
    {
        n = size - 1U;
    }
    memcpy(out, lh_str_view_get_data(&name), n);
    out[n] = 0;
}

/**
 * @brief Создать все каталоги пути до последнего разделителя.
 *
 * Каталог, который уже есть, ошибкой не считается: архив может содержать
 * несколько записей в одном каталоге.
 *
 * @param path Путь к файлу внутри архива.
 */
static inline void
nn_zip_make_dirs(const char *path)
{
    char   buffer[1024];
    size_t length = strlen(path);

    if (length == 0U || length >= sizeof buffer)
    {
        return;
    }
    memcpy(buffer, path, length + 1U);
    for (size_t i = 1U; i < length; ++i)
    {
        if (buffer[i] == '/' || buffer[i] == '\\')
        {
            buffer[i] = 0;
            nn_zip_make_dir(buffer);
            buffer[i] = path[i];
        }
    }
}

/**
 * @brief Запись-каталог: имя кончается разделителем.
 *
 * @param name Имя записи.
 * @return 1, если это каталог; 0, если файл.
 */
static inline int
nn_zip_is_directory(const char *name)
{
    size_t length = strlen(name);

    return length > 0U && (name[length - 1U] == '/' || name[length - 1U] == '\\');
}

#endif /* NN_ZIP_COMMON_H */
