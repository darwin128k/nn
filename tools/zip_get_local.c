/* zip_get_local.c - достать члены zip по локальным заголовкам, без каталога.
 *
 * usage: zip_get_local <file.zip> <имя> <out>   - один член
 *        zip_get_local <file.zip> <dir/>         - все члены в каталог
 *
 * Нужен для набора HealthRing: архив обрезан, центрального каталога нет, но
 * локальные заголовки (PK\3\4) целы и в них есть имя, метод и размеры.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#define LH_SIGNATURE 0x04034b50u
#define MAX_NAME    512
#define CHUNK       (1 << 20)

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
 * @brief Распаковать данные одного члена в файл.
 * @return 0 — успех, 1 — ошибка.
 */
static int
inflate_member(FILE *in, long long data, unsigned long csize, unsigned int method,
               const char *outpath)
{
    FILE         *out;
    z_stream      zs;
    unsigned char *inbuf;
    unsigned char *outbuf;
    long long     left;

    if (_fseeki64(in, data, SEEK_SET) != 0)
    {
        fprintf(stderr, "zip_get_local: не перейти к данным\n");
        return 1;
    }
    out = fopen(outpath, "wb");
    if (out == NULL)
    {
        fprintf(stderr, "zip_get_local: не создать %s\n", outpath);
        return 1;
    }

    memset(&zs, 0, sizeof zs);
    if (method == 8)
    {
        if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
        {
            fprintf(stderr, "zip_get_local: inflateInit2 не удалась\n");
            fclose(out);
            return 1;
        }
    }

    inbuf  = (unsigned char *) malloc(CHUNK);
    outbuf = (unsigned char *) malloc(CHUNK);
    left   = (long long) csize;

    while (left > 0)
    {
        size_t want = (size_t) (left < CHUNK ? left : CHUNK);
        size_t n    = fread(inbuf, 1, want, in);

        if (n == 0)
        {
            break;
        }
        left -= (long long) n;

        if (method == 8)
        {
            zs.next_in  = inbuf;
            zs.avail_in = (unsigned int) n;

            while (zs.avail_in > 0)
            {
                int rc;

                zs.next_out  = outbuf;
                zs.avail_out = CHUNK;
                rc = inflate(&zs, Z_NO_FLUSH);
                if (rc != Z_OK && rc != Z_STREAM_END && rc != Z_BUF_ERROR)
                {
                    fprintf(stderr, "zip_get_local: inflate вернул %d\n", rc);
                    free(inbuf);
                    free(outbuf);
                    fclose(out);
                    return 1;
                }
                fwrite(outbuf, 1, CHUNK - zs.avail_out, out);
                if (rc == Z_STREAM_END)
                {
                    break;
                }
            }
        }
        else
        {
            fwrite(inbuf, 1, n, out);
        }
    }

    if (method == 8)
    {
        inflateEnd(&zs);
    }
    free(inbuf);
    free(outbuf);
    fclose(out);
    return 0;
}

/**
 * @brief Распаковать все члены архива в каталог.
 */
static int
extract_all(const char *zippath, const char *dir)
{
    FILE        *f;
    long long    offset = 0L;
    long long    total;
    int          count = 0;

    f = fopen(zippath, "rb");
    if (f == NULL)
    {
        fprintf(stderr, "zip_get_local: не могу открыть %s\n", zippath);
        return 1;
    }
    _fseeki64(f, 0, SEEK_END);
    total = _ftelli64(f);

    while (offset + 30 <= total)
    {
        unsigned char  hdr[30];
        char           name[MAX_NAME];
        unsigned long  csize;
        unsigned int   method;
        unsigned int   namelen;
        unsigned int   extralen;
        long long      data;
        char           outpath[1024];

        if (_fseeki64(f, offset, SEEK_SET) != 0 || fread(hdr, 1, 30, f) != 30)
        {
            break;
        }
        if (read_u32(hdr) != LH_SIGNATURE)
        {
            break;
        }
        method   = read_u16(hdr + 8);
        csize    = read_u32(hdr + 18);
        namelen  = read_u16(hdr + 26);
        extralen = read_u16(hdr + 28);
        if (namelen >= MAX_NAME)
        {
            namelen = MAX_NAME - 1;
        }
        if (_fseeki64(f, offset + 30, SEEK_SET) != 0 || fread(name, 1, namelen, f) != namelen)
        {
            break;
        }
        name[namelen] = 0;

        data = offset + 30 + namelen + extralen;
        snprintf(outpath, sizeof outpath, "%s%s", dir, name);
        if (inflate_member(f, data, csize, method, outpath) != 0)
        {
            fprintf(stderr, "zip_get_local: не распаковать %s\n", name);
            fclose(f);
            return 1;
        }
        fprintf(stderr, "%s: %lu Б\n", name, csize);
        ++count;

        offset = data + (long long) csize;
    }

    fprintf(stderr, "zip_get_local: распаковано членов: %d\n", count);
    fclose(f);
    return 0;
}

int
main(int argc, char **argv)
{
    FILE         *f;
    long long     data = 0L;
    unsigned long csize = 0UL;
    unsigned long usize = 0UL;
    unsigned int  method = 0U;
    long long     total;
    long long     offset = 0L;

    if (argc < 3)
    {
        fprintf(stderr, "usage: zip_get_local <file.zip> <имя|dir> [out]\n");
        return 1;
    }

    /* Режим "всё": три аргумента или путь каталога с разделителем. */
    if (argc == 3 || strchr(argv[2], '/') != NULL || strchr(argv[2], '\\') != NULL)
    {
        static char dirbuf[1024];
        size_t      len = strlen(argv[2]);

        if (len == 0 || len >= sizeof dirbuf - 2)
        {
            fprintf(stderr, "zip_get_local: неверный путь каталога\n");
            return 1;
        }
        snprintf(dirbuf, sizeof dirbuf, "%s%s", argv[2],
                 (argv[2][len - 1] == '/' || argv[2][len - 1] == '\\') ? "" : "/");
        return extract_all(argv[1], dirbuf);
    }

    if (argc < 4)
    {
        fprintf(stderr, "usage: zip_get_local <file.zip> <имя> <out>\n");
        return 1;
    }

    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "zip_get_local: не могу открыть %s\n", argv[1]);
        return 1;
    }
    _fseeki64(f, 0, SEEK_END);
    total = _ftelli64(f);

    /* ищем член по имени среди локальных заголовков */
    while (offset + 30 <= total)
    {
        unsigned char  hdr[30];
        char           name[MAX_NAME];
        unsigned long  csize2;
        unsigned int   method2;
        unsigned int   namelen;
        unsigned int   extralen;

        if (_fseeki64(f, offset, SEEK_SET) != 0 || fread(hdr, 1, 30, f) != 30)
        {
            break;
        }
        if (read_u32(hdr) != LH_SIGNATURE)
        {
            break;
        }
        method2   = read_u16(hdr + 8);
        csize2    = read_u32(hdr + 18);
        usize     = read_u32(hdr + 22);
        namelen  = read_u16(hdr + 26);
        extralen = read_u16(hdr + 28);
        if (namelen >= MAX_NAME)
        {
            namelen = MAX_NAME - 1;
        }
        if (_fseeki64(f, offset + 30, SEEK_SET) != 0 || fread(name, 1, namelen, f) != namelen)
        {
            break;
        }
        name[namelen] = 0;

        if (strcmp(name, argv[2]) == 0)
        {
            data = offset + 30 + namelen + extralen;
            csize = csize2;
            method = method2;
            break;
        }
        offset = offset + 30 + namelen + extralen + (long long) csize2;
    }

    if (data == 0L)
    {
        fprintf(stderr, "zip_get_local: член %s не найден\n", argv[2]);
        fclose(f);
        return 1;
    }
    fprintf(stderr, "zip_get_local: %s, данные с %lld, сжато %lu, распакованный %lu, метод %u\n",
            argv[2], data, csize, usize, method);

    if (inflate_member(f, data, csize, method, argv[3]) != 0)
    {
        fclose(f);
        return 1;
    }
    fprintf(stderr, "zip_get_local: записано в %s\n", argv[3]);
    fclose(f);
    return 0;
}
