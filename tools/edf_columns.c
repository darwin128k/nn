/* edf_columns.c — сырой дамп колонок шапки EDF.
 *
 * usage: edf_columns <file.edf>
 *
 * Печатает все поля шапки в том порядке, в котором они идут в файле:
 * названия, датчики, единицы, физический минимум и максимум, цифровые
 * минимум и максимум, фильтры, число отсчётов. Это нужно, чтобы понять,
 * в каком порядке поля лежат в конкретном файле.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64

static void
field(char *dst, const char *bytes, int len)
{
    int n = (len < 63) ? len : 63;

    memcpy(dst, bytes, (size_t) n);
    dst[n] = 0;
}

int
main(int argc, char **argv)
{
    FILE *f;
    char  header[FIELD_SIZE];
    char *block;
    int   n;

    if (argc < 2)
    {
        fprintf(stderr, "usage: edf_columns <file.edf>\n");
        return 1;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "edf_columns: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
    {
        fclose(f);
        return 1;
    }
    n = atoi(header + 252);
    if (n <= 0 || n > MAX_SIGNALS)
    {
        fclose(f);
        return 1;
    }
    block = (char *) malloc((size_t) n * FIELD_SIZE);
    if (block == NULL || fread(block, 1, (size_t) n * FIELD_SIZE, f) != (size_t) n * FIELD_SIZE)
    {
        free(block);
        fclose(f);
        return 1;
    }
    {
        const int off_label    = 0;
        const int off_transd  = n * 16;
        const int off_unit    = off_transd + n * 80;
        const int off_physmin = off_unit + n * 8;
        const int off_physmax = off_physmin + n * 8;
        const int off_digmin  = off_physmax + n * 8;
        const int off_digmax  = off_digmin + n * 8;
        const int off_prefilt = off_digmax + n * 8;
        const int off_samples = off_prefilt + n * 80;

        printf("columns at: label=%d transd=%d unit=%d physmin=%d physmax=%d digmin=%d digmax=%d "
               "prefilt=%d samples=%d reserved=%d\n",
               off_label, off_transd, off_unit, off_physmin, off_physmax, off_digmin, off_digmax,
               off_prefilt, off_samples, off_samples + n * 8);
        for (int i = 0; i < n; ++i)
        {
            char label[20];
            char transd[24];
            char unit[12];
            char pmin[12];
            char pmax[12];
            char dmin[12];
            char dmax[12];
            char nsamp[12];

            field(label, block + off_label + 16 * i, 16);
            field(transd, block + off_transd + 80 * i, 20);
            field(unit, block + off_unit + 8 * i, 8);
            field(pmin, block + off_physmin + 8 * i, 8);
            field(pmax, block + off_physmax + 8 * i, 8);
            field(dmin, block + off_digmin + 8 * i, 8);
            field(dmax, block + off_digmax + 8 * i, 8);
            field(nsamp, block + off_samples + 8 * i, 8);
            printf("%2d | %-16s | %-20s | %-8s | pmin=%-8s pmax=%-8s | dmin=%-8s dmax=%-8s | n=%s\n",
                   i, label, transd, unit, pmin, pmax, dmin, dmax, nsamp);
        }
    }
    free(block);
    fclose(f);
    return 0;
}
