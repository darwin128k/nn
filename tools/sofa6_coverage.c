/**
 * @file sofa6_coverage.c
 * @brief Полнота шести компонентов SOFA в собранных состояниях MIMIC-IV.
 *
 * Зачем: SOFA-4 (nn/src/sofa.h) ограничена 0…16 - в Sepsis-2019 и VitalDB нет
 * GCS, PaO₂, FiO₂ и вазопрессоров. В MIMIC-IV они есть: build_mimic_states
 * собирает gcs, pao2, fio2, urine_ml и дозы вазопрессоров. Инструмент меряет,
 * сколько строк закрывают все шесть компонентов, и считает полную SOFA там,
 * где данных хватает. Ничего не выдумывает: отсутствующий компонент - это
 * "нет данных", а не ноль баллов, поэтому строка без полного набора в сумму
 * не идёт.
 *
 * Пороги берутся из nn/src/sofa.h - одно место на все инструменты: там же
 * описаны компоненты дыхания, ЦНС и ССС с дозами вазопрессоров
 * (Vincent et al., Intensive Care Med 1996).
 *
 * Вход: out/mimic_states.csv (собирается build_mimic_states).
 * Выход: отчёт (текст) и CSV по строкам.
 *
 * Запуск: sofa6_coverage <mimic_states.csv> <отчёт.txt> <строки.csv>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sofa.h"

#define MAX_LINE 65536
#define MAX_FIELDS 256
#define MAX_ROWS 8192

/* Компоненты полной SOFA. */
#define C_COAG 0
#define C_LIVER 1
#define C_CARDIO 2
#define C_CNS 3
#define C_RESP 4
#define C_RENAL 5
#define N_COMP 6

static const char *const g_comp_name[N_COMP] = {
    "свёртывание (тромбоциты)", "печень (билирубин)", "ССС (MAP, вазопрессоры)",
    "ЦНС (GCS)",               "дыхание (PaO2/FiO2)", "почки (креатинин, диурез)",
};

/* ------------------------------------------------------------------------- */
/* Разбор CSV                                                                 */
/* ------------------------------------------------------------------------- */

/**
 * @brief Разбивает строку CSV на поля по запятым, учитывая кавычки.
 * @param line Строка, которую править можно (буфер правится на месте).
 * @param fields Массив указателей на поля.
 * @param max_fields Сколько полей помещается в массив.
 * @return Число полей в строке.
 */
static int
split_csv(char *line, char **fields, int max_fields)
{
    int   n   = 0;
    char *p   = line;
    int   inq = 0;

    if (max_fields <= 0)
    {
        return 0;
    }
    fields[n++] = p;
    for (; *p != '\0'; ++p)
    {
        if (inq)
        {
            if (*p == '"')
            {
                if (p[1] == '"')
                {
                    ++p;
                }
                else
                {
                    inq = 0;
                }
            }
        }
        else if (*p == '"')
        {
            inq = 1;
        }
        else if (*p == ',')
        {
            *p = '\0';
            if (n < max_fields)
            {
                fields[n++] = p + 1;
            }
        }
    }
    return n;
}

/**
 * @brief Ищет номер колонки по имени в шапке.
 * @param fields Поля шапки.
 * @param n_fields Число полей шапки.
 * @param name Имя колонки.
 * @return Номер колонки или -1, если колонки нет.
 */
static int
find_col(char **fields, int n_fields, const char *name)
{
    for (int i = 0; i < n_fields; ++i)
    {
        if (strcmp(fields[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

/**
 * @brief Читает число из поля; пустое поле даёт 0.
 * @param text Поле.
 * @param out Куда положить значение.
 * @return 1, если значение разобрано.
 */
static int
parse_num(const char *text, double *out)
{
    if (text == NULL || text[0] == '\0')
    {
        return 0;
    }
    char  *end = NULL;
    double v   = strtod(text, &end);
    if (end == text)
    {
        return 0;
    }
    *out = v;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Сбор состояний                                                              */
/* ------------------------------------------------------------------------- */

typedef struct
{
    char   caseid[64];
    int    day;
    double sofa4;
    int    sofa4_ok;
    int    sofa6;
    int    sofa6_ok;
    int    comps_present;
    int    cardio;
    int    vaso;
} row_t;

static int
cmp_double(const void *a, const void *b)
{
    double x = *(const double *) a;
    double y = *(const double *) b;
    if (x < y) { return -1; }
    if (x > y) { return 1; }
    return 0;
}

/**
 * @brief Квартили массива.
 * @param values Отсортированный массив.
 * @param n Число элементов.
 * @param p25 Выход: 25-й процентиль.
 * @param med Выход: медиана.
 * @param p75 Выход: 75-й процентиль.
 */
static void
quartiles(const double *values, int n, double *p25, double *med, double *p75)
{
    if (n <= 0)
    {
        *p25 = 0.0;
        *med = 0.0;
        *p75 = 0.0;
        return;
    }
    *p25 = values[(int) ((n - 1) * 0.25)];
    *med  = values[(n - 1) / 2];
    *p75 = values[(int) ((n - 1) * 0.75)];
}

int
main(int argc, char **argv)
{
    if (argc < 4)
    {
        fprintf(stderr, "sofa6_coverage: usage: %s <states.csv> <report.txt> <rows.csv>\n", argv[0]);
        return 1;
    }

    FILE *in = fopen(argv[1], "rb");
    if (in == NULL)
    {
        fprintf(stderr, "sofa6_coverage: cannot open %s\n", argv[1]);
        return 1;
    }

    char  *line = malloc(MAX_LINE);
    char  *fields[MAX_FIELDS];
    char **header = NULL;
    int    n_header = 0;

    if (line == NULL || fgets(line, MAX_LINE, in) == NULL)
    {
        fprintf(stderr, "sofa6_coverage: empty input\n");
        free(line);
        fclose(in);
        return 1;
    }
    n_header = split_csv(line, fields, MAX_FIELDS);
    header = malloc(sizeof(char *) * (size_t) n_header);
    if (header == NULL)
    {
        fprintf(stderr, "sofa6_coverage: out of memory\n");
        free(line);
        fclose(in);
        return 1;
    }
    for (int i = 0; i < n_header; ++i)
    {
        header[i] = fields[i];
    }

    int c_case = find_col(header, n_header, "caseid");
    int c_day  = find_col(header, n_header, "day");
    int c_plt  = find_col(header, n_header, "Platelets");
    int c_bil  = find_col(header, n_header, "Bilirubin_total");
    int c_cre  = find_col(header, n_header, "Creatinine");
    int c_map  = find_col(header, n_header, "MAP");
    int c_gcs  = find_col(header, n_header, "gcs");
    int c_pao2 = find_col(header, n_header, "pao2");
    int c_fio2 = find_col(header, n_header, "fio2");
    int c_urine = find_col(header, n_header, "urine_ml");
    int c_vent = find_col(header, n_header, "vent_hours");

    if (c_case < 0 || c_day < 0 || c_plt < 0 || c_bil < 0 || c_cre < 0 || c_map < 0
        || c_gcs < 0 || c_pao2 < 0 || c_fio2 < 0 || c_urine < 0)
    {
        fprintf(stderr, "sofa6_coverage: in %s lack columns\n", argv[1]);
        free(header);
        free(line);
        fclose(in);
        return 1;
    }

    /* Дозы вазопрессоров: в новой сборке есть, в старой - нет. */
    int c_norepi = find_col(header, n_header, "vaso_norepi");
    int c_dopamine = find_col(header, n_header, "vaso_dopamine");
    int c_epi = find_col(header, n_header, "vaso_epinephrine");
    int c_dobuta = find_col(header, n_header, "vaso_dobutamine");
    int c_vother = find_col(header, n_header, "vaso_other");
    int c_vaso_events = find_col(header, n_header, "vaso_events");

    /* Признак присутствия значения: колонка m_* если есть, иначе значение. */
    int c_m_plt   = find_col(header, n_header, "m_Platelets");
    int c_m_bil   = find_col(header, n_header, "m_Bilirubin_total");
    int c_m_cre   = find_col(header, n_header, "m_Creatinine");
    int c_m_map   = find_col(header, n_header, "m_MAP");
    int c_m_gcs   = find_col(header, n_header, "m_gcs");
    int c_m_pao2  = find_col(header, n_header, "m_pao2");
    int c_m_fio2  = find_col(header, n_header, "m_fio2");
    int c_m_urine = find_col(header, n_header, "m_urine");

    row_t *rows = calloc(MAX_ROWS, sizeof(row_t));
    double *sofa4_values = calloc(MAX_ROWS, sizeof(double));
    double *sofa4_full_values = calloc(MAX_ROWS, sizeof(double));
    double *sofa6_values = calloc(MAX_ROWS, sizeof(double));
    if (rows == NULL || sofa4_values == NULL || sofa4_values == NULL || sofa6_values == NULL)
    {
        fprintf(stderr, "sofa6_coverage: out of memory\n");
        free(sofa4_full_values);
        free(sofa4_values);
        free(sofa6_values);
        free(rows);
        free(header);
        free(line);
        fclose(in);
        return 1;
    }
    int n_rows = 0;
    int n_sofa4 = 0;
    int n_sofa4_full = 0;
    int n_sofa6 = 0;

    int comp_present[N_COMP] = {0, 0, 0, 0, 0, 0};
    int comp_present_full = 0;
    int n_vaso = 0;
    int cardio_hist[5] = {0, 0, 0, 0, 0};

    while (n_rows < MAX_ROWS && fgets(line, MAX_LINE, in) != NULL)
    {
        int nf = split_csv(line, fields, MAX_FIELDS);
        if (nf <= c_urine)
        {
            continue;
        }

        row_t *r = &rows[n_rows];

        snprintf(r->caseid, sizeof(r->caseid), "%s", fields[c_case]);
        r->day = atoi(fields[c_day]);

        double plt   = 0.0;
        double bil   = 0.0;
        double cre   = 0.0;
        double map   = 0.0;
        double gcs   = 0.0;
        double pao2  = 0.0;
        double fio2  = 0.0;
        double urine = 0.0;
        double vent  = 0.0;

        int has_plt = parse_num(fields[c_plt], &plt);
        int has_bil = parse_num(fields[c_bil], &bil);
        int has_cre = parse_num(fields[c_cre], &cre);
        int has_map = parse_num(fields[c_map], &map);
        int has_gcs = parse_num(fields[c_gcs], &gcs);
        int has_pao2 = parse_num(fields[c_pao2], &pao2);
        int has_fio2 = parse_num(fields[c_fio2], &fio2);
        int has_urine = parse_num(fields[c_urine], &urine);
        if (c_vent >= 0) { parse_num(fields[c_vent], &vent); }

        if (c_m_plt >= 0)   { has_plt = atoi(fields[c_m_plt]) != 0; }
        if (c_m_bil >= 0)   { has_bil = atoi(fields[c_m_bil]) != 0; }
        if (c_m_cre >= 0)   { has_cre = atoi(fields[c_m_cre]) != 0; }
        if (c_m_map >= 0)   { has_map = atoi(fields[c_m_map]) != 0; }
        if (c_m_gcs >= 0)   { has_gcs = atoi(fields[c_m_gcs]) != 0; }
        if (c_m_pao2 >= 0)  { has_pao2 = atoi(fields[c_m_pao2]) != 0; }
        if (c_m_fio2 >= 0)  { has_fio2 = atoi(fields[c_m_fio2]) != 0; }
        if (c_m_urine >= 0) { has_urine = atoi(fields[c_m_urine]) != 0; }

        double norepi = 0.0;
        double dopamine = 0.0;
        double epinephrine = 0.0;
        int    dobutamine = 0;
        int    other_vaso = 0;
        if (c_norepi >= 0)   { parse_num(fields[c_norepi], &norepi); }
        if (c_dopamine >= 0) { parse_num(fields[c_dopamine], &dopamine); }
        if (c_epi >= 0)      { parse_num(fields[c_epi], &epinephrine); }
        if (c_dobuta >= 0)   { dobutamine = atoi(fields[c_dobuta]) != 0; }
        if (c_vother >= 0)   { other_vaso = atoi(fields[c_vother]) != 0; }

        int has_vaso = (norepi > 0.0) || (dopamine > 0.0) || (epinephrine > 0.0)
                    || dobutamine || other_vaso;
        if (has_vaso == 0 && c_vaso_events >= 0)
        {
            has_vaso = atoi(fields[c_vaso_events]) > 0;
        }
        if (has_vaso)
        {
            n_vaso++;
            r->vaso = 1;
        }

        int present[N_COMP];
        present[C_COAG]  = has_plt;
        present[C_LIVER] = has_bil;
        present[C_CARDIO] = has_map;
        present[C_CNS]   = has_gcs;
        present[C_RESP]  = (has_pao2 && has_fio2);
        present[C_RENAL] = (has_cre && has_urine);

        int n_present = 0;
        for (int c = 0; c < N_COMP; ++c)
        {
            if (present[c])
            {
                comp_present[c]++;
                n_present++;
            }
        }
        r->comps_present = n_present;
        if (n_present == N_COMP)
        {
            comp_present_full++;
        }

        /* SOFA-4: свёртывание, печень, ССС по MAP, почки по креатинину. */
        if (has_plt && has_bil && has_map && has_cre)
        {
            r->sofa4 = sofa_grade_coagulation(plt) + sofa_grade_liver(bil)
                     + sofa_grade_cardiovascular(map) + sofa_grade_renal(cre);
            r->sofa4_ok = 1;
            sofa4_values[n_sofa4++] = r->sofa4;
        }

        /* Полная SOFA: те же четыре плюс ЦНС и дыхание. */
        if (n_present == N_COMP)
        {
            r->cardio = sofa_grade_cardiovascular_full(map, norepi, dopamine, epinephrine,
                                                        dobutamine, other_vaso);
            cardio_hist[r->cardio]++;
            r->sofa6 = sofa_grade_coagulation(plt) + sofa_grade_liver(bil) + r->cardio
                     + sofa_grade_cns(gcs)
                     + sofa_grade_respiratory(pao2, fio2, (vent > 0.0))
                     + sofa_grade_renal_full(cre, urine);
            r->sofa6_ok = 1;
            sofa6_values[n_sofa6++] = r->sofa6;

            /* Тот же SOFA-4 на тех же строках: иначе сравнение медиан было бы
             * сравнением разных подмножеств. */
            r->sofa4 = sofa_grade_coagulation(plt) + sofa_grade_liver(bil)
                     + sofa_grade_cardiovascular(map) + sofa_grade_renal(cre);
            sofa4_full_values[n_sofa4_full++] = r->sofa4;
        }

        n_rows++;
    }

    fclose(in);

    /* Разные пребывания. */
    int n_stays = 0;
    for (int i = 0; i < n_rows; ++i)
    {
        int is_new = 1;
        for (int j = 0; j < i; ++j)
        {
            if (strcmp(rows[j].caseid, rows[i].caseid) == 0)
            {
                is_new = 0;
                break;
            }
        }
        if (is_new)
        {
            n_stays++;
        }
    }

    qsort(sofa4_values, (size_t) n_sofa4, sizeof(double), cmp_double);
    qsort(sofa6_values, (size_t) n_sofa6, sizeof(double), cmp_double);

    double p25_4 = 0.0, med_4 = 0.0, p75_4 = 0.0;
    double p25_6 = 0.0, med_6 = 0.0, p75_6 = 0.0;
    quartiles(sofa4_values, n_sofa4, &p25_4, &med_4, &p75_4);
    quartiles(sofa6_values, n_sofa6, &p25_6, &med_6, &p75_6);

    FILE *rep = fopen(argv[2], "wb");
    if (rep == NULL)
    {
        fprintf(stderr, "sofa6_coverage: cannot write %s\n", argv[2]);
        free(sofa4_full_values);
        free(sofa4_values);
        free(sofa6_values);
        free(rows);
        free(header);
        free(line);
        return 1;
    }

    fprintf(rep, "sofa6_coverage: %s\n", argv[1]);
    fprintf(rep, "строк (дней): %d, пребываний: %d\n", n_rows, n_stays);
    fprintf(rep, "\nпокрытие компонентов (строк с данными из %d):\n", n_rows);
    for (int c = 0; c < N_COMP; ++c)
    {
        fprintf(rep, "  %-30s %6d  %5.1f%%\n", g_comp_name[c], comp_present[c],
                (n_rows > 0) ? 100.0 * (double) comp_present[c] / (double) n_rows : 0.0);
    }
    fprintf(rep, "\nстрок со всеми шестью компонентами: %d (%.1f%%)\n", comp_present_full,
            (n_rows > 0) ? 100.0 * (double) comp_present_full / (double) n_rows : 0.0);
    fprintf(rep, "строк с вазопрессором: %d (%.1f%%)\n", n_vaso,
            (n_rows > 0) ? 100.0 * (double) n_vaso / (double) n_rows : 0.0);

    fprintf(rep, "\nбалл ССС по дозам (из %d строк с полным набором):\n", n_sofa6);
    for (int v = 0; v <= 4; ++v)
    {
        if (cardio_hist[v] > 0)
        {
            fprintf(rep, "  %d балла: %4d\n", v, cardio_hist[v]);
        }
    }

    fprintf(rep, "\nSOFA-4 (по nn/src/sofa.h, 0…16), строк с данными: %d\n", n_sofa4);
    fprintf(rep, "  p25 = %.1f, медиана = %.1f, p75 = %.1f, максимум = %.1f\n", p25_4,
            med_4, p75_4, (n_sofa4 > 0) ? sofa4_values[n_sofa4 - 1] : 0.0);

    fprintf(rep, "\nSOFA-6 (полная, 0…24), строк с полным набором: %d\n", n_sofa6);
    fprintf(rep, "  p25 = %.1f, медиана = %.1f, p75 = %.1f, максимум = %.1f\n", p25_6,
            med_6, p75_6, (n_sofa6 > 0) ? sofa6_values[n_sofa6 - 1] : 0.0);

    if (n_sofa4 > 0 && n_sofa6 > 0)
    {
        fprintf(rep, "\nразница медиан SOFA-6 против SOFA-4: %+.1f балла\n", med_6 - med_4);
    }

    if (n_sofa4_full > 0)
    {
        double p25_4f = 0.0, med_4f = 0.0, p75_4f = 0.0;
        qsort(sofa4_full_values, (size_t) n_sofa4_full, sizeof(double), cmp_double);
        quartiles(sofa4_full_values, n_sofa4_full, &p25_4f, &med_4f, &p75_4f);
        fprintf(rep, "\nна одних и тех же %d строках (где посчитана полная SOFA):\n", n_sofa4_full);
        fprintf(rep, "  SOFA-4: p25 = %.1f, медиана = %.1f, p75 = %.1f\n", p25_4f, med_4f, p75_4f);
        fprintf(rep, "  SOFA-6: p25 = %.1f, медиана = %.1f, p75 = %.1f\n", p25_6, med_6, p75_6);
        fprintf(rep, "  разница медиан: %+.1f балла\n", med_6 - med_4f);
    }

    fprintf(rep, "\nраспределение SOFA-6 по строкам с полным набором:\n");
    int hist[25];
    memset(hist, 0, sizeof(hist));
    for (int i = 0; i < n_sofa6; ++i)
    {
        int v = (int) sofa6_values[i];
        if (v < 0) { v = 0; }
        if (v > 24) { v = 24; }
        hist[v]++;
    }
    for (int v = 0; v <= 24; ++v)
    {
        if (hist[v] > 0)
        {
            fprintf(rep, "  %2d балла: %4d\n", v, hist[v]);
        }
    }

    fprintf(rep, "\nпримеры строк с полным набором:\n");
    int printed = 0;
    for (int i = 0; i < n_rows && printed < 5; ++i)
    {
        if (!rows[i].sofa6_ok)
        {
            continue;
        }
        fprintf(rep, "  пребывание %s, день %d: SOFA-4 = %.0f, SOFA-6 = %d (ССС = %d)\n",
                rows[i].caseid, rows[i].day, rows[i].sofa4, rows[i].sofa6, rows[i].cardio);
        printed++;
    }

    fclose(rep);

    FILE *csv = fopen(argv[3], "wb");
    if (csv == NULL)
    {
        fprintf(stderr, "sofa6_coverage: cannot write %s\n", argv[3]);
        free(sofa4_full_values);
        free(sofa4_values);
        free(sofa6_values);
        free(rows);
        free(header);
        free(line);
        return 1;
    }
    fprintf(csv, "caseid,day,sofa4,sofa4_ok,sofa6,sofa6_ok,comps_present,cardio,vaso\n");
    for (int i = 0; i < n_rows; ++i)
    {
        fprintf(csv, "%s,%d,%.0f,%d,%d,%d,%d,%d,%d\n", rows[i].caseid, rows[i].day,
                rows[i].sofa4, rows[i].sofa4_ok, rows[i].sofa6, rows[i].sofa6_ok,
                rows[i].comps_present, rows[i].cardio, rows[i].vaso);
    }
    fclose(csv);

    printf("sofa6_coverage: строк %d, пребываний %d, полных %d, SOFA-6 медиана %.1f\n", n_rows,
           n_stays, comp_present_full, med_6);

    free(sofa4_full_values);
    free(sofa4_values);
    free(sofa6_values);
    free(rows);
    free(header);
    free(line);
    return 0;
}
