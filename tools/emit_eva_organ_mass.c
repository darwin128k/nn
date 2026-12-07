/* emit_eva_organ_mass.c - генератор опубликованных значений массы органов.
 *
 * usage: emit_eva_organ_mass <bell2022.csv> <pbpk_equations.csv> <out.c>
 *
 * На входе:
 *   1. bell2022.csv - опубликованные полосы (Bell et al. 2022): орган, пол,
 *      основание (weight или age), номер и подпись категории, 25-й, 50-й и
 *      75-й перцентили в граммах.
 *   2. pbpk_equations.csv - коэффициенты уравнений массы по возрасту
 *      (Pharmaceutics 2023;15(10):2467, Table 1): орган, c0..c4, одна масса
 *      или масса пары.
 *
 * На выходе - файл с данными для дерева eva (src/eva/body/organ/mass_data.c).
 * Числа в дерево идут только отсюда: руками они не пишутся.
 *
 * Проверка: nn/tools/check_eva_organ_mass.c читает те же csv и требует, чтобы
 * дерево совпадало с источником в точности.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ORGAN_COUNT 8
#define WEIGHT_ORGAN_COUNT 7
#define WEIGHT_CATEGORY_COUNT 7
#define AGE_CATEGORY_COUNT 6
#define SEX_COUNT 2
#define PERCENTILE_COUNT 3
#define COEFFICIENT_COUNT 5

#define KIND_BRAIN 0
#define KIND_HEART 1
#define KIND_LUNG_LEFT 2
#define KIND_LUNG_RIGHT 3
#define KIND_LIVER 4
#define KIND_KIDNEY_LEFT 5
#define KIND_KIDNEY_RIGHT 6
#define KIND_SPLEEN 7

#define MAX_LINE 1024
#define MAX_FIELD 64

static const char *const g_organ_names[ORGAN_COUNT] = {
    "brain", "heart", "lung_left", "lung_right", "liver", "kidney_left", "kidney_right", "spleen",
};

static const char *const g_weight_labels[WEIGHT_CATEGORY_COUNT] = {
    "130<", "131-150", "151-170", "171-190", "191-210", "211-230", "231+",
};

static const char *const g_age_labels[AGE_CATEGORY_COUNT] = {
    "18-30", "31-40", "41-50", "51-60", "61-70", "71+",
};

static double g_by_weight[WEIGHT_ORGAN_COUNT][SEX_COUNT][WEIGHT_CATEGORY_COUNT][PERCENTILE_COUNT];
static double g_brain_by_age[SEX_COUNT][AGE_CATEGORY_COUNT][PERCENTILE_COUNT];
static double g_coefficients[ORGAN_COUNT][COEFFICIENT_COUNT];
static int    g_by_weight_filled[WEIGHT_ORGAN_COUNT][SEX_COUNT][WEIGHT_CATEGORY_COUNT];
static int    g_brain_filled[SEX_COUNT][AGE_CATEGORY_COUNT];
static int    g_coefficient_filled[ORGAN_COUNT];

static void trim_line(char *line)
{
    size_t length = strlen(line);

    while (length > 0U && (line[length - 1U] == '\n' || line[length - 1U] == '\r'))
    {
        --length;
    }
    line[length] = '\0';
}

static int split_line(char *line, char fields[][MAX_FIELD], int max_fields)
{
    int count = 0;
    char *cursor = line;

    while (count < max_fields)
    {
        char *comma = strchr(cursor, ',');

        if (comma != NULL)
        {
            *comma = '\0';
        }
        {
            size_t length = strlen(cursor);

            if (length > MAX_FIELD - 1U)
            {
                length = MAX_FIELD - 1U;
            }
            memcpy(fields[count], cursor, length);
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

static int sex_index(const char *name)
{
    if (strcmp(name, "female") == 0)
    {
        return 0;
    }
    if (strcmp(name, "male") == 0)
    {
        return 1;
    }
    return -1;
}

static int fail(const char *message, const char *detail)
{
    fprintf(stderr, "ошибка: %s (%s)\n", message, detail);
    return 1;
}

static int read_bands(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[MAX_LINE];
    char  fields[8][MAX_FIELD];
    int   line_number = 0;

    if (file == NULL)
    {
        return fail("не открыт файл", path);
    }
    while (fgets(line, sizeof line, file) != NULL)
    {
        int count;
        int organ;
        int sex;
        int category;
        int basis;
        double p25;
        double p50;
        double p75;

        ++line_number;
        if (line_number == 1)
        {
            continue; /* заголовок */
        }
        if (strchr(line, '\n') == NULL && !feof(file))
        {
            fclose(file);
            return fail("строка длиннее буфера", path);
        }
        trim_line(line);
        count = split_line(line, fields, 8);
        if (count != 8)
        {
            fclose(file);
            return fail("в строке не восемь полей", path);
        }
        organ = organ_index(fields[0]);
        sex = sex_index(fields[1]);
        category = atoi(fields[3]);
        p25 = atof(fields[5]);
        p50 = atof(fields[6]);
        p75 = atof(fields[7]);
        if (organ < 0)
        {
            fclose(file);
            return fail("неизвестный орган", fields[0]);
        }
        if (sex < 0)
        {
            fclose(file);
            return fail("неизвестный пол", fields[1]);
        }
        if (!(p25 > 0.0 && p50 >= p25 && p75 >= p50))
        {
            fclose(file);
            return fail("полоса не упорядочена", fields[0]);
        }

        if (strcmp(fields[2], "weight") == 0)
        {
            basis = 0;
            if (organ == KIND_BRAIN)
            {
                fclose(file);
                return fail("у мозга основание - возраст", fields[0]);
            }
            if (category < 0 || category >= WEIGHT_CATEGORY_COUNT)
            {
                fclose(file);
                return fail("номер категории вне диапазона", fields[3]);
            }
            if (strcmp(fields[4], g_weight_labels[category]) != 0)
            {
                fclose(file);
                return fail("подпись категории не совпадает с номером", fields[4]);
            }
            if (g_by_weight_filled[organ - 1][sex][category])
            {
                fclose(file);
                return fail("строка повторяется", fields[0]);
            }
            g_by_weight[organ - 1][sex][category][0] = p25;
            g_by_weight[organ - 1][sex][category][1] = p50;
            g_by_weight[organ - 1][sex][category][2] = p75;
            g_by_weight_filled[organ - 1][sex][category] = 1;
        }
        else if (strcmp(fields[2], "age") == 0)
        {
            basis = 1;
            if (organ != KIND_BRAIN)
            {
                fclose(file);
                return fail("возрастное основание есть только у мозга", fields[0]);
            }
            if (category < 0 || category >= AGE_CATEGORY_COUNT)
            {
                fclose(file);
                return fail("номер категории вне диапазона", fields[3]);
            }
            if (strcmp(fields[4], g_age_labels[category]) != 0)
            {
                fclose(file);
                return fail("подпись категории не совпадает с номером", fields[4]);
            }
            if (g_brain_filled[sex][category])
            {
                fclose(file);
                return fail("строка повторяется", fields[0]);
            }
            g_brain_by_age[sex][category][0] = p25;
            g_brain_by_age[sex][category][1] = p50;
            g_brain_by_age[sex][category][2] = p75;
            g_brain_filled[sex][category] = 1;
        }
        else
        {
            fclose(file);
            return fail("неизвестное основание", fields[2]);
        }
        (void)basis;
    }
    fclose(file);
    return 0;
}

static int read_equations(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[MAX_LINE];
    char  fields[8][MAX_FIELD];
    int   line_number = 0;

    if (file == NULL)
    {
        return fail("не открыт файл", path);
    }
    while (fgets(line, sizeof line, file) != NULL)
    {
        int   count;
        int   coefficient;
        int   targets[2];
        int   target_count;
        double value[COEFFICIENT_COUNT];

        ++line_number;
        if (line_number == 1)
        {
            continue; /* заголовок */
        }
        trim_line(line);
        count = split_line(line, fields, 7);
        if (count != 7)
        {
            fclose(file);
            return fail("в строке не семь полей", path);
        }
        for (coefficient = 0; coefficient < COEFFICIENT_COUNT; ++coefficient)
        {
            value[coefficient] = atof(fields[1 + coefficient]);
        }
        target_count = 0;
        if (strcmp(fields[0], "lungs") == 0)
        {
            targets[target_count++] = KIND_LUNG_LEFT;
            targets[target_count++] = KIND_LUNG_RIGHT;
        }
        else if (strcmp(fields[0], "kidneys") == 0)
        {
            targets[target_count++] = KIND_KIDNEY_LEFT;
            targets[target_count++] = KIND_KIDNEY_RIGHT;
        }
        else
        {
            const int organ = organ_index(fields[0]);

            if (organ < 0)
            {
                fclose(file);
                return fail("неизвестный орган", fields[0]);
            }
            targets[target_count++] = organ;
        }
        if (strcmp(fields[6], "one") != 0 && strcmp(fields[6], "pair") != 0)
        {
            fclose(file);
            return fail("неизвестная область уравнения", fields[6]);
        }
        for (coefficient = 0; coefficient < target_count; ++coefficient)
        {
            const int organ = targets[coefficient];

            if (g_coefficient_filled[organ])
            {
                fclose(file);
                return fail("уравнение повторяется", fields[0]);
            }
            for (int index = 0; index < COEFFICIENT_COUNT; ++index)
            {
                g_coefficients[organ][index] = value[index];
            }
            g_coefficient_filled[organ] = 1;
        }
    }
    fclose(file);
    return 0;
}

static int check_complete(void)
{
    int organ;
    int sex;
    int category;

    for (organ = 0; organ < WEIGHT_ORGAN_COUNT; ++organ)
    {
        for (sex = 0; sex < SEX_COUNT; ++sex)
        {
            for (category = 0; category < WEIGHT_CATEGORY_COUNT; ++category)
            {
                if (!g_by_weight_filled[organ][sex][category])
                {
                    return fail("нет строки по массе тела", g_organ_names[organ + 1]);
                }
            }
        }
    }
    for (sex = 0; sex < SEX_COUNT; ++sex)
    {
        for (category = 0; category < AGE_CATEGORY_COUNT; ++category)
        {
            if (!g_brain_filled[sex][category])
            {
                return fail("нет строки по возрасту для мозга", g_organ_names[KIND_BRAIN]);
            }
        }
    }
    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        if (!g_coefficient_filled[organ])
        {
            return fail("нет уравнения", g_organ_names[organ]);
        }
    }
    return 0;
}

static void write_percentile(FILE *out, double value)
{
    fprintf(out, "%.1ff", value);
}

static int write_output(const char *path)
{
    /* Двоичный режим: в дереве eva переводы строк LF, а fprintf в текстовом
     * режиме на Windows пишет CRLF. */
    FILE *out = fopen(path, "wb");
    int   organ;
    int   sex;
    int   category;
    int   percentile;
    int   coefficient;

    if (out == NULL)
    {
        return fail("не открыт файл на запись", path);
    }
    fprintf(out, "/*\n");
    fprintf(out, " * @file mass_data.c\n");
    fprintf(out, " * @brief Опубликованные значения массы органов - сгенерировано.\n");
    fprintf(out, " *\n");
    fprintf(out, " * Файл создан генератором nn/tools/emit_eva_organ_mass.c из\n");
    fprintf(out, " * nn/data/organ_mass/bell2022.csv и nn/data/organ_mass/pbpk_equations.csv.\n");
    fprintf(out, " * Руками не правится: числа проверяются инструментом\n");
    fprintf(out, " * nn/tools/check_eva_organ_mass.c.\n");
    fprintf(out, " *\n");
    fprintf(out, " * Таблицы: Bell MD, Long T, Roden AC, Cooper FI, Sanchez H, Trower C,\n");
    fprintf(out, " * Martinez C, Hooper JE; Autopsy Committee of the College of American\n");
    fprintf(out, " * Pathologists. Updating Normal Organ Weights Using a Large Current Sample\n");
    fprintf(out, " * Database. Arch Pathol Lab Med. 2022;146(12):1486-1495.\n");
    fprintf(out, " * doi:10.5858/arpa.2021-0287-OA. PMID 35344994.\n");
    fprintf(out, " *\n");
    fprintf(out, " * Уравнения: Shenkoya B, Yellepedi V, Katz JM, Gopalakrishnan M.\n");
    fprintf(out, " * Predicting Maternal and Infant Tetrahydrocannabinol Exposure in\n");
    fprintf(out, " * Lactating Cannabis Users: A Physiologically Based Pharmacokinetic\n");
    fprintf(out, " * Modeling Approach. Pharmaceutics. 2023;15(10):2467.\n");
    fprintf(out, " * doi:10.3390/pharmaceutics15102467. Table 1.\n");
    fprintf(out, " */\n\n");
    fprintf(out, "#include <eva/body/organ/mass.h>\n\n");

    fprintf(out, "const lh_float_t\n");
    fprintf(out, "    eva_body_organ_mass_by_weight_g");
    fprintf(out, "[EVA_BODY_ORGAN_MASS_ORGAN_BY_WEIGHT_COUNT][2]\n");
    fprintf(out, "                                  [EVA_BODY_ORGAN_MASS_WEIGHT_CATEGORY_COUNT]\n");
    fprintf(out, "                                  [EVA_BODY_ORGAN_MASS_PERCENTILE_COUNT] = {\n");
    for (organ = 0; organ < WEIGHT_ORGAN_COUNT; ++organ)
    {
        fprintf(out, "    /* %s */\n", g_organ_names[organ + 1]);
        fprintf(out, "    {\n");
        for (sex = 0; sex < SEX_COUNT; ++sex)
        {
            fprintf(out, "        /* %s */\n", sex == 0 ? "female" : "male");
            fprintf(out, "        {\n");
            for (category = 0; category < WEIGHT_CATEGORY_COUNT; ++category)
            {
                fprintf(out, "            {");
                for (percentile = 0; percentile < PERCENTILE_COUNT; ++percentile)
                {
                    if (percentile > 0)
                    {
                        fprintf(out, ", ");
                    }
                    write_percentile(out, g_by_weight[organ][sex][category][percentile]);
                }
                fprintf(out, "},\n");
            }
            fprintf(out, "        },\n");
        }
        fprintf(out, "    },\n");
    }
    fprintf(out, "};\n\n");

    fprintf(out, "const lh_float_t\n");
    fprintf(out, "    eva_body_organ_mass_brain_by_age_g");
    fprintf(out, "[2][EVA_BODY_ORGAN_MASS_AGE_CATEGORY_COUNT]\n");
    fprintf(out, "                                     [EVA_BODY_ORGAN_MASS_PERCENTILE_COUNT] = {\n");
    for (sex = 0; sex < SEX_COUNT; ++sex)
    {
        fprintf(out, "    /* %s */\n", sex == 0 ? "female" : "male");
        fprintf(out, "    {\n");
        for (category = 0; category < AGE_CATEGORY_COUNT; ++category)
        {
            fprintf(out, "        {");
            for (percentile = 0; percentile < PERCENTILE_COUNT; ++percentile)
            {
                if (percentile > 0)
                {
                    fprintf(out, ", ");
                }
                write_percentile(out, g_brain_by_age[sex][category][percentile]);
            }
            fprintf(out, "},\n");
        }
        fprintf(out, "    },\n");
    }
    fprintf(out, "};\n\n");

    fprintf(out, "const lh_float_t\n");
    fprintf(out, "    eva_body_organ_mass_equation_coefficients");
    fprintf(out, "[eva_body_organ_mass_kind_count]\n");
    fprintf(out, "                                               ");
    fprintf(out, "[EVA_BODY_ORGAN_MASS_COEFFICIENT_COUNT] = {\n");
    for (organ = 0; organ < ORGAN_COUNT; ++organ)
    {
        fprintf(out, "    /* %s */\n", g_organ_names[organ]);
        fprintf(out, "    {");
        for (coefficient = 0; coefficient < COEFFICIENT_COUNT; ++coefficient)
        {
            if (coefficient > 0)
            {
                fprintf(out, ", ");
            }
            fprintf(out, "%.6g", g_coefficients[organ][coefficient]);
        }
        fprintf(out, "},\n");
    }
    fprintf(out, "};\n");
    fclose(out);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 4)
    {
        fprintf(stderr, "usage: emit_eva_organ_mass <bell2022.csv> <pbpk_equations.csv> <out.c>\n");
        return 2;
    }
    if (read_bands(argv[1]) != 0)
    {
        return 1;
    }
    if (read_equations(argv[2]) != 0)
    {
        return 1;
    }
    if (check_complete() != 0)
    {
        return 1;
    }
    if (write_output(argv[3]) != 0)
    {
        return 1;
    }
    printf("записано: %s\n", argv[3]);
    return 0;
}
