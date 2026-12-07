/* emit_eva_body_disease.c - болезни настоящих людей: данные кирпича eva/body/disease.
 *
 * usage: emit_eva_body_disease <nhanes_dir> <out.c> <out.csv>
 *
 * Вход: файлы NHANES (CDC, public domain) в nhanes_dir по циклам I (2015-2016),
 * J (2017-2018), L (2021-2023): DEMO (пол, возраст), DIQ (диабет), BPQ
 * (гипертония), MCQ (болезнь печени), GLU (глюкоза), GHB (HbA1c), INS
 * (инсулин), BPX/BPXO (давление), BIOPRO (билирубин).
 *
 * Выход:
 *   1. out.c - файл данных кирпича в дереве eva (src/eva/body/disease/data.c);
 *   2. out.csv - те же люди построчно, для чтения глазами.
 *
 * ЧТО В КИРПИЧЕ И ПОЧЕМУ.
 *
 * Болезнь в eva - это набор измеренных признаков, а не ярлык. Поэтому в
 * кирпиче лежат две вещи:
 *
 *   1. Распространённость: сколько людей в полосе возраста и пола имеют
 *      какое сочетание болезней. Считано совместно, а не по отдельности:
 *      диабет и гипертония ходят вместе чаще, чем по отдельности.
 *   2. Пулы больных: реальные люди, у которых болезнь есть, вместе со своими
 *      измеренными значениями. Значения переносятся от того же человека,
 *      поэтому связь "диабет - повышенная глюкоза" держится по построению.
 *
 * Болезни три, и у каждой есть измеренная подпись в показателях тела:
 *   - диабет (DIQ010, "doctor told you have diabetes", с 1 года): глюкоза
 *     натощак и гликированный гемоглобин;
 *   - гипертония (BPQ020, "ever told you had high blood pressure", с 16 лет):
 *     систолическое и диастолическое давление;
 *   - болезнь печени (MCQ160l, "ever told you had any liver condition", с 20
 *     лет): билирубин общий, альбумин и щелочная фосфатаза.
 *
 * Оговорки, которые нельзя забывать:
 *   - вопросы разные спрашивают разных людей: с 16 лет про гипертонию, с 20 -
 *     про печень, с 1 года - про диабет. Поэтому в каждой полосе возраста
 *     записано, какие болезни там вообще спрашивали (маска known), и сочетания
 *     считаются только по тем людям, которые ответили на все эти вопросы.
 *     Правило выбора маски: самая полная маска, у которой людей не меньше
 *     тридцати; если такой нет - самая многочисленная;
 *   - ответ "да" - это сообщение врачу, а не измерение. Диабет, который лечат,
 *     может иметь глюкозу в норме; это правда, а не ошибка данных;
 *   - подпись печени по билирубину слабая: у больных он выше на 0,9 мкмоль/л.
 *     Настоящая подпись печени - щелочная фосфатаза (+11,4 ед/л) и альбумин
 *     (-0,7 г/л): оба показателя теперь есть в теле, поэтому в кирпич они
 *     попадают вместе с билирубином;
 *
 * Единицы приводятся к тем, что использует eva:
 *   глюкоза         ммоль/л  = LBDGLUSI (или LBXGLU / 18.016)
 *   HbA1c           %        = LBXGH
 *   инсулин         пмоль/л  = LBDINSI (или LBXIN * 6.945)
 *   давление        мм рт. ст.
 *   билирубин общий мкмоль/л = LBDSTBSI (или LBXSTB * 17.104)
 *   альбумин        г/л      = LBXSAL * 10 (или LBDSALSI)
 *   щелочная фосфатаза ед/л  = LBXSAPSI
 */

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/memory/allocator.h>
#include <lh/core/memory/view.h>
#include <lh/core/str/view.h>
#include <lh/core/xpt.h>

#include "../src/xpt_file.h"

#define MAX_PEOPLE 40000
#define MAX_CYCLES 3

/** @brief Болезни кирпича: диабет, гипертония, болезнь печени. */
#define DISEASE_COUNT 3

/** @brief Полосы возраста по пять лет: 0-4 ... 75-79, 80 и старше. */
#define BAND_COUNT 17

/** @brief Полов в таблице: женский, мужской. */
#define SEX_COUNT 2

/** @brief Минимум людей в маске, чтобы её считать надёжной. */
#define MIN_KNOWN_PEOPLE 30

/** @brief Бит болезни: диабет. */
#define DISEASE_DIABETES 1
/** @brief Бит болезни: гипертония. */
#define DISEASE_HYPERTENSION 2
/** @brief Бит болезни: болезнь печени. */
#define DISEASE_LIVER 4

/** @brief Метки болезней в отчёте. */
static const char *g_disease_names[DISEASE_COUNT] = { "диабет", "гипертония", "болезнь печени" };

/** @brief Куда класть измерение человека. */
typedef enum
{
    SLOT_GLUCOSE,
    SLOT_HBA1C,
    SLOT_INSULIN,
    SLOT_SBP,
    SLOT_DBP,
    SLOT_BILIRUBIN,
    SLOT_ALBUMIN,
    SLOT_ALKPHOS
} slot_t;

/** @brief Человек: демография, болезни и измерения. */
typedef struct
{
    long   seqn;
    int    age;
    int    sex;       /**< 1 - мужской, 2 - женский (нумерация NHANES). */
    int    known;     /**< Маска: на какие болезни человек ответил. */
    int    combo;     /**< Маска: какие болезни у человека есть. */
    double value[8];  /**< Измерения по слотам. */
    unsigned has;     /**< Маска измеренных значений. */
} person_t;

/** @brief Биты измеренных значений человека. */
#define HAS_GLUCOSE 0x01u
#define HAS_HBA1C 0x02u
#define HAS_INSULIN 0x04u
#define HAS_SBP 0x08u
#define HAS_DBP 0x10u
#define HAS_BILIRUBIN 0x20u
#define HAS_ALBUMIN 0x40u
#define HAS_ALKPHOS 0x80u

/**
 * @brief Какие измерения нужны, чтобы больной попал в пул своей болезни.
 *
 * Все признаки болезни сразу: иначе тело взяло бы у больного часть подписи,
 * а остальное оставило бы от донора, и подпись рассыпалась бы.
 */
static const unsigned POOL_MARKERS[DISEASE_COUNT] = {
    HAS_GLUCOSE | HAS_HBA1C | HAS_INSULIN,
    HAS_SBP | HAS_DBP,
    HAS_BILIRUBIN | HAS_ALBUMIN | HAS_ALKPHOS};

/** @brief Имя переменной и множитель перевода в единицы eva. */
typedef struct
{
    const char *name;
    double      factor;
} var_t;

static person_t g_people[MAX_PEOPLE];
static int      g_people_count = 0;

/** @brief Порядок людей по SEQN: бинарный поиск по нему. */
static int g_order[MAX_PEOPLE];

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
    int low  = 0;
    int high = g_people_count - 1;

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
 * @brief Найти переменную в файле: сначала как есть, потом без учёта регистра.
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

    if (!file_exists(path))
    {
        return 1;
    }
    if (xpt_file_open(&xpt, path) == 0)
    {
        fprintf(stderr, "emit_eva_body_disease: не открылся %s\n", path);
        return 1;
    }
    seqn = find_var(&xpt, "SEQN");
    age  = find_var(&xpt, "RIDAGEYR");
    sex  = find_var(&xpt, "RIAGENDR");
    for (long row = 0; row < xpt_rows(&xpt); ++row)
    {
        person_t *person;
        int       missing = 0;

        if (g_people_count >= MAX_PEOPLE)
        {
            break;
        }
        person       = &g_people[g_people_count];
        person->seqn = (long) xpt_number(&xpt.xpt, row, seqn, &missing);
        person->age  = (int) xpt_number(&xpt.xpt, row, age, &missing);
        person->sex  = (int) xpt_number(&xpt.xpt, row, sex, &missing);
        ++g_people_count;
    }
    xpt_file_close(&xpt);
    return 0;
}

/**
 * @brief Прочитать ответ на один вопрос о болезни.
 *
 * @param path Файл модуля.
 * @param var Имя переменной.
 * @param bit Бит болезни.
 * @return Сколько людей ответили.
 */
static int
read_condition(const char *path, const char *var, int bit)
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
        int    missing = 0;
        int    person_index;
        double answer;
        long   seqn_value;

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
        g_people[person_index].known |= bit;
        if ((int) answer == 1)
        {
            g_people[person_index].combo |= bit;
        }
    }
    xpt_file_close(&xpt);
    return answered;
}

/**
 * @brief Прочитать одно число из файла и разложить его по людям.
 *
 * @param path Файл.
 * @param var Имя переменной.
 * @param factor Множитель перевода в единицы eva.
 * @param slot Куда класть значение.
 * @param has_bit Бит измеренности.
 * @return Сколько значений прочитано.
 */
static int
read_value(const char *path, const char *var, double factor, slot_t slot, unsigned has_bit)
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
    if (index < 0 || seqn < 0 || xpt_is_char(&xpt.xpt, index))
    {
        xpt_file_close(&xpt);
        return 0;
    }
    for (long row = 0; row < xpt_rows(&xpt); ++row)
    {
        int    missing = 0;
        int    person_index;
        double raw;
        long   seqn_value;

        seqn_value = (long) xpt_number(&xpt.xpt, row, seqn, &missing);
        raw        = xpt_number(&xpt.xpt, row, index, &missing);
        if (missing)
        {
            continue;
        }
        person_index = find_person(seqn_value);
        if (person_index < 0)
        {
            continue;
        }
        /* Ноль - это "не измерено": в файлах NHANES пропущенное значение
         * приходит точкой, а нулевой анализ невозможен. */
        if (raw * factor <= 0.0)
        {
            continue;
        }
        g_people[person_index].value[slot] = raw * factor;
        g_people[person_index].has |= has_bit;
        ++counted;
    }
    xpt_file_close(&xpt);
    return counted;
}

/**
 * @brief Прочитать значение: первую переменную из списка, которая нашлась.
 *
 * @param path Файл.
 * @param vars Переменные с множителями перевода.
 * @param count Сколько переменных в списке.
 * @param slot Куда класть значение.
 * @param has_bit Бит измеренности.
 * @return Сколько значений прочитано.
 */
static int
read_value_first(const char *path, const var_t *vars, int count, slot_t slot, unsigned has_bit)
{
    for (int i = 0; i < count; ++i)
    {
        int read_count = read_value(path, vars[i].name, vars[i].factor, slot, has_bit);

        if (read_count > 0)
        {
            return read_count;
        }
    }
    return 0;
}

/**
 * @brief Прочитать давление: среднее замеров 2 и 3, как считает CDC/NCHS.
 *
 * @param path Файл.
 * @param prefix Имя переменной без номера ("BPXSY", "BPXDI", "BPXOSY").
 * @param readings Сколько замеров в файле.
 * @param minimum Минимальное правдоподобное значение, мм рт. ст.
 * @param slot Куда класть значение.
 * @param has_bit Бит измеренности.
 * @return Сколько значений прочитано.
 */
static int
read_pressure(const char *path, const char *prefix, int readings, double minimum, slot_t slot,
              unsigned has_bit)
{
    xpt_file_t xpt;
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
    seqn = find_var(&xpt, "SEQN");
    if (seqn < 0)
    {
        xpt_file_close(&xpt);
        return 0;
    }
    for (long row = 0; row < xpt_rows(&xpt); ++row)
    {
        int    missing = 0;
        int    person_index;
        double sum    = 0.0;
        double total  = 0.0;
        int    n      = 0;
        int    all    = 0;
        long   seqn_value;

        seqn_value = (long) xpt_number(&xpt.xpt, row, seqn, &missing);
        if (missing)
        {
            continue;
        }
        for (int i = 1; i <= readings; ++i)
        {
            char   name[16];
            int    index;
            double value;

            snprintf(name, sizeof name, "%s%d", prefix, i);
            index = find_var(&xpt, name);
            if (index < 0 || xpt_is_char(&xpt.xpt, index))
            {
                continue;
            }
            value = xpt_number(&xpt.xpt, row, index, &missing);
            if (missing || value <= 0.0)
            {
                continue;
            }
            total += value;
            ++all;
            if (i == 2 || i == 3)
            {
                sum += value;
                ++n;
            }
        }
        if (n == 0)
        {
            sum   = total;
            n     = all;
        }
        if (n == 0)
        {
            continue;
        }
        if (sum / (double) n < minimum)
        {
            /* Неправдоподобный замер: у живого человека такого давления не
             * бывает (в NHANES 2015-2018 таких записей 253). */
            continue;
        }
        person_index = find_person(seqn_value);
        if (person_index < 0)
        {
            continue;
        }
        g_people[person_index].value[slot] = sum / (double) n;
        g_people[person_index].has |= has_bit;
        ++counted;
    }
    xpt_file_close(&xpt);
    return counted;
}

/** @brief Верхние границы полос возраста; последняя полоса - 80 и старше. */
static const int g_band_max[BAND_COUNT - 1] = { 4,  9,  15, 19, 24, 29, 34, 39,
                                                  44, 49, 54, 59, 64, 69, 74, 79 };

/**
 * @brief Полоса возраста.
 *
 * Границы полос подобраны под вопросы: про гипертонию спрашивают с 16 лет, про
 * печень - с 20. Полоса 16-19 знает про диабет и гипертонию, полосы до неё -
 * только про диабет, полосы от 20 лет - про все три. Если бы полосы были
 * ровно по пять лет, полоса 15-19 смешала бы тех, кто отвечал на все вопросы,
 * с теми, кто отвечал только на вопрос о диабете.
 *
 * @param age Возраст, лет.
 * @return Номер полосы: 0 - 0-4, 3 - 16-19, 16 - 80 и старше.
 */
static int
age_band(int age)
{
    if (age < 0)
    {
        return 0;
    }
    for (int band = 0; band < BAND_COUNT - 1; ++band)
    {
        if (age <= g_band_max[band])
        {
            return band;
        }
    }
    return BAND_COUNT - 1;
}

/**
 * @brief Номер пола в таблице: женский, мужской.
 *
 * @param sex Пол в нумерации NHANES: 1 - мужской, 2 - женский.
 * @return Номер пола в таблице.
 */
static int
sex_index(int sex)
{
    return (sex == 1) ? 1 : 0;
}

/**
 * @brief Сколько битов в маске.
 *
 * @param mask Маска.
 * @return Число установленных битов.
 */
static int
popcount(int mask)
{
    int count = 0;

    for (int i = 0; i < 8; ++i)
    {
        if ((mask & (1 << i)) != 0)
        {
            ++count;
        }
    }
    return count;
}

/**
 * @brief Напечатать подпись: среднее значение у больных и у остальных.
 *
 * @param bit Бит болезни.
 * @param name Название измерения.
 * @param slot Слот измерения.
 * @param has_bit Бит измеренности.
 */
static void
report_signature(int bit, const char *name, slot_t slot, unsigned has_bit)
{
    int    count_sick = 0;
    int    count_well = 0;
    double sum_sick   = 0.0;
    double sum_well   = 0.0;
    int    index      = (bit == DISEASE_DIABETES) ? 0 : ((bit == DISEASE_HYPERTENSION) ? 1 : 2);

    for (int i = 0; i < g_people_count; ++i)
    {
        const person_t *person = &g_people[i];

        if ((person->has & has_bit) == 0U)
        {
            continue;
        }
        if ((person->combo & bit) != 0)
        {
            sum_sick += person->value[slot];
            ++count_sick;
        }
        else if ((person->known & bit) != 0)
        {
            sum_well += person->value[slot];
            ++count_well;
        }
    }
    if (count_sick < 30 || count_well < 30)
    {
        printf("%-18s %-24s мало данных: %d / %d\n", g_disease_names[index], name, count_sick,
               count_well);
        return;
    }
    printf("%-18s %-24s %6d / %6d | %9.3f | %9.3f | %+9.3f\n", g_disease_names[index], name,
           count_sick, count_well, sum_sick / (double) count_sick, sum_well / (double) count_well,
           (sum_sick / (double) count_sick) - (sum_well / (double) count_well));
}

int
main(int argc, char **argv)
{
    const char        *dir;
    char               path[512];
    const char        *cycles[MAX_CYCLES] = { "I", "J", "L" };
    static unsigned long counts[SEX_COUNT][BAND_COUNT][8][8];
    static unsigned long totals[SEX_COUNT][BAND_COUNT];
    static int          known_mask[SEX_COUNT][BAND_COUNT];
    static int          pool_index[DISEASE_COUNT][MAX_PEOPLE];
    int                 pool_count[DISEASE_COUNT] = { 0, 0, 0 };
    static const var_t glucose_vars[2]  = { { "LBDGLUSI", 1.0 }, { "LBXGLU", 1.0 / 18.016 } };
    static const var_t hba1c_vars[1]    = { { "LBXGH", 1.0 } };
    static const var_t insulin_vars[2]  = { { "LBDINSI", 1.0 }, { "LBXIN", 6.945 } };
    static const var_t bilirubin_vars[2] = { { "LBDSTBSI", 1.0 }, { "LBXSTB", 17.104 } };
    /* Альбумин в г/л с шагом 0,1: в NHANES он есть и в г/дл (LBXSAL), и в г/л
     * (LBDSALSI, целое число). Берём г/дл и переводим - иначе шаг 1 г/л съел бы
     * подпись печени (альбумин ниже на 0,7 г/л). */
    static const var_t albumin_vars[2]   = { { "LBXSAL", 10.0 }, { "LBDSALSI", 10.0 } };
    static const var_t alkphos_vars[1]   = { { "LBXSAPSI", 1.0 } };
    FILE               *out_c   = NULL;
    FILE               *out_csv = NULL;

    if (argc < 4)
    {
        fprintf(stderr, "usage: emit_eva_body_disease <nhanes_dir> <out.c> <out.csv>\n");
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
    fprintf(stderr, "emit_eva_body_disease: людей %d\n", g_people_count);

    /* Ответы о болезнях. */
    for (int c = 0; c < MAX_CYCLES; ++c)
    {
        const char *cycle = cycles[c];

        snprintf(path, sizeof path, "%s/DIQ_%s.xpt", dir, cycle);
        fprintf(stderr, "emit_eva_body_disease: DIQ010_%s ответили %d\n", cycle,
                read_condition(path, "DIQ010", DISEASE_DIABETES));

        snprintf(path, sizeof path, "%s/BPQ_%s.xpt", dir, cycle);
        fprintf(stderr, "emit_eva_body_disease: BPQ020_%s ответили %d\n", cycle,
                read_condition(path, "BPQ020", DISEASE_HYPERTENSION));

        snprintf(path, sizeof path, "%s/MCQ_%s.xpt", dir, cycle);
        fprintf(stderr, "emit_eva_body_disease: MCQ160l_%s ответили %d\n", cycle,
                read_condition(path, "MCQ160L", DISEASE_LIVER));
    }

    /* Измерения. */
    for (int c = 0; c < MAX_CYCLES; ++c)
    {
        const char *cycle = cycles[c];

        snprintf(path, sizeof path, "%s/GLU_%s.xpt", dir, cycle);
        read_value_first(path, glucose_vars, 2, SLOT_GLUCOSE, HAS_GLUCOSE);

        snprintf(path, sizeof path, "%s/GHB_%s.xpt", dir, cycle);
        read_value_first(path, hba1c_vars, 1, SLOT_HBA1C, HAS_HBA1C);

        snprintf(path, sizeof path, "%s/INS_%s.xpt", dir, cycle);
        read_value_first(path, insulin_vars, 2, SLOT_INSULIN, HAS_INSULIN);

        snprintf(path, sizeof path, "%s/BIOPRO_%s.xpt", dir, cycle);
        read_value_first(path, bilirubin_vars, 2, SLOT_BILIRUBIN, HAS_BILIRUBIN);
        read_value_first(path, albumin_vars, 2, SLOT_ALBUMIN, HAS_ALBUMIN);
        read_value_first(path, alkphos_vars, 1, SLOT_ALKPHOS, HAS_ALKPHOS);

        snprintf(path, sizeof path, "%s/BPX_%s.xpt", dir, cycle);
        if (file_exists(path))
        {
            read_pressure(path, "BPXSY", 4, 60.0, SLOT_SBP, HAS_SBP);
            read_pressure(path, "BPXDI", 4, 30.0, SLOT_DBP, HAS_DBP);
        }
        else
        {
            snprintf(path, sizeof path, "%s/BPXO_%s.xpt", dir, cycle);
            read_pressure(path, "BPXOSY", 3, 60.0, SLOT_SBP, HAS_SBP);
            read_pressure(path, "BPXODI", 3, 30.0, SLOT_DBP, HAS_DBP);
        }
    }

    /* Совместная распространённость: по полу и полосе возраста. */
    for (int i = 0; i < g_people_count; ++i)
    {
        const person_t *person = &g_people[i];

        if (person->known == 0 || person->sex < 1 || person->sex > 2)
        {
            continue;
        }
        counts[sex_index(person->sex)][age_band(person->age)][person->known][person->combo] += 1UL;
        totals[sex_index(person->sex)][age_band(person->age)] += 1UL;
    }

    /* В каждой ячейке выбираем самую полную маску, у которой людей не меньше
     * тридцати; если такой нет - самую многочисленную. */
    for (int s = 0; s < SEX_COUNT; ++s)
    {
        for (int b = 0; b < BAND_COUNT; ++b)
        {
            int best      = 0;
            int best_people = 0;

            for (int bits = 3; bits >= 1; --bits)
            {
                for (int mask = 1; mask < 8; ++mask)
                {
                    unsigned long people = 0;

                    if (popcount(mask) != bits)
                    {
                        continue;
                    }
                    for (int combo = 0; combo < 8; ++combo)
                    {
                        people += counts[s][b][mask][combo];
                    }
                    if (people >= (unsigned long) MIN_KNOWN_PEOPLE)
                    {
                        known_mask[s][b] = mask;
                        best              = mask;
                        break;
                    }
                }
                if (best != 0)
                {
                    break;
                }
            }
            if (best != 0)
            {
                continue;
            }
            for (int mask = 1; mask < 8; ++mask)
            {
                unsigned long people = 0;

                for (int combo = 0; combo < 8; ++combo)
                {
                    people += counts[s][b][mask][combo];
                }
                if (people > (unsigned long) best_people)
                {
                    best_people   = (int) people;
                    known_mask[s][b] = mask;
                }
            }
        }
    }

    /* Пулы больных: у каждой болезни свой набор людей и их измерения. */
    for (int i = 0; i < g_people_count; ++i)
    {
        const person_t *person = &g_people[i];

        for (int d = 0; d < DISEASE_COUNT; ++d)
        {
            const int bit = 1 << d;

            if ((person->combo & bit) == 0)
            {
                continue;
            }
            /*
             * В пул идут только те больные, у которых измерены все признаки
             * болезни. Иначе тело получало бы от больного половину подписи, а
             * вторую половину - от донора, и подпись болезни в теле рассыпалась
             * бы: например, у больного печенью без щелочной фосфатазы в теле
             * оставалась бы чужая, донорская.
             */
            if ((person->has & POOL_MARKERS[d]) != POOL_MARKERS[d])
            {
                continue;
            }
            if (pool_count[d] < MAX_PEOPLE)
            {
                pool_index[d][pool_count[d]++] = i;
            }
        }
    }

    /* Отчёт для чтения глазами. */
    printf("=== Совместная распространённость (люди, ответившие на все вопросы полосы) ===\n");
    printf("%-10s %4s %8s %8s %10s %10s %10s\n", "полоса", "пол", "известно", "людей", "диабет",
           "гиперт.", "печень");
    for (int b = 0; b < BAND_COUNT; ++b)
    {
        for (int s = 0; s < SEX_COUNT; ++s)
        {
            const int     mask = known_mask[s][b];
            unsigned long total = 0;
            unsigned long sick[DISEASE_COUNT] = { 0, 0, 0 };
            const int     from = (b == 0) ? 0 : g_band_max[b - 1] + 1;

            if (mask == 0)
            {
                continue;
            }
            for (int combo = 0; combo < 8; ++combo)
            {
                total += counts[s][b][mask][combo];
                for (int d = 0; d < DISEASE_COUNT; ++d)
                {
                    if ((combo & (1 << d)) != 0)
                    {
                        sick[d] += counts[s][b][mask][combo];
                    }
                }
            }
            if (b == BAND_COUNT - 1)
            {
                printf("%2d+       %4s %8d %8lu %10lu %10lu %10lu\n", from, (s == 0) ? "ж" : "м", mask,
                       total, sick[0], sick[1], sick[2]);
            }
            else
            {
                printf("%2d-%-7d %4s %8d %8lu %10lu %10lu %10lu\n", from, g_band_max[b],
                       (s == 0) ? "ж" : "м", mask, total, sick[0], sick[1], sick[2]);
            }
        }
    }

    printf("\n=== Подпись: среднее измерения у больных и у остальных ===\n");
    report_signature(DISEASE_DIABETES, "глюкоза, ммоль/л", SLOT_GLUCOSE, HAS_GLUCOSE);
    report_signature(DISEASE_DIABETES, "HbA1c, %", SLOT_HBA1C, HAS_HBA1C);
    report_signature(DISEASE_DIABETES, "инсулин, пмоль/л", SLOT_INSULIN, HAS_INSULIN);
    report_signature(DISEASE_HYPERTENSION, "систолическое, мм рт. ст.", SLOT_SBP, HAS_SBP);
    report_signature(DISEASE_HYPERTENSION, "диастолическое, мм рт. ст.", SLOT_DBP, HAS_DBP);
    report_signature(DISEASE_LIVER, "билирубин, мкмоль/л", SLOT_BILIRUBIN, HAS_BILIRUBIN);
    report_signature(DISEASE_LIVER, "альбумин, г/л", SLOT_ALBUMIN, HAS_ALBUMIN);
    report_signature(DISEASE_LIVER, "щелочная фосфатаза, ед/л", SLOT_ALKPHOS, HAS_ALKPHOS);

    printf("\n=== Пулы больных ===\n");
    for (int d = 0; d < DISEASE_COUNT; ++d)
    {
        int age_min = 200;
        int age_max = 0;

        for (int i = 0; i < pool_count[d]; ++i)
        {
            const int age = g_people[pool_index[d][i]].age;

            if (age < age_min)
            {
                age_min = age;
            }
            if (age > age_max)
            {
                age_max = age;
            }
        }
        printf("%-18s %6d человек, возраст %d-%d\n", g_disease_names[d], pool_count[d], age_min,
               age_max);
    }

    /* Файл данных кирпича. */
    out_c = fopen(argv[2], "wb");
    out_csv = fopen(argv[3], "wb");
    if (out_c == NULL || out_csv == NULL)
    {
        fprintf(stderr, "emit_eva_body_disease: не могу создать файлы\n");
        return 1;
    }

    fprintf(out_c,
            "/*\n"
            " * @file data.c\n"
            " * @brief Болезни настоящих людей: распространённость и пулы больных - сгенерировано.\n"
            " *\n"
            " * Источник: NHANES (CDC/NCHS, public domain), циклы 2015-2016, 2017-2018 и\n"
            " * 2021-2023: модули DEMO (пол, возраст), DIQ (диабет), BPQ (гипертония),\n"
            " * MCQ (болезнь печени), GLU, GHB, INS, BPX/BPXO, BIOPRO.\n"
            " *\n"
            " * Распространённость - совместная: сколько людей в полосе возраста и пола\n"
            " * имеют какое сочетание болезней. Диабет и гипертония ходят вместе чаще,\n"
            " * чем по отдельности, поэтому по отдельности их считать нельзя.\n"
            " *\n"
            " * Маска known в каждой ячейке: какие болезни там вообще спрашивали. Про\n"
            " * гипертонию спрашивают с 16 лет, про печень - с 20, про диабет - с года.\n"
            " * Правило выбора маски: самая полная маска, у которой людей не меньше\n"
            " * тридцати; если такой нет - самая многочисленная.\n"
            " *\n"
            " * Пулы больных - реальные люди, у которых болезнь есть, вместе со своими\n"
            " * измеренными значениями. Значения переносятся от того же человека, поэтому\n"
            " * связь \"диабет - повышенная глюкоза\" держится по построению.\n"
            " *\n"
            " * Оговорки:\n"
            " *   - ответ \"да\" - это сообщение врачу, а не измерение: диабет, который\n"
            " *     лечат, может иметь глюкозу в норме;\n"
            " *   - подпись печени по билирубину слабая (у больных выше на 0,9 мкмоль/л).\n"
            " *     Настоящая подпись печени - щелочная фосфатаза и альбумин, но таких\n"
            " *     показателей в теле пока нет, и в дерево они не попадают;\n"
            " *   - инсулин измерен натощак (около 70 %% пула), это режим измерения, а не\n"
            " *     свойство тела.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла - он перезаписывается\n"
            " * инструментом emit_eva_body_disease проекта nn.\n"
            " */\n\n"
            "#include <eva/body/disease.h>\n\n");

    fprintf(out_c, "const lh_u16_t eva_body_disease_band_age_min[EVA_BODY_DISEASE_BAND_COUNT] = {\n");
    for (int b = 0; b < BAND_COUNT; ++b)
    {
        fprintf(out_c, "    %dU,\n", (b == 0) ? 0 : g_band_max[b - 1] + 1);
    }
    fprintf(out_c, "};\n\n");

    fprintf(out_c, "const lh_u16_t eva_body_disease_band_age_max[EVA_BODY_DISEASE_BAND_COUNT] = {\n");
    for (int b = 0; b < BAND_COUNT; ++b)
    {
        fprintf(out_c, "    %dU,\n", (b == BAND_COUNT - 1) ? 120 : g_band_max[b]);
    }
    fprintf(out_c, "};\n\n");

    fprintf(out_c, "const lh_u8_t eva_body_disease_known_mask[EVA_BODY_DISEASE_SEX_COUNT *\n"
                   "                                 EVA_BODY_DISEASE_BAND_COUNT] = {\n");    for (int s = 0; s < SEX_COUNT; ++s)
    {
        for (int b = 0; b < BAND_COUNT; ++b)
        {
            fprintf(out_c, "    %dU,\n", known_mask[s][b]);
        }
    }
    fprintf(out_c, "};\n\n");

    fprintf(out_c, "const lh_u32_t eva_body_disease_counts[EVA_BODY_DISEASE_SEX_COUNT *\n"
                   "                                EVA_BODY_DISEASE_BAND_COUNT *\n"
                   "                                EVA_BODY_DISEASE_COMBO_COUNT] = {\n");
    for (int s = 0; s < SEX_COUNT; ++s)
    {
        for (int b = 0; b < BAND_COUNT; ++b)
        {
            for (int combo = 0; combo < 8; ++combo)
            {
                unsigned long value = 0;

                if (known_mask[s][b] != 0)
                {
                    value = counts[s][b][known_mask[s][b]][combo];
                }
                fprintf(out_c, "    %luUL,\n", value);
            }
        }
    }
    fprintf(out_c, "};\n\n");

    fprintf(out_c, "const lh_u32_t eva_body_disease_total[EVA_BODY_DISEASE_SEX_COUNT *\n"
                   "                              EVA_BODY_DISEASE_BAND_COUNT] = {\n");
    for (int s = 0; s < SEX_COUNT; ++s)
    {
        for (int b = 0; b < BAND_COUNT; ++b)
        {
            unsigned long total = 0;

            if (known_mask[s][b] != 0)
            {
                for (int combo = 0; combo < 8; ++combo)
                {
                    total += counts[s][b][known_mask[s][b]][combo];
                }
            }
            fprintf(out_c, "    %luUL,\n", total);
        }
    }
    fprintf(out_c, "};\n\n");

    /* Пулы. */
    for (int d = 0; d < DISEASE_COUNT; ++d)
    {
        const char *name   = (d == 0) ? "diabetes"
                                    : ((d == 1) ? "hypertension" : "liver");
        const char *prefix = "eva_body_disease_";

        fprintf(out_c, "/* Пул больных: %s. */\n", g_disease_names[d]);
        fprintf(out_c, "const lh_usize_t %s%s_count = %dU;\n\n", prefix, name, pool_count[d]);

        fprintf(out_c, "const lh_u8_t %s%s_age_years[] = {\n", prefix, name);
        for (int i = 0; i < pool_count[d]; ++i)
        {
            fprintf(out_c, "    %dU,\n", g_people[pool_index[d][i]].age);
        }
        fprintf(out_c, "};\n\n");

        fprintf(out_c, "const lh_u8_t %s%s_sex[] = {\n", prefix, name);
        for (int i = 0; i < pool_count[d]; ++i)
        {
            /* В eva пол: 1 - женский, 2 - мужской; в NHANES наоборот. */
            fprintf(out_c, "    %dU,\n", (g_people[pool_index[d][i]].sex == 1) ? 2U : 1U);
        }
        fprintf(out_c, "};\n\n");

        if (d == 0)
        {
            fprintf(out_c, "const lh_u8_t %s%s_has[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];
                unsigned        mask   = 0U;

                if ((person->has & HAS_GLUCOSE) != 0U)
                {
                    mask |= 0x01U;
                }
                if ((person->has & HAS_HBA1C) != 0U)
                {
                    mask |= 0x02U;
                }
                if ((person->has & HAS_INSULIN) != 0U)
                {
                    mask |= 0x04U;
                }
                fprintf(out_c, "    %uU,\n", mask);
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u16_t %s%s_glucose_x100[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_GLUCOSE] * 100.0 + 0.5));
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u16_t %s%s_hba1c_x100[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_HBA1C] * 100.0 + 0.5));
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u16_t %s%s_insulin[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_INSULIN] + 0.5));
            }
            fprintf(out_c, "};\n\n");
        }
        else if (d == 1)
        {
            fprintf(out_c, "const lh_u8_t %s%s_has[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];
                unsigned        mask   = 0U;

                if ((person->has & HAS_SBP) != 0U)
                {
                    mask |= 0x01U;
                }
                if ((person->has & HAS_DBP) != 0U)
                {
                    mask |= 0x02U;
                }
                fprintf(out_c, "    %uU,\n", mask);
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u8_t %s%s_systolic[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_SBP] + 0.5));
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u8_t %s%s_diastolic[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_DBP] + 0.5));
            }
            fprintf(out_c, "};\n\n");
        }
        else
        {
            fprintf(out_c, "const lh_u8_t %s%s_has[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];
                unsigned        mask   = 0U;

                if ((person->has & HAS_BILIRUBIN) != 0U)
                {
                    mask |= 0x01U;
                }
                if ((person->has & HAS_ALBUMIN) != 0U)
                {
                    mask |= 0x02U;
                }
                if ((person->has & HAS_ALKPHOS) != 0U)
                {
                    mask |= 0x04U;
                }
                fprintf(out_c, "    %uU,\n", mask);
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u16_t %s%s_bilirubin_x10[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_BILIRUBIN] * 10.0 + 0.5));
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u16_t %s%s_albumin_x10[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_ALBUMIN] * 10.0 + 0.5));
            }
            fprintf(out_c, "};\n\n");

            fprintf(out_c, "const lh_u16_t %s%s_alkaline_phosphatase[] = {\n", prefix, name);
            for (int i = 0; i < pool_count[d]; ++i)
            {
                const person_t *person = &g_people[pool_index[d][i]];

                fprintf(out_c, "    %dU,\n", (int) floor(person->value[SLOT_ALKPHOS] + 0.5));
            }
            fprintf(out_c, "};\n\n");
        }
    }

    /* Таблица людей для чтения глазами. */
    fprintf(out_csv, "seqn,age,sex,known,combo,glucose_mmol,hba1c_percent,insulin_pmol,"
                     "systolic,diastolic,bilirubin_umol,albumin_g_l,alk_phos_u_l\n");
    for (int d = 0; d < DISEASE_COUNT; ++d)
    {
        for (int i = 0; i < pool_count[d]; ++i)
        {
            const person_t *person = &g_people[pool_index[d][i]];

            fprintf(out_csv, "%ld,%d,%d,%d,%d,%.3f,%.2f,%.1f,%.0f,%.0f,%.2f,%.2f,%.0f\n", person->seqn,
                    person->age, (person->sex == 1) ? 2 : 1, person->known, person->combo,
                    person->value[SLOT_GLUCOSE], person->value[SLOT_HBA1C], person->value[SLOT_INSULIN],
                    person->value[SLOT_SBP], person->value[SLOT_DBP], person->value[SLOT_BILIRUBIN],
                    person->value[SLOT_ALBUMIN], person->value[SLOT_ALKPHOS]);
        }
    }

    fclose(out_c);
    fclose(out_csv);

    return 0;
}
