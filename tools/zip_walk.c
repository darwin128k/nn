/* zip_walk.c — обход zip по локальным заголовкам, без центрального каталога.
 *
 * usage: zip_walk <file> [start_offset]
 *
 * Зачем: у набора HealthRing архив обрезан — в конце нет EOCD и каталога, но
 * локальные заголовки (PK\3\4) на месте, и в них есть имя, метод и размеры.
 * По ним можно и перечислить состав, и вытащить нужный файл.
 *
 * Печатает: offset  method  csize  usize  name
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LH_SIGNATURE 0x04034b50u
#define MAX_NAME     512

static unsigned long
read_u32(const unsigned char *p)
{
    return (unsigned long) p[0] | ((unsigned long) p[1] << 8) | ((unsigned long) p[2] << 16)
           | ((unsigned long) p[3] << 24);
}

static unsigned int
read_u16(const unsigned char *p)
{
    return (unsigned int) p[0] | ((unsigned int) p[1] << 8);
}

/**
 * @brief Разобрать поля локального заголовка по адресу offset.
 * @return 0 — заголовок прочитан, 1 — по offset нет заголовка, 2 — ошибка чтения.
 */
static int
read_header(FILE *f, long long offset, unsigned char *hdr, char *name, unsigned long *csize,
            unsigned long *usize, unsigned int *method, unsigned int *namelen,
            unsigned int *extralen)
{
    if (_fseeki64(f, offset, SEEK_SET) != 0)
    {
        return 2;
    }
    if (fread(hdr, 1, 30, f) != 30)
    {
        return 2;
    }
    if (read_u32(hdr) != LH_SIGNATURE)
    {
        return 1;
    }

    *method   = read_u16(hdr + 8);
    *csize    = read_u32(hdr + 18);
    *usize    = read_u32(hdr + 22);
    *namelen  = read_u16(hdr + 26);
    *extralen = read_u16(hdr + 28);

    if (*namelen >= MAX_NAME)
    {
        *namelen = MAX_NAME - 1;
    }

    /* Имя идут сразу за фиксированной частью. */
    if (_fseeki64(f, offset + 30, SEEK_SET) != 0)
    {
        return 2;
    }
    if (fread(name, 1, *namelen, f) != *namelen)
    {
        return 2;
    }
    name[*namelen] = 0;

    /* ZIP64: размеры 0xFFFFFFFF, реальные лежат в дополнительном поле. */
    if ((*csize == 0xFFFFFFFFu || *usize == 0xFFFFFFFFu) && *extralen > 0)
    {
        unsigned char extra[256];
        unsigned int len = (*extralen > 256u) ? 256u : *extralen;
        unsigned int p = 0;

        if (_fseeki64(f, offset + 30 + *namelen, SEEK_SET) != 0)
        {
            return 2;
        }
        if (fread(extra, 1, len, f) != len)
        {
            return 2;
        }
        while (p + 4 <= len)
        {
            unsigned int  id   = read_u16(extra + p);
            unsigned int  size = read_u16(extra + p + 2);
            unsigned char *val  = extra + p + 4;

            if (id == 0x0001u)
            {
                unsigned int q = 0;

                if (*usize == 0xFFFFFFFFu && q + 8 <= size)
                {
                    *usize = read_u32(val + q);
                    q += 8;
                }
                if (*csize == 0xFFFFFFFFu && q + 8 <= size)
                {
                    *csize = read_u32(val + q);
                }
                break;
            }
            p += 4 + size;
        }
    }

    return 0;
}

int
main(int argc, char **argv)
{
    FILE         *f;
    long long    offset;
    long long    size;
    unsigned long index = 0UL;
    unsigned long total_c = 0UL;

    if (argc < 2)
    {
        fprintf(stderr, "usage: zip_walk <file> [start_offset]\n");
        return 1;
    }

    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "zip_walk: не могу открыть %s\n", argv[1]);
        return 1;
    }
    _fseeki64(f, 0, SEEK_END);
    size = _ftelli64(f);

    offset = (argc > 2) ? strtoll(argv[2], NULL, 10) : 0L;

    while (offset + 30 <= size)
    {
        unsigned char  hdr[30];
        char           name[MAX_NAME];
        unsigned long  csize = 0UL;
        unsigned long  usize = 0UL;
        unsigned int   method = 0U;
        unsigned int   namelen = 0U;
        unsigned int   extralen = 0U;
        int            rc;

        rc = read_header(f, offset, hdr, name, &csize, &usize, &method, &namelen, &extralen);
        if (rc == 2)
        {
            fprintf(stderr, "zip_walk: не читается заголовок на %lld\n", offset);
            break;
        }
        if (rc == 1)
        {
            fprintf(stderr, "zip_walk: на %lld заголовка нет (конец архива)\n", offset);
            break;
        }

        long long next = offset + 30L + (long) namelen + (long) extralen + (long) csize;

        printf("%lld\t%u\t%lu\t%lu\t%lld\t%s\n", offset, method, csize, usize, next, name);
        fflush(stdout);

        total_c += csize;
        ++index;

        offset = next;
    }

    fprintf(stderr, "zip_walk: записей %lu, суммарно сжато %lu, файл %lld байт\n", index, total_c, size);
    fclose(f);
    return 0;
}
