/* Временная диагностика заголовков XPT. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int
main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "data/nhanes/DEMO_I.xpt";
    FILE *f = fopen(path, "rb");
    long n = 0;
    long nh = -1;
    long oh = -1;
    unsigned char *b = NULL;

    if (!f)
    {
        perror("fopen");
        return 1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    rewind(f);
    b = (unsigned char *) malloc((size_t) n);
    if (!b || fread(b, 1, (size_t) n, f) != (size_t) n)
    {
        puts("short read");
        return 1;
    }
    fclose(f);

    for (long i = 0; i + 20 <= n; ++i)
    {
        if (memcmp(b + i, "HEADER RECORD*******", 20) == 0)
        {
            if (memcmp(b + i + 20, "NAMESTR HEADER", 13) == 0) { nh = i; }
            if (memcmp(b + i + 20, "OBS     HEADER", 12) == 0) { oh = i; }
        }
    }
    printf("size=%ld namestr=%ld obs=%ld\n", n, nh, oh);
    if (nh >= 0)
    {
        char d[5];
        int k;

        for (k = 0; k < 4; ++k)
        {
            const unsigned char c = b[nh + 53 + k];

            d[k] = (c >= '0' && c <= '9') ? (char) c : ' ';
        }
        d[4] = 0;
        printf("nvars field='%s' -> %d\n", d, atoi(d));
        printf("align check: namestr+80+140*nvars = %ld, aligned=%ld\n", nh + 80 + 140L * atoi(d),
               ((nh + 80 + 140L * atoi(d) + 79) / 80) * 80);
    }
    return 0;
}
