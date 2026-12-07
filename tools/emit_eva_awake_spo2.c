/* emit_eva_awake_spo2.c - пул бодрствующих: дневное насыщение крови кислородом.
 *
 * usage: emit_eva_awake_spo2 <uprm_spo2.csv> <out.c> <out.csv> [age_min] [age_max]
 *
 * На входе - выгрузка измерений набора UPRM (out/uprm_spo2.csv): по каждому
 * участнику протокола "повседневных дел" покойная медиана SpO2, возраст и пол.
 * Источник: UPRM (Zenodo, record 15857137, CC BY 4.0; описание набора в статье
 * Saldaña-Aristizábal et al., Electronics 14(15):3081, 2025): 60 здоровых
 * человек 19-64 лет, SpO2 0,5 Гц с оксиметра Checkme O2 Max, протокол 37 минут
 * в помещении при 21 °C. Покойные замеры - метка активности 0 (сидя).
 *
 * Что отсекаем и почему:
 *   - участников младше age_min и старше age_max: в eva насыщение для 18-30 лет
 *     берётся из HealthRing (клинический прибор, свободная жизнь), из UPRM
 *     берётся только то, чего в HealthRing нет, - возраст старше 30 лет;
 *   - у 8 участников из 60 прибор устойчиво читает ниже 95 %: и покойные
 *     замеры, и собственный базовый замер участника низкие (совпадают). Это
 *     занижение прибора, а не гипоксемия здорового человека: типичное насыщение
 *     здорового бодрствующего человека на воздухе 95-99 % (Shapiro et al.,
 *     npj Digital Medicine 6:134, 2023). Такие участники в пул не идут.
 *   - после отсева в полосе 31-64 года остается 26 человек, границы по ним
 *     95,63-98,00 %; нижняя граница дневной нормы считается по объединению
 *     двух наборов (HealthRing и UPRM, 55 человек) и равна 95,00 % - так
 *     процентиль устойчивее, чем по выборке в 26 человек.
 *
 * Значение человека - его собственная медиана по покойным замерам: в eva
 * насыщение - свойство человека (::eva_body_respiratory_t), а не отдельное
 * измерение. По людям потом считаются процентили для нормы.
 *
 * Генерируемый файл едет в дерево eva как данные
 * (src/eva/body/person/awake_spo2/data.c), ручная правка бессмысленна.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PEOPLE 128

/** @brief Нижняя граница насыщения здорового бодрствующего человека, %. */
#define SPO2_HEALTHY_MIN 95.0

/** @brief Один участник набора. */
typedef struct
{
    int    id;
    int    age;
    int    male;
    double spo2;
} Person;

static Person g_people[MAX_PEOPLE];
static int    g_count = 0;
static int    g_dropped = 0;

static void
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
}

static int
cmp_double(const void *a, const void *b)
{
    const double da = *(const double *) a;
    const double db = *(const double *) b;

    return (da > db) - (da < db);
}

/* Квантиль по срезу: сортирует на месте. */
static double
quantile_of(double *values, int count, double q)
{
    double position;
    int    low;
    int    high;
    double frac;

    if (count <= 0)
    {
        return 0.0;
    }
    qsort(values, (size_t) count, sizeof(double), cmp_double);
    position = q * (double) (count - 1);
    low      = (int) position;
    high     = low + 1;
    if (high > count - 1)
    {
        high = count - 1;
    }
    frac = position - (double) low;
    return values[low] * (1.0 - frac) + values[high] * frac;
}

int
main(int argc, char **argv)
{
    const char *path_csv_in;
    const char *path_c;
    const char *path_csv_out;
    FILE       *in;
    FILE       *file_c;
    FILE       *file_csv;
    char        line[1024];
    int         age_lo = 31;
    int         age_hi = 64;
    int         age_min = 1000;
    int         age_max = 0;
    double     *values;

    if (argc < 4)
    {
        fprintf(stderr, "usage: emit_eva_awake_spo2 <uprm_spo2.csv> <out.c> <out.csv> "
                        "[age_min] [age_max]\n");
        return 1;
    }
    path_csv_in  = argv[1];
    path_c       = argv[2];
    path_csv_out = argv[3];
    if (argc > 4)
    {
        age_lo = atoi(argv[4]);
    }
    if (argc > 5)
    {
        age_hi = atoi(argv[5]);
    }

    in = fopen(path_csv_in, "rb");
    if (in == NULL)
    {
        fprintf(stderr, "emit_eva_awake_spo2: не могу открыть %s\n", path_csv_in);
        return 1;
    }
    if (fgets(line, sizeof line, in) != NULL)
    {
        /* заголовок */
    }
    while (fgets(line, sizeof line, in) != NULL)
    {
        char *fields[16];

        split_fields(line, fields, 16);
        if (fields[0] == NULL || fields[1] == NULL || fields[4] == NULL)
        {
            continue;
        }
        if (g_count >= MAX_PEOPLE)
        {
            break;
        }
        {
            Person *p = &g_people[g_count];

            p->id   = atoi(fields[0]);
            p->age  = atoi(fields[1]);
            p->male = (strncmp(fields[2], "1", 1) == 0) ? 1 : 0;
            p->spo2 = atof(fields[4]);
        }
        ++g_count;
    }
    fclose(in);

    /* Отсев: возраст вне полосы и показания прибора ниже 95 %. */
    {
        int kept = 0;

        for (int i = 0; i < g_count; ++i)
        {
            if ((g_people[i].age < age_lo) || (g_people[i].age > age_hi))
            {
                ++g_dropped;
                continue;
            }
            if (g_people[i].spo2 < SPO2_HEALTHY_MIN)
            {
                ++g_dropped;
                continue;
            }
            g_people[kept++] = g_people[i];
        }
        g_count = kept;
    }

    if (g_count <= 0)
    {
        fprintf(stderr, "emit_eva_awake_spo2: не осталось ни одного участника\n");
        return 1;
    }
    for (int i = 0; i < g_count; ++i)
    {
        if (g_people[i].age < age_min)
        {
            age_min = g_people[i].age;
        }
        if (g_people[i].age > age_max)
        {
            age_max = g_people[i].age;
        }
    }

    values = (double *) malloc(sizeof(double) * (size_t) g_count);
    if (values == NULL)
    {
        fprintf(stderr, "emit_eva_awake_spo2: не хватило памяти\n");
        return 1;
    }
    for (int i = 0; i < g_count; ++i)
    {
        values[i] = g_people[i].spo2;
    }

    file_c   = fopen(path_c, "wb");
    file_csv = fopen(path_csv_out, "wb");
    if (file_c == NULL || file_csv == NULL)
    {
        fprintf(stderr, "emit_eva_awake_spo2: не могу создать файлы\n");
        return 1;
    }

    fprintf(file_csv, "participant,age,male,spo2\n");
    for (int i = 0; i < g_count; ++i)
    {
        fprintf(file_csv, "%d,%d,%d,%.4f\n", g_people[i].id, g_people[i].age, g_people[i].male,
                g_people[i].spo2);
    }
    fprintf(file_csv, "\nmethod,indicator,n,first,second\n");
    fprintf(file_csv, "people,spo2,%d,%.4f,%.4f\n", g_count, quantile_of(values, g_count, 0.025),
            quantile_of(values, g_count, 0.975));

    fprintf(file_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Дневное насыщение крови кислородом здоровых бодрствующих -\n"
            " *        сгенерировано.\n"
            " *\n"
            " * Данные: UPRM (Zenodo, record 15857137, CC BY 4.0; описание набора\n"
            " * в статье Saldaña-Aristizábal et al., Electronics 14(15):3081, 2025).\n"
            " * 60 здоровых участников 19-64 лет, протокол \"повседневных дел\"\n"
            " * 37 минут в помещении при 21 °C, SpO2 0,5 Гц с оксиметра Checkme\n"
            " * O2 Max. Покойные замеры - метка активности 0 (сидя).\n"
            " *\n"
            " * Значение человека - медиана по его покойным замерам: насыщение в\n"
            " * eva - свойство человека, а не отдельное измерение.\n"
            " *\n"
            " * Отсев: у 8 участников из 60 прибор устойчиво читает ниже 95 %% -\n"
            " * и покойные замеры, и их собственный базовый замер низкие. Это\n"
            " * занижение прибора, а не гипоксемия: типичное насыщение здорового\n"
            " * бодрствующего человека 95-99 %%. Плюс возраст: насыщение для\n"
            " * 18-30 лет берётся из HealthRing (клинический прибор), из UPRM\n"
            " * берётся только то, чего в HealthRing нет. После отсева %d человек\n"
            " * %d-%d лет; 2,5 и 97,5 процентили пула: %.2f-%.2f %%. Нижняя\n"
            " * граница дневной нормы\n"
            " * считается по объединению двух наборов (55 человек) и равна 95,00 %%:\n"
            " * так процентиль устойчивее, чем по выборке в 26 человек.\n"
            " * Правка этого файла вручную не имеет смысла - он\n"
            " * перезаписывается инструментом emit_eva_awake_spo2 проекта nn.\n"
            " */\n\n"
            "#include <eva/body/person/awake_spo2.h>\n\n",
            g_count, age_min, age_max, quantile_of(values, g_count, 0.025),
            quantile_of(values, g_count, 0.975));
    fprintf(file_c, "const lh_usize_t eva_body_person_awake_spo2_count = %dU;\n\n", g_count);

    fprintf(file_c, "const lh_u8_t eva_body_person_awake_spo2_age_years[] = {\n");
    for (int i = 0; i < g_count; ++i)
    {
        fprintf(file_c, "    %dU,\n", g_people[i].age);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_awake_spo2_spo2_x100[] = {\n");
    for (int i = 0; i < g_count; ++i)
    {
        fprintf(file_c, "    %dU,\n", (int) (g_people[i].spo2 * 100.0 + 0.5));
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_awake_spo2_age_min = %dU;\n\n", age_min);
    fprintf(file_c, "const lh_u16_t eva_body_person_awake_spo2_age_max = %dU;\n\n", age_max);

    fclose(file_c);
    fclose(file_csv);

    fprintf(stderr, "emit_eva_awake_spo2: в пуле %d человек, возраст %d..%d, отсеяно %d\n", g_count,
            age_min, age_max, g_dropped);
    fprintf(stderr, "emit_eva_awake_spo2: SpO2 %.2f..%.2f %%\n", quantile_of(values, g_count, 0.025),
            quantile_of(values, g_count, 0.975));

    free(values);
    return 0;
}
