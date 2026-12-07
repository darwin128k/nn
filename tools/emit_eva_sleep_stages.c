/* emit_eva_sleep_stages.c — выгрузка стадий сна в дерево eva.
 *
 * usage: emit_eva_sleep_stages <sleep_stages.csv> <out.c>
 *
 * На входе — пул стадий сна по людям: file,age,male,nights,sleep_s,period_s,
 * rem_s,n1_s,n2_s,n3_s,n4_s. По строке один человек, его ночи усреднены
 * медианой (как в пуле спящихся: у человека в Sleep-EDF две ночи).
 *
 * На выходе — кирпич eva: пол, возраст, сколько человек спал (минуты), сколько
 * длился период от засыпания до последнего пробуждения (минуты) и доли стадий
 * сна от времени сна (тысячные).
 *
 * Почему доли, а не минуты по стадиям. Минуты по стадиям зависят от того, сколько
 * человек спал в эту ночь, а доля — это архитектура сна: во сколько глубоко и
 * во сколько фазы сон меняются. Доли переносятся на любую длину ночи, а минуты
 * пришлось бы делить на ночь заново.
 *
 * Квантование: минуты — шаг 1, доли — шаг 0,1 % (тысячные). Эпохи
 * полисоннографии идут по 30 с, и в ночи в семь часов одна эпоха — это 0,12 %,
 * то есть тысячные разрешают разметку, а не округляют её.
 *
 * Сумма пяти долей равна 1000 с точностью до округления: каждая доля округлена
 * отдельно, поэтому сумма может отличаться на единицу.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PEOPLE 512

/** @brief Один человек пула: всё, что в дерево едет. */
typedef struct
{
    int    sex;
    int    age;
    int    sleep_minutes;
    int    period_minutes;
    int    rem_permille;
    int    n1_permille;
    int    n2_permille;
    int    n3_permille;
    int    n4_permille;
} person_t;

/**
 * @brief Округлить половину вверх.
 *
 * @param value Значение.
 * @return Ближайшее целое, половина — вверх.
 */
static int
round_half_up(double value)
{
    return (int) (value + 0.5);
}

int
main(int argc, char **argv)
{
    const char *path_pool;
    const char *path_c;
    FILE       *pool;
    FILE       *file_c;
    char        line[512];
    person_t    people[MAX_PEOPLE];
    int         written = 0;

    if (argc < 3)
    {
        fprintf(stderr, "usage: emit_eva_sleep_stages <sleep_stages.csv> <out.c>\n");
        return 1;
    }
    path_pool = argv[1];
    path_c    = argv[2];

    pool = fopen(path_pool, "r");
    if (pool == NULL)
    {
        fprintf(stderr, "emit_eva_sleep_stages: не могу открыть %s\n", path_pool);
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
        double sleep_s = 0.0;
        double period_s = 0.0;
        double rem_s = 0.0;
        double n1_s = 0.0;
        double n2_s = 0.0;
        double n3_s = 0.0;
        double n4_s = 0.0;
        int    fields;
        person_t *person;

        fields = sscanf(line, "%63[^,],%d,%d,%d,%lf,%lf,%lf,%lf,%lf,%lf,%lf", file, &age, &male,
                        &nights, &sleep_s, &period_s, &rem_s, &n1_s, &n2_s, &n3_s, &n4_s);
        if (fields < 11 || written >= MAX_PEOPLE)
        {
            continue;
        }
        if (sleep_s <= 0.0)
        {
            continue;
        }
        person              = &people[written++];
        person->sex         = (male != 0) ? 2 : 1; /* конвенция eva: 1 — женский */
        person->age         = age;
        person->sleep_minutes  = round_half_up(sleep_s / 60.0);
        person->period_minutes = round_half_up(period_s / 60.0);
        person->rem_permille = round_half_up(1000.0 * rem_s / sleep_s);
        person->n1_permille  = round_half_up(1000.0 * n1_s / sleep_s);
        person->n2_permille  = round_half_up(1000.0 * n2_s / sleep_s);
        person->n3_permille  = round_half_up(1000.0 * n3_s / sleep_s);
        person->n4_permille  = round_half_up(1000.0 * n4_s / sleep_s);
    }
    fclose(pool);

    file_c = fopen(path_c, "wb");
    if (file_c == NULL)
    {
        fprintf(stderr, "emit_eva_sleep_stages: не могу создать %s\n", path_c);
        return 1;
    }
    fprintf(file_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Стадии сна здоровых людей: как устроена их ночь.\n"
            " *\n"
            " * Данные: Sleep-EDF Database Expanded (Sleep Cassette), PhysioNet,\n"
            " * CC BY 4.0. 78 человек, 153 ночи: у 75 человек две ночи, у трёх\n"
            " * одна. Ночь - фактический сон по гипнограмме: кластер сна с\n"
            " * наибольшим количеством сна (пауза до часа не рвёт ночь).\n"
            " *\n"
            " * В пуле по одному человеку, а не по одной записи: у человека в\n"
            " * Sleep-EDF две ночи, и 153 записи - это 78 человек. Значение\n"
            " * человека - медиана его ночей.\n"
            " *\n"
            " * Доли стадий - от времени сна своей ночи, поэтому в сумме дают\n"
            " * тысячу с точностью до округления каждой доли отдельно.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_sleep_stages проекта nn.\n"
            " */\n\n"
            "#include <eva/body/person/sleep_stages.h>\n\n");
    fprintf(file_c, "const lh_usize_t eva_body_person_sleep_stages_count = %dU;\n\n", written);

    fprintf(file_c, "const lh_u8_t eva_body_person_sleep_stages_sex[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].sex);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u8_t eva_body_person_sleep_stages_age_years[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].age);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_sleep_stages_sleep_minutes[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].sleep_minutes);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_sleep_stages_period_minutes[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].period_minutes);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_sleep_stages_rem_permille[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].rem_permille);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_sleep_stages_n1_permille[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].n1_permille);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_sleep_stages_n2_permille[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].n2_permille);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_sleep_stages_n3_permille[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].n3_permille);
    }
    fprintf(file_c, "};\n\n");

    fprintf(file_c, "const lh_u16_t eva_body_person_sleep_stages_n4_permille[] = {\n");
    for (int i = 0; i < written; ++i)
    {
        fprintf(file_c, "    %d,\n", people[i].n4_permille);
    }
    fprintf(file_c, "};\n\n");

    /* Домен возрастов по полу: ниже младшего измеренного и выше старшего
     * данных нет, и значение не выдумывается. */
    {
        int age_min[2] = {0, 0};
        int age_max[2] = {0, 0};

        for (int i = 0; i < written; ++i)
        {
            const int slot = (people[i].sex == 2) ? 1 : 0;

            if (age_min[slot] == 0 || people[i].age < age_min[slot])
            {
                age_min[slot] = people[i].age;
            }
            if (people[i].age > age_max[slot])
            {
                age_max[slot] = people[i].age;
            }
        }
        fprintf(file_c, "const lh_u8_t eva_body_person_sleep_stages_age_min[] = {\n");
        fprintf(file_c, "    %d,\n    %d,\n};\n\n", age_min[0], age_min[1]);
        fprintf(file_c, "const lh_u8_t eva_body_person_sleep_stages_age_max[] = {\n");
        fprintf(file_c, "    %d,\n    %d,\n};\n", age_max[0], age_max[1]);
    }

    fclose(file_c);
    fprintf(stderr, "emit_eva_sleep_stages: выгружено %d человек\n", written);
    return 0;
}
