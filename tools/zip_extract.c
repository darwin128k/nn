/* zip_extract.c — выборочная распаковка файлов из zip-архива.
 *
 * usage: zip_extract <file.zip> <маска имени> <каталог для извлечения>
 *
 * Архив большой (HealthRing — 2,58 ГБ), а нужны из него только метки, поэтому
 * распаковывается не всё, а записи, имя которых содержит маску.
 *
 * Формат zip читает кирпич lh/core/zip: запись EOCD ищется по хвосту файла
 * (lh_zip_eocd_try_find), записи центрального каталога отдаёт lh_zip_t, данные
 * члена распаковывает lh_zip_inflate_try_entry — с проверкой размеров и CRC-32
 * по тому, что архив записал о члене. Своего разбора формата и zlib здесь
 * больше нет.
 *
 * Память: архив с каталогом загружается целиком, а каждый член распаковывается
 * в буфер по своему несжатому размеру.
 */

#include "zip_common.h"

#include <lh/core/zip/inflate.h>

/**
 * @brief Распаковать одну запись архива в файл.
 *
 * @param entry Запись из центрального каталога.
 * @param name  Имя записи (уже скопировано в буфер).
 * @param path  Куда писать.
 * @return 0 при успехе; 1, если файл не создан, распаковка не удалась или
 *         запись не совпала с тем, что архив о ней записал.
 */
static int
extract_entry(const lh_zip_entry_t *entry, const char *name, const char *path)
{
    FILE       *out;
    lh_usize_t   capacity = lh_zip_entry_get_uncompressed_size(entry);
    lh_usize_t   written  = 0U;
    lh_byte_t   *data;

    out = fopen(path, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "zip_extract: не могу создать %s\n", path);
        return 1;
    }
    data = (lh_byte_t *) malloc(capacity > 0U ? (size_t) capacity : 1U);
    if (data == NULL)
    {
        fprintf(stderr, "zip_extract: нет памяти на %s\n", name);
        fclose(out);
        return 1;
    }
    if (!lh_zip_inflate_try_entry(entry, data, capacity, &written))
    {
        fprintf(stderr, "zip_extract: распаковка не удалась: %s (метод %u)\n", name,
                (unsigned) lh_zip_entry_get_method(entry));
        free(data);
        fclose(out);
        return 1;
    }
    if (fwrite(data, 1, (size_t) written, out) != (size_t) written)
    {
        fprintf(stderr, "zip_extract: запись не удалась\n");
        free(data);
        fclose(out);
        return 1;
    }
    free(data);
    fclose(out);
    fprintf(stderr, "zip_extract: %s (%lu → %lu байт)\n", name,
            (unsigned long) lh_zip_entry_get_compressed_size(entry),
            (unsigned long) lh_zip_entry_get_uncompressed_size(entry));
    return 0;
}

/**
 * @brief Распаковать записи архива, имя которых содержит маску.
 *
 * @param path   Файл архива.
 * @param mask   Подстрока имени.
 * @param dir    Каталог для извлечения.
 * @return 0 при успехе; 1 при любой ошибке.
 */
static int
extract_archive(const char *path, const char *mask, const char *dir)
{
    FILE            *f;
    long             size = 0L;
    lh_zip_eocd_t    eocd;
    char            *buffer;
    lh_memory_view_t archive;
    lh_zip_t         zip;
    lh_zip_entry_t   entry;
    unsigned long    extracted = 0UL;

    f = nn_zip_open("zip_extract", path, &size);
    if (f == NULL)
    {
        return 1;
    }
    if (!nn_zip_find_eocd(f, size, &eocd))
    {
        fprintf(stderr, "zip_extract: в %s нет каталога\n", path);
        fclose(f);
        return 1;
    }
    buffer = nn_zip_read_all(f, size);
    fclose(f);
    if (buffer == NULL)
    {
        fprintf(stderr, "zip_extract: не прочитать %s\n", path);
        return 1;
    }
    lh_memory_view_init(&archive, buffer, (lh_usize_t) size);
    lh_zip_init(&zip, archive);
    if (!lh_zip_try_open_central(&zip))
    {
        fprintf(stderr, "zip_extract: в %s нет каталога\n", path);
        free(buffer);
        return 1;
    }

    while (lh_zip_next(&zip, &entry))
    {
        char name[NN_ZIP_MAX_NAME];
        char out_path[1024];

        nn_zip_copy_name(name, sizeof name, lh_zip_entry_get_name(&entry));
        if (strstr(name, mask) == NULL)
        {
            continue;
        }
        snprintf(out_path, sizeof out_path, "%s/%s", dir, name);
        nn_zip_make_dirs(out_path);
        /* Запись-каталог: файла не создаёт, каталог уже готов. */
        if (nn_zip_is_directory(name))
        {
            continue;
        }
        if (extract_entry(&entry, name, out_path) != 0)
        {
            free(buffer);
            return 1;
        }
        ++extracted;
    }

    fprintf(stderr, "zip_extract: извлечено %lu записей\n", extracted);
    free(buffer);
    return 0;
}

int
main(int argc, char **argv)
{
    if (argc < 4)
    {
        fprintf(stderr, "usage: zip_extract <file.zip> <маска имени> <каталог>\n");
        return 1;
    }
    return extract_archive(argv[1], argv[2], argv[3]);
}
