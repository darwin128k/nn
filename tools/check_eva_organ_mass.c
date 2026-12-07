/* check_eva_organ_mass.c - сверка опубликованных масс органов на VitalDB.
 *
 * usage: check_eva_organ_mass <vitaldb.csv> <bell2022.csv> <pbpk_equations.csv>
 *                             <report.txt> [cases.csv]
 *
 * Что проверяем.
 *
 * 1. Дерево против источника. Каждая строка bell2022.csv и pbpk_equations.csv
 *    должна совпасть с тем, что лежит в libeva.a, до последнего знака. Числа
 *    в дереве приходят из генератора, но генератор можно запустить на
 *    испорченном csv - сверка это ловит.
 *
 * 2. Модель на настоящих людях. 6388 случаев VitalDB (PhysioNet, CC BY 4.0):
 *    возраст, пол, рост, масса тела. Считаем, что модель выдаёт живому
 *    человеку, и смотрим:
 *      - покрытие: у кого значение есть, у кого нет;
 *      - распределение предсказанных масс;
 *      - связь предсказанной массы с массой тела: в статье Bell et al. она
 *        сильная для сердца, печени и селезёнки, слабая для лёгких и почек и
 *        нулевая для мозга. Это проверка того, что модель устроена так, как
 *        описано в источнике, а не только того, что числа совпали;
 *      - расхождение двух опубликованных источников на одном и том же
 *        человеке: таблицы вскрытий и уравнения по возрасту.
 *
 * Чего этот инструмент не делает: он не проверяет массу органов по
 * вскрытиям - таких данных в VitalDB нет. Он проверяет, что дерево eva
 * совпадает с источником и что модель ведёт себя на настоящих людях так,
 * как обещает источник.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <eva/body/organ/mass.h>
#include <eva/body/sex.h>

#define MAX_CASES 20000
#define ORGAN_COUNT 8
#define MAX_SOURCE_ROWS 256
#define MAX_LINE 4096
#define MAX_FIELD 64
#define SOURCE_WEIGHT_CATEGORIES 7
#define PERCENTILES 3
#define POUNDS_PER_KG 2.20462

static const char *const g_organ_names[ORGAN_COUNT] = {
    "brain", "heart", "lung_left", "lung_right", "liver", "kidney_left", "kidney_right", "spleen",
};

static const double g_weight_lb_upper[SOURCE_WEIGHT_CATEGORIES - 1] = {
    130.0, 150.0, 170.0, 190.0, 210.0, 230.0,
};

typedef struct vitaldb_case
{
    long long caseid;
    double    age;       /* возраст в годах с дробью, как в VitalDB */
    int       age_years; /* целые годы, как в eva */
    int       male;      /* 1 — мужской, 0 — женский */
    double    height;
    double    weight;
    double    bmi;
    int       icu_days;
    int       died;
} vitaldb_case_t;

typedef struct organ_stats
{
    double *mass;        /* предсказанная масса органа у взрослых, г */
    double *body;        /* масса тела человека, кг */
    double *rel;         /* (таблица - уравнение) / уравнения */
    double *child_mass;  /* масса органа у детей (уравнение), г */
    double *band_mass;   /* масса в полосе 41-50 лет, мужчины */
    double *band_body;   /* масса тела в полосе 41-50 лет, мужчины */
    int     n_mass;
    int     n_rel;
    int     n_child;
    int     n_band;
} organ_stats_t;

typedef struct source_row
{
    char   organ[MAX_FIELD];
    char   sex[MAX_FIELD];
    char   basis[MAX_FIELD];
    int    category;
    double percentiles[PERCENTILES];
} source_row_t;

typedef struct coefficient_row
{
    char   organ[MAX_FIELD];
    char   scope[MAX_FIELD];
    double values[5];
} coefficient_row_t;

static vitaldb_case_t g_cases[MAX_CASES];
static int             g_case_count;
static organ_stats_t   g_stats[ORGAN_COUNT];
static source_row_t    g_source[MAX_SOURCE_ROWS];
static int             g_source_count;
static coefficient_row_t g_coefficients[ORGAN_COUNT];
static int                g_coefficient_count;

static int split_line(char *line, char fields[][MAX_FIELD], int max_fields)
{
    int count = 0;
    char *cursor = line;

    while (count < max_fields)
    {
        char *comma = strchr(cursor, ',');
        char *value = cursor;

        if (comma != NULL)
        {
            *comma = '\0';
        }
        if (*value == '"')
        {
            size_t length = strlen(value);

            if (length >= 2U && value[length - 1U] == '"')
            {
                value[length - 1U] = '\0';
                ++value;
            }
        }
        {
            size_t length = strlen(value);

            if (length > MAX_FIELD - 1U)
            {
                length = MAX_FIELD - 1U;
            }
            memcpy(fields[count], value, length);
            fields[count][length] = '\0';
        }
        ++count;
        if (comma == NULL)
        {
            break;
        }
        cursor = comma + 1;
    }
    return count;
}

static void copy_field(char *destination, const char *source)
{
    size_t length = strlen(source);

    if (length > MAX_FIELD - 1U)
    {
        length = MAX_FIELD - 1U;
    }
    memcpy(destination, source, length);
    destination[length] = '\0';
}

static void trim_line(char *line)
{
    size_t length = strlen(line);

    while (length > 0U && (line[length - 1U] == '\n' || line[length - 1U] == '\r'))
    {
        --length;
    }
    line[length] = '\0';
}

static int parse_age(const char *text, double *age)
{
    if (text[0] == '>')
    {
        /* VitalDB так помечает людей старше 89 лет. */
        *age = 90.0;
        return 1;
    }
    if (text[0] == '\0')
    {
        return 0;
    }
    *age = atof(text);
    return 1;
}

static int read_vitaldb(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[MAX_LINE];
    char  fields[24][MAX_FIELD];
    int   line_number = 0;

    if (file == NULL)
    {
        fprintf(stderr, "ошибка: не открыт файл %s\n", path);
        return 1;
    }
    while (fgets(line, sizeof line, file) != NULL)
    {
        int count;
        vitaldb_case_t item;

        ++line_number;
        if (line_number == 1)
        {
            continue; /* заголовок */
        }
        trim_line(line);
        count = split_line(line, fields, 18);
        if (count < 17)
        {
            fprintf(stderr, "ошибка: в строке %d мало полей\n", line_number);
            fclose(file);
            return 1;
        }
        item.caseid = atoll(fields[0]);
        item.icu_days = atoi(fields[10]);
        item.died = atoi(fields[11]);
        if (!parse_age(fields[12], &item.age))
        {
            continue;
        }
        item.age_years = (int) floor(item.age + 0.5);
        if (item.age_years < 0)
        {
            item.age_years = 0;
        }
        if (strcmp(fields[13], "M") == 0)
        {
            item.male = 1;
        }
        else if (strcmp(fields[13], "F") == 0)
        {
            item.male = 0;
        }
        else
        {
            continue;
        }
        item.height = atof(fields[14]);
        item.weight = atof(fields[15]);
        item.bmi = atof(fields[16]);
        if (g_case_count >= MAX_CASES)
        {
            fprintf(stderr, "ошибка: больше %d случаев\n", MAX_CASES);
            fclose(file);
            return 1;
        }
        g_cases[g_case_count++] = item;
    }
    fclose(file);
    return 0;
}

static int read_source(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[MAX_LINE];
    char  fields[8][MAX_FIELD];
    int   line_number = 0;

    if (file == NULL)
    {
        fprintf(stderr, "ошибка: не открыт файл %s\n", path);
        return 1;
    }
    while (fgets(line, sizeof line, file) != NULL)
    {
        int count;

        ++line_number;
        if (line_number == 1)
        {
            continue;
        }
        trim_line(line);
        count = split_line(line, fields, 8);
        if (count != 8)
        {
            fprintf(stderr, "ошибка: в строке %d не восемь полей\n", line_number);
            fclose(file);
            return 1;
        }
        if (g_source_count >= MAX_SOURCE_ROWS)
        {
            fprintf(stderr, "ошибка: больше %d строк\n", MAX_SOURCE_ROWS);
            fclose(file);
            return 1;
        }
        copy_field(g_source[g_source_count].organ, fields[0]);
        copy_field(g_source[g_source_count].sex, fields[1]);
        copy_field(g_source[g_source_count].basis, fields[2]);
        g_source[g_source_count].category = atoi(fields[3]);
        g_source[g_source_count].percentiles[0] = atof(fields[5]);
        g_source[g_source_count].percentiles[1] = atof(fields[6]);
        g_source[g_source_count].percentiles[2] = atof(fields[7]);
        ++g_source_count;
    }
    fclose(file);
    return 0;
}

static int read_coefficients(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[MAX_LINE];
    char  fields[8][MAX_FIELD];
    int   line_number = 0;

    if (file == NULL)
    {
        fprintf(stderr, "ошибка: не открыт файл %s\n", path);
        return 1;
    }
    while (fgets(line, sizeof line, file) != NULL)
    {
        int count;
        int index;

        ++line_number;
        if (line_number == 1)
        {
            continue;
        }
        trim_line(line);
        count = split_line(line, fields, 7);
        if (count != 7)
        {
            fprintf(stderr, "ошибка: в строке %d не семь полей\n", line_number);
            fclose(file);
            return 1;
        }
        if (g_coefficient_count >= ORGAN_COUNT)
        {
            fprintf(stderr, "ошибка: больше %d уравнений\n", ORGAN_COUNT);
            fclose(file);
            return 1;
        }
        copy_field(g_coefficients[g_coefficient_count].organ, fields[0]);
        copy_field(g_coefficients[g_coefficient_count].scope, fields[6]);
        for (index = 0; index < 5; ++index)
        {
            g_coefficients[g_coefficient_count].values[index] = atof(fields[1 + index]);
        }
        ++g_coefficient_count;
    }
    fclose(file);
    return 0;
}

static int organ_index(const char *name)
{
    int index;

    for (index = 0; index < ORGAN_COUNT; ++index)
    {
        if (strcmp(name, g_organ_names[index]) == 0)
        {
            return index;
        }
    }
    return -1;
}

static int compare_double(const void *left, const void *right)
{
    const double a = *(const double *) left;
    const double b = *(const double *) right;

    if (a < b)
    {
        return -1;
    }
    if (a > b)
    {
        return 1;
    }
    return 0;
}

static double percentile(const double *sorted, int count, double part)
{
    double position;

    if (count <= 0)
    {
        return 0.0;
    }
    position = part * (double) (count - 1);
    {
        const int low = (int) floor(position);
        const int high = (int) ceil(position);
        const double fraction = position - (double) low;

        return sorted[low] + (sorted[high] - sorted[low]) * fraction;
    }
}

static double correlation(const double *x, const double *y, int count)
{
    double mean_x = 0.0;
    double mean_y = 0.0;
    double sum_xx = 0.0;
    double sum_yy = 0.0;
    double sum_xy = 0.0;
    int    index;

    if (count < 2)
    {
        return 0.0;
    }
    for (index = 0; index < count; ++index)
    {
        mean_x += x[index];
        mean_y += y[index];
    }
    mean_x /= (double) count;
    mean_y /= (double) count;
    for (index = 0; index < count; ++index)
    {
        const double dx = x[index] - mean_x;
        const double dy = y[index] - mean_y;

        sum_xx += dx * dx;
        sum_yy += dy * dy;
        sum_xy += dx * dy;
    }
    if (sum_xx <= 0.0 || sum_yy <= 0.0)
    {
        return 0.0;
    }
    return sum_xy / sqrt(sum_xx * sum_yy);
}

static int check_tree(void)
{
    int mismatches = 0;
    int index;

    for (index = 0; index < g_source_count; ++index)
    {
        const source_row_t *row = &g_source[index];
        const int organ = organ_index(row->organ);
        const int sex = (strcmp(row->sex, "male") == 0) ? 1 : 0;
        int       part;

        if (organ < 0)
        {
            fprintf(stderr, "ошибка: неизвестный орган %s\n", row->organ);
            ++mismatches;
            continue;
        }
        for (part = 0; part < PERCENTILES; ++part)
        {
            double in_tree;

            if (strcmp(row->basis, "age") == 0)
            {
                in_tree = eva_body_organ_mass_brain_by_age_g[sex][row->category][part];
            }
            else
            {
                in_tree = eva_body_organ_mass_by_weight_g[organ - 1][sex][row->category][part];
            }
            if (fabs(in_tree - row->percentiles[part]) > 0.05)
            {
                fprintf(stderr, "ошибка: %s %s категория %d, перцентиль %d: в дереве %.1f, "
                                "в источнике %.1f\n",
                        row->organ, row->sex, row->category, part, in_tree, row->percentiles[part]);
                ++mismatches;
            }
        }
    }
    return mismatches;
}

static int check_coefficients(void)
{
    int mismatches = 0;
    int index;

    for (index = 0; index < g_coefficient_count; ++index)
    {
        const coefficient_row_t *row = &g_coefficients[index];
        int                      kinds[2];
        int                      kind_count = 0;
        int                      kind;

        if (strcmp(row->organ, "lungs") == 0)
        {
            kinds[kind_count++] = eva_body_organ_mass_kind_lung_left;
            kinds[kind_count++] = eva_body_organ_mass_kind_lung_right;
        }
        else if (strcmp(row->organ, "kidneys") == 0)
        {
            kinds[kind_count++] = eva_body_organ_mass_kind_kidney_left;
            kinds[kind_count++] = eva_body_organ_mass_kind_kidney_right;
        }
        else
        {
            const int organ = organ_index(row->organ);

            if (organ < 0)
            {
                fprintf(stderr, "ошибка: неизвестный орган %s\n", row->organ);
                ++mismatches;
                continue;
            }
            kinds[kind_count++] = organ;
        }
        for (kind = 0; kind < kind_count; ++kind)
        {
            int coefficient;

            for (coefficient = 0; coefficient < 5; ++coefficient)
            {
                const double in_tree =
                    eva_body_organ_mass_equation_coefficients[kinds[kind]][coefficient];

                if (fabs(in_tree - row->values[coefficient]) > 0.0001)
                {
                    fprintf(stderr,
                            "ошибка: %s, коэффициент %d: в дереве %g, в источнике %g\n", row->organ,
                            coefficient, in_tree, row->values[coefficient]);
                    ++mismatches;
                }
            }
        }
    }
    return mismatches;
}

static int weight_category(double weight_kg)
{
    const double pounds = weight_kg * POUNDS_PER_KG;
    int          category = 0;

    while (category < SOURCE_WEIGHT_CATEGORIES - 1 && pounds > g_weight_lb_upper[category])
    {
        ++category;
    }
    return category;
}

static void collect(void)
{
    int index;
    int organ;

    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        g_stats[organ].mass = (double *) calloc(MAX_CASES, sizeof(double));
        g_stats[organ].body = (double *) calloc(MAX_CASES, sizeof(double));
        g_stats[organ].rel = (double *) calloc(MAX_CASES, sizeof(double));
        g_stats[organ].child_mass = (double *) calloc(MAX_CASES, sizeof(double));
        g_stats[organ].band_mass = (double *) calloc(MAX_CASES, sizeof(double));
        g_stats[organ].band_body = (double *) calloc(MAX_CASES, sizeof(double));
        g_stats[organ].n_mass = 0;
        g_stats[organ].n_rel = 0;
        g_stats[organ].n_child = 0;
        g_stats[organ].n_band = 0;
    }

    for (index = 0; index < g_case_count; ++index)
    {
        const vitaldb_case_t *item = &g_cases[index];
        const eva_body_sex_t   sex = item->male ? eva_body_sex_male : eva_body_sex_female;

        for (organ = 0; organ < ORGAN_COUNT; ++organ)
        {
            const lh_float_t table = eva_body_organ_mass_get(
                (eva_body_organ_mass_kind_t) organ, sex, (lh_u16_t) item->age_years,
                (lh_float_t) item->weight);
            const lh_float_t equation = eva_body_organ_mass_model_get(
                eva_body_organ_mass_model_equation, (eva_body_organ_mass_kind_t) organ, sex,
                (lh_u16_t) item->age_years, (lh_float_t) item->weight);

            if (item->age_years < 18)
            {
                /* У детей и младенцев таблицы нет: значение из уравнений. */
                if (table > 0.0f)
                {
                    g_stats[organ].child_mass[g_stats[organ].n_child] = table;
                    ++g_stats[organ].n_child;
                }
                continue;
            }
            if (table > 0.0f)
            {
                g_stats[organ].mass[g_stats[organ].n_mass] = table;
                g_stats[organ].body[g_stats[organ].n_mass] = item->weight;
                ++g_stats[organ].n_mass;
            }
            if (table > 0.0f && equation > 0.0f)
            {
                g_stats[organ].rel[g_stats[organ].n_rel] =
                    ((double) table - (double) equation) / (double) equation;
                ++g_stats[organ].n_rel;
            }
            /* Полоса 41-50 лет: возраст внутри полосы не меняет модель, поэтому
             * связь массы органа с массой тела здесь не спутана с возрастом. */
            if (item->male && item->age_years >= 41 && item->age_years <= 50 && table > 0.0f)
            {
                g_stats[organ].band_mass[g_stats[organ].n_band] = table;
                g_stats[organ].band_body[g_stats[organ].n_band] = item->weight;
                ++g_stats[organ].n_band;
            }
        }
    }
}

static void write_cases(const char *path)
{
    FILE *out = fopen(path, "w");
    int   index;
    int   organ;

    if (out == NULL)
    {
        fprintf(stderr, "ошибка: не открыт файл на запись %s\n", path);
        return;
    }
    fprintf(out, "caseid,age,age_years,sex,height,weight,bmi");
    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        fprintf(out, ",%s_g", g_organ_names[organ]);
    }
    fprintf(out, "\n");
    for (index = 0; index < g_case_count; ++index)
    {
        const vitaldb_case_t *item = &g_cases[index];
        const eva_body_sex_t   sex = item->male ? eva_body_sex_male : eva_body_sex_female;

        fprintf(out, "%lld,%.1f,%d,%s,%.1f,%.1f,%.1f", item->caseid, item->age, item->age_years,
                item->male ? "M" : "F", item->height, item->weight, item->bmi);
        for (organ = 0; organ < ORGAN_COUNT; ++organ)
        {
            const lh_float_t mass = eva_body_organ_mass_get(
                (eva_body_organ_mass_kind_t) organ, sex, (lh_u16_t) item->age_years,
                (lh_float_t) item->weight);

            fprintf(out, ",%.1f", mass);
        }
        fprintf(out, "\n");
    }
    fclose(out);
}

static void write_report(const char *path, int tree_mismatches, int coefficient_mismatches)
{
    FILE *out = fopen(path, "w");
    int   index;
    int   organ;
    int   adults = 0;
    int   children = 0;
    int   infants = 0;
    int   categories[SOURCE_WEIGHT_CATEGORIES];
    int   inside_band = 0;
    int   band_total = 0;

    if (out == NULL)
    {
        fprintf(stderr, "ошибка: не открыт файл на запись %s\n", path);
        return;
    }
    for (index = 0; index < SOURCE_WEIGHT_CATEGORIES; ++index)
    {
        categories[index] = 0;
    }

    fprintf(out, "Массы органов: опубликованные таблицы и уравнения на случаях VitalDB\n");
    fprintf(out, "=============================================================\n\n");
    fprintf(out, "случаев VitalDB: %d\n", g_case_count);

    for (index = 0; index < g_case_count; ++index)
    {
        const vitaldb_case_t *item = &g_cases[index];
        int                    category;

        if (item->age_years >= 18)
        {
            ++adults;
            category = weight_category(item->weight);
            if (category >= 0 && category < SOURCE_WEIGHT_CATEGORIES)
            {
                ++categories[category];
            }
        }
        else if (item->age_years >= 1)
        {
            ++children;
        }
        else
        {
            ++infants;
        }
    }
    fprintf(out, "из них взрослых (18+): %d, детей (1-17): %d, младенцев (<1): %d\n", adults,
            children, infants);

    fprintf(out, "\nРаспределение взрослых по опубликованным категориям массы тела:\n");
    for (index = 0; index < SOURCE_WEIGHT_CATEGORIES; ++index)
    {
        fprintf(out, "  категория %d: %d\n", index, categories[index]);
    }

    fprintf(out, "\nПредсказанные массы у взрослых на настоящих пациентах (граммы):\n");
    fprintf(out, "%-13s %6s %8s %8s %8s %8s %8s %7s %8s\n", "орган", "n", "мин", "p25", "медиана",
            "p75", "макс", "r(вес)", "r(41-50)");
    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        organ_stats_t *stats = &g_stats[organ];
        static double  sorted[MAX_CASES];
        double        r;
        double        r_band;

        if (stats->n_mass <= 0)
        {
            fprintf(out, "%-13s %6d  (значений нет)\n", g_organ_names[organ], stats->n_mass);
            continue;
        }
        memcpy(sorted, stats->mass, (size_t) stats->n_mass * sizeof(double));
        qsort(sorted, (size_t) stats->n_mass, sizeof(double), compare_double);
        r = correlation(stats->mass, stats->body, stats->n_mass);
        r_band = correlation(stats->band_mass, stats->band_body, stats->n_band);
        fprintf(out, "%-13s %6d %8.1f %8.1f %8.1f %8.1f %8.1f %7.3f %8.3f\n",
                g_organ_names[organ], stats->n_mass, sorted[0],
                percentile(sorted, stats->n_mass, 0.25), percentile(sorted, stats->n_mass, 0.5),
                percentile(sorted, stats->n_mass, 0.75), sorted[stats->n_mass - 1], r, r_band);
    }
    fprintf(out, "r(вес) - связь предсказанной массы с массой тела по всем взрослым;\n");
    fprintf(out, "r(41-50) - то же внутри полосы 41-50 лет у мужчин: внутри полосы возраст\n");
    fprintf(out, "модель не меняет, поэтому связь не спутана с возрастом. У мозга её быть не\n");
    fprintf(out, "должно: в источнике масса мозга от массы тела не зависит.\n");

    fprintf(out, "\nПредсказанные массы у детей (граммы, по уравнениям):\n");
    fprintf(out, "%-13s %6s %8s %8s %8s\n", "орган", "n", "мин", "медиана", "макс");
    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        organ_stats_t *stats = &g_stats[organ];
        static double  sorted[MAX_CASES];

        if (stats->n_child <= 0)
        {
            continue;
        }
        memcpy(sorted, stats->child_mass, (size_t) stats->n_child * sizeof(double));
        qsort(sorted, (size_t) stats->n_child, sizeof(double), compare_double);
        fprintf(out, "%-13s %6d %8.1f %8.1f %8.1f\n", g_organ_names[organ], stats->n_child,
                sorted[0], percentile(sorted, stats->n_child, 0.5), sorted[stats->n_child - 1]);
    }

    fprintf(out, "\nРасхождение двух опубликованных источников на одном человеке,\n");
    fprintf(out, "(таблицы вскрытий - уравнения по возрасту) / уравнения, %%:\n");
    fprintf(out, "%-13s %6s %10s %10s %10s\n", "орган", "n", "p25", "медиана", "p75");
    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        organ_stats_t *stats = &g_stats[organ];
        static double  sorted[MAX_CASES];

        if (stats->n_rel <= 0)
        {
            continue;
        }
        memcpy(sorted, stats->rel, (size_t) stats->n_rel * sizeof(double));
        qsort(sorted, (size_t) stats->n_rel, sizeof(double), compare_double);
        fprintf(out, "%-13s %6d %9.1f%% %9.1f%% %9.1f%%\n", g_organ_names[organ], stats->n_rel,
                percentile(sorted, stats->n_rel, 0.25) * 100.0,
                percentile(sorted, stats->n_rel, 0.5) * 100.0,
                percentile(sorted, stats->n_rel, 0.75) * 100.0);
    }

    fprintf(out, "\nСкачок на границе 18 лет: один и тот же человек (мужчина, 80 кг).\n");
    fprintf(out, "Уравнение в 17 лет против таблицы в 18 лет:\n");
    fprintf(out, "%-13s %10s %10s %9s\n", "орган", "уравнение", "таблица", "скачок");
    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        const lh_float_t at_17 = eva_body_organ_mass_model_get(
            eva_body_organ_mass_model_equation, (eva_body_organ_mass_kind_t) organ,
            eva_body_sex_male, 17U, 80.0f);
        const lh_float_t at_18 = eva_body_organ_mass_get((eva_body_organ_mass_kind_t) organ,
                                                          eva_body_sex_male, 18U, 80.0f);
        double           jump;

        if (at_17 <= 0.0f || at_18 <= 0.0f)
        {
            continue;
        }
        jump = ((double) at_18 - (double) at_17) / (double) at_17 * 100.0;
        fprintf(out, "%-13s %10.1f %10.1f %8.1f%%\n", g_organ_names[organ], at_17, at_18, jump);
    }

    fprintf(out, "\nПроверка дерева против источника:\n");
    fprintf(out, "  строк в bell2022.csv: %d, расхождений: %d\n", g_source_count, tree_mismatches);
    fprintf(out, "  уравнений в pbpk_equations.csv: %d, расхождений: %d\n", g_coefficient_count,
            coefficient_mismatches);

    fprintf(out, "\nМодель даёт опубликованную медиану и лежит в опубликованной полосе:\n");
    for (index = 0; index < g_case_count; ++index)
    {
        const vitaldb_case_t *item = &g_cases[index];
        const eva_body_sex_t   sex = item->male ? eva_body_sex_male : eva_body_sex_female;

        if (item->age_years < 18)
        {
            continue;
        }
        for (organ = 0; organ < ORGAN_COUNT; ++organ)
        {
            eva_body_organ_mass_band_t band;
            const lh_float_t mass = eva_body_organ_mass_get(
                (eva_body_organ_mass_kind_t) organ, sex, (lh_u16_t) item->age_years,
                (lh_float_t) item->weight);

            if (mass <= 0.0f)
            {
                continue;
            }
            if (!eva_body_organ_mass_band_get((eva_body_organ_mass_kind_t) organ, sex,
                                              (lh_u16_t) item->age_years,
                                              (lh_float_t) item->weight, &band))
            {
                continue;
            }
            ++band_total;
            if (mass >= band.p25_g && mass <= band.p75_g && fabs(mass - band.p50_g) < 0.001)
            {
                ++inside_band;
            }
        }
    }
    fprintf(out, "  значений у взрослых: %d, из них в опубликованной полосе: %d\n", band_total,
            inside_band);
    fclose(out);
}

int main(int argc, char **argv)
{
    int tree_mismatches;
    int coefficient_mismatches;

    if (argc < 5 || argc > 6)
    {
        fprintf(stderr, "usage: check_eva_organ_mass <vitaldb.csv> <bell2022.csv> "
                        "<pbpk_equations.csv> <report.txt> [cases.csv]\n");
        return 2;
    }
    if (read_vitaldb(argv[1]) != 0)
    {
        return 1;
    }
    if (read_source(argv[2]) != 0)
    {
        return 1;
    }
    if (read_coefficients(argv[3]) != 0)
    {
        return 1;
    }
    tree_mismatches = check_tree();
    coefficient_mismatches = check_coefficients();
    collect();
    write_report(argv[4], tree_mismatches, coefficient_mismatches);
    if (argc == 6)
    {
        write_cases(argv[5]);
    }
    printf("случаев: %d\n", g_case_count);
    printf("расхождений с источником: %d\n", tree_mismatches + coefficient_mismatches);
    return (tree_mismatches + coefficient_mismatches) == 0 ? 0 : 1;
}
