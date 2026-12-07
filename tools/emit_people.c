/**
 * @file emit_people.c
 * @brief Выгрузка пула доноров в дерево eva — данные, а не код.
 *
 * Генератор человека в eva ищет ближайшего по (возраст, рост, вес) реального
 * человека и переносит его показатели. Таблица этих людей и есть данные: она
 * едет в дерево eva как есть, сгенерированная этим инструментом.
 *
 * В пул попадают люди с антропометрией и общим анализом крови: переносить
 * половину показателей нельзя, а кровь есть у всех, кому есть и рост. Остальные
 * показатели у донора могут отсутствовать — NHANES меряет глюкозу и креатинин с
 * двенадцати лет, давление с восьми, холестерин с шести. Кто чего измерен,
 * записано маской `eva_body_person_donors_has`; показателей восемнадцать, поэтому
 * маска 32-битная.
 *
 * Значения квантуются до целых с шагом, который физически осмыслен (гемоглобин
 * — до 1 г/л, глюкоза — до 0,01 ммоль/л), чтобы таблица не разрослась
 * текстом. Шаги записаны в заголовке eva.
 *
 * Использование: emit_people <table.csv> <eva/src/eva/body/person/donors.c>
 *                            [out/people_donors.csv]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PEOPLE 40000
#define IND_COUNT 9

/** @brief Показатели в порядке таблицы: sbp, dbp, hgb, rbc, wbc, plt, glu, chol, crea. */
static const char *IND_NAMES[IND_COUNT] = {"sbp", "dbp", "hgb", "rbc", "wbc",
                                           "plt", "glu", "chol", "crea"};

typedef struct
{
    int    seqn;
    int    age;
    int    sex;
    double height;
    double weight;
    double v[IND_COUNT];
    int    has[IND_COUNT];
    double hr;   /* пульс покоя, уд/мин */
    int    has_hr;
    double tbil; /* билирубин общий, мкмоль/л */
    int    has_tbil;
    double map;  /* среднее артериальное давление, мм рт. ст. */
    int    has_map;
    double hba1c;   /* гликированный гемоглобин, % */
    int    has_hba1c;
    double insulin; /* инсулин, пмоль/л */
    int    has_insulin;
    double vitd;    /* 25-OH витамин D, нмоль/л */
    int    has_vitd;
    double tfr;     /* трансферриновый рецептор, мг/л */
    int    has_tfr;
    double albumin; /* альбумин, г/л */
    int    has_albumin;
    double alkphos; /* щелочная фосфатаза, ед/л */
    int    has_alkphos;
} person_t;

static person_t g_people[MAX_PEOPLE];
static int      g_count;

static int
split_csv(char *line, char **fields, int max)
{
    int   count = 0;
    char *p = line;

    while (count < max)
    {
        char *comma = strchr(p, ',');

        fields[count++] = p;
        if (comma == NULL)
        {
            break;
        }
        *comma = '\0';
        p = comma + 1;
    }
    if (count > 0)
    {
        char  *last = fields[count - 1];
        size_t len = strlen(last);

        while (len > 0 && (last[len - 1] == '\n' || last[len - 1] == '\r'))
        {
            last[--len] = '\0';
        }
    }
    return count;
}

static int
read_table(const char *path)
{
    FILE *file = fopen(path, "r");
    char  line[512];

    if (file == NULL)
    {
        fprintf(stderr, "emit_people: не могу открыть %s\n", path);
        return 0;
    }
    while (fgets(line, sizeof(line), file) != NULL && g_count < MAX_PEOPLE)
    {
        char     *fields[32];
        int       count;
        person_t *p = &g_people[g_count];

        count = split_csv(line, fields, 32);
        if (count < 17)
        {
            continue;
        }
        memset(p, 0, sizeof(*p));
        p->seqn = atoi(fields[0]);
        p->age = atoi(fields[2]);
        p->sex = atoi(fields[3]);
        if (fields[4][0] != '\0')
        {
            p->height = atof(fields[4]);
        }
        if (fields[5][0] != '\0')
        {
            p->weight = atof(fields[5]);
        }
        for (int i = 0; i < IND_COUNT; ++i)
        {
            if (fields[7 + i][0] != '\0')
            {
                p->v[i] = atof(fields[7 + i]);
                p->has[i] = 1;
            }
        }
        if (fields[16][0] != '\0')
        {
            p->hr = atof(fields[16]);
            p->has_hr = 1;
        }
        /* Билирубин общий: нужен печени для балла орган-дисфункции. В NHANES он
         * есть не у всех (анализ крови не у всех сдают), поэтому он отдельный
         * бит, а не часть полного набора: полный набор от этого не меняется. */
        if (count > 17 && fields[17][0] != '\0')
        {
            p->tbil = atof(fields[17]);
            p->has_tbil = 1;
        }
        /* Среднее артериальное давление: колонка map таблицы, посчитанная в
         * prepare по формуле (SBP + 2*DBP) / 3 - стандартная формула, в данных
         * Sepsis-2019 измеренный MAP расходится с ней медианно на 0,67 мм рт. ст.
         * Формула живёт в одном месте, чтобы пул доноров и норма брали одно и то
         * же число. */
        if (count > 18 && fields[18][0] != '\0')
        {
            p->map = atof(fields[18]);
            p->has_map = 1;
        }
        else if (p->has[0] && p->has[1])
        {
            p->map = (p->v[0] + 2.0 * p->v[1]) / 3.0;
            p->has_map = 1;
        }
        /* Эндокринные показатели: у каждого свой бит маски. NHANES меряет их
         * не всем (инсулин — только натощак, это около 41 % взрослых), поэтому
         * в полный набор они не входят: полный набор от этого не меняется. */
        if (count > 19 && fields[19][0] != '\0')
        {
            p->hba1c = atof(fields[19]);
            p->has_hba1c = 1;
        }
        if (count > 20 && fields[20][0] != '\0')
        {
            p->insulin = atof(fields[20]);
            p->has_insulin = 1;
        }
        if (count > 21 && fields[21][0] != '\0')
        {
            p->vitd = atof(fields[21]);
            p->has_vitd = 1;
        }
        if (count > 22 && fields[22][0] != '\0')
        {
            p->tfr = atof(fields[22]);
            p->has_tfr = 1;
        }
        /* Альбумин и щелочная фосфатаза: биохимию сдают не все (подвыборка
         * NHANES), поэтому у каждого свой бит маски, а в полный набор они не
         * входят: полный набор от этого не меняется. */
        if (count > 24 && fields[24][0] != '\0')
        {
            p->albumin = atof(fields[24]);
            p->has_albumin = 1;
        }
        if (count > 25 && fields[25][0] != '\0')
        {
            p->alkphos = atof(fields[25]);
            p->has_alkphos = 1;
        }
        ++g_count;
    }
    fclose(file);
    return 1;
}

/** @brief Годится ли человек в доноры: антропометрия, пол, возраст и анализы. */
static int
is_donor(const person_t *p)
{
    if (p->age < 1 || p->sex < 1 || p->sex > 2)
    {
        return 0;
    }
    if (p->height <= 0.0 || p->weight <= 0.0)
    {
        return 0;
    }
    /* Общий анализ крови (гемоглобин, эритроциты, лейкоциты, тромбоциты) есть
     * у всех, кому NHANES меряет и рост: без него переносить нечего. */
    if (!p->has[2] || !p->has[3] || !p->has[4] || !p->has[5])
    {
        return 0;
    }
    if (p->age >= 12)
    {
        /* С двенадцати лет NHANES меряет все девять показателей — тем, у кого
         * они есть, набор полный, и донор берётся только с полным. */
        for (int k = 0; k < IND_COUNT; ++k)
        {
            if (!p->has[k])
            {
                return 0;
            }
        }
    }
    return 1;
}

static void
emit_array_u8(FILE *file, const char *name, const int *values, int count)
{
    fprintf(file, "const lh_u8_t %s[%d] = {\n", name, count);
    for (int i = 0; i < count; ++i)
    {
        if (i % 20 == 0)
        {
            fprintf(file, "\n   ");
        }
        fprintf(file, " %3d,", values[i]);
    }
    fprintf(file, "\n};\n\n");
}

static void
emit_array_u16(FILE *file, const char *name, const int *values, int count)
{
    fprintf(file, "const lh_u16_t %s[%d] = {\n", name, count);
    for (int i = 0; i < count; ++i)
    {
        if (i % 20 == 0)
        {
            fprintf(file, "\n   ");
        }
        fprintf(file, " %u,", (unsigned) values[i]);
    }
    fprintf(file, "\n};\n\n");
}

/** @brief Маска измеренных показателей: 18 бит, поэтому она 32-битная. */
static void
emit_array_u32(FILE *file, const char *name, const unsigned int *values, int count)
{
    fprintf(file, "const lh_u32_t %s[%d] = {\n", name, count);
    for (int i = 0; i < count; ++i)
    {
        if (i % 20 == 0)
        {
            fprintf(file, "\n   ");
        }
        fprintf(file, " %u,", values[i]);
    }
    fprintf(file, "\n};\n\n");
}

int
main(int argc, char **argv)
{
    const char *path_table = (argc > 1) ? argv[1] : "out/table.csv";
    const char *path_out = (argc > 2) ? argv[2] : "out/donors.c";
    const char *path_csv = (argc > 3) ? argv[3] : "out/people_donors.csv";
    FILE       *file;
    FILE       *csv;
    int        *sex;
    int        *age;
    int        *height;
    int        *weight;
    unsigned int *has;
    int        *heart_rate;
    int        *bilirubin;
    int        *mean_arterial;
    int        *hba1c;
    int        *insulin;
    int        *vitamin_d;
    int        *transferrin;
    int        *albumin;
    int        *alkphos;
    int         count = 0;
    int         count_with_hr = 0;
    int         count_with_tbil = 0;
    int         count_with_map = 0;
    int         count_with_hba1c = 0;
    int         count_with_insulin = 0;
    int         count_with_vitd = 0;
    int         count_with_tfr = 0;
    int         count_with_albumin = 0;
    int         count_with_alkphos = 0;

    if (!read_table(path_table))
    {
        return 1;
    }

    sex = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    age = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    height = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    weight = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    has = (unsigned int *) calloc((size_t) MAX_PEOPLE, sizeof(unsigned int));
    heart_rate = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    bilirubin = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    mean_arterial = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    hba1c = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    insulin = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    vitamin_d = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    transferrin = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    albumin = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    alkphos = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
    if (sex == NULL || age == NULL || height == NULL || weight == NULL || has == NULL ||
        heart_rate == NULL || bilirubin == NULL || mean_arterial == NULL || hba1c == NULL ||
        insulin == NULL || vitamin_d == NULL || transferrin == NULL || albumin == NULL ||
        alkphos == NULL)
    {
        fprintf(stderr, "emit_people: нет памяти\n");
        return 1;
    }

    /* Пул: полные люди. */
    for (int i = 0; i < g_count; ++i)
    {
        const person_t *p = &g_people[i];

        if (!is_donor(p))
        {
            continue;
        }
        sex[count] = (p->sex == 1) ? 2 : 1; /* NHANES: 1 — мужской; eva: 2 — мужской */
        age[count] = p->age;
        height[count] = (int) (p->height + 0.5);
        weight[count] = (int) (p->weight + 0.5);
        for (int k = 0; k < IND_COUNT; ++k)
        {
            if (p->has[k])
            {
                has[count] |= (1 << k);
            }
        }
        /* Пульс покоя — отдельный бит: NHANES меряет его не всем (только тем,
         * кому меряли давление), и в полный набор он не входит. */
        if (p->has_hr)
        {
            has[count] |= (1 << 9);
            heart_rate[count] = (int) (p->hr + 0.5);
            ++count_with_hr;
        }
        /* Билирубин общий — тоже отдельный бит: анализ крови сдают не все. */
        if (p->has_tbil)
        {
            has[count] |= (1 << 10);
            bilirubin[count] = (int) (p->tbil * 10.0 + 0.5);
            ++count_with_tbil;
        }
        /* Среднее артериальное давление — из давления донора, отдельный бит:
         * давление в NHANES есть не у всех. */
        if (p->has_map)
        {
            has[count] |= (1 << 11);
            mean_arterial[count] = (int) (p->map + 0.5);
            ++count_with_map;
        }
        /* Эндокринные показатели: у каждого свой бит маски, потому что
         * измерены они не у всех. */
        if (p->has_hba1c)
        {
            has[count] |= (1 << 12);
            hba1c[count] = (int) (p->hba1c * 100.0 + 0.5);
            ++count_with_hba1c;
        }
        if (p->has_insulin)
        {
            has[count] |= (1 << 13);
            insulin[count] = (int) (p->insulin + 0.5);
            ++count_with_insulin;
        }
        if (p->has_vitd)
        {
            has[count] |= (1 << 14);
            vitamin_d[count] = (int) (p->vitd + 0.5);
            ++count_with_vitd;
        }
        if (p->has_tfr)
        {
            has[count] |= (1 << 15);
            transferrin[count] = (int) (p->tfr * 100.0 + 0.5);
            ++count_with_tfr;
        }
        /* Альбумин и щелочная фосфатаза: биохимию сдают не все, поэтому у
         * каждого свой бит маски. */
        if (p->has_albumin)
        {
            has[count] |= (1u << 16);
            albumin[count] = (int) (p->albumin * 10.0 + 0.5);
            ++count_with_albumin;
        }
        if (p->has_alkphos)
        {
            has[count] |= (1u << 17);
            alkphos[count] = (int) (p->alkphos + 0.5);
            ++count_with_alkphos;
        }
        ++count;
    }
    fprintf(stderr,
            "emit_people: доноров=%d (с пульсом покоя %d, с билирубином %d, с MAP %d, "
            "с HbA1c %d, с инсулином %d, с витамином D %d, с трансферрином %d, "
            "с альбумином %d, с ЩФ %d)\n",
            count, count_with_hr, count_with_tbil, count_with_map, count_with_hba1c,
            count_with_insulin, count_with_vitd, count_with_tfr, count_with_albumin,
            count_with_alkphos);

    /* Самопроверка: пол в выгрузке — в конвенции eva (2 — мужской). Если перевод
     * с NHANES (1 — мужской) сломается, мужчины окажутся женщинами. Ловим это
     * по физике: у NHANES-мужчин средний вес выше на 10,7 кг. */
    {
        double weight_male = 0.0;
        double weight_female = 0.0;
        long   count_male = 0;
        long   count_female = 0;

        for (int i = 0; i < count; ++i)
        {
            if (age[i] < 18)
            {
                continue; /* Взрослые: у детей разброс по полу меньше. */
            }
            if (sex[i] == 2)
            {
                weight_male += (double) weight[i];
                ++count_male;
            }
            else
            {
                weight_female += (double) weight[i];
                ++count_female;
            }
        }
        if (count_male == 0 || count_female == 0)
        {
            fprintf(stderr, "emit_people: нет взрослых одного из полов\n");
            return 1;
        }
        weight_male /= (double) count_male;
        weight_female /= (double) count_female;
        fprintf(stderr, "emit_people: мужчин=%ld (%.1f кг), женщин=%ld (%.1f кг)\n", count_male,
                weight_male, count_female, weight_female);
        if (weight_male < weight_female + 5.0)
        {
            fprintf(stderr, "emit_people: пол перепутан — мужчины легче женщин\n");
            return 1;
        }
    }

    file = fopen(path_out, "wb");
    csv = fopen(path_csv, "wb");
    if (file == NULL || csv == NULL)
    {
        fprintf(stderr, "emit_people: не могу создать файлы\n");
        return 1;
    }

    fprintf(file,
            "/*\n"
            " * @file donors.c\n"
            " * @brief Пул доноров для генератора человека — сгенерировано emit_people.\n"
            " *\n"
            " * Данные: NHANES (CDC/NCHS), циклы 2015-2016, 2017-2018, 2021-2023.\n"
            " * Пул — %d человек с антропометрией и общим анализом крови.\n"
            " * Генератор человека в eva ищет среди них ближайшего по (возраст, рост,\n"
            " * вес) и переносит его показатели: так остаточные корреляции между\n"
            " * показателями сохраняются такими же, как у живых людей.\n"
            " *\n"
            " * Не у всех доноров есть все показатели: NHANES меряет давление с\n"
            " * восьми лет, холестерин с шести, глюкозу и креатинин с двенадцати.\n"
            " * Что измерено у донора — в маске eva_body_person_donors_has.\n"
            " *\n"
            " * Квантование (шаг в файле): возраст — 1 год, рост — 1 см, вес — 1 кг,\n"
            " * давление — 1 мм рт. ст., гемоглобин — 1 г/л, эритроциты — 0,01,\n"
            " * лейкоциты — 0,1, тромбоциты — 1, глюкоза и холестерин — 0,01 ммоль/л,\n"
            " * креатинин — 0,1 мкмоль/л, билирубин — 0,1 мкмоль/л, MAP — 1 мм рт. ст.,\n"
            " * HbA1c — 0,01 %%, инсулин — 1 пмоль/л, витамин D — 1 нмоль/л,\n"
            " * трансферриновый рецептор — 0,01 мг/л, альбумин — 0,1 г/л,\n"
            " * щелочная фосфатаза — 1 ед/л.\n"
            " *\n"
            " * Билирубин, MAP, четыре эндокринных и два печёночных показателя —\n"
            " * отдельные биты маски: анализ крови сдают не все, MAP считается из\n"
            " * давления по формуле (SBP + 2*DBP) / 3, инсулин NHANES меряет\n"
            " * натощак (около 41 %% взрослых), а биохимию (альбумин и щелочная\n"
            " * фосфатаза) сдаёт подвыборка обследованных. Маска 32-битная:\n"
            " * показателей восемнадцать.\n"
            " *\n"
            " * Правка этого файла вручную не имеет смысла: он перезаписывается\n"
            " * инструментом emit_people проекта nn.\n"
            " */\n\n"
            "#include <eva/body/person/donors.h>\n\n",
            count);

    fprintf(file, "const lh_usize_t eva_body_person_donors_count = %dU;\n\n", count);

    emit_array_u8(file, "eva_body_person_donors_sex", sex, count);
    emit_array_u8(file, "eva_body_person_donors_age_years", age, count);
    emit_array_u8(file, "eva_body_person_donors_height_cm", height, count);
    emit_array_u8(file, "eva_body_person_donors_weight_kg", weight, count);
    emit_array_u32(file, "eva_body_person_donors_has", has, count);
    emit_array_u8(file, "eva_body_person_donors_heart_rate", heart_rate, count);
    emit_array_u16(file, "eva_body_person_donors_bilirubin_x10", bilirubin, count);
    emit_array_u8(file, "eva_body_person_donors_mean_arterial", mean_arterial, count);
    emit_array_u16(file, "eva_body_person_donors_hba1c_x100", hba1c, count);
    emit_array_u16(file, "eva_body_person_donors_insulin", insulin, count);
    emit_array_u16(file, "eva_body_person_donors_vitamin_d", vitamin_d, count);
    emit_array_u16(file, "eva_body_person_donors_transferrin_x100", transferrin, count);
    emit_array_u16(file, "eva_body_person_donors_albumin_x10", albumin, count);
    emit_array_u16(file, "eva_body_person_donors_alkaline_phosphatase", alkphos, count);

    /* Значения показателей: отдельный проход, в том же порядке доноров. */
    {
        for (int k = 0; k < IND_COUNT; ++k)
        {
            int *values = (int *) calloc((size_t) MAX_PEOPLE, sizeof(int));
            int  n = 0;
            char name[128];

            if (values == NULL)
            {
                fprintf(stderr, "emit_people: нет памяти\n");
                return 1;
            }
            for (int i = 0; i < g_count; ++i)
            {
                const person_t *p = &g_people[i];
                double         scaled = p->v[k];

                if (!is_donor(p))
                {
                    continue;
                }
                if (k == 3)
                {
                    scaled = p->v[k] * 100.0;
                }
                else if (k == 4)
                {
                    scaled = p->v[k] * 10.0;
                }
                else if (k == 6 || k == 7)
                {
                    scaled = p->v[k] * 100.0;
                }
                else if (k == 8)
                {
                    scaled = p->v[k] * 10.0;
                }
                values[n++] = (int) (scaled + 0.5);
            }
            snprintf(name, sizeof(name), "eva_body_person_donors_%s", IND_NAMES[k]);
            if (k == 3)
            {
                snprintf(name, sizeof(name), "eva_body_person_donors_rbc_x100");
            }
            else if (k == 4)
            {
                snprintf(name, sizeof(name), "eva_body_person_donors_wbc_x10");
            }
            else if (k == 6)
            {
                snprintf(name, sizeof(name), "eva_body_person_donors_glucose_x100");
            }
            else if (k == 7)
            {
                snprintf(name, sizeof(name), "eva_body_person_donors_cholesterol_x100");
            }
            else if (k == 8)
            {
                snprintf(name, sizeof(name), "eva_body_person_donors_creatinine_x10");
            }
            if (k == 2 || k == 0 || k == 1)
            {
                emit_array_u8(file, name, values, n);
            }
            else
            {
                emit_array_u16(file, name, values, n);
            }
            free(values);
        }
    }

    fclose(file);

    /* Читаемая копия — для сверки и для глаз. */
    fprintf(csv, "seqn,sex,age,height,weight");
    for (int k = 0; k < IND_COUNT; ++k)
    {
        fprintf(csv, ",%s", IND_NAMES[k]);
    }
    fprintf(csv, ",heart_rate,tbil,map,hba1c,insulin,vitd,tfr,albumin,alk_phos,has\n");
    {
        int n = 0;

        for (int i = 0; i < g_count; ++i)
        {
            const person_t *p = &g_people[i];
            unsigned int   mask = 0U;

            if (!is_donor(p))
            {
                continue;
            }
            for (int k = 0; k < IND_COUNT; ++k)
            {
                if (p->has[k])
                {
                    mask |= (1 << k);
                }
            }
            if (p->has_hr)
            {
                mask |= (1 << 9);
            }
            if (p->has_tbil)
            {
                mask |= (1 << 10);
            }
            if (p->has_map)
            {
                mask |= (1 << 11);
            }
            if (p->has_hba1c)
            {
                mask |= (1 << 12);
            }
            if (p->has_insulin)
            {
                mask |= (1 << 13);
            }
            if (p->has_vitd)
            {
                mask |= (1 << 14);
            }
            if (p->has_tfr)
            {
                mask |= (1u << 15);
            }
            if (p->has_albumin)
            {
                mask |= (1u << 16);
            }
            if (p->has_alkphos)
            {
                mask |= (1u << 17);
            }
            fprintf(csv, "%d,%d,%d,%.4f,%.4f", p->seqn, p->sex, p->age, p->height, p->weight);
            for (int k = 0; k < IND_COUNT; ++k)
            {
                fprintf(csv, ",%.4f", p->v[k]);
            }
            fprintf(csv, ",%.4f,%.4f,%.4f", p->has_hr ? p->hr : 0.0, p->has_tbil ? p->tbil : 0.0,
                    p->has_map ? p->map : 0.0);
            fprintf(csv, ",%.4f,%.4f,%.4f,%.4f", p->has_hba1c ? p->hba1c : 0.0,
                    p->has_insulin ? p->insulin : 0.0, p->has_vitd ? p->vitd : 0.0,
                    p->has_tfr ? p->tfr : 0.0);
            fprintf(csv, ",%.4f,%.4f", p->has_albumin ? p->albumin : 0.0,
                    p->has_alkphos ? p->alkphos : 0.0);
            fprintf(csv, ",%u\n", mask);
            ++n;
        }
        fprintf(stderr, "emit_people: выгружено %d доноров → %s\n", n, path_out);
    }
    fclose(csv);

    free(sex);
    free(age);
    free(height);
    free(weight);
    free(has);
    free(heart_rate);
    return 0;
}
