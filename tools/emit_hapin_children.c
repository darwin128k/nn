/* emit_hapin_children.c — детские измерения из полного набора HAPIN.
 *
 * usage: emit_hapin_children <cform.tab> <out.csv>
 *
 * Источник: HAPIN Trial Deidentified 1.0 Full Datasets (UNC Dataverse,
 * doi:10.15139/S3/E5YIFW), файл HAPIN_Cform_ITT_20230728_unfmt.tab. Набор
 * открытый: все файлы unrestricted, заявка на доступ не нужна.
 *
 * Что в форме ребёнка (Cform):
 *   c31_*  — визит здоровья (1, 3, 6, 9, 12 мес): частота дыхания, посчитанная
 *            вручную за две минуты по 60 с, и насыщение тремя замерами
 *            (60, 90, 120 с) пульсоксиметром Masimo Rad G;
 *   c36a_* — визит развития: те же измерения плюс поведение ребёнка во время
 *            насыщения (спит / бодрствует / плачет);
 *   c36_*  — визит по болезни;
 *   c40_*  — эпизод пневмонии.
 *
 * Для нормы здорового ребёнка годятся визиты здоровья (c31) и визиты развития
 * (c36a). Визиты по болезни — это больные дети, они в норму здоровых не идут;
 * мы их считаем, но не берём.
 *
 * Что отдаём:
 *   out.csv — по строке на визит с измерениями: сайт, домохозяйство, вид
 *     визита, возраст в месяцах, пол, два счёта дыхания, метод, три замера
 *     насыщения, поведение;
 *   отчёт в stdout — сколько детей и измерений по сайтам и видам визитов.
 *
 * Файл табличный: 1003 столбца, значения в кавычках, разделитель — табуляция.
 * Стандартные разделители here не годятся: в кавычках бывают табуляции, и
 * имена столбцов повторяются. Поэтому свой разбор, а из строки берутся только
 * нужные поля: держать все 1003 столбца для каждой из 29 тысяч строк — это
 * полгигабайта памяти ради ничего.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Максимум столбцов в форме. */
#define MAX_COLS 2048

/** @brief Максимум строк данных. */
#define MAX_ROWS 200000

/** @brief Длина строки таблицы. */
#define LINE_MAX 65536

/** @brief Максимум домохозяйств. */
#define MAX_HH 1000000

/** @brief Число сайтов в отчёте. */
#define SITE_COUNT 8

/** @brief Визит здоровья. */
#define VISIT_HEALTH 0

/** @brief Визит развития. */
#define VISIT_DEVELOP 1

/** @brief Визит по болезни. */
#define VISIT_ILLNESS 2

/** @brief Визит при рождении. */
#define VISIT_BIRTH 3

/**
 * @brief Одно измерение: визит к ребёнку с его возрастом и числами.
 */
typedef struct
{
    char   site[32];
    long   hhid;
    int    sex;
    double age;
    double rr1;
    double rr2;
    double method;
    double oxy[3];
    double behave;
    int    visit;
    int    has_oxy;
    int    illness_none;
    int    illness_cough;
    int    illness_fast_breath;
    int    illness_diff_breath;
    int    illness_diarrhea;
} child_t;

/**
 * @brief Домохозяйство: сайт и пол ребёнка.
 */
typedef struct
{
    char site[32];
    int  sex;
} hh_t;

/**
 * @brief Снять кавычки.
 *
 * @param value Значение из файла.
 * @return Значение без кавычек.
 */
char *unquote(char *value)
{
    size_t length = strlen(value);

    if (length >= 2U && value[0] == '"' && value[length - 1U] == '"')
    {
        value[length - 1U] = '\0';
        value += 1;
    }

    return value;
}

/**
 * @brief Разделить строку на поля по табуляции с учётом кавычек.
 *
 * @param line Строка.
 * @param cells Куда класть значения.
 * @param max Максимум полей.
 * @return Число полей, -1 при переполнении.
 */
int split_tsv(char *line, char **cells, int max)
{
    int  count = 0;
    int  quoted = 0;
    char *cursor = line;

    cells[count++] = line;

    while (*cursor != '\0')
    {
        if (*cursor == '"')
        {
            quoted = !quoted;
        } else if (*cursor == '\t' && quoted == 0)
        {
            *cursor = '\0';
            if (count >= max)
            {
                return -1;
            }

            cells[count++] = cursor + 1;
        }

        cursor += 1;
    }

    return count;
}

/**
 * @brief Значение пустое или нет данных.
 *
 * @param value Значение.
 * @return 1 - данных нет.
 */
int is_empty(const char *value)
{
    if (value == NULL || value[0] == '\0')
    {
        return 1;
    }

    return strcmp(value, "\"\"") == 0 ? 1 : 0;
}

/**
 * @brief Найти номер столбца по имени.
 *
 * @param header Имена столбцов.
 * @param cols Число столбцов.
 * @param name Имя.
 * @return Номер столбца или -1.
 */
int column_index(char **header, int cols, const char *name)
{
    int i;

    for (i = 0; i < cols; ++i)
    {
        if (strcmp(header[i], name) == 0)
        {
            return i;
        }
    }

    return -1;
}

/**
 * @brief Значение столбца как число.
 *
 * @param cells Поля строки.
 * @param cols Число столбцов.
 * @param index Номер столбца.
 * @param out Значение.
 * @return 1 - число есть.
 */
int cell_number(char **cells, int cols, int index, double *out)
{
    if (index < 0 || index >= cols || is_empty(cells[index]))
    {
        return 0;
    }

    *out = atof(cells[index]);

    return 1;
}

/**
 * @brief Значение столбца строки, если оно есть.
 *
 * @param cells Поля строки.
 * @param cols Число столбцов.
 * @param index Номер столбца.
 * @param out Значение.
 * @return 1 - значение есть.
 */
int cell_text(char **cells, int cols, int index, char **out)
{
    if (index < 0 || index >= cols || is_empty(cells[index]))
    {
        return 0;
    }

    *out = cells[index];

    return 1;
}

/**
 * @brief Основной разбор.
 *
 * @param argc Число аргументов.
 * @param argv Аргументы.
 * @return Код возврата.
 */
int main(int argc, char **argv)
{
    FILE    *file = NULL;
    FILE    *out = NULL;
    char    *line = NULL;
    char    *cells[MAX_COLS];
    char    *header[MAX_COLS];
    child_t *rows = NULL;
    hh_t    *hh = NULL;
    int      cols = 0;
    int      row_count = 0;
    int      i;
    int      j;
    int      idx_site;
    int      idx_hhid;
    int      idx_sex;
    int      idx_c30_age;
    int      idx_c31_age;
    int      idx_c31_rr1;
    int      idx_c31_rr2;
    int      idx_c31_method;
    int      idx_c31_oxy[3];
    int      idx_c36a_age;
    int      idx_c36a_rr1;
    int      idx_c36a_rr2;
    int      idx_c36a_method;
    int      idx_c36a_oxy[3];
    int      idx_c36a_behave;
    int      idx_c36_age;
    int      idx_c36_rr1;
    int      idx_c31_ill_none;
    int      idx_c31_ill_cough;
    int      idx_c31_ill_fast;
    int      idx_c31_ill_diff;
    int      idx_c31_ill_diar;
    int      site_rows[SITE_COUNT];
    int      site_meas[SITE_COUNT];
    int      visit_meas[4];
    int      complete = 0;
    int      total = 0;
    int      illness = 0;
    int      birth = 0;
    char     site_name[SITE_COUNT][32];

    if (argc < 3)
    {
        fprintf(stderr, "usage: emit_hapin_children <cform.tab> <out.csv>\n");
        return 1;
    }

    file = fopen(argv[1], "rb");
    if (file == NULL)
    {
        fprintf(stderr, "emit_hapin_children: не открылся %s\n", argv[1]);
        return 1;
    }

    out = fopen(argv[2], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "emit_hapin_children: не открылся %s на запись\n", argv[2]);
        fclose(file);
        return 1;
    }

    line = malloc(LINE_MAX);
    rows = malloc(sizeof(child_t) * MAX_ROWS);
    hh = calloc((size_t) MAX_HH, sizeof(hh_t));

    if (line == NULL || rows == NULL || hh == NULL)
    {
        fprintf(stderr, "emit_hapin_children: не хватило памяти\n");
        return 1;
    }

    if (fgets(line, LINE_MAX, file) == NULL)
    {
        fprintf(stderr, "emit_hapin_children: пустой файл\n");
        return 1;
    }

    cols = split_tsv(line, header, MAX_COLS);
    if (cols <= 0)
    {
        fprintf(stderr, "emit_hapin_children: не разобралась шапка\n");
        return 1;
    }

    for (i = 0; i < cols; ++i)
    {
        header[i] = unquote(header[i]);
    }

    idx_site = column_index(header, cols, "irc");
    idx_hhid = column_index(header, cols, "hhid");
    idx_sex = column_index(header, cols, "c30_sex");
    idx_c30_age = column_index(header, cols, "c30_age");
    idx_c31_age = column_index(header, cols, "c31_age");
    idx_c31_rr1 = column_index(header, cols, "c31_rr1");
    idx_c31_rr2 = column_index(header, cols, "c31_rr2");
    idx_c31_method = column_index(header, cols, "c31_rr_method");
    idx_c31_oxy[0] = column_index(header, cols, "c31_oxy_60");
    idx_c31_oxy[1] = column_index(header, cols, "c31_oxy_90");
    idx_c31_oxy[2] = column_index(header, cols, "c31_oxy_120");
    idx_c36a_age = column_index(header, cols, "c36a_age");
    idx_c36a_rr1 = column_index(header, cols, "c36a_rr1");
    idx_c36a_rr2 = column_index(header, cols, "c36a_rr2");
    idx_c36a_method = column_index(header, cols, "c36a_rr_method");
    idx_c36a_oxy[0] = column_index(header, cols, "c36a_oxy_60");
    idx_c36a_oxy[1] = column_index(header, cols, "c36a_oxy_90");
    idx_c36a_oxy[2] = column_index(header, cols, "c36a_oxy_120");
    idx_c36a_behave = column_index(header, cols, "c36a_behave_oxy");
    idx_c36_age = column_index(header, cols, "c36_age");
    idx_c36_rr1 = column_index(header, cols, "c36_rr1");
    idx_c31_ill_none = column_index(header, cols, "c31_illness_None");
    idx_c31_ill_cough = column_index(header, cols, "c31_illness_cough");
    idx_c31_ill_fast = column_index(header, cols, "c31_illness_breath");
    idx_c31_ill_diff = column_index(header, cols, "c31_illness_Diffbreath");
    idx_c31_ill_diar = column_index(header, cols, "c31_illness_Diarrhea");

    fprintf(stderr, "столбцов: %d\n", cols);

    while (fgets(line, LINE_MAX, file) != NULL)
    {
        char *copy = strdup(line);
        int   count;

        if (copy == NULL)
        {
            break;
        }

        count = split_tsv(copy, cells, MAX_COLS);

        if (count <= 0 || row_count >= MAX_ROWS)
        {
            free(copy);
            continue;
        }

        {
            child_t *row = &rows[row_count];
            char    *text = NULL;
            double   number = 0.0;
            int      k;

            memset(row, 0, sizeof(child_t));
            row->has_oxy = 1;

            if (cell_text(cells, cols, idx_site, &text) != 0)
            {
                snprintf(row->site, sizeof(row->site), "%s", unquote(text));
            }

            if (cell_text(cells, cols, idx_hhid, &text) != 0)
            {
                row->hhid = atol(text);
            }

            if (cell_number(cells, cols, idx_sex, &number) != 0)
            {
                row->sex = (int) number;
            }

            if (cell_number(cells, cols, idx_c31_age, &number) != 0)
            {
                row->visit = VISIT_HEALTH;
                row->age = number;
            } else if (cell_number(cells, cols, idx_c36a_age, &number) != 0)
            {
                row->visit = VISIT_DEVELOP;
                row->age = number;
            } else if (cell_number(cells, cols, idx_c36_age, &number) != 0)
            {
                row->visit = VISIT_ILLNESS;
                row->age = number;
            } else if (cell_number(cells, cols, idx_c30_age, &number) != 0)
            {
                row->visit = VISIT_BIRTH;
                row->age = number;
            } else
            {
                free(copy);
                continue;
            }

            if (row->visit == VISIT_HEALTH)
            {
                (void) cell_number(cells, cols, idx_c31_rr1, &row->rr1);
                (void) cell_number(cells, cols, idx_c31_rr2, &row->rr2);
                (void) cell_number(cells, cols, idx_c31_method, &row->method);

                (void) cell_number(cells, cols, idx_c31_ill_none, &number);
                row->illness_none = (int) number;
                (void) cell_number(cells, cols, idx_c31_ill_cough, &number);
                row->illness_cough = (int) number;
                (void) cell_number(cells, cols, idx_c31_ill_fast, &number);
                row->illness_fast_breath = (int) number;
                (void) cell_number(cells, cols, idx_c31_ill_diff, &number);
                row->illness_diff_breath = (int) number;
                (void) cell_number(cells, cols, idx_c31_ill_diar, &number);
                row->illness_diarrhea = (int) number;

                for (k = 0; k < 3; ++k)
                {
                    if (cell_number(cells, cols, idx_c31_oxy[k], &row->oxy[k]) == 0)
                    {
                        row->oxy[k] = -1.0;
                        row->has_oxy = 0;
                    }
                }
            } else if (row->visit == VISIT_DEVELOP)
            {
                (void) cell_number(cells, cols, idx_c36a_rr1, &row->rr1);
                (void) cell_number(cells, cols, idx_c36a_rr2, &row->rr2);
                (void) cell_number(cells, cols, idx_c36a_method, &row->method);
                (void) cell_number(cells, cols, idx_c36a_behave, &row->behave);

                for (k = 0; k < 3; ++k)
                {
                    if (cell_number(cells, cols, idx_c36a_oxy[k], &row->oxy[k]) == 0)
                    {
                        row->oxy[k] = -1.0;
                        row->has_oxy = 0;
                    }
                }
            } else if (row->visit == VISIT_ILLNESS)
            {
                (void) cell_number(cells, cols, idx_c36_rr1, &row->rr1);
            }

            free(copy);
        }

        row_count += 1;
    }

    fclose(file);
    fprintf(stderr, "строк данных: %d\n", row_count);

    /* Пол и сайт — по домохозяйству: они записаны один раз, при рождении. */
    for (i = 0; i < row_count; ++i)
    {
        if (rows[i].hhid < 0 || rows[i].hhid >= MAX_HH)
        {
            continue;
        }

        if (hh[rows[i].hhid].site[0] == '\0' && rows[i].site[0] != '\0')
        {
            snprintf(hh[rows[i].hhid].site, sizeof(hh[rows[i].hhid].site), "%s", rows[i].site);
        }

        if (hh[rows[i].hhid].sex == 0 && rows[i].sex != 0)
        {
            hh[rows[i].hhid].sex = rows[i].sex;
        }
    }

    fprintf(out, "site,hhid,visit,age_months,sex,rr1,rr2,rr_method,spo2_60,spo2_90,spo2_120,behave,"
            "ill_none,ill_cough,ill_fast,ill_diff,ill_diar\n");

    for (i = 0; i < SITE_COUNT; ++i)
    {
        site_rows[i] = 0;
        site_meas[i] = 0;
    }

    for (i = 0; i < 4; ++i)
    {
        visit_meas[i] = 0;
    }

    for (i = 0; i < row_count; ++i)
    {
        const child_t *row = &rows[i];
        int           site_index = 0;

        if (row->visit == VISIT_ILLNESS)
        {
            if (row->rr1 > 0.0)
            {
                illness += 1;
            }

            continue;
        }

        if (row->visit == VISIT_BIRTH)
        {
            birth += 1;
            continue;
        }

        if (row->age <= 0.0)
        {
            continue;
        }

        for (j = 0; j < SITE_COUNT; ++j)
        {
            if (site_name[j][0] == '\0')
            {
                snprintf(site_name[j], sizeof(site_name[j]), "%s", row->site);
                site_index = j;
                break;
            }

            if (strcmp(site_name[j], row->site) == 0)
            {
                site_index = j;
                break;
            }
        }

        site_rows[site_index] += 1;

        if (row->rr1 > 0.0 || row->rr2 > 0.0)
        {
            visit_meas[row->visit] += 1;
            site_meas[site_index] += 1;
            total += 1;
        }

        if (row->has_oxy == 1 && row->rr1 > 0.0 && row->rr2 > 0.0)
        {
            complete += 1;
        }

        fprintf(out, "%s,%ld,%s,%.1f,%d,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%d,%d,%d,%d,%d\n",
                row->site, row->hhid,
                (row->visit == VISIT_HEALTH) ? "health" : "development", row->age,
                (row->hhid < MAX_HH) ? hh[row->hhid].sex : 0, row->rr1, row->rr2, row->method,
                row->oxy[0],
                row->oxy[1], row->oxy[2], row->behave, row->illness_none, row->illness_cough,
                row->illness_fast_breath, row->illness_diff_breath, row->illness_diarrhea);
    }

    fclose(out);

    printf("строк в таблице: %d\n", row_count);
    printf("визитов при рождении: %d\n", birth);
    printf("визитов здоровья с измерениями дыхания: %d\n", visit_meas[VISIT_HEALTH]);
    printf("визитов развития с измерениями дыхания: %d\n", visit_meas[VISIT_DEVELOP]);
    printf("визитов по болезни с дыханием (в норму не идут): %d\n", illness);
    printf("визитов с полными данными (2 счёта + 3 насыщения): %d\n", complete);
    printf("измерений дыхания всего: %d\n", total);
    printf("по сайтам:\n");

    for (i = 0; i < SITE_COUNT; ++i)
    {
        if (site_name[i][0] == '\0')
        {
            continue;
        }

        printf("  %-12s визитов %6d, измерений дыхания %6d\n", site_name[i], site_rows[i],
               site_meas[i]);
    }

    return 0;
}
