/* emit_eva_published_norms.c - слой нормы из публикаций: границы там, где пула нет.
 *
 * usage: emit_eva_published_norms <reference.csv> <out.c> <out.csv>
 *
 * На входе - таблица опубликованных референсов
 * (data/published/published_reference.csv). Каждая строка - либо полоса из
 * публикации с готовыми границами (kind = band), либо опубликованная
 * регрессия среднего по возрасту (kind = model).
 *
 * Что считаем:
 *   1. Для каждого года жизни берём все строки, которые этот год накрывают, и
 *      оставляем самые широкие границы: нижнюю - меньшую, верхнюю - большую.
 *   2. Широкие границы - это требование eva: здоровый человек не должен
 *      выпадать из своей нормы. Год жизни - это возрастной отрезок, а не
 *      точка, поэтому полоса года должна накрыть норму внутри года целиком.
 *   3. Соседние годы с одинаковыми границами сливаются в одну полосу.
 *   4. Год, который не накрыла ни одна строка, остаётся пустым: в этом слое
 *      лежат только те домены, где пула нет. Пустые годы печатаются в отчёт.
 *
 * Два вида строк:
 *   - band: границы опубликованы как есть (Crocker 2020; Alahmadi 2025;
 *     Fleming 2011 - процентили ЧДД и насыщения);
 *   - model: опубликована регрессия среднего по возрасту и разброс около
 *     неё (Shapiro 2023 - дневное SpO2 у 33 080 человек). Граница считается
 *     как среднее модели в самом старом году полосы минус SIGMA разбросов:
 *     это примерно 2,5-й процентиль, то же правило, что и у взрослых.
 *
 * Почему граница модели - это среднее минус два разброса:
 *   Граница нормы у взрослых 18-64 лет - это эмпирический 2,5-й процентиль
 *   55 здоровых людей. Тот же смысл у процентиля даёт среднее минус два
 *   стандартных отклонения: примерно 2,3-й процентиль нормального
 *   распределения. Иначе граница попадала бы в середину распределения
 *   здоровых: у 70-летнего среднее дневное SpO2 по модели Shapiro 2023
 *   95,40 %, и предварительная граница 95 % помечала бы 36 % здоровых
 *   семилетних, а к 90 годам - уже 59 % (считает
 *   tools/calc_published_false_alarm.c).
 *
 * Генерируемый файл едет в дерево eva как данные
 * (src/eva/body/norm/published/data.c), ручная правка бессмысленна.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Показатели: дыхание и насыщение. */
#define IND_COUNT 2

/** @brief Дыхание. */
#define IND_RR 0

/** @brief Насыщение крови кислородом. */
#define IND_SPO2 1

/** @brief Верхняя граница насыщения: предел шкалы, а не процентиль. */
#define SPO2_TOP 100.0

/** @brief Сколько разбросов отнимаем от среднего: 2,5-й процентиль. */
#define SIGMA 2.0

/** @brief Старший год, который смотрим: 120 лет. */
#define MAX_AGE_YEARS 120

/** @brief Максимум строк в эталонной таблице. */
#define MAX_ROWS 64

/** @brief Максимум полос у одного показателя.
 *
 * Должно совпадать с EVA_BODY_NORM_PUBLISHED_MAX_BAND_COUNT в дереве eva.
 */
#define MAX_BAND_COUNT 9

/** @brief Строка эталонной таблицы. */
typedef struct
{
    char   source[32];
    int    indicator;
    int    age_min_months;
    int    age_max_months;
    int    is_model;
    double lower;
    double upper;
    double constant;
    double slope;
    double see;
    char   note[96];
} row_t;

/** @brief Одна полоса готовой нормы. */
typedef struct
{
    int    age_min_years;
    int    age_max_years;
    double lower;
    double upper;
    char   sources[128];
} band_t;

static row_t g_rows[MAX_ROWS];
static int   g_row_count = 0;

static band_t g_bands[IND_COUNT][MAX_BAND_COUNT];
static int    g_band_count[IND_COUNT];

/** @brief Разбор строки на поля по запятой. */
static int
split_fields(char *line, char **fields, int max_fields)
{
    int n = 0;

    fields[n++] = line;
    while (*line != 0 && n < max_fields)
    {
        if (*line == ',')
        {
            *line = 0;
            fields[n++] = line + 1;
        }
        ++line;
    }
    while (n < max_fields)
    {
        fields[n++] = NULL;
    }
    return n;
}

/** @brief Число из поля; 0, если поле пустое или не число. */
static double
parse_num(const char *s)
{
    char  *end = NULL;
    double v;

    if (s == NULL || s[0] == 0)
    {
        return 0.0;
    }
    v = strtod(s, &end);
    if (end == s)
    {
        return 0.0;
    }
    return v;
}

/** @brief Прочитать эталонную таблицу. */
static int
read_reference(const char *path)
{
    FILE *file = fopen(path, "rb");
    char  line[1024];

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_published_norms: не могу открыть %s\n", path);
        return 0;
    }
    if (fgets(line, sizeof line, file) != NULL)
    {
        /* заголовок */
    }
    while (fgets(line, sizeof line, file) != NULL)
    {
        char *fields[12];
        int   count;

        count = (int) strlen(line);
        while ((count > 0) && ((line[count - 1] == '\n') || (line[count - 1] == '\r')))
        {
            line[--count] = 0;
        }
        if (line[0] == 0)
        {
            continue;
        }
        split_fields(line, fields, 12);
        if (fields[0] == NULL || fields[1] == NULL || fields[2] == NULL || fields[3] == NULL
            || fields[4] == NULL)
        {
            continue;
        }
        if (g_row_count >= MAX_ROWS)
        {
            fprintf(stderr, "emit_eva_published_norms: слишком много строк в %s\n", path);
            fclose(file);
            return 0;
        }
        {
            row_t *row = &g_rows[g_row_count];

            snprintf(row->source, sizeof row->source, "%s", fields[0]);
            if (strcmp(fields[1], "rr") == 0)
            {
                row->indicator = IND_RR;
            }
            else if (strcmp(fields[1], "spo2") == 0)
            {
                row->indicator = IND_SPO2;
            }
            else
            {
                fprintf(stderr, "emit_eva_published_norms: неизвестный показатель %s\n", fields[1]);
                fclose(file);
                return 0;
            }
            row->age_min_months = (int) parse_num(fields[2]);
            row->age_max_months = (int) parse_num(fields[3]);
            if (strcmp(fields[4], "model") == 0)
            {
                row->is_model = 1;
            }
            else if (strcmp(fields[4], "band") == 0)
            {
                row->is_model = 0;
            }
            else
            {
                fprintf(stderr, "emit_eva_published_norms: неизвестный вид строки %s\n", fields[4]);
                fclose(file);
                return 0;
            }
            row->lower    = parse_num(fields[5]);
            row->upper    = parse_num(fields[6]);
            row->constant = parse_num(fields[7]);
            row->slope    = parse_num(fields[8]);
            row->see      = parse_num(fields[9]);
            if (fields[10] != NULL)
            {
                snprintf(row->note, sizeof row->note, "%s", fields[10]);
            }
            if (row->age_max_months <= row->age_min_months)
            {
                fprintf(stderr, "emit_eva_published_norms: пустой возрастной отрезок в строке %d\n",
                        g_row_count + 2);
                fclose(file);
                return 0;
            }
            if (row->is_model && (row->see <= 0.0))
            {
                fprintf(stderr, "emit_eva_published_norms: у модели нет разброса в строке %d\n",
                        g_row_count + 2);
                fclose(file);
                return 0;
            }
            ++g_row_count;
        }
    }
    fclose(file);
    return g_row_count > 0;
}

/** @brief Накрывает ли строка год жизни. */
static int
row_covers_year(const row_t *row, int year)
{
    const int year_begin = year * 12;
    const int year_end   = year_begin + 12;

    return (row->age_min_months < year_end) && (row->age_max_months > year_begin);
}

/** @brief Дописать источник строки в список источников полосы. */
static void
add_source(char *sources, size_t capacity, const char *source)
{
    const size_t used = strlen(sources);

    if (used == 0)
    {
        snprintf(sources, capacity, "%s", source);
        return;
    }
    if (strstr(sources, source) != NULL)
    {
        return;
    }
    snprintf(sources + used, capacity - used, "+%s", source);
}

/** @brief Границы строки: у модели - самый низкий её край. */
static void
row_bounds(const row_t *row, double *out_lower, double *out_upper)
{
    if (row->is_model)
    {
        const int    age_first = row->age_min_months / 12;
        const int    age_last  = (row->age_max_months - 1) / 12;
        const double first     = row->constant + row->slope * (double) age_first
                                 - SIGMA * row->see;
        const double last = row->constant + row->slope * (double) age_last - SIGMA * row->see;

        *out_lower = (first < last) ? first : last;
        *out_upper = (row->indicator == IND_SPO2) ? SPO2_TOP : row->upper;
        return;
    }
    *out_lower = row->lower;
    if (row->upper > 0.0)
    {
        *out_upper = row->upper;
    }
    else
    {
        *out_upper = (row->indicator == IND_SPO2) ? SPO2_TOP : 0.0;
    }
}

/** @brief Границы года по самой широкой из накрывающих его строк. */
static int
year_bounds(int indicator, int year, double *out_lower, double *out_upper, char *sources,
            size_t capacity)
{
    double lower = 0.0;
    double upper = 0.0;
    int    found = 0;

    for (int i = 0; i < g_row_count; ++i)
    {
        const row_t *row = &g_rows[i];
        double       row_lower = 0.0;
        double       row_upper = 0.0;

        if (row->indicator != indicator)
        {
            continue;
        }
        if (!row_covers_year(row, year))
        {
            continue;
        }
        row_bounds(row, &row_lower, &row_upper);
        if (!found)
        {
            lower = row_lower;
            upper = row_upper;
            found = 1;
        }
        else
        {
            if (row_lower < lower)
            {
                lower = row_lower;
            }
            if (row_upper > upper)
            {
                upper = row_upper;
            }
        }
        add_source(sources, capacity, row->source);
    }
    if (!found)
    {
        return 0;
    }
    *out_lower = lower;
    *out_upper = upper;
    return 1;
}

/** @brief Слить соседние годы с одинаковыми границами в полосы. */
static void
build_bands(void)
{
    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        band_t *bands = g_bands[indicator];
        int     count = 0;

        for (int year = 0; year <= MAX_AGE_YEARS; ++year)
        {
            double  lower = 0.0;
            double  upper = 0.0;
            char    sources[128];
            band_t *band;

            sources[0] = 0;
            if (!year_bounds(indicator, year, &lower, &upper, sources, sizeof sources))
            {
                continue;
            }
            if ((count > 0) && (bands[count - 1].lower == lower) && (bands[count - 1].upper == upper)
                && (bands[count - 1].age_max_years == (year - 1)))
            {
                bands[count - 1].age_max_years = year;
                add_source(bands[count - 1].sources, sizeof bands[count - 1].sources, sources);
                continue;
            }
            if (count >= MAX_BAND_COUNT)
            {
                fprintf(stderr, "emit_eva_published_norms: слишком много полос\n");
                g_band_count[indicator] = count;
                return;
            }
            band                = &bands[count++];
            band->age_min_years = year;
            band->age_max_years = year;
            band->lower         = lower;
            band->upper         = upper;
            snprintf(band->sources, sizeof band->sources, "%s", sources);
        }
        g_band_count[indicator] = count;
    }
}

/** @brief Есть ли строка, которая накрывает этот год. */
static int
year_covered(int indicator, int year)
{
    for (int i = 0; i < g_row_count; ++i)
    {
        if ((g_rows[i].indicator == indicator) && row_covers_year(&g_rows[i], year))
        {
            return 1;
        }
    }
    return 0;
}

/** @brief Напечатать домены показателя и пустые годы между ними. */
static void
print_domains(int indicator)
{
    int open = -1;

    printf("домен %s:\n", (indicator == IND_RR) ? "дыхание" : "насыщение");
    for (int year = 0; year <= MAX_AGE_YEARS; ++year)
    {
        if (year_covered(indicator, year))
        {
            if (open < 0)
            {
                open = year;
            }
        }
        else if (open >= 0)
        {
            printf("  %d-%d лет\n", open, year - 1);
            open = -1;
        }
    }
    if (open >= 0)
    {
        printf("  %d-%d лет\n", open, MAX_AGE_YEARS);
    }
}

/** @brief Сколько значений в файле данных должно быть на полосу. */
static int
max_band_count(void)
{
    int result = 0;

    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        if (g_band_count[indicator] > result)
        {
            result = g_band_count[indicator];
        }
    }
    return result;
}

/** @brief Записать таблицу полос в файл данных eva. */
static void
write_c(const char *path)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_published_norms: не могу записать %s\n", path);
        return;
    }
    fprintf(file,
            "/*\n"
            " * @file data.c\n"
            " * @brief Границы нормы из публикаций - сгенерировано.\n"
            " *\n"
            " * Этот слой закрывает те домены, где своего пула в eva нет. Взрослые\n"
            " * 18-64 лет (насыщение) и 18-78 лет (дыхание) берутся из измерений,\n"
            " * остальное - отсюда.\n"
            " *\n"
            " * ДЕТИ (0-17 лет):\n"
            " *   - дыхание - Fleming et al., Lancet 2011;377(9770):1011-1018,\n"
            " *     Web Table 4: 1-й и 99-й процентили частоты дыхания по 13\n"
            " *     возрастным полосам от рождения до 18 лет (69 исследований;\n"
            " *     3881 ребёнок). Измерения бодрствующих здоровых детей в покое -\n"
            " *     то же условие, что и дневная норма у взрослых;\n"
            " *   - насыщение - Crocker et al., Lancet Glob Health 2020\n"
            " *     (PMC7034060): 5-й процентиль SpO2 у здоровых детей младше двух\n"
            " *     лет (Индия, 1-919 м, уровень моря; 1570 детей). Числовых\n"
            " *     таблиц в статье нет, значения сняты с кривых, точность чтения\n"
            " *     0,5 %%; и Alahmadi et al., Saudi Med J 2025;46(4):358-363:\n"
            " *     973 ребёнка 0-18 лет, ниже 97 %% не было ни одного.\n"
            " *\n"
            " * 65 ЛЕТ И СТАРШЕ (насыщение):\n"
            " *   - Shapiro et al., npj Digital Medicine 2023;6:134: дневное SpO2\n"
            " *     33 080 человек, дневная модель по низковысотным: 97,65 -\n"
            " *     0,0322 * возраст, разброс SEE 1,14 %%. Граница полосы -\n"
            " *     среднее модели в самом старом году полосы минус два разброса:\n"
            " *     это примерно 2,5-й процентиль, то же правило, что и у взрослых\n"
            " *     18-64 лет (эмпирический 2,5-й процентиль 55 здоровых людей);\n"
            " *   - сверка: Crapo et al., Am J Respir Crit Care Med\n"
            " *     1999;160(5):1525-1531, артериальное насыщение здоровых\n"
            " *     некурящих (SaO2 = 97,66 - 0,0296 * возраст, SEE 0,85) даёт\n"
            " *     границы на 0,8-1,0 %% выше. Взят более осторожный вариант:\n"
            " *     измерение того же типа (пульсоксиметрия), и он сходится с нашей\n"
            " *     собственной нормой взрослых (модель даёт 96,966 %% при среднем\n"
            " *     возрасте 21,24 года, у 29 людей HealthRing среднее 96,996 %%).\n"
            " *\n"
            " * Полосы по годам жизни: год - это возрастной отрезок, а не точка, и\n"
            " * граница года накрывает всю норму внутри года целиком.\n"
            " *\n"
            " * Верхняя граница насыщения - единица, а не процентиль: выше 100 %%\n"
            " * насыщения не бывает, это предел шкалы.\n"
            " *\n"
            " * Границы опубликованные, а не измерены на пуле: своего пула детей и\n"
            " * людей старше 64 лет в eva нет, поэтому ложные срабатывания на\n"
            " * здоровых не считали. Когда пул появится (WAVES; Mwaniki;\n"
            " * Apple Heart & Movement Study), норма переедёт на данные, как у\n"
            " * взрослых 18-78 лет.\n"
            " *\n"
            " * Одно исключение: насыщение за первый год жизни (12-23 месяца).\n"
            " * Пул HAPIN есть, и опубликованная граница за этот год\n"
            " * противоречит измеренным детям (96,5 %% помечали бы 7,9 %% здоровых,\n"
            " * измеренные 96,0 %% - 2,1 %%), поэтому дневная норма отвечает\n"
            " * раньше опубликованной и берёт измеренную полосу. Сама опубликованная\n"
            " * граница здесь остаётся: это правда о публикации, и видно, чем она\n"
            " * заменена.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_published_norms проекта nn.\n"
            " */\n"
            "\n"
            "#include <eva/body/norm/published.h>\n"
            "\n");
    fprintf(file,
            "const lh_u8_t eva_body_norm_published_band_count[EVA_BODY_NORM_PUBLISHED_INDICATOR_COUNT] = {\n");
    fprintf(file, "    /* respiratory_rate */\n    %dU,\n", g_band_count[IND_RR]);
    fprintf(file, "    /* spo2 */\n    %dU,\n", g_band_count[IND_SPO2]);
    fprintf(file, "};\n\n");

    fprintf(file, "const lh_u16_t\n"
                  "    eva_body_norm_published_band_age_min[EVA_BODY_NORM_PUBLISHED_INDICATOR_COUNT]\n"
                  "                                         [EVA_BODY_NORM_PUBLISHED_MAX_BAND_COUNT] = {\n");
    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        fprintf(file, "    /* %s */\n", (indicator == IND_RR) ? "respiratory_rate" : "spo2");
        for (int band = 0; band < MAX_BAND_COUNT; ++band)
        {
            const int age_min =
                (band < g_band_count[indicator]) ? g_bands[indicator][band].age_min_years : 0;

            fprintf(file, "    %dU,\n", age_min);
        }
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const lh_u16_t\n"
                  "    eva_body_norm_published_band_age_max[EVA_BODY_NORM_PUBLISHED_INDICATOR_COUNT]\n"
                  "                                         [EVA_BODY_NORM_PUBLISHED_MAX_BAND_COUNT] = {\n");
    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        fprintf(file, "    /* %s */\n", (indicator == IND_RR) ? "respiratory_rate" : "spo2");
        for (int band = 0; band < MAX_BAND_COUNT; ++band)
        {
            const int age_max =
                (band < g_band_count[indicator]) ? g_bands[indicator][band].age_max_years : 0;

            fprintf(file, "    %dU,\n", age_max);
        }
    }
    fprintf(file, "};\n\n");

    fprintf(file, "const lh_float_t\n"
                  "    eva_body_norm_published_band_bounds[EVA_BODY_NORM_PUBLISHED_INDICATOR_COUNT]\n"
                  "                                         [EVA_BODY_NORM_PUBLISHED_MAX_BAND_COUNT][2] = {\n");
    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        const int precision = (indicator == IND_RR) ? 2 : 4;

        /* Скобки по показателю обязательны: без них компилятор трактует пару
         * границ как инициализатор первой полосы показателя, а остальные - как
         * лишние. */
        fprintf(file, "    /* %s */\n    {\n", (indicator == IND_RR) ? "respiratory_rate" : "spo2");
        for (int band = 0; band < MAX_BAND_COUNT; ++band)
        {
            double lower = 0.0;
            double upper = 0.0;

            if (band < g_band_count[indicator])
            {
                lower = g_bands[indicator][band].lower;
                upper = g_bands[indicator][band].upper;
                if (indicator == IND_SPO2)
                {
                    /* В eva насыщение - доля, в публикации - проценты. */
                    lower /= 100.0;
                    upper /= 100.0;
                }
            }
            fprintf(file, "        {%.*ff, %.*ff},\n", precision, lower, precision, upper);
        }
        fprintf(file, "    },\n");
    }
    fprintf(file, "};\n");
    fclose(file);
}

/** @brief Записать отчёт по полосам. */
static void
write_csv(const char *path)
{
    FILE *file = fopen(path, "wb");

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_published_norms: не могу записать %s\n", path);
        return;
    }
    fprintf(file, "indicator,unit,age_min_years,age_max_years,lower,upper,sources\n");
    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        for (int band = 0; band < g_band_count[indicator]; ++band)
        {
            const band_t *b = &g_bands[indicator][band];

            fprintf(file, "%s,%s,%d,%d,%.4f,%.4f,%s\n",
                    (indicator == IND_RR) ? "respiratory_rate" : "spo2",
                    (indicator == IND_RR) ? "breaths_per_min" : "percent", b->age_min_years,
                    b->age_max_years, b->lower, b->upper, b->sources);
        }
    }
    fclose(file);
}

int
main(int argc, char **argv)
{
    if (argc < 4)
    {
        fprintf(stderr, "usage: emit_eva_published_norms <reference.csv> <out.c> <out.csv>\n");
        return 1;
    }
    if (!read_reference(argv[1]))
    {
        return 1;
    }
    build_bands();
    if (max_band_count() > MAX_BAND_COUNT)
    {
        fprintf(stderr, "emit_eva_published_norms: полос больше %d\n", MAX_BAND_COUNT);
        return 1;
    }
    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        if (g_band_count[indicator] == 0)
        {
            fprintf(stderr, "emit_eva_published_norms: у показателя %d нет полос\n", indicator);
            return 1;
        }
    }

    printf("строк в эталонной таблице: %d\n", g_row_count);
    printf("полос дыхания: %d\n", g_band_count[IND_RR]);
    printf("полос насыщения: %d\n", g_band_count[IND_SPO2]);
    printf("максимум полос у показателя: %d\n", max_band_count());
    print_domains(IND_RR);
    print_domains(IND_SPO2);
    for (int indicator = 0; indicator < IND_COUNT; ++indicator)
    {
        for (int band = 0; band < g_band_count[indicator]; ++band)
        {
            const band_t *b = &g_bands[indicator][band];

            printf("  %-16s %3d-%3d лет: %8.2f .. %8.2f  [%s]\n",
                   (indicator == IND_RR) ? "respiratory_rate" : "spo2", b->age_min_years,
                   b->age_max_years, b->lower, b->upper, b->sources);
        }
    }
    write_c(argv[2]);
    write_csv(argv[3]);
    return 0;
}
