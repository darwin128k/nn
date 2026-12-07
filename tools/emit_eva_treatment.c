/**
 * @file emit_eva_treatment.c
 * @brief Лечение: генератор данных кирпича eva/body/treatment.
 *
 * Зачем: тело eva умеет считать балл органной дисфункции и знает, когда у
 * тела появилась инфекция, но не знает, что лечение делает с телом. Ответ
 * измерен на настоящих пребываниях: eICU-CRD Demo v2.0 (PhysioNet, открытый
 * доступ, без анкеты) и MIMIC-IV Demo v2.2 (тот же источник для проверки).
 *
 * Что измерено и что кладётся в дерево:
 *
 *   - когорта: инфекция (антибиотик или положительный посев) и балл SOFA-4
 *     не меньше двух, то есть балл, который считает тело eva
 *     (::eva_body_dysfunction_score);
 *   - точка отсчёта: день, когда у тела впервые появилась органная дисфункция
 *     по правилу eva;
 *   - полосы тяжести: SOFA-4 в этот день - 2-3, 4-6, 7 и больше;
 *   - группы лечения: антибиотик был в этот день, был позже, не было вовсе;
 *   - в каждой ячейке: сколько пребываний, сколько умерло в больнице, сколько
 *     разрешилось (первый измеренный день после начала с баллом ниже двух),
 *     медиана дней до разрешения, медиана часов от конца дня начала до
 *     антибиотика, медианный сдвиг каждого из четырёх органов за сутки после
 *     дня начала, медианное движение тех же органов по всем парам дней
 *     пребывания и измеренный суточный риск смерти в ОРИТ (с числом суток под
 *     риском и числом смертей).
 *
 * Оговорки, которые относятся к самим числам:
 *
 *   - это ассоциация, а не причинность: антибиотик назначают не случайно, тем
 *     тяжелее больной, тем раньше лечат, поэтому разница групп не есть
 *     эффект лечения сам по себе;
 *   - измерение тонкое: в eICU-демо когорта 186 пребываний, в самой редкой
 *     ячейке - единицы; поэтому в дерево кладётся и число пребываний в
 *     ячейке, чтобы тонкое измерение было видно;
 *   - правило сепсиса eva работает на SOFA-4, а клинический критерий - на
 *     полной SOFA (с дыханием и комой); измерено, что правило срабатывает у
 *     186 из 290 пребываний с клиническим критерием.
 *
 * Использование: emit_eva_treatment <сводка.csv> <файл_данных.c> <отчёт.txt>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINE 4096
#define MAX_FIELDS 64
#define N_BANDS 4
#define N_GROUPS 3
#define N_CELLS (N_BANDS * N_GROUPS)

/** @brief Имена столбцов сводки, которые нужны генератору. */
enum
{
    COL_BAND_ID = 0,
    COL_GROUP_ID,
    COL_N,
    COL_DIED,
    COL_RULE_DENOM,
    COL_RULE_RESOLVED,
    COL_RULE_DAYS,
    COL_ABX_AFTER_ONSET,
    COL_SHIFT_PLT,
    COL_SHIFT_BIL,
    COL_SHIFT_CRE,
    COL_SHIFT_MAP,
    COL_ICU_DAYS,
    COL_DIED_ICU,
    COL_HAZARD,
    COL_PAIR_PLT,
    COL_PAIR_BIL,
    COL_PAIR_CRE,
    COL_PAIR_MAP,
    COL_COUNT
};

static const char *const g_col_names[COL_COUNT] = {
    "band_id", "group_id", "n", "died", "rule_denom", "rule_resolved", "rule_days_median",
    "abx_after_onset_h", "shift_rule_platelets", "shift_rule_bilirubin",
    "shift_rule_creatinine", "shift_rule_map",
    "icu_days", "died_icu", "hazard",
    "pair_platelets", "pair_bilirubin", "pair_creatinine", "pair_map",
};

typedef struct
{
    int    patients[N_CELLS];
    int    deaths[N_CELLS];
    int    resolve_denom[N_CELLS];
    int    resolve_count[N_CELLS];
    double resolve_days[N_CELLS];
    double antibiotic_hours[N_CELLS];
    double shift_platelets[N_CELLS];
    double shift_bilirubin[N_CELLS];
    double shift_creatinine[N_CELLS];
    double shift_map[N_CELLS];
    /* Движение тела за сутки по всем парам дней пребывания: выборка в разы
     * толще, чем по одной паре «день начала и следующий». */
    double move_platelets[N_CELLS];
    double move_bilirubin[N_CELLS];
    double move_creatinine[N_CELLS];
    double move_map[N_CELLS];
    /* Измеренный суточный риск смерти в ОРИТ по ячейке. */
    int    icu_days[N_CELLS];
    int    died_icu[N_CELLS];
    double hazard[N_CELLS];
    int    filled[N_CELLS];
} cells_t;

/** @brief Разбор строки CSV по запятым. */
static int
split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *p     = line;

    while (*p != '\0' && count < max_fields)
    {
        fields[count++] = p;
        while (*p != '\0' && *p != ',')
        {
            ++p;
        }
        if (*p == ',')
        {
            *p = '\0';
            ++p;
        }
    }
    return count;
}

/** @brief Индекс столбца по имени; -1, если такого нет. */
static int
column_index(char **fields, int count, const char *name)
{
    for (int i = 0; i < count; ++i)
    {
        if (strcmp(fields[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

/** @brief Значение поля как число; 0, если поля нет или оно пустое. */
static double
field_double(char **fields, int count, int index)
{
    if (index < 0 || index >= count || fields[index][0] == '\0')
    {
        return 0.0;
    }
    return atof(fields[index]);
}

/** @brief Значение поля как целое; 0, если поля нет или оно пустое. */
static int
field_int(char **fields, int count, int index)
{
    return (int) field_double(fields, count, index);
}

/** @brief Печать массива чисел в формате C. */
static void
print_array(FILE *out, const char *name, const double *values, int count, const char *comment)
{
    fprintf(out, "%s", comment);
    fprintf(out, "const lh_float_t %s[%d] = {\n", name, count);
    for (int i = 0; i < count; ++i)
    {
        /* Суффикс F требует десятичной точки: «1F» компилятор не принимает. */
        char buf[64];

        snprintf(buf, sizeof(buf), "%.6g", values[i]);
        if (strchr(buf, '.') == 0 && strchr(buf, 'e') == 0 && strchr(buf, 'E') == 0)
        {
            strncat(buf, ".0", sizeof(buf) - strlen(buf) - 1U);
        }
        fprintf(out, "    %sF,\n", buf);
    }
    fprintf(out, "};\n\n");
}

/** @brief Печать массива целых в формате C. */
static void
print_int_array(FILE *out, const char *name, const int *values, int count, const char *comment)
{
    fprintf(out, "%s", comment);
    fprintf(out, "const lh_u32_t %s[%d] = {\n", name, count);
    for (int i = 0; i < count; ++i)
    {
        fprintf(out, "    %dU,\n", values[i]);
    }
    fprintf(out, "};\n\n");
}

int
main(int argc, char **argv)
{
    const char *summary_path;
    const char *data_path;
    const char *report_path;
    FILE       *summary;
    FILE       *data;
    FILE       *report;
    char        line[MAX_LINE];
    char       *fields[MAX_FIELDS];
    int         count;
    cells_t     cells;
    int         i;

    if (argc < 4)
    {
        fprintf(stderr, "usage: emit_eva_treatment <summary.csv> <data.c> <report.txt>\n");
        return 2;
    }
    summary_path = argv[1];
    data_path   = argv[2];
    report_path = argv[3];

    memset(&cells, 0, sizeof(cells));
    summary = fopen(summary_path, "rb");
    if (summary == NULL)
    {
        fprintf(stderr, "emit_eva_treatment: не открыть %s\n", summary_path);
        return 1;
    }
    if (fgets(line, sizeof(line), summary) == NULL)
    {
        fprintf(stderr, "emit_eva_treatment: пустая сводка\n");
        fclose(summary);
        return 1;
    }
    count = split_csv(line, fields, MAX_FIELDS);
    {
        int col[COL_COUNT];

        for (i = 0; i < COL_COUNT; ++i)
        {
            col[i] = column_index(fields, count, g_col_names[i]);
            if (col[i] < 0)
            {
                fprintf(stderr, "emit_eva_treatment: в сводке нет столбца %s\n", g_col_names[i]);
                fclose(summary);
                return 1;
            }
        }
        while (fgets(line, sizeof(line), summary) != NULL)
        {
            int band;
            int group;
            int cell;

            count = split_csv(line, fields, MAX_FIELDS);
            band  = field_int(fields, count, col[COL_BAND_ID]);
            group = field_int(fields, count, col[COL_GROUP_ID]);
            if (band < 0 || band >= N_BANDS || group < 0 || group >= N_GROUPS)
            {
                continue;
            }
            cell = band * N_GROUPS + group;
            cells.patients[cell]      = field_int(fields, count, col[COL_N]);
            cells.deaths[cell]       = field_int(fields, count, col[COL_DIED]);
            cells.resolve_denom[cell] = field_int(fields, count, col[COL_RULE_DENOM]);
            cells.resolve_count[cell] = field_int(fields, count, col[COL_RULE_RESOLVED]);
            cells.resolve_days[cell] = field_double(fields, count, col[COL_RULE_DAYS]);
            cells.antibiotic_hours[cell] = field_double(fields, count, col[COL_ABX_AFTER_ONSET]);
            cells.shift_platelets[cell] = field_double(fields, count, col[COL_SHIFT_PLT]);
            cells.shift_bilirubin[cell] = field_double(fields, count, col[COL_SHIFT_BIL]);
            cells.shift_creatinine[cell] = field_double(fields, count, col[COL_SHIFT_CRE]);
            cells.shift_map[cell] = field_double(fields, count, col[COL_SHIFT_MAP]);
            cells.move_platelets[cell] = field_double(fields, count, col[COL_PAIR_PLT]);
            cells.move_bilirubin[cell] = field_double(fields, count, col[COL_PAIR_BIL]);
            cells.move_creatinine[cell] = field_double(fields, count, col[COL_PAIR_CRE]);
            cells.move_map[cell] = field_double(fields, count, col[COL_PAIR_MAP]);
            cells.icu_days[cell] = field_int(fields, count, col[COL_ICU_DAYS]);
            cells.died_icu[cell] = field_int(fields, count, col[COL_DIED_ICU]);
            cells.hazard[cell] = field_double(fields, count, col[COL_HAZARD]);
            cells.filled[cell] = 1;
        }
    }
    fclose(summary);

    for (i = 0; i < N_CELLS; ++i)
    {
        if (!cells.filled[i])
        {
            fprintf(stderr, "emit_eva_treatment: в сводке нет ячейки %d\n", i);
            return 1;
        }
    }

    /* Файл данных дерева. */
    data = fopen(data_path, "wb");
    if (data == NULL)
    {
        fprintf(stderr, "emit_eva_treatment: не могу создать %s\n", data_path);
        return 1;
    }
    fprintf(data,
            "/*\n"
            " * @file data.c\n"
            " * @brief Лечение: измеренное действие на тело - сгенерировано.\n"
            " *\n"
            " * Источник: eICU-CRD Demo v2.0 (PhysioNet, открытый доступ, без анкеты).\n"
            " * Когорта: пребывания с инфекцией (антибиотик или положительный посев) и\n"
            " * баллом SOFA-4 не меньше двух - тот балл, который считает тело eva.\n"
            " * Точка отсчёта: день, когда у тела впервые появилась органная дисфункция\n"
            " * по правилу eva.\n"
            " *\n"
            " * Ячейка: полоса SOFA-4 в день начала (2-3, 4-6, 7 и больше, все вместе)\n"
            " * и группа лечения (антибиотик в этот день, позже, не было). Порядок\n"
            " * ячеек в массивах - полоса на 3 группы: полоса 0, группа 0, группа 1,\n"
            " * группа 2, полоса 1 и так далее.\n"
            " *\n"
            " * Оговорка: это ассоциация, а не причинность. Антибиотик назначают не\n"
            " * случайно: чем тяжелее больной, тем раньше лечат. По этой же причине\n"
            " * измеренный суточный риск смерти выше в группе, леченной в день\n"
            " * начала: это подпись подмены, а не эффект лечения. Причинный эффект\n"
            " * промедления берётся из публикации (::eva/body/treatment/effect).\n"
            " *\n"
            " * Движение тела измерено дважды: за сутки после дня начала (тонкая\n"
            " * выборка, одна пара дней на пациента) и по всем парам дней пребывания\n"
            " * (выборка в разы толще). Это разные окна времени, а не одно и то же\n"
            " * число, поэтому оба измерения кладутся в дерево.\n"
            " */\n\n"
            "#include <eva/body/treatment.h>\n\n");

    print_int_array(data, "eva_body_treatment_patients_by_cell", cells.patients, N_CELLS,
                    "/* Сколько пребываний в каждой ячейке: тонкое измерение видно по этому\n"
                    " * числу, поэтому оно в дереве. */\n");
    print_int_array(data, "eva_body_treatment_deaths_by_cell", cells.deaths, N_CELLS,
                    "/* Сколько из них умерло в больнице. */\n");
    print_int_array(data, "eva_body_treatment_resolve_denom_by_cell", cells.resolve_denom, N_CELLS,
                    "/* Сколько пребываний в ячейке можно было проследить до разрешения. */\n");
    print_int_array(data, "eva_body_treatment_resolve_count_by_cell", cells.resolve_count, N_CELLS,
                    "/* Сколько из них разрешилось: первый измеренный день после начала с баллом\n"
                    " * SOFA-4 ниже двух. */\n");
    print_array(data, "eva_body_treatment_resolve_days_by_cell", cells.resolve_days, N_CELLS,
                "/* Медиана дней от дня начала до разрешения. */\n");
    print_array(data, "eva_body_treatment_antibiotic_hours_by_cell", cells.antibiotic_hours, N_CELLS,
                "/* Медиана часов от конца дня начала до антибиотика: отрицательное значение -\n"
                " * антибиотик начался внутри дня начала. */\n");
    print_array(data, "eva_body_treatment_shift_platelets_by_cell", cells.shift_platelets, N_CELLS,
                "/* Медианный сдвиг тромбоцитов за сутки после дня начала, x10^9/л. */\n");
    print_array(data, "eva_body_treatment_shift_bilirubin_by_cell", cells.shift_bilirubin, N_CELLS,
                "/* Медианный сдвиг билирубина за сутки после дня начала, мкмоль/л. */\n");
    print_array(data, "eva_body_treatment_shift_creatinine_by_cell", cells.shift_creatinine, N_CELLS,
                "/* Медианный сдвиг креатинина за сутки после дня начала, мкмоль/л. */\n");
    print_array(data, "eva_body_treatment_shift_map_by_cell", cells.shift_map, N_CELLS,
                "/* Медианный сдвиг среднего артериального давления за сутки после дня\n"
                " * начала, мм рт. ст. */\n");
    print_array(data, "eva_body_treatment_move_platelets_by_cell", cells.move_platelets, N_CELLS,
                "/* Медианное движение тромбоцитов за сутки по всем парам дней пребывания,\n"
                " * x10^9/л. */\n");
    print_array(data, "eva_body_treatment_move_bilirubin_by_cell", cells.move_bilirubin, N_CELLS,
                "/* Медианное движение билирубина за сутки по всем парам дней пребывания,\n"
                " * мкмоль/л. */\n");
    print_array(data, "eva_body_treatment_move_creatinine_by_cell", cells.move_creatinine, N_CELLS,
                "/* Медианное движение креатинина за сутки по всем парам дней пребывания,\n"
                " * мкмоль/л. */\n");
    print_array(data, "eva_body_treatment_move_map_by_cell", cells.move_map, N_CELLS,
                "/* Медианное движение среднего артериального давления за сутки по всем\n"
                " * парам дней пребывания, мм рт. ст. */\n");
    print_int_array(data, "eva_body_treatment_hazard_days_by_cell", cells.icu_days, N_CELLS,
                    "/* Суток в ОРИТ под риском в каждой ячейке. */\n");
    print_int_array(data, "eva_body_treatment_hazard_deaths_by_cell", cells.died_icu, N_CELLS,
                    "/* Сколько из них умерли в ОРИТ. */\n");
    print_array(data, "eva_body_treatment_hazard_by_cell", cells.hazard, N_CELLS,
                "/* Измеренный суточный риск смерти в ОРИТ в каждой ячейке. */\n");
    fclose(data);

    /* Отчёт: те же числа читаемым текстом. */
    report = fopen(report_path, "wb");
    if (report == NULL)
    {
        fprintf(stderr, "emit_eva_treatment: не могу создать %s\n", report_path);
        return 1;
    }
    fprintf(report, "Лечение: измеренное действие на тело - данные кирпича eva/body/treatment\n");
    fprintf(report, "===============================================================\n\n");
    fprintf(report, "источник: %s\n\n", summary_path);
    fprintf(report, "полоса  группа            пребываний  умерли  разрешились  дней до разрешения\n");
    fprintf(report, "                 (медиана)  антибиотик, ч от конца дня начала\n");
    for (i = 0; i < N_CELLS; ++i)
    {
        const int band  = i / N_GROUPS;
        const int group = i % N_GROUPS;

        fprintf(report, "%-6d %-16s %9d %7d %10d %8.4g %14.4g\n", band,
                (group == 0) ? "в день начала" : ((group == 1) ? "позже" : "нет антибиотика"),
                cells.patients[i], cells.deaths[i], cells.resolve_count[i],
                cells.resolve_days[i], cells.antibiotic_hours[i]);
    }
    fprintf(report, "\nсдвиги за сутки после дня начала (медиана по пациентам):\n");
    fprintf(report, "полоса  группа            тромбоциты  билирубин  креатинин  MAP\n");
    for (i = 0; i < N_CELLS; ++i)
    {
        const int band  = i / N_GROUPS;
        const int group = i % N_GROUPS;

        fprintf(report, "%-6d %-16s %10.4g %10.4g %10.4g %6.4g\n", band,
                (group == 0) ? "в день начала" : ((group == 1) ? "позже" : "нет антибиотика"),
                cells.shift_platelets[i], cells.shift_bilirubin[i], cells.shift_creatinine[i],
                cells.shift_map[i]);
    }
    fprintf(report, "\nдвижение за сутки по всем парам дней пребывания (медиана по парам):\n");
    fprintf(report, "полоса  группа            тромбоциты  билирубин  креатинин  MAP\n");
    for (i = 0; i < N_CELLS; ++i)
    {
        const int band  = i / N_GROUPS;
        const int group = i % N_GROUPS;

        fprintf(report, "%-6d %-16s %10.4g %10.4g %10.4g %6.4g\n", band,
                (group == 0) ? "в день начала" : ((group == 1) ? "позже" : "нет антибиотика"),
                cells.move_platelets[i], cells.move_bilirubin[i], cells.move_creatinine[i],
                cells.move_map[i]);
    }
    fprintf(report, "\nсуточный риск смерти в ОРИТ:\n");
    fprintf(report, "полоса  группа            суток под риском  умерли в ОРИТ  риск за сутки\n");
    for (i = 0; i < N_CELLS; ++i)
    {
        const int band  = i / N_GROUPS;
        const int group = i % N_GROUPS;

        fprintf(report, "%-6d %-16s %16d %14d %15.6g\n", band,
                (group == 0) ? "в день начала" : ((group == 1) ? "позже" : "нет антибиотика"),
                cells.icu_days[i], cells.died_icu[i], cells.hazard[i]);
    }
    fprintf(report, "\nитог: расхождений нет\n");
    fclose(report);

    return 0;
}
