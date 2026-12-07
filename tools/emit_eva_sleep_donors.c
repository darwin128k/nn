/* emit_eva_sleep_donors.c — выгрузка здоровых спящихся людей в дерево eva.
 *
 * usage: emit_eva_sleep_donors <sleepers.csv> <out.c>
 *
 * На входе — пул спящихся в формате file,age,male,hours,respiratory_rate,
 * core_temperature: по строке один человек, его ночные дыхание и температура.
 *
 * На выходе — кирпич eva: пол, возраст, что измерено, частота дыхания (×10) и
 * температура (×100).
 *
 * Почему в пуле по одному человеку, а не по одной записи. В Sleep-EDF у
 * человека две ночи: SC4001E0 и SC4002E0 — это один и тот же человек в разные
 * ночи, а 153 записи — это 78 человек. Ночной нормой кирпич берёт четыре
 * ближайших по возрасту, и если обе ночи одного человека попадают в четверку,
 * то полосу держат два-три человека вместо четырёх (проверено: в среднем 2,2
 * разных человека). Значение человека — медиана его ночей.
 *
 * Что это за измерение. Ночь — не окно часов суток 23–05, а фактический сон по
 * гипнограмме: у SC4001E0 сон лежит между 00:43 и 06:43, и окно 23–05
 * включало полтора часа бодрствования, обрезая полтора часа сна. Ночь считается
 * по главному эпизоду сна (в 80 записях из 153 первый эпизод — вечерняя
 * дремота), и час записи берётся, только если человек спал в нём не меньше
 * половины времени.
 *
 * Что измерено у человека, а что нет, лежит в маске: температура есть не у
 * всех (у части записей масштаб в шапке EDF испорчен), а дыхание — у всех (от
 * масштаба оно не зависит).
 *
 * Генерируемый файл едет в дерево eva как данные (src/eva/body/person/sleepers/
 * data.c), ручная правка бессмысленна.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PEOPLE 512

/** @brief Один человек пула: всё, что в дерево едет. */
typedef struct
{
    char   file[64];
    int    age;
    int    male;
    int    nights;
    double respiratory;
    double temperature;
} person_t;

/** @brief Готовая строка будущего файла данных. */
typedef struct
{
    const char *file;
    int         sex;
    int         age;
    int         has;
    int         respiratory_x10;
    int         temperature_x100;
    double      respiratory;
    double      temperature;
    int         nights;
} row_t;

int
main(int argc, char **argv)
{
    const char *path_pool;
    const char *path_c;
    FILE       *pool;
    FILE       *file_c;
    char        line[512];
    row_t       rows[MAX_PEOPLE];
    int         written = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: emit_eva_sleep_donors <sleepers.csv> <out.c>\n");
        return 1;
    }
    path_pool = argv[1];
    path_c    = argv[2];

    pool = fopen(path_pool, "r");
    if (pool == NULL)
    {
        fprintf(stderr, "emit_eva_sleep_donors: не могу открыть %s\n", path_pool);
        return 1;
    }
    if (fgets(line, sizeof(line), pool) == NULL)
    {
        fclose(pool);
        return 1;
    }
    while (fgets(line, sizeof(line), pool) != NULL)
    {
        char   file[64];
        int    age = 0;
        int    male = 0;
        int    nights = 0;
        double respiratory = 0.0;
        double temperature = 0.0;
        int    fields;
        row_t *row;

        fields = sscanf(line, "%63[^,],%d,%d,%d,%lf,%lf", file, &age, &male, &nights, &respiratory,
                        &temperature);
        if (fields < 6 || written >= MAX_PEOPLE)
        {
            continue;
        }
        row         = &rows[written++];
        row->file   = file;
        row->sex    = (male != 0) ? 2 : 1; /* конвенция eva: 1 — женский */
        row->age    = age;
        row->nights = nights;
        row->has    = 0x0001U;             /* дыхание измерено */
        if (temperature > 0.0)
        {
            row->has |= 0x0002U; /* температура измерена */
        }
        row->respiratory_x10 = (int) (respiratory * 10.0 + 0.5);
        row->temperature_x100 = (int) (temperature * 100.0 + 0.5);
        row->respiratory      = respiratory;
        row->temperature      = temperature;
    }
    fclose(pool);

    file_c = fopen(path_c, "wb");
    if (file_c == NULL)
    {
        fprintf(stderr, "emit_eva_sleep_donors: не могу создать %s\n", path_c);
        return 1;
    }

    fprintf(file_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Здоровые спящиеся люди: их ночные витальные показатели.\n"
            " *\n"
            " * Данные: Sleep-EDF Database Expanded (Sleep Cassette), PhysioNet,\n"
            " * CC BY 4.0. У каждого человека есть канал oro-nasal дыхания и\n"
            " * ректальный термистор, поэтому из ночной записи восстанавливаются\n"
            " * частота дыхания и температура тела.\n"
            " *\n"
            " * В пуле по одному человеку, а не по одной записи: у человека в\n"
            " * Sleep-EDF две ночи, и 153 записи - это 78 человек. Значение\n"
            " * человека - медиана его ночей.\n"
            " *\n"
            " * Ночь - это фактический сон по гипнограмме (главный эпизод сна,\n"
            " * часы, где человек спал не меньше половины времени), а не окно\n"
            " * часов суток 23-05: в окне были часы бодрствования и обрезанный\n"
            " * сон. Масштаб температуры в шапке EDF\n"
            " * испорчен у части записей, и у них температуры нет: в маске\n"
            " * EVA_BODY_PERSON_SLEEPERS_HAS_TEMPERATURE бит не стоит.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_sleep_donors проекта nn.\n"
            " */\n\n"
            "#include <eva/body/person/sleepers.h>\n\n");
    fprintf(file_c, "const lh_usize_t eva_body_person_sleepers_count = %dU;\n\n", written);
    fprintf(file_c, "const lh_u8_t eva_body_person_sleepers_sex[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", rows[i].sex);
    }
    fprintf(file_c, "};\n\n");
    fprintf(file_c, "const lh_u8_t eva_body_person_sleepers_age_years[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", rows[i].age);
    }
    fprintf(file_c, "};\n\n");
    fprintf(file_c, "const lh_u16_t eva_body_person_sleepers_has[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    0x%04X,\n", rows[i].has);
    }
    fprintf(file_c, "};\n\n");
    fprintf(file_c, "const lh_u8_t eva_body_person_sleepers_respiratory_rate_x10[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", rows[i].respiratory_x10);
    }
    fprintf(file_c, "};\n\n");
    fprintf(file_c, "const lh_u16_t eva_body_person_sleepers_core_temperature_x100[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", rows[i].temperature_x100);
    }
    fprintf(file_c, "};\n\n");

    /* Домен возрастов по полу: ниже младшего измеренного и выше старшего
     * данных нет, и норма не выдумывается. */
    {
        int age_min[2] = {0, 0};
        int age_max[2] = {0, 0};

        for (int i = 0; i < written; ++i)
        {
            const int slot = (rows[i].sex == 2) ? 1 : 0;

            if (age_min[slot] == 0 || rows[i].age < age_min[slot])
            {
                age_min[slot] = rows[i].age;
            }
            if (rows[i].age > age_max[slot])
            {
                age_max[slot] = rows[i].age;
            }
        }
        fprintf(file_c, "const lh_u8_t eva_body_person_sleepers_age_min[] = {\n");
        fprintf(file_c, "    %d,\n    %d,\n};\n\n", age_min[0], age_min[1]);
        fprintf(file_c, "const lh_u8_t eva_body_person_sleepers_age_max[] = {\n");
        fprintf(file_c, "    %d,\n    %d,\n};\n", age_max[0], age_max[1]);
    }

    fclose(file_c);
    fprintf(stderr, "emit_eva_sleep_donors: выгружено %d человек\n", written);
    return 0;
}
