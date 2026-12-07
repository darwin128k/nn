/* measure_nhanes_disease.c - болезни настоящих людей: распространённость и подпись.
 *
 * usage: measure_nhanes_disease <data_dir>
 *
 * На входе - файлы NHANES (CDC, public domain) в data_dir: DEMO, MCQ, DIQ, BPQ,
 * CBC, GLU, GHB, TFR, BIOPRO, BPX/BPXO по циклам I (2015-2016), J (2017-2018),
 * L (2021-2023).
 *
 * Что считает:
 *   1. Распространённость каждой болезни: доля ответивших "да" среди ответивших,
 *      всего и отдельно по полу и по возрастным полосам. Полосы: 1-19, 20-39,
 *      40-59, 60+ (в NHANES есть дети с года, и у них MCQ заполняет родитель).
 *   2. Подпись болезни: среднее измерения у больных и у тех, кто болезнь не
 *      имеет. Если болезнь в данных настоящая, измерение у больных должно
 *      отличаться в ту же сторону, что и ожидается. Если не отличается - болезнь
 *      в данных есть, а связи с телом нет.
 *
 * Правила кодов NHANES: 1 - да, 2 - нет, 7 - отказ, 9 - не знаю; отсутствие
 * значения - точка в XPORT.
 *
 * Подпись считается по объединённым циклам: человек с SEQN в разных циклах -
 * разные люди, но один и тот же человек по полу и возрасту.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/memory/allocator.h>
#include <lh/core/memory/view.h>
#include <lh/core/str/view.h>
#include <lh/core/xpt.h>

#include "../src/xpt_file.h"

#define MAX_PERSONS 60000
#define MAX_COND 24
#define MAX_MEAS 12
#define MAX_CYCLES 3

/** @brief Человек: демография, болезни и измерения. */
typedef struct
{
    long   seqn;
    int    age;
    int    sex;  /**< 1 - мужской, 2 - женский. */
    int    cond[MAX_COND];  /**< 1 - да, 0 - нет, -1 - неизвестно. */
    double meas[MAX_MEAS];
    int    has[MAX_MEAS];
} person_t;

/** @brief Описание болезни: откуда и какая переменная. */
typedef struct
{
    const char *name;   /**< Название для отчёта. */
    const char *file;   /**< Файл модуля: MCQ, DIQ, BPQ. */
    const char *vars[3]; /**< Возможные переменные: первая найденная и есть. */
} cond_def_t;

/** @brief Описание измерения: откуда и какая переменная. */
typedef struct
{
    const char *name;
    const char *file;
    const char *var;
} meas_def_t;

static const cond_def_t g_conds[MAX_COND] = {
    { "астма", "MCQ", { "MCQ010", 0, 0 } },
    { "артрит", "MCQ", { "MCQ160A", 0, 0 } },
    { "сердечная недостаточность", "MCQ", { "MCQ160B", 0, 0 } },
    { "ишемическая болезнь сердца", "MCQ", { "MCQ160C", 0, 0 } },
    { "стенокардия", "MCQ", { "MCQ160D", 0, 0 } },
    { "инфаркт миокарда", "MCQ", { "MCQ160E", 0, 0 } },
    { "инсульт", "MCQ", { "MCQ160F", 0, 0 } },
    { "проблема с щитовидкой", "MCQ", { "MCQ160M", 0, 0 } },
    { "ХОБЛ, эмфизема, бронхит", "MCQ", { "MCQ160P", "MCQ160O", 0 } },
    { "болезнь печени", "MCQ", { "MCQ160L", 0, 0 } },
    { "рак", "MCQ", { "MCQ220", 0, 0 } },
    { "желчнокаменная болезнь", "MCQ", { "MCQ550", 0, 0 } },
    { "подагра", "MCQ", { "MCQ160N", 0, 0 } },
    { "эмфизема", "MCQ", { "MCQ160G", 0, 0 } },
    { "хронический бронхит", "MCQ", { "MCQ160K", 0, 0 } },
    { "диабет", "DIQ", { "DIQ010", 0, 0 } },
    { "диабет на инсулине", "DIQ", { "DIQ050", 0, 0 } },
    { "диабет на таблетках", "DIQ", { "DIQ070", 0, 0 } },
    { "гипертония", "BPQ", { "BPQ020", 0, 0 } },
    { "гипертония, два визита", "BPQ", { "BPQ030", 0, 0 } },
    { "высокий холестерин", "BPQ", { "BPQ080", 0, 0 } },
    { "гипертония, лечится", "BPQ", { "BPQ150", 0, 0 } }
};

#define COND_COUNT 22

static const meas_def_t g_measures[MAX_MEAS] = {
    { "глюкоза натощак, мг/дл", "GLU", "LBXGLU" },
    { "HbA1c, %", "GHB", "LBXGH" },
    { "гемоглобин, г/дл", "CBC", "LBXHGB" },
    { "трансферриновый рецептор, мг/л", "TFR", "LBXTFR" },
    { "систолическое, мм рт. ст.", "BPX", "BPXSY1" },
    { "систолическое (BPXO), мм рт. ст.", "BPXO", "BPXOSY1" },
    { "диастолическое, мм рт. ст.", "BPX", "BPXDI1" },
    { "диастолическое (BPXO), мм рт. ст.", "BPXO", "BPXODI1" },
    { "альбумин, г/дл", "BIOPRO", "LBXSAL" },
    { "билирубин общий, мг/дл", "BIOPRO", "LBXSTB" },
    { "щелочная фосфатаза, ед/л", "BIOPRO", "LBXSAPSI" },
    { "свободный Т4", "TFR", "LBXT4FREE" }
};

#define MEAS_COUNT 12

static person_t g_people[MAX_PERSONS];
static int       g_people_count = 0;

/** @brief Порядок людей по SEQN: бинарный поиск по нему. */
static int g_order[MAX_PERSONS];

/**
 * @brief Сравнение людей по SEQN.
 *
 * @param left Первый человек.
 * @param right Второй человек.
 * @return Разница по SEQN.
 */
static int
compare_seqn(const void *left, const void *right)
{
    const person_t *a = &g_people[*(const int *) left];
    const person_t *b = &g_people[*(const int *) right];

    if (a->seqn < b->seqn)
    {
        return -1;
    }
    if (a->seqn > b->seqn)
    {
        return 1;
    }
    return 0;
}

/**
 * @brief Найти человека по SEQN.
 *
 * @param seqn Номер человека.
 * @return Номер в массиве или -1.
 */
static int
find_person(long seqn)
{
    int  low  = 0;
    int  high = g_people_count - 1;

    while (low <= high)
    {
        int mid = (low + high) / 2;

        if (g_people[g_order[mid]].seqn == seqn)
        {
            return g_order[mid];
        }
        if (g_people[g_order[mid]].seqn < seqn)
        {
            low = mid + 1;
        }
        else
        {
            high = mid - 1;
        }
    }
    return -1;
}

/**
 * @brief Найти переменную в файле: сначала как есть, потом в верхнем и нижнем
 *        регистре (в разных циклах регистр различается).
 *
 * @param xpt Файл.
 * @param name Имя переменной.
 * @return Индекс переменной или -1.
 */
static int
find_var(const xpt_file_t *xpt, const char *name)
{
    const int        exact     = xpt_find_var(&xpt->xpt, name);
    const lh_usize_t count     = lh_xpt_get_variable_count(&xpt->xpt);
    const size_t     name_size = strlen(name);

    if (exact >= 0)
    {
        return exact;
    }
    for (lh_usize_t i = 0; i < count; ++i)
    {
        const lh_xpt_variable_t *var  = lh_xpt_try_get_variable(&xpt->xpt, i);
        const lh_str_view_t      have = lh_xpt_variable_get_name(var);
        const char              *data = lh_str_view_get_data(&have);
        int                      same = 1;

        if (lh_str_view_get_size(&have) != (lh_usize_t) name_size)
        {
            continue;
        }
        for (size_t k = 0; k < name_size; ++k)
        {
            if (toupper((unsigned char) name[k]) != toupper((unsigned char) data[k]))
            {
                same = 0;
                break;
            }
        }
        if (same)
        {
            return (int) i;
        }
    }
    return -1;
}

/**
 * @brief Прочитать демографию и создать людей.
 *
 * @param path Файл DEMO.
 * @return 0, если прочитан; 1, если нет.
 */
static int
read_demo(const char *path)
{
    xpt_file_t xpt;
    int        seqn;
    int        age;
    int        sex;

    if (xpt_file_open(&xpt, path) == 0)
    {
        fprintf(stderr, "measure_nhanes_disease: не открылся %s\n", path);
        return 1;
    }
    seqn = find_var(&xpt, "SEQN");
    age  = find_var(&xpt, "RIDAGEYR");
    sex  = find_var(&xpt, "RIAGENDR");
    for (long row = 0; row < xpt_rows(&xpt); ++row)
    {
        person_t *person;
        int       missing = 0;

        if (g_people_count >= MAX_PERSONS)
        {
            break;
        }
        person = &g_people[g_people_count];
        person->seqn = (long) xpt_number(&xpt.xpt, row, seqn, &missing);
        person->age  = (int) xpt_number(&xpt.xpt, row, age, &missing);
        person->sex  = (int) xpt_number(&xpt.xpt, row, sex, &missing);
        for (int i = 0; i < MAX_COND; ++i)
        {
            person->cond[i] = -1;
        }
        for (int i = 0; i < MAX_MEAS; ++i)
        {
            person->meas[i] = 0.0;
            person->has[i]  = 0;
        }
        ++g_people_count;
    }
    xpt_file_close(&xpt);
    return 0;
}

/**
 * @brief Есть ли файл на диске: не все модули есть в каждом цикле.
 *
 * @param path Путь к файлу.
 * @return 1, если файл есть; 0, если нет.
 */
static int
file_exists(const char *path)
{
    FILE *file = fopen(path, "rb");

    if (file == NULL)
    {
        return 0;
    }
    fclose(file);
    return 1;
}

/**
 * @brief Разнести по людям один вопрос или один код ответа.
 *
 * @param path Файл модуля.
 * @param var Имя переменной.
 * @param slot Номер болезни в массиве cond.
 * @param code 0 - обычный вопрос (1 - да, 2 - нет); иначе - значение ответа,
 *             при котором считаем "да" (например DIQ050: 1 - диабет первого типа,
 *             2 - второго).
 * @return Сколько людей получили ответ.
 */
static int
read_condition(const char *path, const char *var, int slot, int code)
{
    xpt_file_t xpt;
    int        index;
    int        seqn;
    int        answered = 0;

    if (!file_exists(path))
    {
        return 0;
    }
    if (xpt_file_open(&xpt, path) == 0)
    {
        return 0;
    }
    index = find_var(&xpt, var);
    seqn  = find_var(&xpt, "SEQN");
    if (index < 0 || seqn < 0)
    {
        xpt_file_close(&xpt);
        return 0;
    }
    for (long row = 0; row < xpt_rows(&xpt); ++row)
    {
        int       missing = 0;
        int       person_index;
        double    answer;
        long      seqn_value;

        seqn_value = (long) xpt_number(&xpt.xpt, row, seqn, &missing);
        answer     = xpt_number(&xpt.xpt, row, index, &missing);
        if (missing)
        {
            continue;
        }
        person_index = find_person(seqn_value);
        if (person_index < 0)
        {
            continue;
        }
        ++answered;
        if (code == 0)
        {
            if ((int) answer == 1)
            {
                g_people[person_index].cond[slot] = 1;
            }
            else if ((int) answer == 2)
            {
                g_people[person_index].cond[slot] = 0;
            }
        }
        else
        {
            g_people[person_index].cond[slot] = ((int) answer == code) ? 1 : 0;
        }
    }
    xpt_file_close(&xpt);
    return answered;
}

/**
 * @brief Разнести по людям одно измерение.
 *
 * @param path Файл модуля.
 * @param var Имя переменной.
 * @param slot Номер измерения.
 * @return Сколько людей получили значение.
 */
static int
read_measure(const char *path, const char *var, int slot)
{
    xpt_file_t xpt;
    int        index;
    int        seqn;
    int        counted = 0;

    if (!file_exists(path))
    {
        return 0;
    }
    if (xpt_file_open(&xpt, path) == 0)
    {
        return 0;
    }
    index = find_var(&xpt, var);
    seqn  = find_var(&xpt, "SEQN");
    if (index < 0 || seqn < 0)
    {
        xpt_file_close(&xpt);
        return 0;
    }
    for (long row = 0; row < xpt_rows(&xpt); ++row)
    {
        int    missing = 0;
        int    person_index;
        double value;
        long   seqn_value;

        seqn_value = (long) xpt_number(&xpt.xpt, row, seqn, &missing);
        value      = xpt_number(&xpt.xpt, row, index, &missing);
        if (missing)
        {
            continue;
        }
        person_index = find_person(seqn_value);
        if (person_index < 0)
        {
            continue;
        }
        g_people[person_index].meas[slot] = value;
        g_people[person_index].has[slot]  = 1;
        ++counted;
    }
    xpt_file_close(&xpt);
    return counted;
}

/**
 * @brief Полоса возраста.
 *
 * @param age Возраст, лет.
 * @return 0 - 1-19, 1 - 20-39, 2 - 40-59, 3 - 60 и старше.
 */
static int
age_band(int age)
{
    if (age < 20)
    {
        return 0;
    }
    if (age < 40)
    {
        return 1;
    }
    if (age < 60)
    {
        return 2;
    }
    return 3;
}

/**
 * @brief Напечатать распространённость одной болезни.
 *
 * @param slot Номер болезни.
 */
static void
report_prevalence(int slot)
{
    int answered = 0;
    int sick     = 0;
    int male[2]  = { 0, 0 };
    int female[2] = { 0, 0 };
    int band[4][2] = { { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 } };

    for (int i = 0; i < g_people_count; ++i)
    {
        const person_t *person = &g_people[i];
        int             band_index;

        if (person->cond[slot] < 0)
        {
            continue;
        }
        ++answered;
        if (person->cond[slot] == 1)
        {
            ++sick;
        }
        if (person->sex == 1)
        {
            ++male[person->cond[slot]];
        }
        else
        {
            ++female[person->cond[slot]];
        }
        band_index           = age_band(person->age);
        ++band[band_index][person->cond[slot]];
    }
    if (answered == 0)
    {
        printf("%-32s ответа нет\n", g_conds[slot].name);
        return;
    }
    printf("%-32s %6d %6.1f%% | м %5.1f%% (%5d) | ж %5.1f%% (%5d) |", g_conds[slot].name, answered,
           100.0 * (double) sick / (double) answered,
           100.0 * (double) male[1] / (double) (male[0] + male[1]), male[1],
           100.0 * (double) female[1] / (double) (female[0] + female[1]), female[1]);
    for (int b = 0; b < 4; ++b)
    {
        if (band[b][0] + band[b][1] > 0)
        {
            printf(" %5.1f%% (%5d)", 100.0 * (double) band[b][1] / (double) (band[b][0] + band[b][1]),
                   band[b][1]);
        }
        else
        {
            printf(" %10s", "-");
        }
    }
    printf("\n");
}

/**
 * @brief Напечатать подпись: среднее измерения у больных и у здоровых.
 *
 * @param slot Номер болезни.
 * @param measure_slot Номер измерения.
 */
static void
report_signature(int slot, int measure_slot)
{
    int    count_sick = 0;
    int    count_well = 0;
    double sum_sick   = 0.0;
    double sum_well   = 0.0;

    for (int i = 0; i < g_people_count; ++i)
    {
        const person_t *person = &g_people[i];

        if (person->cond[slot] < 0 || !person->has[measure_slot])
        {
            continue;
        }
        if (person->cond[slot] == 1)
        {
            sum_sick += person->meas[measure_slot];
            ++count_sick;
        }
        else
        {
            sum_well += person->meas[measure_slot];
            ++count_well;
        }
    }
    if (count_sick < 30 || count_well < 30)
    {
        printf("%-32s %-34s мало данных: %d / %d\n", g_conds[slot].name, g_measures[measure_slot].name,
               count_sick, count_well);
        return;
    }
    printf("%-32s %-34s %5d / %5d | %8.2f | %8.2f | %+8.2f\n", g_conds[slot].name,
           g_measures[measure_slot].name, count_sick, count_well,
           sum_sick / (double) count_sick, sum_well / (double) count_well,
           (sum_sick / (double) count_sick) - (sum_well / (double) count_well));
}

int
main(int argc, char **argv)
{
    const char *dir;
    char        path[512];
    const char *cycles[MAX_CYCLES] = { "I", "J", "L" };

    if (argc < 2)
    {
        fprintf(stderr, "usage: measure_nhanes_disease <data_dir>\n");
        return 1;
    }
    dir = argv[1];

    for (int c = 0; c < MAX_CYCLES; ++c)
    {
        snprintf(path, sizeof path, "%s/DEMO_%s.xpt", dir, cycles[c]);
        if (read_demo(path) != 0)
        {
            return 1;
        }
    }
    for (int i = 0; i < g_people_count; ++i)
    {
        g_order[i] = i;
    }
    qsort(g_order, (size_t) g_people_count, sizeof g_order[0], compare_seqn);
    fprintf(stderr, "measure_nhanes_disease: людей %d\n", g_people_count);

    for (int c = 0; c < MAX_CYCLES; ++c)
    {
        const char *cycle = cycles[c];

        for (int slot = 0; slot < COND_COUNT; ++slot)
        {
            const cond_def_t *def = &g_conds[slot];

            if (strcmp(def->file, "DIQ") == 0)
            {
                /* Все вопросы DIQ - обычные "да/нет"; отдельного вопроса о типе
                 * диабета в NHANES нет, поэтому тип и не измеряется. */
            }
            for (int v = 0; v < 3 && def->vars[v] != 0; ++v)
            {
                snprintf(path, sizeof path, "%s/%s_%s.xpt", dir, def->file, cycle);
                if (read_condition(path, def->vars[v], slot, 0) > 0)
                {
                    break;
                }
            }        }
        for (int slot = 0; slot < MEAS_COUNT; ++slot)
        {
            const meas_def_t *def = &g_measures[slot];

            snprintf(path, sizeof path, "%s/%s_%s.xpt", dir, def->file, cycle);
            read_measure(path, def->var, slot);
        }
    }

    printf("=== Распространённость болезней (NHANES I+J+L, 2015-2023) ===\n");
    printf("%-32s %6s %7s | %-22s | %-22s | 1-19      20-39     40-59     60+\n", "болезнь",
           "ответов", "доля", "мужчины", "женщины");
    for (int slot = 0; slot < COND_COUNT; ++slot)
    {
        report_prevalence(slot);
    }

    printf("\n=== Подпись: среднее измерения у больных и у здоровых ===\n");
    printf("%-32s %-34s %11s | %10s | %10s | %9s\n", "болезнь", "измерение", "да / нет", "у больных",
           "у здоровых", "разница");
    report_signature(15, 0);  /* диабет - глюкоза натощак */
    report_signature(15, 1);  /* диабет - HbA1c */
    report_signature(18, 4);  /* гипертония - систолическое (BPX) */
    report_signature(18, 5);  /* гипертония - систолическое (BPXO) */
    report_signature(18, 6);  /* гипертония - диастолическое (BPX) */
    report_signature(18, 7);  /* гипертония - диастолическое (BPXO) */
    /* Щитовидку проверить нечем: модуля щитовидной железы (ТТГ, св. Т4) в
     * скачанных циклах нет, а TFR - это трансферриновый рецептор, не ТТГ. */
    report_signature(9, 8);   /* печень - альбумин */
    report_signature(9, 9);   /* печень - билирубин */
    report_signature(9, 10);  /* печень - щелочная фосфатаза */
    report_signature(1, 2);   /* артрит - гемоглобин (связи не ожидается) */
    report_signature(8, 4);   /* ХОБЛ - систолическое (связи не ожидается) */
    return 0;
}
