/**
 * @file build_day_states.c
 * @brief Сборка дневных состояний организма из открытых данных VitalDB.
 *
 * Источник: VitalDB Open Dataset (PhysioNet 1.0.0), CC BY 4.0.
 *   clinical_data.csv — пооперационная картина пациента;
 *   lab_data.csv      — результаты лабораторий с привязкой ко времени
 *                        (dt — секунды от начала записи операции).
 *
 * Что делает инструмент:
 *   1. читает клиническую таблицу: время выписки, срок в ОРИТ, смерть в стационаре;
 *   2. читает лаборатории и раскладывает их по суткам: день нумеруется от
 *      начала операции (день 0 — день операции, отрицательные дни — дооперационные,
 *      положительные — послеоперационные);
 *   3. для каждого дня собирает состояние: по каждому показателю — последнее
 *      измерение, сделанное не позже конца этого дня (то есть значение
 *      переносится вперёд, если показатель не измеряли каждый день);
 *   4. пишет CSV: caseid, день, сколько показателей измерено в этот день,
 *      значения, маска «измерено сегодня / перенесено с прошлого дня»,
 *      признаки пациента (ОРИТ, смерть, возраст, пол, приём, выписка).
 *
 * Чего инструмент НЕ делает: не отбрасывает выбросы и не чинит значения —
 * чистка это отдельный шаг, и её решения видны в числах.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DAY_SECONDS 86400

/* Показатели, за которыми следит eva и которые есть в VitalDB, плюс те,
 * что нужны для полноты картины (электролиты, белок, печень). */
static const char *const g_indicators[] = {
    "hb",  "hct", "wbc", "plt",  "gluc", "cr",   "na",   "k",    "alb",
    "ast", "alt", "bun", "lac",  "crp",  "tbil", "tprot", "gfr",
};
static const int g_indicator_count = (int) (sizeof(g_indicators) / sizeof(g_indicators[0]));

/* Перевод в единицы eva: гемоглобин г/л, глюкоза ммоль/л, креатинин мкмоль/л.
 * Остальные показатели в VitalDB и в eva считаются одинаково. */
static const double g_scale[17] = {
    10.0,      /* hb:  г/дл → г/л      */
    1.0,       /* hct: %                */
    1.0,       /* wbc: ×10⁹/л          */
    1.0,       /* plt: ×10⁹/л          */
    0.05551,   /* gluc: мг/дл → ммоль/л */
    88.4,      /* cr:  мг/дл → мкмоль/л */
    1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0, 1.0,
};

#define MAX_CASES 7000
#define MAX_LABS  400000

typedef struct lab
{
    int    case_id;
    long   dt;
    int    indicator; /**< индекс в g_indicators, -1 — неинтересный показатель. */
    double value;
} lab_t;

typedef struct case_info
{
    int  case_id;
    int  icu_days;
    int  death_inhosp;
    long adm;
    long dis;
    int  age;
    int  sex_male;
} case_info_t;

static case_info_t g_cases[MAX_CASES + 1];
static lab_t       *g_labs;
static int          g_lab_count;

static int indicator_index(const char *name)
{
    for (int i = 0; i < g_indicator_count; ++i)
    {
        if (strcmp(g_indicators[i], name) == 0)
        {
            return i;
        }
    }
    return -1;
}

static long floor_div_day(long dt)
{
    long day = dt / DAY_SECONDS;
    if (dt < 0 && dt % DAY_SECONDS != 0)
    {
        day -= 1;
    }
    return day;
}

static void read_clinical(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "build_day_states: no file %s\n", path);
        exit(1);
    }

    char line[4096];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }

    /* PhysioNet пишет UTF-8 BOM: без снятия первая колонка не узнаётся. */
    if ((unsigned char) line[0] == 0xEF && (unsigned char) line[1] == 0xBB &&
        (unsigned char) line[2] == 0xBF)
    {
        memmove(line, line + 3, strlen(line + 3) + 1);
    }

    /* Нужные колонки: caseid, adm, dis, icu_days, death_inhosp, age, sex. */
    int   idx_case = -1, idx_adm = -1, idx_dis = -1, idx_icu = -1;
    int   idx_death = -1, idx_age = -1, idx_sex = -1;
    int   col = 0;
    char *token = strtok(line, ",");
    while (token)
    {
        if (strcmp(token, "caseid") == 0)             idx_case = col;
        else if (strcmp(token, "adm") == 0)           idx_adm = col;
        else if (strcmp(token, "dis") == 0)           idx_dis = col;
        else if (strcmp(token, "icu_days") == 0)      idx_icu = col;
        else if (strcmp(token, "death_inhosp") == 0)  idx_death = col;
        else if (strcmp(token, "age") == 0)           idx_age = col;
        else if (strcmp(token, "sex") == 0)           idx_sex = col;
        col++;
        token = strtok(NULL, ",");
    }
    if (idx_case < 0 || idx_adm < 0 || idx_dis < 0)
    {
        fprintf(stderr, "build_day_states: no needed columns in clinical_data.csv\n");
        exit(1);
    }

    while (fgets(line, sizeof(line), f))
    {
        int   cid = 0, icu = 0, death = 0, age = 0;
        long  adm = 0, dis = 0;
        char  sex[8] = {0};
        col = 0;
        char *p = line;
        while (p && *p)
        {
            char *comma = strchr(p, ',');
            if (comma)
            {
                *comma = '\0';
            }
            if (col == idx_case)       cid = atoi(p);
            else if (col == idx_adm)   adm = atol(p);
            else if (col == idx_dis)   dis = atol(p);
            else if (col == idx_icu)   icu = atoi(p);
            else if (col == idx_death) death = atoi(p);
            else if (col == idx_age)   age = atoi(p);
            else if (col == idx_sex && p[0]) { sex[0] = p[0]; sex[1] = '\0'; }
            col++;
            p = comma ? comma + 1 : NULL;
        }
        if (cid < 0 || cid > MAX_CASES)
        {
            continue;
        }
        case_info_t *ci = &g_cases[cid];
        ci->case_id      = cid;
        ci->icu_days     = icu;
        ci->death_inhosp = death;
        ci->adm          = adm;
        ci->dis          = dis;
        ci->age          = age;
        ci->sex_male     = (sex[0] == 'M') ? 1 : 0;
    }
    fclose(f);
}

static void read_labs(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
    {
        fprintf(stderr, "build_day_states: no file %s\n", path);
        exit(1);
    }

    g_labs = (lab_t *) malloc(sizeof(lab_t) * MAX_LABS);
    if (!g_labs)
    {
        exit(1);
    }

    char line[512];
    if (!fgets(line, sizeof(line), f))
    {
        exit(1);
    }
    while (fgets(line, sizeof(line), f))
    {
        int    cid = 0;
        long   dt  = 0;
        char   name[32] = {0};
        double value    = 0.0;
        if (sscanf(line, "%d,%ld,%31[^,],%lf", &cid, &dt, name, &value) != 4)
        {
            continue;
        }
        int ind = indicator_index(name);
        if (ind < 0 || cid < 0 || cid > MAX_CASES)
        {
            continue;
        }
        if (g_lab_count >= MAX_LABS)
        {
            break;
        }
        lab_t *l = &g_labs[g_lab_count++];
        l->case_id   = cid;
        l->dt        = dt;
        l->indicator = ind;
        l->value     = value;
    }
    fclose(f);
}

static int compare_lab(const void *a, const void *b)
{
    const lab_t *la = (const lab_t *) a;
    const lab_t *lb = (const lab_t *) b;
    if (la->case_id != lb->case_id)
    {
        return (la->case_id < lb->case_id) ? -1 : 1;
    }
    if (la->dt != lb->dt)
    {
        return (la->dt < lb->dt) ? -1 : 1;
    }
    return la->indicator - lb->indicator;
}

int main(int argc, char **argv)
{
    const char *clinical_path =
        (argc > 1) ? argv[1] : "H:/Projects/nn/data/vitaldb/clinical_data.csv";
    const char *lab_path = (argc > 2) ? argv[2] : "H:/Projects/nn/data/vitaldb/lab_data.csv";
    const char *out_path = (argc > 3) ? argv[3] : "H:/Projects/nn/out/day_states.csv";

    read_clinical(clinical_path);
    read_labs(lab_path);
    qsort(g_labs, (size_t) g_lab_count, sizeof(lab_t), compare_lab);

    /* Состояние на конец дня: значение показателя, было ли оно измерено в этот
     * день и встречалось ли вообще (иначе значение неизвестно, а не ноль). */
    double value[g_indicator_count];
    int    measured[g_indicator_count];
    int    have[g_indicator_count];

    FILE *out = fopen(out_path, "wb");
    if (!out)
    {
        fprintf(stderr, "build_day_states: cannot write %s\n", out_path);
        exit(1);
    }

    fprintf(out, "caseid,day,n_measured");
    for (int i = 0; i < g_indicator_count; ++i)
    {
        fprintf(out, ",%s", g_indicators[i]);
    }
    for (int i = 0; i < g_indicator_count; ++i)
    {
        fprintf(out, ",m_%s", g_indicators[i]);
    }
    fprintf(out, ",icu_days,death_inhosp,age,male,adm,dis\n");

    int  total_days      = 0;
    int  total_measured  = 0;
    long per_indicator_measured[g_indicator_count];
    long per_indicator_days[g_indicator_count];
    int  cases_with_days = 0;
    int  max_day_reached = 0;

    memset(per_indicator_measured, 0, sizeof(per_indicator_measured));
    memset(per_indicator_days, 0, sizeof(per_indicator_days));

    int pos = 0;
    while (pos < g_lab_count)
    {
        int cid = g_labs[pos].case_id;
        int end = pos;
        while (end < g_lab_count && g_labs[end].case_id == cid)
        {
            end++;
        }

        long day_lo = floor_div_day(g_labs[pos].dt);
        long day_hi = floor_div_day(g_labs[end - 1].dt);
        if (day_hi - day_lo > 30)
        {
            pos = end;
            continue;
        }

        for (int i = 0; i < g_indicator_count; ++i)
        {
            value[i]    = 0.0;
            measured[i] = 0;
            have[i]     = 0;
        }

        int  cursor     = pos;
        int  case_days  = 0;
        long day        = day_lo;
        for (; day <= day_hi; ++day)
        {
            /* Значения, измеренные в этом дне, обновляют состояние. */
            while (cursor < end && floor_div_day(g_labs[cursor].dt) == day)
            {
                const lab_t *l = &g_labs[cursor];
                value[l->indicator]    = l->value * g_scale[l->indicator];
                measured[l->indicator] = 1;
                have[l->indicator]     = 1;
                cursor++;
            }

            int n_measured = 0;
            for (int i = 0; i < g_indicator_count; ++i)
            {
                n_measured += measured[i];
            }

            /* День без измерений тоже пишется: иначе переход «день → день+1»
             * склеивается через пропущенный день. */
            fprintf(out, "%d,%ld,%d", cid, day, n_measured);
            for (int i = 0; i < g_indicator_count; ++i)
            {
                if (have[i])
                {
                    fprintf(out, ",%.6g", value[i]);
                }
                else
                {
                    fprintf(out, ",nan");
                }
            }
            for (int i = 0; i < g_indicator_count; ++i)
            {
                fprintf(out, ",%d", measured[i]);
            }
            fprintf(out, ",%d,%d,%d,%d,%ld,%ld\n", g_cases[cid].icu_days, g_cases[cid].death_inhosp,
                    g_cases[cid].age, g_cases[cid].sex_male, g_cases[cid].adm, g_cases[cid].dis);

            total_days++;
            case_days++;
            total_measured += n_measured;
            for (int i = 0; i < g_indicator_count; ++i)
            {
                per_indicator_days[i]++;
                per_indicator_measured[i] += measured[i];
            }
            if (day > max_day_reached)
            {
                max_day_reached = (int) day;
            }

            /* К концу дня измеренное становится перенесённым. */
            for (int i = 0; i < g_indicator_count; ++i)
            {
                measured[i] = 0;
            }
        }

        if (case_days > 0)
        {
            cases_with_days++;
        }
        pos = end;
    }

    fclose(out);

    printf("build_day_states: days=%d, cases=%d, mean measured per day=%.2f\n", total_days,
           cases_with_days, (double) total_measured / (total_days ? total_days : 1));
    printf("build_day_states: max day index = %d\n", max_day_reached);
    printf("build_day_states: coverage (share of days the indicator was measured):\n");
    for (int i = 0; i < g_indicator_count; ++i)
    {
        double share = per_indicator_days[i]
                           ? (double) per_indicator_measured[i] / (double) per_indicator_days[i]
                           : 0.0;
        printf("  %-6s %6.1f%%  (%ld of %ld days)\n", g_indicators[i], share * 100.0,
               per_indicator_measured[i], per_indicator_days[i]);
    }

    return 0;
}
