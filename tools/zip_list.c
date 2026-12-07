/* zip_list.c — содержимое zip-архива: имена, размеры, метод сжатия.
 *
 * usage: zip_list <file.zip> [фильтр]
 *
 * Центральный каталог читает кирпич lh/core/zip. Сначала по хвосту файла
 * ищется запись EOCD (lh_zip_eocd_try_find): у архива без неё — а именно таким
 * приходит обрезанный HealthRing на 2,5 ГБ — список сразу говорит «нет
 * каталога» и ничего не загружает. Если запись есть, архив читается в память
 * целиком, и lh_zip_t отдаёт записи по одной.
 *
 * Память: архив с каталогом загружается целиком, поэтому список большого
 * полного архива требует памяти по его размеру.
 */

#include "zip_common.h"

/**
 * @brief Показать записи архива, подошедшие под фильтр.
 *
 * @param path   Файл архива.
 * @param filter Подстрока имени; NULL — показать все записи.
 * @return 0 при успехе; 1, если архив не открыт или в нём нет каталога.
 */
static int
list_archive(const char *path, const char *filter)
{
    FILE           *f;
    long            size = 0L;
    lh_zip_eocd_t   eocd;
    char           *buffer;
    lh_memory_view_t archive;
    lh_zip_t        zip;
    lh_zip_entry_t  entry;
    unsigned long   shown   = 0UL;
    unsigned long   total_c = 0UL;
    unsigned long   total_u = 0UL;
    unsigned long   index   = 0UL;

    f = nn_zip_open("zip_list", path, &size);
    if (f == NULL)
    {
        return 1;
    }
    if (!nn_zip_find_eocd(f, size, &eocd))
    {
        fprintf(stderr, "zip_list: в %s нет каталога (EOCD не найден)\n", path);
        fclose(f);
        return 1;
    }
    fprintf(stderr, "zip_list: %s, %ld байт, записей %lu, каталог с %ld\n", path, size,
            (unsigned long) lh_zip_eocd_get_entries(&eocd),
            (long) lh_zip_eocd_get_directory_offset(&eocd));

    buffer = nn_zip_read_all(f, size);
    fclose(f);
    if (buffer == NULL)
    {
        fprintf(stderr, "zip_list: не прочитать %s\n", path);
        return 1;
    }
    lh_memory_view_init(&archive, buffer, (lh_usize_t) size);
    lh_zip_init(&zip, archive);
    if (!lh_zip_try_open_central(&zip))
    {
        fprintf(stderr, "zip_list: в %s нет каталога (EOCD не найден)\n", path);
        free(buffer);
        return 1;
    }

    while (lh_zip_next(&zip, &entry))
    {
        char          name[NN_ZIP_MAX_NAME];
        unsigned long csize = (unsigned long) lh_zip_entry_get_compressed_size(&entry);
        unsigned long usize = (unsigned long) lh_zip_entry_get_uncompressed_size(&entry);

        nn_zip_copy_name(name, sizeof name, lh_zip_entry_get_name(&entry));
        total_c += csize;
        total_u += usize;

        if (filter == NULL || strstr(name, filter) != NULL)
        {
            printf("%-12lu %-12lu %s%s\n", csize, usize,
                   lh_zip_entry_is_stored(&entry)
                       ? "store"
                       : (lh_zip_entry_is_deflated(&entry) ? "deflate" : "other"),
                   name);
            ++shown;
        }
        ++index;
    }
    /* Записи в каталоге ещё остались, а следующая не прочиталась целиком. */
    if (lh_zip_get_remaining(&zip) > 0U)
    {
        fprintf(stderr, "zip_list: запись %lu битая\n", index);
    }

    fprintf(stderr, "zip_list: показано %lu записей, всего сжато %lu, распакованный %lu\n", shown,
            total_c, total_u);
    free(buffer);
    return 0;
}

int
main(int argc, char **argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "usage: zip_list <file.zip> [фильтр]\n");
        return 1;
    }
    return list_archive(argv[1], argc > 2 ? argv[2] : NULL);
}
