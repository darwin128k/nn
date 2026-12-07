/* edf_header.c — разбор шапки EDF: показывает поля каждого сигнала.
 *
 * usage: edf_header <file.edf>
 *
 * Sleep-EDF пишет поля шапки поколоночно: сначала все названия сигналов
 * (по 16 байт), потом все датчики (по 80), потом единицы (по 8), потом
 * физический минимум и максимум, потом цифровые, потом фильтры (по 80),
 * потом число отсчётов (по 8).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIELD_SIZE 256
#define MAX_SIGNALS 64

static void
copy_field(char *dst, const char *bytes, int len)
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
        fprintf(stderr, "usage: edf_header <file.edf>\n");
        return 1;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "edf_header: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fread(header, 1, FIELD_SIZE, f) != FIELD_SIZE)
    {
        fprintf(stderr, "edf_header: короткий файл\n");
        fclose(f);
        return 1;
    }
    printf("patient: %.80s\n", header + 8);
    printf("n_records: %s\n", header + 236);
    printf("duration: %s\n", header + 244);
    printf("n_signals: %s\n", header + 252);
    n = atoi(header + 252);
    if (n <= 0 || n > MAX_SIGNALS)
    {
        fprintf(stderr, "edf_header: неправдоподобное число сигналов\n");
        fclose(f);
        return 1;
    }

    block = (char *) malloc((size_t) n * FIELD_SIZE);
    if (block == NULL || fread(block, 1, (size_t) n * FIELD_SIZE, f) != (size_t) n * FIELD_SIZE)
    {
        fprintf(stderr, "edf_header: не читается блок сигналов\n");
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

        printf("offsets: label=%d transd=%d unit=%d physmin=%d physmax=%d digmin=%d digmax=%d "
               "prefilt=%d samples=%d\n",
               off_label, off_transd, off_unit, off_physmin, off_physmax, off_digmin, off_digmax,
               off_prefilt, off_samples);
        for (int i = 0; i < n; ++i)
        {
            char label[20];
            char pmin[12];
            char pmax[12];
            char dmin[12];
            char dmax[12];
            char nsamp[12];

            copy_field(label, block + off_label + 16 * i, 16);
            copy_field(pmin, block + off_physmin + 8 * i, 8);
            copy_field(pmax, block + off_physmax + 8 * i, 8);
            copy_field(dmin, block + off_digmin + 8 * i, 8);
            copy_field(dmax, block + off_digmax + 8 * i, 8);
            copy_field(nsamp, block + off_samples + 8 * i, 8);
            printf("signal %d: label=%.16s physmin=%s physmax=%s digmin=%s digmax=%s samples=%s\n", i,
                   label, pmin, pmax, dmin, dmax, nsamp);
        }
    }
    free(block);
    fclose(f);
    return 0;
}
