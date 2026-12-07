/* emit_eva_awake_rr.c - генератор файла данных дневной частоты дыхания eva.
 *
 * usage: emit_eva_awake_rr <resp_pool.csv> <out.c>
 *
 * Вход: свод resp_pool по набору Alsagri (Zenodo, record 23023871, CC BY 4.0;
 * описание набора в статье Alsagri et al., Scientific Data, 2026,
 * DOI 10.1038/s41597-026-08572-7). Колонки: id,cohort,age,gender,smoking,
 * pattern,tv,vc,rr_normal_rip,rr_normal_pzt,rr_normal_force,spread_normal,...
 *
 * Выход: src/eva/body/person/awake_rr/data.c - пул здоровых бодрствующих
 *        с дневной частотой дыхания.
 *
 * Отбор:
 *   - три ремня (RIP, PZT, Force) должны сойтись в пределах 1,0 /мин:
 *     дыхание видно по-настоящему, если его видят три независимых датчика;
 *   - бессимптомные когорты (cohort A) - все;
 *   - клинические - только с нормальной спирометрией (pattern Normal): их
 *     набирали при обследовании, и без нормы спирометрии такой человек в пул
 *     здоровых не годится.
 *
 * Значение человека: частота по ремню RIP (респираторная индуктивная
 * плетизмография - стандартный способ мерять дыхание поясом). Задача
 * Normal_Breathing: тихое дыхание сидя.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Максимум людей в пуле. */
#define MAX_PEOPLE 256

/** @brief Максимум полей в строке CSV. */
#define MAX_FIELDS 32

/** @brief Допуск расхождения ремней, /мин. */
#define BELT_TOLERANCE 1.0

static int
split_line(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *cursor = line;

    while (count < max_fields)
    {
        char *comma = strchr(cursor, ',');

        fields[count++] = cursor;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        cursor = comma + 1;
    }
    return count;
}

static void
trim(char *value)
{
    size_t len = strlen(value);

    while ((len > 0U) && ((value[len - 1U] == ' ') || (value[len - 1U] == '\t') || (value[len - 1U] == '\r')
                         || (value[len - 1U] == '\n')))
    {
        value[--len] = '\0';
    }
}

int
main(int argc, char **argv)
{
    FILE *in;
    FILE *out;
    char  line[2048];
    int   ages[MAX_PEOPLE];
    int   rates[MAX_PEOPLE];
    int   count = 0;
    int   age_min = 999;
    int   age_max = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: emit_eva_awake_rr <resp_pool.csv> <out.c>\n");
        return 1;
    }
    in = fopen(argv[1], "rb");
    if (in == NULL)
    {
        fprintf(stderr, "emit_eva_awake_rr: нет файла %s\n", argv[1]);
        return 1;
    }
    while (fgets(line, sizeof(line), in) != NULL)
    {
        char *fields[MAX_FIELDS];
        int   n = split_line(line, fields, MAX_FIELDS);

        if (n < 12)
        {
            continue;
        }
        if (strcmp(fields[0], "id") == 0)
        {
            continue;
        }
        trim(fields[5]);
        trim(fields[1]);

        const int age = atoi(fields[2]);
        const double rr = atof(fields[8]);
        const double spread = atof(fields[11]);
        const int healthy = (strcmp(fields[1], "A") == 0) || (strcmp(fields[5], "Normal") == 0);

        if ((count >= MAX_PEOPLE) || (rr <= 0.0) || (spread > BELT_TOLERANCE) || (healthy == 0))
        {
            continue;
        }
        ages[count] = age;
        rates[count] = (int) (rr * 100.0 + 0.5);
        ++count;
        if (age < age_min)
        {
            age_min = age;
        }
        if (age > age_max)
        {
            age_max = age;
        }
    }
    fclose(in);

    out = fopen(argv[2], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "emit_eva_awake_rr: не могу создать %s\n", argv[2]);
        return 1;
    }
    fprintf(out, "/*\n"
                  " * @file data.c\n"
                  " * @brief Дневная частота дыхания здоровых бодрствующих - сгенерировано.\n"
                  " *\n"
                  " * Данные: набор ремней Alsagri (Zenodo, record 23023871, CC BY 4.0;\n"
                  " * описание набора в статье Alsagri et al., Scientific Data, 2026,\n"
                  " * DOI 10.1038/s41597-026-08572-7). 104 взрослых, три ремня (RIP, PZT,\n"
                  " * Force), 10 Гц, пять задач. Частота дыхания взята из задачи\n"
                  " * Normal_Breathing: тихое дыхание сидя, окна по 30 с.\n"
                  " *\n"
                  " * Отбор: три ремня сходятся в пределах 1,0 /мин (иначе дыхание в\n"
                  " * окне не выделяется - это артефакт), и человек здоров: бессимптомные\n"
                  " * когорты все, клинические - только с нормальной спирометрией.\n"
                  " * После отсева %d человек, возраст %d-%d лет.\n"
                  " *\n"
                  " * Оговорки, которые нельзя забывать:\n"
                  " *   - это лабораторный покой, а не бытовой день: в HealthRing\n"
                  " *     (дневная жизнь, ремень) медиана выше, 18,4 /мин против 15,4;\n"
                  " *   - старше 64 лет в пуле всего несколько человек: граница для них\n"
                  " *     держится на маленьком числе измерений;\n"
                  " *   - задачи речи и ходьбы не берутся: там ремни расходятся, спектр\n"
                  " *     плоский, дыхание не выделяется (так и в самой статье набора).\n"
                  " *\n"
                  " * Значение человека - частота по ремню RIP. Шаг хранения 0,01 /мин:\n"
                  " * границы дневной нормы считаются по тем же значениям и должны\n"
                  " * храниться точнее шага 0,1, иначе округление переносит людей\n"
                  " * через границу.\n"
                  " *\n"
                  " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
                  " * инструментом emit_eva_awake_rr проекта nn.\n"
                  " */\n\n"
                  "#include <eva/body/person/awake_rr.h>\n\n",
            count, age_min, age_max);
    fprintf(out, "const lh_usize_t eva_body_person_awake_rr_count = %dU;\n\n", count);
    fprintf(out, "const lh_u8_t eva_body_person_awake_rr_age_years[] = {\n");
    for (int i = 0; i < count; ++i)
    {
        fprintf(out, "    %dU,\n", ages[i]);
    }
    fprintf(out, "};\n\n");
    fprintf(out, "const lh_u16_t eva_body_person_awake_rr_rate_x100[] = {\n");
    for (int i = 0; i < count; ++i)
    {
        fprintf(out, "    %dU,\n", rates[i]);
    }
    fprintf(out, "};\n\n");
    fprintf(out, "const lh_u16_t eva_body_person_awake_rr_age_min = %dU;\n\n", age_min);
    fprintf(out, "const lh_u16_t eva_body_person_awake_rr_age_max = %dU;\n", age_max);
    fclose(out);

    printf("emit_eva_awake_rr: %d человек, возраст %d-%d\n", count, age_min, age_max);
    return 0;
}
