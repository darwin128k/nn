/* edf_dump.c — разбор заголовка EDF: сигналы, частоты, единицы.
 *
 * usage: edf_dump <file.edf>
 * EDF — European Data Format: 256 байт общей шапки, затем по 256 байт на
 * сигнал, затем записи данных (int16, little-endian).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EDF_HEADER_BYTES 256
#define EDF_SIGNAL_BYTES 256

static void
print_field(const char *label, const char *bytes, int len)
{
    char buf[128];
    int  n = (len < 127) ? len : 127;

    memcpy(buf, bytes, (size_t) n);
    buf[n] = 0;
    printf("%-18s %s\n", label, buf);
}

static int
read_int(const char *bytes, int len)
{
    char buf[64];
    int  n = (len < 63) ? len : 63;

    memcpy(buf, bytes, (size_t) n);
    buf[n] = 0;
    return atoi(buf);
}

static double
read_double(const char *bytes, int len)
{
    char buf[64];
    int  n = (len < 63) ? len : 63;

    memcpy(buf, bytes, (size_t) n);
    buf[n] = 0;
    return atof(buf);
}

int
main(int argc, char **argv)
{
    FILE       *f;
    char        header[EDF_HEADER_BYTES];
    int         n_signals;
    int         n_records;
    double      record_seconds;
    int         header_bytes;
    char       *signal_headers;
    int         record_samples = 0;

    if (argc < 2)
    {
        fprintf(stderr, "usage: edf_dump <file.edf>\n");
        return 1;
    }
    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "edf_dump: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fread(header, 1, EDF_HEADER_BYTES, f) != EDF_HEADER_BYTES)
    {
        fprintf(stderr, "edf_dump: короткий заголовок\n");
        fclose(f);
        return 1;
    }

    print_field("версия", header + 0, 8);
    print_field("пациент", header + 8, 80);
    print_field("запись", header + 88, 80);
    print_field("дата", header + 168, 8);
    print_field("время", header + 176, 8);
    header_bytes = read_int(header + 184, 8);
    n_records    = read_int(header + 236, 8);
    record_seconds = read_double(header + 244, 8);
    n_signals    = read_int(header + 252, 4);

    printf("%-18s %d\n", "сигналов", n_signals);
    printf("%-18s %d\n", "записей", n_records);
    printf("%-18s %.3f с\n", "длина записи", record_seconds);
    printf("%-18s %d\n", "байт шапки", header_bytes);

    signal_headers = (char *) malloc((size_t) n_signals * (size_t) EDF_SIGNAL_BYTES);
    if (signal_headers == NULL)
    {
        fclose(f);
        return 1;
    }
    for (int i = 0; i < n_signals; ++i)
    {
        if (fread(signal_headers + (size_t) i * EDF_SIGNAL_BYTES, 1, EDF_SIGNAL_BYTES, f) !=
            EDF_SIGNAL_BYTES)
        {
            fprintf(stderr, "edf_dump: не хватило шапок сигналов\n");
            free(signal_headers);
            fclose(f);
            return 1;
        }
    }

    printf("\n%-20s %-10s %-10s %-10s %-10s %-8s\n", "сигнал", "ед.", "физ.мин", "физ.макс",
           "дин.макс", "замеров");
    for (int i = 0; i < n_signals; ++i)
    {
        const char *h   = signal_headers + (size_t) i * EDF_SIGNAL_BYTES;
        char        label[17];
        char        unit[9];
        int         samples;

        memcpy(label, h, 16);
        label[16] = 0;
        memcpy(unit, h + 96, 8);
        unit[8] = 0;
        samples = read_int(h + 216, 8);
        record_samples += samples;

        printf("%-20s %-10s %-10.4g %-10.4g %-10.4g %-8d (%.3f Гц)\n", label, unit,
               read_double(h + 104, 8), read_double(h + 112, 8), read_double(h + 128, 8), samples,
               (double) samples / record_seconds);
    }
    printf("\nзамеров на запись: %d, байт записи: %d\n", record_samples, record_samples * 2);

    free(signal_headers);
    fclose(f);
    return 0;
}
