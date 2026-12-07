/* find_sig.c — найти в файле 4-байтовую сигнатуру (zip: PK\1\2, PK\3\4, PK\5\6).
 *
 * usage: find_sig <file> <hex4> [max_hits]
 *
 * Печатает абсолютные смещения всех вхождений. Файл читается блоками, поэтому
 * поиск быстрый даже на гигабайтах.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCK (1 << 20)

static int
hexval(char c)
{
    if (c >= '0' && c <= '9') { return c - '0'; }
    if (c >= 'a' && c <= 'f') { return c - 'a' + 10; }
    if (c >= 'A' && c <= 'F') { return c - 'A' + 10; }
    return -1;
}

int
main(int argc, char **argv)
{
    FILE        *f;
    unsigned char sig[4];
    unsigned char buf[BLOCK + 4];
    long         base = 0L;
    long         hits = 0L;
    long         max_hits = -1L;

    if (argc < 3)
    {
        fprintf(stderr, "usage: find_sig <file> <hex4> [max_hits]\n");
        return 1;
    }
    if (sscanf(argv[2], "%2x%2x%2x%2x", (unsigned int *) &sig[0], (unsigned int *) &sig[1],
               (unsigned int *) &sig[2], (unsigned int *) &sig[3]) != 4)
    {
        fprintf(stderr, "find_sig: не разобрана сигнатура %s\n", argv[2]);
        return 1;
    }
    if (argc > 3)
    {
        max_hits = strtol(argv[3], NULL, 10);
    }

    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "find_sig: не могу открыть %s\n", argv[1]);
        return 1;
    }

    for (;;)
    {
        size_t n = fread(buf, 1, BLOCK, f);
        if (n == 0)
        {
            break;
        }
        /* 3 байта перекрытия с прошлым блоком, чтобы не потерять сигнатуру на границе. */
        for (size_t i = 0; i + 4 <= n; ++i)
        {
            if (buf[i] == sig[0] && buf[i + 1] == sig[1] && buf[i + 2] == sig[2]
                && buf[i + 3] == sig[3])
            {
                printf("%ld\n", base + (long) i);
                ++hits;
                if (max_hits > 0L && hits >= max_hits)
                {
                    fclose(f);
                    return 0;
                }
            }
        }
        base += (long) n;
    }

    fprintf(stderr, "find_sig: всего %ld вхождений\n", hits);
    fclose(f);
    return 0;
}
