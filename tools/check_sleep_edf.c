/* check_sleep_edf.c -- сверка локальных файлов Sleep-EDF с официальными суммами PhysioNet.
 *
 *   check_sleep_edf <sums.txt> <index_list.txt> <root_dir> <report.txt> [urls.txt] [nohash]
 *
 * sums.txt      -- SHA256SUMS.txt PhysioNet, строки "<hash> <префикс/имя>"
 * index_list.txt-- строки "<префикс> <локальный_подкаталог> <путь_к_html_листингу>"
 * root_dir      -- корень, внутри подкаталоги из index_list.txt
 * report.txt    -- отчёт (UTF-8)
 * urls.txt      -- (необязательно) curl-конфиг для докачки недостающих файлов
 * nohash        -- (необязательно) не пересчитывать SHA-256, только состав
 *
 * Ничего не скачивает и не меняет: только читает и считает.
 * Основанием для «недостаёт» служит файл официальных сумм (он полный),
 * листинги каталогов дают размеры.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/stat.h>

#define MAX_ENTRIES 4096
#define MAX_GROUPS 8
#define NAME_LEN 200

typedef struct
{
    char prefix[NAME_LEN];
    char name[NAME_LEN];
    char hash[65];
} sum_entry;

typedef struct
{
    char prefix[NAME_LEN];
    char subdir[NAME_LEN];
    char index_path[1024];
    long long bytes;
    int files;
} group;

typedef struct
{
    char name[NAME_LEN];
    long long size;
} idx_entry;

typedef struct
{
    idx_entry *items;
    int count;
} idx_list;

/* ---------- SHA-256 ---------- */

typedef struct
{
    unsigned int h[8];
    unsigned char block[64];
    size_t block_len;
    unsigned long long total;
} sha256_ctx;

static const unsigned int SHA256_K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

#define ROTR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

void sha256_compress(sha256_ctx *ctx, const unsigned char *p)
{
    unsigned int w[64];
    unsigned int a, b, c, d, e, f, g, h;
    int i;

    for (i = 0; i < 16; i++)
    {
        w[i] = ((unsigned int)p[i * 4] << 24) | ((unsigned int)p[i * 4 + 1] << 16) |
               ((unsigned int)p[i * 4 + 2] << 8) | ((unsigned int)p[i * 4 + 3]);
    }
    for (i = 16; i < 64; i++)
    {
        unsigned int s0 = ROTR32(w[i - 15], 7) ^ ROTR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        unsigned int s1 = ROTR32(w[i - 2], 17) ^ ROTR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    a = ctx->h[0];
    b = ctx->h[1];
    c = ctx->h[2];
    d = ctx->h[3];
    e = ctx->h[4];
    f = ctx->h[5];
    g = ctx->h[6];
    h = ctx->h[7];

    for (i = 0; i < 64; i++)
    {
        unsigned int S1 = ROTR32(e, 6) ^ ROTR32(e, 11) ^ ROTR32(e, 25);
        unsigned int ch = (e & f) ^ ((~e) & g);
        unsigned int t1 = h + S1 + ch + SHA256_K[i] + w[i];
        unsigned int S0 = ROTR32(a, 2) ^ ROTR32(a, 13) ^ ROTR32(a, 22);
        unsigned int maj = (a & b) ^ (a & c) ^ (b & c);
        unsigned int t2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }

    ctx->h[0] += a;
    ctx->h[1] += b;
    ctx->h[2] += c;
    ctx->h[3] += d;
    ctx->h[4] += e;
    ctx->h[5] += f;
    ctx->h[6] += g;
    ctx->h[7] += h;
}

void sha256_init(sha256_ctx *ctx)
{
    ctx->h[0] = 0x6a09e667u;
    ctx->h[1] = 0xbb67ae85u;
    ctx->h[2] = 0x3c6ef372u;
    ctx->h[3] = 0xa54ff53au;
    ctx->h[4] = 0x510e527fu;
    ctx->h[5] = 0x9b05688cu;
    ctx->h[6] = 0x1f83d9abu;
    ctx->h[7] = 0x5be0cd19u;
    ctx->block_len = 0;
    ctx->total = 0;
}

void sha256_update(sha256_ctx *ctx, const unsigned char *data, size_t len)
{
    size_t i = 0;

    ctx->total += (unsigned long long)len;
    if (ctx->block_len > 0)
    {
        size_t take = 64 - ctx->block_len;
        if (take > len)
        {
            take = len;
        }
        memcpy(ctx->block + ctx->block_len, data, take);
        ctx->block_len += take;
        i = take;
        if (ctx->block_len == 64)
        {
            sha256_compress(ctx, ctx->block);
            ctx->block_len = 0;
        }
    }
    for (; i + 64 <= len; i += 64)
    {
        sha256_compress(ctx, data + i);
    }
    if (i < len)
    {
        memcpy(ctx->block, data + i, len - i);
        ctx->block_len = len - i;
    }
}

void sha256_final(sha256_ctx *ctx, char *hex)
{
    unsigned long long bits = ctx->total * 8ull;
    unsigned char pad[72];
    size_t padlen;
    int i;

    memset(pad, 0, sizeof(pad));
    pad[0] = 0x80;
    padlen = (ctx->block_len < 56) ? (56 - ctx->block_len) : (120 - ctx->block_len);
    sha256_update(ctx, pad, padlen);
    ctx->total -= padlen;

    for (i = 0; i < 8; i++)
    {
        pad[i] = (unsigned char)((bits >> (56 - 8 * i)) & 0xffu);
    }
    sha256_update(ctx, pad, 8);

    for (i = 0; i < 8; i++)
    {
        sprintf(hex + i * 8, "%08x", ctx->h[i]);
    }
    hex[64] = 0;
}

int sha256_file(const char *path, char *hex)
{
    unsigned char buf[65536];
    size_t n;
    FILE *f = fopen(path, "rb");
    sha256_ctx ctx;

    if (!f)
    {
        return 0;
    }
    sha256_init(&ctx);
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
    {
        sha256_update(&ctx, buf, n);
    }
    if (ferror(f))
    {
        fclose(f);
        return 0;
    }
    fclose(f);
    sha256_final(&ctx, hex);
    return 1;
}

/* ---------- разбор входов ---------- */

void split_path(const char *path, char *prefix, char *name)
{
    const char *slash = strrchr(path, '/');
    const char *back = strrchr(path, '\\');
    const char *cut = path;

    if (slash && slash > cut)
    {
        cut = slash + 1;
    }
    if (back && back > cut)
    {
        cut = back + 1;
    }
    if (cut == path)
    {
        prefix[0] = 0;
    }
    else
    {
        size_t len = (size_t)(cut - path - 1);
        if (len >= NAME_LEN)
        {
            len = NAME_LEN - 1;
        }
        memcpy(prefix, path, len);
        prefix[len] = 0;
    }
    snprintf(name, NAME_LEN, "%s", cut);
}

int parse_sums(const char *path, sum_entry *out)
{
    FILE *f = fopen(path, "rb");
    char line[1024];
    int count = 0;

    if (!f)
    {
        fprintf(stderr, "не открыть sums: %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), f))
    {
        char *hash = line;
        char *sp = strchr(line, ' ');
        char *name;
        size_t len;

        if (!sp)
        {
            continue;
        }
        *sp = 0;
        name = sp + 1;
        len = strlen(name);
        while (len > 0 && (name[len - 1] == '\n' || name[len - 1] == '\r'))
        {
            name[--len] = 0;
        }
        if (strlen(hash) != 64)
        {
            continue;
        }
        if (count >= MAX_ENTRIES)
        {
            break;
        }
        split_path(name, out[count].prefix, out[count].name);
        snprintf(out[count].hash, 65, "%s", hash);
        count++;
    }
    fclose(f);
    return count;
}

int parse_index(const char *path, idx_list *out)
{
    FILE *f = fopen(path, "rb");
    char line[2048];
    int count = 0;

    if (!f)
    {
        fprintf(stderr, "не открыть index: %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), f))
    {
        char *href = strstr(line, "href=\"");
        char *close_quote;
        char *end;
        char *p;
        char *rest;
        char namebuf[NAME_LEN];
        size_t nlen;
        long long size = 0;

        if (!href)
        {
            continue;
        }
        href += 6;
        close_quote = strchr(href, '"');
        if (!close_quote)
        {
            continue;
        }
        /* Имя копируем целиком, а строку режем только по закрывающей кавычке:
         * иначе теряется колонка с размером, а цифры берутся из имени. */
        nlen = (size_t)(close_quote - href);
        if (nlen >= NAME_LEN)
        {
            nlen = NAME_LEN - 1;
        }
        memcpy(namebuf, href, nlen);
        namebuf[nlen] = 0;
        *close_quote = 0;
        rest = close_quote + 1;

        if (strstr(namebuf, ".edf") == 0)
        {
            continue;
        }
        end = rest;
        while (*end != 0)
        {
            end++;
        }
        while (end > rest)
        {
            end--;
            if (*end >= '0' && *end <= '9')
            {
                p = end;
                while (p > rest && p[-1] >= '0' && p[-1] <= '9')
                {
                    p--;
                }
                size = atoll(p);
                break;
            }
        }
        if (count >= MAX_ENTRIES)
        {
            break;
        }
        snprintf(out->items[count].name, NAME_LEN, "%s", namebuf);
        out->items[count].size = size;
        count++;
    }
    fclose(f);
    out->count = count;
    return count;
}

int parse_groups(const char *path, group *groups)
{
    FILE *f = fopen(path, "rb");
    char line[2048];
    int count = 0;

    if (!f)
    {
        fprintf(stderr, "не открыть список листингов: %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), f))
    {
        char prefix[NAME_LEN];
        char subdir[NAME_LEN];
        char path_i[1024];
        int n;

        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r')
        {
            continue;
        }
        n = sscanf(line, "%199s %199s %1023[^\n]", prefix, subdir, path_i);
        if (n != 3)
        {
            continue;
        }
        if (count >= MAX_GROUPS)
        {
            break;
        }
        snprintf(groups[count].prefix, NAME_LEN, "%s", prefix);
        snprintf(groups[count].subdir, NAME_LEN, "%s", subdir);
        snprintf(groups[count].index_path, 1024, "%s", path_i);
        count++;
    }
    fclose(f);
    return count;
}

int find_group(group *groups, int groups_n, const char *prefix)
{
    int i;

    for (i = 0; i < groups_n; i++)
    {
        if (strcmp(groups[i].prefix, prefix) == 0)
        {
            return i;
        }
    }
    return -1;
}

long long index_size(idx_list *idx, const char *name)
{
    int i;

    for (i = 0; i < idx->count; i++)
    {
        if (strcmp(idx->items[i].name, name) == 0)
        {
            return idx->items[i].size;
        }
    }
    return -1;
}

/* ---------- основной ход ---------- */

int main(int argc, char **argv)
{
    sum_entry *sums;
    group groups[MAX_GROUPS];
    idx_list *indexes;
    DIR *dir;
    struct dirent *ent;
    const char *sums_path;
    const char *index_list_path;
    const char *root_dir;
    const char *report_path;
    const char *urls_path = 0;
    int nohash = 0;
    FILE *report;
    FILE *urls = 0;
    int sums_n;
    int groups_n;
    int local = 0;
    int ok = 0;
    int bad = 0;
    int unknown = 0;
    int missing = 0;
    int missing_small = 0;
    int missing_big = 0;
    long long missing_small_bytes = 0;
    long long missing_big_bytes = 0;
    long long local_bytes = 0;
    int i;
    int g;

    if (argc < 5)
    {
        fprintf(stderr,
                "usage: check_sleep_edf <sums.txt> <index_list.txt> <root_dir> <report.txt> "
                "[urls.txt] [nohash]\n");
        return 2;
    }
    sums_path = argv[1];
    index_list_path = argv[2];
    root_dir = argv[3];
    report_path = argv[4];
    if (argc > 5 && strcmp(argv[5], "nohash") != 0)
    {
        urls_path = argv[5];
    }
    if (argc > 5 && strcmp(argv[5], "nohash") == 0)
    {
        nohash = 1;
    }
    if (argc > 6 && strcmp(argv[6], "nohash") == 0)
    {
        nohash = 1;
    }

    sums = (sum_entry *)calloc(MAX_ENTRIES, sizeof(sum_entry));
    indexes = (idx_list *)calloc(MAX_GROUPS, sizeof(idx_list));
    if (!sums || !indexes)
    {
        fprintf(stderr, "не хватило памяти\n");
        return 2;
    }
    for (i = 0; i < MAX_GROUPS; i++)
    {
        indexes[i].items = (idx_entry *)calloc(MAX_ENTRIES, sizeof(idx_entry));
    }

    sums_n = parse_sums(sums_path, sums);
    groups_n = parse_groups(index_list_path, groups);
    for (g = 0; g < groups_n; g++)
    {
        parse_index(groups[g].index_path, &indexes[g]);
    }

    report = fopen(report_path, "wb");
    if (!report)
    {
        fprintf(stderr, "не открыть отчёт: %s\n", report_path);
        return 2;
    }
    if (urls_path)
    {
        urls = fopen(urls_path, "wb");
    }

    fprintf(report, "Сверка локальных файлов Sleep-EDF с официальными суммами PhysioNet\n");
    fprintf(report, "=====================================================================\n\n");
    fprintf(report, "источник сумм: %s (записей %d)\n", sums_path, sums_n);
    fprintf(report, "корень данных: %s\n\n", root_dir);

    for (g = 0; g < groups_n; g++)
    {
        char sub_path[1024];
        group *grp = &groups[g];

        snprintf(sub_path, sizeof(sub_path), "%s/%s", root_dir, grp->subdir);
        dir = opendir(sub_path);
        if (!dir)
        {
            fprintf(report, "каталог отсутствует: %s\n", sub_path);
            continue;
        }
        while ((ent = readdir(dir)) != 0)
        {
            const char *name = ent->d_name;
            char path[2048];
            char hash_want[65];
            char hash_got[65];
            struct stat st;
            int found = 0;

            if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            {
                continue;
            }
            if (strstr(name, ".edf") == 0)
            {
                continue;
            }
            snprintf(path, sizeof(path), "%s/%s", sub_path, name);
            local++;
            if (stat(path, &st) == 0)
            {
                local_bytes += (long long)st.st_size;
            }
            for (i = 0; i < sums_n; i++)
            {
                if (strcmp(sums[i].prefix, grp->prefix) == 0 &&
                    strcmp(sums[i].name, name) == 0)
                {
                    snprintf(hash_want, sizeof(hash_want), "%s", sums[i].hash);
                    found = 1;
                    break;
                }
            }
            if (!found)
            {
                unknown++;
                fprintf(report, "НЕТ В СУММАХ: %s/%s\n", grp->subdir, name);
                continue;
            }
            if (nohash)
            {
                ok++;
                continue;
            }
            if (!sha256_file(path, hash_got))
            {
                bad++;
                fprintf(report, "НЕ ЧИТАЕТСЯ: %s/%s\n", grp->subdir, name);
                continue;
            }
            if (strcmp(hash_got, hash_want) == 0)
            {
                ok++;
            }
            else
            {
                bad++;
                fprintf(report, "НЕ СОВПАДАЕТ: %s/%s\n  ожидалось %s\n  получено  %s\n",
                        grp->subdir, name, hash_want, hash_got);
            }
        }
        closedir(dir);
    }

    fprintf(report, "1. локально: файлов %d, байт %lld\n", local, local_bytes);
    fprintf(report, "   совпало с официальной суммой: %d\n", ok);
    fprintf(report, "   не совпало: %d\n", bad);
    fprintf(report, "   нет в официальных суммах: %d\n\n", unknown);

    for (i = 0; i < sums_n; i++)
    {
        int gi = find_group(groups, groups_n, sums[i].prefix);
        group *grp;
        char path[1200];
        FILE *probe;
        long long size;

        if (gi < 0)
        {
            continue;
        }
        grp = &groups[gi];
        if (strstr(sums[i].name, ".edf") == 0)
        {
            continue;
        }
        snprintf(path, sizeof(path), "%s/%s/%s", root_dir, grp->subdir, sums[i].name);
        probe = fopen(path, "rb");
        if (probe)
        {
            fclose(probe);
            continue;
        }
        missing++;
        size = index_size(&indexes[gi], sums[i].name);
        if (size < 0)
        {
            size = 0;
        }
        if (strstr(sums[i].name, "-Hypnogram.edf") != 0)
        {
            missing_small++;
            missing_small_bytes += size;
        }
        else
        {
            missing_big++;
            missing_big_bytes += size;
        }
        fprintf(report, "НЕТ ЛОКАЛЬНО: %-14s %-28s %12lld\n", grp->subdir, sums[i].name, size);
        if (urls)
        {
            fprintf(urls, "url = \"https://physionet.org/files/sleep-edfx/1.0.0/%s/%s\"\n",
                    sums[i].prefix, sums[i].name);
            fprintf(urls, "output = \"%s/%s/%s\"\n", root_dir, grp->subdir, sums[i].name);
        }
    }

    fprintf(report, "\n2. недостаёт по официальным суммам: %d\n", missing);
    fprintf(report, "   гипнограмм (мелкие): %d файлов, %lld байт\n", missing_small,
            missing_small_bytes);
    fprintf(report, "   PSG (крупные): %d файлов, %lld байт\n", missing_big, missing_big_bytes);
    fprintf(report, "\nитог: %s\n", bad == 0 ? "расхождений нет" : "есть расхождения");

    fclose(report);
    if (urls)
    {
        fclose(urls);
    }
    return bad == 0 ? 0 : 1;
}
