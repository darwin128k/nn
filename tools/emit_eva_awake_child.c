/* emit_eva_awake_child.c - пул здоровых детей HAPIN для дерева eva.
 *
 * usage: emit_eva_awake_child <children.csv> <verdict.csv> <out.c> <out.csv> [site]
 *
 * Вход:
 *   1. children.csv - визиты из формы ребёнка набора HAPIN (out/hapin_children.csv,
 *      его делает emit_hapin_children.c).
 *   2. verdict.csv - вердикт по полосам года (out/hapin_pediatric_verdict.csv,
 *      его делает check_hapin_pediatric.c): опубликованные границы каждого года
 *      жизни по дыханию и насыщению.
 *
 * Выход:
 *   1. out.c - файл данных пула в дереве eva
 *      (src/eva/body/person/awake_child/data.c);
 *   2. out.csv - тот же пул построчно, для чтения глазами.
 *
 * ЧТО В ПУЛЕ И ПОЧЕМУ.
 *
 * Отбор детей тот же, что и в сверке (check_hapin_pediatric.c): визит здоровья,
 * ребёнок без признаков болезни, значения правдоподобны, сайт уровня моря
 * (Индия; Перу - это Пуно около 3800 м, там насыщение падает на 8 %).
 *
 * Дыхание - среднее двух счётов по 60 с, насыщение - среднее трёх замеров
 * (60, 90 и 120 с): так же, как в статье, по которой опубликованы границы.
 *
 * Качество замера. У ребёнка, объявленного здоровым на уровне моря, насыщение
 * ниже опубликованной границы его возраста - это не физиология: это занижение
 * датчика или пропущенная болезнь. Такой ребёнок в пул не идёт. Это то же
 * правило, что и у взрослых: в пуле UPRM участники, у которых оксиметр устойчиво
 * читал ниже 95 %, в пул не вошли - это занижение прибора, а не гипоксемия.
 * Критерии качества, которые применяла статья, в открытом файле не остались;
 * вместо них взят опубликованный референс возраста, и об этом честно сказано в
 * шапке файла данных.
 *
 * Идентификаторов в пуле нет: ни номера домохозяйства, ни дат, ни имён. В
 * дерево едут только возраст, дыхание и насыщение.
 *
 * ВОЗРАСТ. В eva возраст - целое число лет, а в наборе - месяцы. Ребёнок года
 * жизни 0 - это месяцы 0-11, год 1 - месяцы 12-23. Пул хранит годы, и ребёнок
 * берётся из своей полосы года: месяц внутри года в eva не хранится, и заводить
 * его - значит выдумывать. Поэтому дыхание ребёнка первого года жизни - это
 * смесь месяцев: в 0 месяцев 35-58 /мин, в 11-м 23-47 /мин. Норма это покрывает
 * (полоса года накрывает все месяцы года).
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Максимум детей в пуле. */
#define MAX_CHILDREN 200000

/** @brief Максимум возрастных полос (годов жизни). */
#define MAX_YEARS 24

/** @brief Минимально правдоподобная частота дыхания, /мин. */
#define RR_MIN 5.0

/** @brief Максимально правдоподобная частота дыхания, /мин. */
#define RR_MAX 150.0

/** @brief Минимально правдоподобное насыщение, %. */
#define SPO2_MIN 70.0

/**
 * @brief Опубликованная полоса года: границы и счётчик.
 */
typedef struct
{
    int    present;
    double lower;
    double upper;
} band_t;

/**
 * @brief Снять кавычки и хвостовые пробелы.
 *
 * @param value Значение.
 * @return Значение без кавычек.
 */
char *clean(char *value)
{
    size_t length = strlen(value);

    if (length >= 2U && value[0] == '"' && value[length - 1U] == '"')
    {
        value[length - 1U] = '\0';
        value += 1;
    }

    while (length > 0U && (value[length - 1U] == ' ' || value[length - 1U] == '\r'))
    {
        value[--length] = '\0';
    }

    return value;
}

/**
 * @brief Разделить строку по запятой.
 *
 * @param line Строка.
 * @param cells Куда класть значения.
 * @param max Максимум полей.
 * @return Число полей.
 */
int split_csv(char *line, char **cells, int max)
{
    int   count = 0;
    char *cursor = line;

    cells[count++] = line;

    while (*cursor != '\0')
    {
        if (*cursor == ',')
        {
            *cursor = '\0';
            if (count >= max)
            {
                return -1;
            }

            cells[count++] = cursor + 1;
        }

        cursor += 1;
    }

    return count;
}

/**
 * @brief Прочитать опубликованные границы по годам жизни из файла вердикта.
 *
 * @param path Путь.
 * @param rr Границы дыхания по годам.
 * @param spo2 Границы насыщения по годам.
 * @return 1, если файл прочитан; иначе 0.
 */
int read_verdict(const char *path, band_t *rr, band_t *spo2)
{
    FILE *file = fopen(path, "rb");
    char  line[4096];
    char *cells[32];
    int   header = 1;

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_awake_child: не открылся %s\n", path);
        return 0;
    }

    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        int cols;
        int year;
        int indicator;

        if (header == 1)
        {
            header = 0;
            continue;
        }

        cols = split_csv(line, cells, 32);
        if (cols < 13)
        {
            continue;
        }

        year = atoi(clean(cells[2]));
        if (year < 0 || year >= MAX_YEARS)
        {
            continue;
        }

        indicator = (strcmp(clean(cells[1]), "rr") == 0) ? 0 : 1;

        {
            band_t *slot = (indicator == 0) ? &rr[year] : &spo2[year];

            slot->present = 1;
            slot->lower   = atof(clean(cells[6]));
            slot->upper   = atof(clean(cells[7]));
        }
    }

    fclose(file);

    return 1;
}

/**
 * @brief Основной разбор.
 *
 * @param argc Число аргументов.
 * @param argv Аргументы.
 * @return Код возврата.
 */
int main(int argc, char **argv)
{
    FILE    *file = NULL;
    FILE    *out_c = NULL;
    FILE    *out_csv = NULL;
    char     line[4096];
    char    *cells[32];
    band_t   rr_band[MAX_YEARS];
    band_t   spo2_band[MAX_YEARS];
    unsigned char  *ages = NULL;
    unsigned short *rr_x100 = NULL;
    unsigned short *spo2_x100 = NULL;
    int      count = 0;
    int      header = 1;
    int      i;
    int      total = 0;
    int      no_rr = 0;
    int      bad_rr = 0;
    int      bad_spo2 = 0;
    int      low_quality = 0;
    const char *site = (argc > 5) ? argv[5] : "India";

    if (argc < 5)
    {
        fprintf(stderr,
                "usage: emit_eva_awake_child <children.csv> <verdict.csv> <out.c> <out.csv> [site]\n");
        return 1;
    }

    memset(rr_band, 0, sizeof(rr_band));
    memset(spo2_band, 0, sizeof(spo2_band));

    ages     = (unsigned char *) malloc(sizeof(unsigned char) * MAX_CHILDREN);
    rr_x100  = (unsigned short *) malloc(sizeof(unsigned short) * MAX_CHILDREN);
    spo2_x100 = (unsigned short *) malloc(sizeof(unsigned short) * MAX_CHILDREN);

    if (ages == NULL || rr_x100 == NULL || spo2_x100 == NULL)
    {
        fprintf(stderr, "emit_eva_awake_child: не хватило памяти\n");
        return 1;
    }

    if (read_verdict(argv[2], rr_band, spo2_band) == 0)
    {
        return 1;
    }

    file = fopen(argv[1], "rb");
    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_awake_child: не открылся %s\n", argv[1]);
        return 1;
    }

    out_c = fopen(argv[3], "wb");
    out_csv = fopen(argv[4], "wb");
    if (out_c == NULL || out_csv == NULL)
    {
        fprintf(stderr, "emit_eva_awake_child: не могу создать файлы\n");
        return 1;
    }

    fprintf(out_csv, "age_years,age_months,rr_per_min,spo2_percent\n");

    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        double age = 0.0;
        double rr1 = 0.0;
        double rr2 = 0.0;
        double oxy[3];
        double rr = 0.0;
        double spo2 = 0.0;
        int    cols;
        int    year;

        if (header == 1)
        {
            header = 0;
            continue;
        }

        cols = split_csv(line, cells, 32);
        if (cols < 17)
        {
            continue;
        }

        if (strcmp(clean(cells[0]), site) != 0 || strcmp(clean(cells[2]), "health") != 0)
        {
            continue;
        }

        /* c31_illness_None: ребёнок без признаков болезни. */
        if (atoi(clean(cells[12])) != 1)
        {
            continue;
        }

        age = atof(clean(cells[3]));
        rr1 = atof(clean(cells[5]));
        rr2 = atof(clean(cells[6]));
        oxy[0] = atof(clean(cells[8]));
        oxy[1] = atof(clean(cells[9]));
        oxy[2] = atof(clean(cells[10]));

        if (age <= 0.0)
        {
            continue;
        }

        if (rr1 < 0.5 && rr2 < 0.5)
        {
            no_rr += 1;
            continue;
        }

        if ((rr1 >= 0.5 && (rr1 < RR_MIN || rr1 > RR_MAX))
            || (rr2 >= 0.5 && (rr2 < RR_MIN || rr2 > RR_MAX)))
        {
            bad_rr += 1;
            continue;
        }

        if (oxy[0] < SPO2_MIN || oxy[1] < SPO2_MIN || oxy[2] < SPO2_MIN || oxy[0] > 100.0
            || oxy[1] > 100.0 || oxy[2] > 100.0)
        {
            bad_spo2 += 1;
            continue;
        }

        if (rr1 < 0.5)
        {
            rr1 = rr2;
        }

        if (rr2 < 0.5)
        {
            rr2 = rr1;
        }

        rr   = (rr1 + rr2) / 2.0;
        spo2 = (oxy[0] + oxy[1] + oxy[2]) / 3.0;

        year = (int) (age / 12.0);
        if (year < 0 || year >= MAX_YEARS)
        {
            continue;
        }

        total += 1;

        /* Качество замера: значение внутри опубликованной полосы возраста. */
        if (rr < rr_band[year].lower || rr > rr_band[year].upper
            || spo2 < spo2_band[year].lower || spo2 > spo2_band[year].upper)
        {
            low_quality += 1;
            continue;
        }

        if (count >= MAX_CHILDREN)
        {
            break;
        }

        ages[count]      = (unsigned char) year;
        rr_x100[count]   = (unsigned short) (floor(rr * 100.0 + 0.5));
        spo2_x100[count] = (unsigned short) (floor(spo2 * 100.0 + 0.5));
        count += 1;

        fprintf(out_csv, "%d,%.1f,%.2f,%.2f\n", year, age, rr, spo2);
    }

    fclose(file);

    fprintf(out_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Пул здоровых детей: дневное дыхание и насыщение - сгенерировано.\n"
            " *\n"
            " * Источник: набор HAPIN (UNC Dataverse, doi:10.15139/S3/E5YIFW, открытый,\n"
            " * без заявки на доступ), форма ребёнка: визиты здоровья. Дети Индии\n"
            " * (сайт уровня моря; Перу - это Пуно около 3800 м, там насыщение падает\n"
            " * на 8 %%), без признаков болезни, с правдоподобными значениями.\n"
            " *\n"
            " * Дыхание - среднее двух счётов по 60 с, насыщение - среднее трёх\n"
            " * замеров (60, 90 и 120 с): так же, как в статье, по которой опубликованы\n"
            " * границы.\n"
            " *\n"
            " * КАЧЕСТВО ЗАМЕРА: у ребёнка, объявленного здоровым на уровне моря,\n"
            " * насыщение ниже опубликованной границы его возраста - это не\n"
            " * физиология, а занижение датчика или пропущенная болезнь; такой ребёнок\n"
            " * в пул не идёт. Так же и у взрослых: участники пула UPRM, у которых\n"
            " * оксиметр устойчиво читал ниже 95 %%, в пул не вошли. Критерии\n"
            " * качества, которые применяла статья, в открытом файле не остались -\n"
            " * вместо них взят опубликованный референс возраста.\n"
            " *\n"
            " * ВОЗРАСТ: в eva возраст - целое число лет, в наборе - месяцы. Пул\n"
            " * хранит годы, и ребёнок берётся из своей полосы года: месяц внутри\n"
            " * года в eva не хранится. Поэтому дыхание ребёнка первого года жизни -\n"
            " * смесь месяцев (в 0 месяцев 35-58 /мин, в 11-м 23-47 /мин), и полоса\n"
            " * года норма накрывает целиком.\n"
            " *\n"
            " * Идентификаторов нет: ни номера домохозяйства, ни дат, ни имён.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_awake_child проекта nn.\n"
            " */\n\n"
            "#include <eva/body/person/awake_child.h>\n\n");

    fprintf(out_c, "const lh_usize_t eva_body_person_awake_child_count = %dU;\n\n", count);

    fprintf(out_c, "const lh_u8_t eva_body_person_awake_child_age_years[] = {\n");
    for (i = 0; i < count; ++i)
    {
        fprintf(out_c, "    %dU,\n", ages[i]);
    }
    fprintf(out_c, "};\n\n");

    fprintf(out_c, "const lh_u16_t eva_body_person_awake_child_rr_x100[] = {\n");
    for (i = 0; i < count; ++i)
    {
        fprintf(out_c, "    %dU,\n", rr_x100[i]);
    }
    fprintf(out_c, "};\n\n");

    fprintf(out_c, "const lh_u16_t eva_body_person_awake_child_spo2_x100[] = {\n");
    for (i = 0; i < count; ++i)
    {
        fprintf(out_c, "    %dU,\n", spo2_x100[i]);
    }
    fprintf(out_c, "};\n\n");

    fprintf(out_c, "const lh_u16_t eva_body_person_awake_child_age_min = 0U;\n\n");
    fprintf(out_c, "const lh_u16_t eva_body_person_awake_child_age_max = 1U;\n");

    fclose(out_c);
    fclose(out_csv);

    printf("сайт: %s, детей взято: %d\n", site, total);
    printf("отброшено: дыхания нет вовсе %d, дыхание вне правдоподобного %d, насыщение вне "
           "правдоподобного %d, замер вне опубликованной полосы %d\n",
           no_rr, bad_rr, bad_spo2, low_quality);
    printf("в пуле: %d детей\n", count);

    free(ages);
    free(rr_x100);
    free(spo2_x100);

    return 0;
}
