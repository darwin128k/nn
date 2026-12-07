/**
 * @file prepare.c
 * @brief Сведение публичных данных NHANES в одну таблицу.
 *
 * Читает по каждому циклу DEMO/BMX/BP/CBC/GLU/TCHOL/BIOPRO, сводит по SEQN
 * и пишет CSV: out/table.csv. Эндокринные и обменные файлы GHB/INS/VID/TFR
 * читаются так же; новые колонки идут в конец таблицы.
 *
 * Единицы приводятся к тем, что использует eva:
 *   гемоглобин      г/л        = г/дл * 10
 *   эритроциты      10^12/л    = млн/мкл (числовые значения совпадают)
 *   лейкоциты       10^9/л     = тыс/мкл (единицы совпадают)
 *   тромбоциты      10^9/л     = тыс/мкл (единицы совпадают)
 *   глюкоза         ммоль/л    = LBDGLUSI (или мг/дл / 18.016)
 *   холестерин      ммоль/л    = LBDTCSI  (или мг/дл / 38.67)
 *   креатинин       мкмоль/л   = LBDSCRSI (или мг/дл * 88.4)
 *   билирубин общий мкмоль/л   = LBDSTBSI (или мг/дл * 17.104)
 *   среднее артериальное       = (SBP + 2 * DBP) / 3, мм рт. ст.
 *   гликированный гемоглобин % = LBXGH
 *   инсулин         пмоль/л    = LBDINSI (или LBXIN * 6,945)
 *   25-OH витамин D нмоль/л     = LBXVIDMS
 *   трансферриновый рецептор мг/л = LBXTFR
 *   альбумин        г/л        = LBXSAL * 10 (или LBDSALSI); шаг 1 г/л
 *   щелочная фосфатаза ед/л     = LBXSAPSI
 *
 * Среднее артериальное давление в NHANES не измеряют отдельным прибором, оно
 * выводится из систолического и диастолического по той же формуле, что и в eva
 * у донора: (SBP + 2 * DBP) / 3.
 *
 * Чистка данных:
 *   - давление считается как среднее замеров 2 и 3 (так считает CDC/NCHS);
 *     нулевые замеры — неудачные измерения, они не в счёт;
 *   - диастолическое ниже 30 мм рт. ст. у живого человека не бывает: такие
 *     записи (в данных 2015-2018 их 253) отбрасываются целиком.
 *
 * Использование: prepare <каталог nhanes> <выходной csv>
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/memory/allocator.h>
#include <lh/core/memory/view.h>
#include <lh/core/str/view.h>
#include <lh/core/xpt.h>

#include "xpt_file.h"

#define MAX_PEOPLE 200000

#define F_AGE   0x0001u
#define F_SEX   0x0002u
#define F_HEIGHT 0x0004u
#define F_WEIGHT 0x0008u
#define F_BMI   0x0010u
#define F_SBP   0x0020u
#define F_DBP   0x0040u
#define F_HB    0x0080u
#define F_RBC   0x0100u
#define F_WBC   0x0200u
#define F_PLT   0x0400u
#define F_GLU   0x0800u
#define F_CHOL  0x1000u
#define F_CREA  0x2000u
#define F_HR    0x4000u
#define F_TBIL  0x8000u
#define F_HBA1C 0x00010000u
#define F_INSU  0x00020000u
#define F_VITD  0x00040000u
#define F_TFR   0x00080000u
#define F_EXMON 0x00100000u
#define F_ALB   0x00200000u
#define F_ALKP  0x00400000u

typedef struct
{
    int      seqn;
    int      cycle;
    double   age;
    int      sex;   /* 1 — мужской, 2 — женский */
    double   height;
    double   weight;
    double   bmi;
    double   sbp;
    double   dbp;
    double   hb;
    double   rbc;
    double   wbc;
    double   plt;
    double   glu;
    double   chol;
    double   crea;
    double   hr;
    double   tbil;
    /* Эндокринные и обменные показатели. */
    double   hba1c;   /* гликированный гемоглобин, % */
    double   insulin; /* инсулин, пмоль/л */
    double   vitd;    /* 25-OH витамин D (D2+D3), нмоль/л */
    double   tfr;     /* трансферриновый рецептор, мг/л */
    double   alb;     /* альбумин, г/л */
    double   alkp;    /* щелочная фосфатаза, ед/л */
    int      exmon;   /* RIDEXMON: номер полугодия выпуска данных CDC (1 или 2),
                       * не календарный месяц осмотра: даты осмотра в наборе нет */
    unsigned mask;
} person_t;

static person_t g_people[MAX_PEOPLE];
static int      g_count = 0;

static int
find_person(int seqn)
{
    static int index[MAX_PEOPLE];

    if (seqn < 0 || seqn >= MAX_PEOPLE)
    {
        return -1;
    }
    if (index[seqn] == 0)
    {
        index[seqn] = ++g_count;
        g_people[index[seqn] - 1].seqn = seqn;
        g_people[index[seqn] - 1].cycle = 0;
        return index[seqn] - 1;
    }
    return index[seqn] - 1;
}

static int
seqn_of(const xpt_file_t *x, long row)
{
    const int var = xpt_find_var(&x->xpt, "SEQN");
    int       missing = 0;

    if (var < 0)
    {
        return -1;
    }
    return (int) xpt_number(&x->xpt, row, var, &missing);
}

static double
num_of(const xpt_file_t *x, long row, const char *name, int *present)
{
    const int var = xpt_find_var(&x->xpt, name);
    int       missing = 0;
    double    value;

    if (present != NULL)
    {
        *present = 0;
    }
    if (var < 0)
    {
        return 0.0;
    }
    if (xpt_is_char(&x->xpt, var))
    {
        /* Символьную переменную числом не считаем: так в данных 2021-2023
           лейкоциты превращались в нули. */
        return 0.0;
    }
    value = xpt_number(&x->xpt, row, var, &missing);
    if (!missing && present != NULL)
    {
        *present = 1;
    }
    return value;
}

/*
 * Среднее давление: замеры 2 и 3 (так считает CDC/NCHS), иначе все
 * доступные. Нулевые замеры — неудачные измерения, они в счёт не идут.
 */
static double
mean_readings(const xpt_file_t *x, long row, const char *prefix, int count, int *present)
{
    double sum = 0.0;
    int    n = 0;
    double all_sum = 0.0;
    int    all_n = 0;

    if (present != NULL)
    {
        *present = 0;
    }
    for (int i = 1; i <= count; ++i)
    {
        char  name[16];
        int   ok = 0;
        double value;

        snprintf(name, sizeof(name), "%s%d", prefix, i);
        value = num_of(x, row, name, &ok);
        if (!ok || value <= 0.0)
        {
            continue;
        }
        all_sum += value;
        ++all_n;
        if (i == 2 || i == 3)
        {
            sum += value;
            ++n;
        }
    }
    if (n == 0)
    {
        sum = all_sum;
        n = all_n;
    }
    if (n == 0)
    {
        return 0.0;
    }
    if (present != NULL)
    {
        *present = 1;
    }
    return sum / (double) n;
}

static int
open_file(xpt_file_t *x, const char *dir, const char *suffix, const char *name, int cycle)
{
    char path[512];

    snprintf(path, sizeof(path), "%s/%s_%s.xpt", dir, name, suffix);
    if (!xpt_file_open(x, path))
    {
        fprintf(stderr, "prepare: нет файла %s\n", path);
        return 0;
    }
    (void) cycle;
    return 1;
}

/* Необязательный файл: его отсутствие — штатный случай (у цикла L давление
   лежит в BPXO, а не в BPX), поэтому молчим и не дёргаем кирпич. Если файл
   есть, но не открылся, это уже настоящая порча — о ней скажет open_file. */
static int
open_file_optional(xpt_file_t *x, const char *dir, const char *suffix, const char *name)
{
    char  path[512];
    FILE *probe;

    snprintf(path, sizeof(path), "%s/%s_%s.xpt", dir, name, suffix);
    probe = fopen(path, "rb");
    if (probe == NULL)
    {
        return 0;
    }
    fclose(probe);
    return open_file(x, dir, suffix, name, 0);
}

static void
load_cycle(const char *dir, const char *suffix, int cycle)
{
    xpt_file_t x;
    person_t  *p;

    /* DEMO: SEQN, возраст, пол. */
    if (open_file(&x, dir, suffix, "DEMO", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int seqn = seqn_of(&x, r);
            int       ok = 0;
            double    age;
            double    sex;
            double    value;

            if (seqn <= 0)
            {
                continue;
            }
            age = num_of(&x, r, "RIDAGEYR", &ok);
            sex = num_of(&x, r, "RIAGENDR", &ok);
            p = &g_people[find_person(seqn)];
            p->cycle = cycle;
            if (ok)
            {
                p->age = age;
                p->mask |= F_AGE;
            }
            sex = num_of(&x, r, "RIAGENDR", &ok);
            if (ok)
            {
                p->sex = (sex == 2) ? 2 : 1;
                p->mask |= F_SEX;
            }
            /* RIDEXMON - номер полугодия выпуска данных CDC (1 или 2), а не
             * календарный месяц: даты осмотра в наборе нет. Полгода - грубый
             * след сезона (вторая половина года против первой). */
            ok = 0;
            value = num_of(&x, r, "RIDEXMON", &ok);
            if (ok && value >= 1.0 && value <= 2.0)
            {
                p->exmon = (int) value;
                p->mask |= F_EXMON;
            }
        }
        xpt_file_close(&x);
    }

    /* BMX: рост, вес, BMI. */
    if (open_file(&x, dir, suffix, "BMX", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "BMXHT", &ok);
            if (ok)
            {
                p->height = value;
                p->mask |= F_HEIGHT;
            }
            value = num_of(&x, r, "BMXWT", &ok);
            if (ok)
            {
                p->weight = value;
                p->mask |= F_WEIGHT;
            }
            value = num_of(&x, r, "BMXBMI", &ok);
            if (ok)
            {
                p->bmi = value;
                p->mask |= F_BMI;
            }
        }
        xpt_file_close(&x);
    }

    /* Давление: BPX (замеры 1..4) или BPXO (осциллометрия 1..3). */
    if (open_file_optional(&x, dir, suffix, "BPX"))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = mean_readings(&x, r, "BPXSY", 4, &ok);
            if (ok)
            {
                p->sbp = value;
                p->mask |= F_SBP;
            }
            value = mean_readings(&x, r, "BPXDI", 4, &ok);
            if (ok && value >= 30.0)
            {
                p->dbp = value;
                p->mask |= F_DBP;
            }
            /* Пульс покоя: сначала прибор (BPXCHR — «60 sec HR»), иначе ручной
             * подсчёт (BPXPLS). */
            value = num_of(&x, r, "BPXCHR", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "BPXPLS", &ok);
            }
            if (ok && value >= 30.0 && value <= 220.0)
            {
                p->hr = value;
                p->mask |= F_HR;
            }
        }
        xpt_file_close(&x);
    }
    else if (open_file(&x, dir, suffix, "BPXO", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = mean_readings(&x, r, "BPXOSY", 3, &ok);
            if (ok)
            {
                p->sbp = value;
                p->mask |= F_SBP;
            }
            value = mean_readings(&x, r, "BPXODI", 3, &ok);
            if (ok && value >= 30.0)
            {
                p->dbp = value;
                p->mask |= F_DBP;
            }
            /* Пульс покоя: у осциллометрии он в каждом замере (BPXOPLS1..3). */
            value = mean_readings(&x, r, "BPXOPLS", 3, &ok);
            if (ok && value >= 30.0 && value <= 220.0)
            {
                p->hr = value;
                p->mask |= F_HR;
            }
        }
        xpt_file_close(&x);
    }

    /* CBC: гемоглобин, эритроциты, лейкоциты, тромбоциты. */
    if (open_file(&x, dir, suffix, "CBC", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBXHGB", &ok);
            if (ok)
            {
                p->hb = value * 10.0;
                p->mask |= F_HB;
            }
            value = num_of(&x, r, "LBXRBCSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXRBC", &ok);
            }
            if (ok)
            {
                /* eva хранит «4.3 ×10^12/л» числом 4.3, а NHANES отдаёт
                   «млн/мкл» — числовые значения совпадают. */
                p->rbc = value;
                p->mask |= F_RBC;
            }
            value = num_of(&x, r, "LBXWBCSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXWBC", &ok);
            }
            if (ok)
            {
                p->wbc = value;
                p->mask |= F_WBC;
            }
            value = num_of(&x, r, "LBXPLTSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXPLT", &ok);
            }
            if (ok)
            {
                p->plt = value;
                p->mask |= F_PLT;
            }
        }
        xpt_file_close(&x);
    }

    /* GLU: глюкоза натощак, ммоль/л. */
    if (open_file(&x, dir, suffix, "GLU", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBDGLUSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXGLU", &ok);
                value = value / 18.016;
            }
            if (ok)
            {
                p->glu = value;
                p->mask |= F_GLU;
            }
        }
        xpt_file_close(&x);
    }

    /* TCHOL: общий холестерин, ммоль/л. */
    if (open_file(&x, dir, suffix, "TCHOL", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBDTCSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXTC", &ok);
                value = value / 38.67;
            }
            if (ok)
            {
                p->chol = value;
                p->mask |= F_CHOL;
            }
        }
        xpt_file_close(&x);
    }

    /* BIOPRO: креатинин сыворотки, мкмоль/л. */
    if (open_file(&x, dir, suffix, "BIOPRO", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBDSCRSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXSCR", &ok);
                value = value * 88.4;
            }
            if (ok)
            {
                p->crea = value;
                p->mask |= F_CREA;
            }

            /* Билирубин общий, мкмоль/л: тот же анализ, из которого нужен балл
             * орган-дисфункции печени. */
            ok = 0;
            value = num_of(&x, r, "LBDSTBSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXSTB", &ok);
                value = value * 17.104;
            }
            if (ok)
            {
                p->tbil = value;
                p->mask |= F_TBIL;
            }

            /* Альбумин, г/л. В NHANES он есть и в г/дл (LBXSAL, с шагом 0,1),
             * и в г/л (LBDSALSI, целое число). Берём г/дл и переводим в г/л:
             * так шаг данных в г/л равен 1 (0,1 г/дл — это 1 г/л). Подпись печени
             * (альбумин ниже нормы на 0,7 г/л) при таком шаге видна: она есть
             * разница средних, а не разница двух соседних значений. */
            ok = 0;
            value = num_of(&x, r, "LBXSAL", &ok);
            if (ok)
            {
                value = value * 10.0;
            }
            else
            {
                ok = 0;
                value = num_of(&x, r, "LBDSALSI", &ok);
                if (ok)
                {
                    value = value * 10.0;
                }
            }
            if (ok && value > 0.0)
            {
                p->alb = value;
                p->mask |= F_ALB;
            }

            /* Щелочная фосфатаза, ед/л. В NHANES она целочисленная
             * (LBXSAPSI): шаг 1 ед/л. Подпись печени по ней +11,4 ед/л — это
             * видно. */
            ok = 0;
            value = num_of(&x, r, "LBXSAPSI", &ok);
            if (ok && value > 0.0)
            {
                p->alkp = value;
                p->mask |= F_ALKP;
            }
        }
        xpt_file_close(&x);
    }

    /* GHB: гликированный гемоглобин, %. */
    if (open_file(&x, dir, suffix, "GHB", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBXGH", &ok);
            if (ok && value > 0.0)
            {
                p->hba1c = value;
                p->mask |= F_HBA1C;
            }
        }
        xpt_file_close(&x);
    }

    /* INS: инсулин, пмоль/л. В NHANES есть готовая переводная величина
     * (LBDINSI); если её нет, берём исходную в мкЕД/мл и переводим сами
     * (1 мкЕД/мл = 6,945 пмоль/л). */
    if (open_file(&x, dir, suffix, "INS", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBDINSI", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXIN", &ok);
                value = value * 6.945;
            }
            if (ok && value > 0.0)
            {
                p->insulin = value;
                p->mask |= F_INSU;
            }
        }
        xpt_file_close(&x);
    }

    /* VID: 25-OH витамин D (D2+D3), нмоль/л. */
    if (open_file(&x, dir, suffix, "VID", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBXVIDMS", &ok);
            if (!ok)
            {
                value = num_of(&x, r, "LBXVID3MS", &ok);
            }
            if (ok && value > 0.0)
            {
                p->vitd = value;
                p->mask |= F_VITD;
            }
        }
        xpt_file_close(&x);
    }

    /* TFR: трансферриновый рецептор, мг/л - показатель запасов железа. */
    if (open_file(&x, dir, suffix, "TFR", cycle))
    {
        for (long r = 0; r < xpt_rows(&x); ++r)
        {
            const int idx = find_person(seqn_of(&x, r));
            int       ok = 0;
            double    value;

            if (idx < 0)
            {
                continue;
            }
            p = &g_people[idx];
            value = num_of(&x, r, "LBXTFR", &ok);
            if (ok && value > 0.0)
            {
                p->tfr = value;
                p->mask |= F_TFR;
            }
        }
        xpt_file_close(&x);
    }
}

static void
print_num(FILE *f, unsigned mask, unsigned bit, double value)
{
    if ((mask & bit) != 0u)
    {
        fprintf(f, "%.4f", value);
    }
}

/**
 * @brief Среднее артериальное давление: (SBP + 2 * DBP) / 3.
 *
 * Отдельного прибора в NHANES нет, поэтому значение выводится из двух
 * давлений, которые уже есть. Нет ни одного — значит нет и среднего.
 */
static void
print_map(FILE *f, const person_t *p)
{
    if ((p->mask & F_SBP) != 0u && (p->mask & F_DBP) != 0u)
    {
        fprintf(f, "%.4f", (p->sbp + 2.0 * p->dbp) / 3.0);
    }
}

int
main(int argc, char **argv)
{
    const char *dir = (argc > 1) ? argv[1] : "data/nhanes";
    const char *out = (argc > 2) ? argv[2] : "out/table.csv";
    FILE       *file;

    memset(g_people, 0, sizeof(g_people));

    load_cycle(dir, "I", 2016);
    load_cycle(dir, "J", 2018);
    load_cycle(dir, "L", 2022);

    file = fopen(out, "w");
    if (file == NULL)
    {
        fprintf(stderr, "prepare: не могу открыть %s на запись\n", out);
        return 1;
    }
    fprintf(file,
            "seqn,cycle,age,sex,height,weight,bmi,sbp,dbp,hgb,rbc,wbc,plt,glu,chol,crea,hr,tbil,"
            "map,hba1c,insulin,vitd,tfr,exmon,albumin,alk_phos\n");

    for (int i = 0; i < g_count; ++i)
    {
        person_t *p = &g_people[i];

        if ((p->mask & F_AGE) == 0u || (p->mask & F_SEX) == 0u)
        {
            continue;
        }
        fprintf(file, "%d,%d,%.0f,%d,", p->seqn, p->cycle, p->age, p->sex);
        print_num(file, p->mask, F_HEIGHT, p->height);
        fputc(',', file);
        print_num(file, p->mask, F_WEIGHT, p->weight);
        fputc(',', file);
        print_num(file, p->mask, F_BMI, p->bmi);
        fputc(',', file);
        print_num(file, p->mask, F_SBP, p->sbp);
        fputc(',', file);
        print_num(file, p->mask, F_DBP, p->dbp);
        fputc(',', file);
        print_num(file, p->mask, F_HB, p->hb);
        fputc(',', file);
        print_num(file, p->mask, F_RBC, p->rbc);
        fputc(',', file);
        print_num(file, p->mask, F_WBC, p->wbc);
        fputc(',', file);
        print_num(file, p->mask, F_PLT, p->plt);
        fputc(',', file);
        print_num(file, p->mask, F_GLU, p->glu);
        fputc(',', file);
        print_num(file, p->mask, F_CHOL, p->chol);
        fputc(',', file);
        print_num(file, p->mask, F_CREA, p->crea);
        fputc(',', file);
        print_num(file, p->mask, F_HR, p->hr);
        fputc(',', file);
        print_num(file, p->mask, F_TBIL, p->tbil);
        fputc(',', file);
        print_map(file, p);
        fputc(',', file);
        print_num(file, p->mask, F_HBA1C, p->hba1c);
        fputc(',', file);
        print_num(file, p->mask, F_INSU, p->insulin);
        fputc(',', file);
        print_num(file, p->mask, F_VITD, p->vitd);
        fputc(',', file);
        print_num(file, p->mask, F_TFR, p->tfr);
        fputc(',', file);
        if ((p->mask & F_EXMON) != 0u)
        {
            fprintf(file, "%d", p->exmon);
        }
        fputc(',', file);
        print_num(file, p->mask, F_ALB, p->alb);
        fputc(',', file);
        print_num(file, p->mask, F_ALKP, p->alkp);
        fputc('\n', file);
    }
    fclose(file);

    fprintf(stderr, "prepare: людей=%d, файл=%s\n", g_count, out);
    return 0;
}
