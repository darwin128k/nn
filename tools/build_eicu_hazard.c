/**
 * @file build_eicu_hazard.c
 * @brief Риск по суткам: состояние тела и событие смерти по дням (eICU-CRD Demo).
 *
 * Зачем: кирпич `eva/body/outcome` отвечает на вопрос «умрёт ли человек за
 * пребывание» - это риск без горизонта. Миру нужен риск на сутки: человек
 * живёт по дням, и на каждый день спрашивается «умрёт ли он завтра».
 *
 * Данные: eICU-CRD Demo v2.0 (PhysioNet, открытый доступ). Событие времени
 * берётся из `patient.csv.gz`:
 *
 *   - `unitdischargestatus` = Expired - человек умер в ОРИТ, момент смерти -
 *     это `unitdischargeoffset` (минуты от поступления в ОРИТ);
 *   - иначе пребывание в ОРИТ закончилось выпиской или переводом, и момент
 *     `unitdischargeoffset` - это момент, после которого человек в ОРИТ уже
 *     не под риском.
 *
 * Состояние тела в каждый день берётся из файла состояний (`eicu_states.csv`),
 * который построен из тех же данных: это балл SOFA-4 в том виде, в каком его
 * считает тело eva (свёртывание, печень, сердечно-сосудистая система, почки по
 * креатинину).
 *
 * Что в файле: для каждого дня под риском - идентификатор пребывания, номер
 * дня, балл SOFA-4, возраст и признак «умер в этот день». Дни, для которых
 * состояние неизвестно, в файл не попадают: у них нет ни балла, ни смысла.
 *
 * Использование: build_eicu_hazard <каталог_eicu> <eicu_states.csv> <выход.csv>
 *                 [<отчёт.txt>]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <zlib.h>

#include "sofa.h"

#define MAX_LINE 65536
#define MAX_FIELDS 64
#define MAX_STAYS 4000
#define MAX_DAYS 60
#define MINUTES_PER_DAY (24 * 60)

/** @brief Пребывание: событие времени и состояние по дням. */
typedef struct
{
    int  record_id;
    int  hospital_id;
    int  age;
    int  unit_minutes;     /**< минут от поступления в ОРИТ до выписки из ОРИТ */
    int  unit_death;       /**< умер в ОРИТ */
    int  hospital_death;   /**< умер в больнице */
    int  apache_death;     /**< умер в больнице по apachePatientResult */
    int  day_score[MAX_DAYS]; /**< балл SOFA-4 дня, -1 если состояния нет */
    int  day_seen[MAX_DAYS];
    int  day_flags[MAX_DAYS]; /**< какие из четырёх показателей тела измерены: бит 0 - тромбоциты, 1 - билирубин, 2 - давление, 3 - креатинин */
    int  day_computable[MAX_DAYS]; /**< 1 - тело может посчитать балл этого дня */
} stay_t;

/**
 * @brief Разбор строки CSV с кавычками: значение в кавычках может содержать
 *        запятую, кавычка внутри экранируется удвоением.
 *
 * @param line Строка; изменяется на месте.
 * @param fields Куда класть поля.
 * @param max_fields Сколько полей помещается.
 * @return Число полей.
 */
static int
split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *p     = line;

    while (*p != '\0' && count < max_fields)
    {
        if (*p == '"')
        {
            char *dst = ++p;
            char *src = p;

            while (*src != '\0')
            {
                if (*src == '"')
                {
                    if (src[1] == '"')
                    {
                        *dst++ = '"';
                        src += 2;
                        continue;
                    }
                    ++src;
                    break;
                }
                *dst++ = *src++;
            }
            *dst = '\0';
            fields[count++] = p;
            while (*src != '\0' && *src != ',')
            {
                ++src;
            }
            if (*src == ',')
            {
                ++src;
            }
            p = src;
            continue;
        }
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

/**
 * @brief Номер столбца по имени.
 *
 * @param fields Поля строки.
 * @param count Число полей.
 * @param name Имя столбца.
 * @return Номер столбца или -1.
 */
static int
col_index(char **fields, int count, const char *name)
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

int
main(int argc, char **argv)
{
    stay_t *stays = NULL;
    FILE   *states = NULL;
    FILE   *out = NULL;
    FILE   *report = NULL;
    char    path[1024];
    char    line[MAX_LINE];
    char   *fields[MAX_FIELDS];
    int     records = 0;
    int     at_risk_days = 0;
    int     events = 0;
    int     icu_deaths = 0;
    int     hospital_deaths = 0;
    int     hospital_death_rows = 0;
    int     hospital_death_count = 0;
    int     without_state = 0;
    int     apache_deaths = 0;
    int     apache_death_rows = 0;

    if (argc < 4 || argc > 5)
    {
        fprintf(stderr, "usage: build_eicu_hazard <каталог_eicu> <eicu_states.csv> <выход.csv> "
                        "[<отчёт.txt>]\n");
        return 1;
    }
    stays = (stay_t *) calloc(MAX_STAYS, sizeof(stay_t));
    if (stays == NULL)
    {
        fprintf(stderr, "build_eicu_hazard: не хватило памяти\n");
        return 1;
    }

    /* События времени: patient.csv.gz */
    snprintf(path, sizeof(path), "%s/patient.csv.gz", argv[1]);
    {
        gzFile file = gzopen(path, "rb");
        int    i_id;
        int    i_hospital_id;
        int    i_age;
        int    i_unit_status;
        int    i_unit_offset;
        int    i_hosp_status;

        if (file == NULL)
        {
            fprintf(stderr, "build_eicu_hazard: нет файла %s\n", path);
            return 1;
        }
        if (gzgets(file, line, MAX_LINE) == NULL)
        {
            fprintf(stderr, "build_eicu_hazard: пустой %s\n", path);
            gzclose(file);
            return 1;
        }
        {
            const int count = split_csv(line, fields, MAX_FIELDS);

            i_id          = col_index(fields, count, "patientunitstayid");
            i_hospital_id = col_index(fields, count, "patienthealthsystemstayid");
            i_age         = col_index(fields, count, "age");
            i_unit_status = col_index(fields, count, "unitdischargestatus");
            i_unit_offset = col_index(fields, count, "unitdischargeoffset");
            i_hosp_status = col_index(fields, count, "hospitaldischargestatus");
        }
        if (i_id < 0 || i_unit_offset < 0)
        {
            fprintf(stderr, "build_eicu_hazard: в patient.csv.gz нет нужных столбцов\n");
            gzclose(file);
            return 1;
        }
        while (gzgets(file, line, MAX_LINE) != NULL)
        {
            const int count = split_csv(line, fields, MAX_FIELDS);
            int       id;

            if (count <= i_id)
            {
                continue;
            }
            id = atoi(fields[i_id]);
            if (id <= 0 || records >= MAX_STAYS)
            {
                continue;
            }
            stays[records].record_id = id;
            stays[records].hospital_id =
                (i_hospital_id >= 0 && i_hospital_id < count) ? atoi(fields[i_hospital_id]) : id;
            stays[records].age       = (i_age >= 0) ? atoi(fields[i_age]) : -1;
            stays[records].unit_minutes =
                (i_unit_offset < count) ? atoi(fields[i_unit_offset]) : -1;
            if (i_unit_status >= 0 && i_unit_status < count)
            {
                stays[records].unit_death = (strcmp(fields[i_unit_status], "Expired") == 0) ? 1 : 0;
            }
            if (i_hosp_status >= 0 && i_hosp_status < count)
            {
                stays[records].hospital_death =
                    (strcmp(fields[i_hosp_status], "Expired") == 0) ? 1 : 0;
            }
            ++records;
        }
        gzclose(file);
    }
    fprintf(stderr, "build_eicu_hazard: пребываний=%d\n", records);

    /* Вторая таблица исхода: apachePatientResult.csv.gz. Она считает смерть в
     * больнице по-своему, и число расходится с patient.csv.gz. Расхождение
     * считается и попадает в отчёт, а не сглаживается: измерять исход надо по
     * тому, что написано в источнике. */
    snprintf(path, sizeof(path), "%s/apachePatientResult.csv.gz", argv[1]);
    {
        gzFile file = gzopen(path, "rb");
        int    i_death;
        int    i_id;

        if (file != NULL)
        {
            if (gzgets(file, line, MAX_LINE) != NULL)
            {
                const int count = split_csv(line, fields, MAX_FIELDS);

                i_death = col_index(fields, count, "actualhospitalmortality");
                i_id    = col_index(fields, count, "patientunitstayid");
                while (gzgets(file, line, MAX_LINE) != NULL)
                {
                    const int n = split_csv(line, fields, MAX_FIELDS);
                    int       index = -1;

                    if (i_death < 0 || i_death >= n || strcmp(fields[i_death], "EXPIRED") != 0)
                    {
                        continue;
                    }
                    ++apache_death_rows;
                    if (i_id < 0 || i_id >= n)
                    {
                        continue;
                    }
                    for (int i = 0; i < records; ++i)
                    {
                        if (stays[i].record_id == atoi(fields[i_id]))
                        {
                            index = i;
                            break;
                        }
                    }
                    if (index >= 0)
                    {
                        stays[index].apache_death = 1;
                    }
                }
            }
            gzclose(file);
        }
    }
    for (int i = 0; i < records; ++i)
    {
        if (stays[i].apache_death != 0)
        {
            ++apache_deaths;
        }
    }

    /* Состояние по дням: eicu_states.csv */
    states = fopen(argv[2], "rb");
    if (states == NULL)
    {
        fprintf(stderr, "build_eicu_hazard: не могу открыть %s\n", argv[2]);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), states) == NULL)
    {
        fclose(states);
        fprintf(stderr, "build_eicu_hazard: пустой %s\n", argv[2]);
        return 1;
    }
    {
        /* Колонки файла состояний eICU: record_id, day, age, ... Нужны показатели
         * тела, из которых считается балл: тромбоциты (16), билирубин (20),
         * среднее артериальное давление (19), креатинин (18). А также баллы
         * компонентов за день - если тело не может посчитать балл, берётся он. */
        const int i_resp = 29;
        const int i_coag = 30;
        const int i_liver = 31;
        const int i_cv = 32;
        const int i_cns = 33;
        const int i_total_creat = 37;
        /* Показатели тела, из которых считается балл: тромбоциты (16),
         * билирубин (20), среднее артериальное давление (19), креатинин (18).
         * Нужны, чтобы знать, какие из них измерены в этот день: без этого
         * сравнивать баллы соседних дней нельзя. */
        const int i_platelets = 16;
        const int i_bilirubin = 20;
        const int i_map = 19;
        const int i_creatinine = 18;

        while (fgets(line, (int) sizeof(line), states) != NULL)
        {
            const int count = split_csv(line, fields, MAX_FIELDS);
            int       id;
            int       day;
            int       body_score = 0;
            int       body_computable = 0;
            int       index = -1;

            if (count <= i_total_creat)
            {
                continue;
            }
            id  = atoi(fields[0]);
            day = atoi(fields[1]);
            if (day < 0 || day >= MAX_DAYS)
            {
                continue;
            }
            for (int i = 0; i < records; ++i)
            {
                if (stays[i].record_id == id)
                {
                    index = i;
                    break;
                }
            }
            if (index < 0)
            {
                continue;
            }
            /* Балл SOFA-4 дня - так, как его считает тело eva: свёртывание,
             * печень, сердечно-сосудистая система и почки по креатинину. Печень
             * без билирубина засчитывается нулём - так же, как в теле.
             * Если тело не может посчитать балл (нет тромбоцитов, давления или
             * креатинина), берётся балл по данным набора, какой он есть. Такой
             * день помечается: на нём балл занижен, и сравнивать его с
             * вчерашним нельзя. */
            {
                const double platelets  = atof(fields[i_platelets]);
                const double bilirubin  = atof(fields[i_bilirubin]);
                const double map        = atof(fields[i_map]);
                const double creatinine = atof(fields[i_creatinine]);
                const int    computable = (platelets >= 0.0 && map >= 0.0 && creatinine >= 0.0);

                if (computable != 0)
                {
                    body_score = sofa_grade_coagulation(platelets)
                                 + ((bilirubin >= 0.0) ? sofa_grade_liver(bilirubin) : 0)
                                 + sofa_grade_cardiovascular(map) + sofa_grade_renal(creatinine);
                    body_computable = 1;
                }
                else
                {
                    body_score = atoi(fields[i_coag]) + atoi(fields[i_liver]) + atoi(fields[i_cv])
                                 + (atoi(fields[i_total_creat]) - atoi(fields[i_resp])
                                    - atoi(fields[i_coag]) - atoi(fields[i_liver]) - atoi(fields[i_cv])
                                    - atoi(fields[i_cns]));
                    body_computable = 0;
                }
            }
            stays[index].day_score[day] = body_score;
            stays[index].day_seen[day] = 1;
            stays[index].day_computable[day] = body_computable;
            {
                int flags = 0;

                if (atof(fields[i_platelets]) >= 0.0) { flags |= 1; }
                if (atof(fields[i_bilirubin]) >= 0.0) { flags |= 2; }
                if (atof(fields[i_map]) >= 0.0) { flags |= 4; }
                if (atof(fields[i_creatinine]) >= 0.0) { flags |= 8; }
                stays[index].day_flags[day] = flags;
            }
        }
    }
    fclose(states);

    /* Дни под риском и события. */
    out = fopen(argv[3], "wb");
    if (out == NULL)
    {
        fprintf(stderr, "build_eicu_hazard: не могу создать %s\n", argv[3]);
        return 1;
    }
    fprintf(out, "record_id,day,sofa4,age,died_today,delta,cum_worst,comparable,computable\n");
    for (int i = 0; i < records; ++i)
    {
        const stay_t *s = &stays[i];
        int           last_day;
        int           death_day = -1;
        int           cum_worst = -1;

        if (s->unit_minutes < 0)
        {
            continue;
        }
        last_day = s->unit_minutes / MINUTES_PER_DAY;
        if (last_day >= MAX_DAYS)
        {
            last_day = MAX_DAYS - 1;
        }
        if (s->unit_death != 0)
        {
            death_day = s->unit_minutes / MINUTES_PER_DAY;
            ++icu_deaths;
            if (death_day >= MAX_DAYS)
            {
                death_day = MAX_DAYS - 1;
            }
        }
        if (s->hospital_death != 0)
        {
            ++hospital_death_rows;
        }
        for (int day = 0; day <= last_day; ++day)
        {
            const int died = (day == death_day) ? 1 : 0;
            int       delta = 0;
            int       comparable = 0;

            if (s->day_seen[day] == 0)
            {
                ++without_state;
                continue;
            }
            /* Траектория: на сколько балл изменился за сутки и каким был
             * худший балл за пребывание к этому дню. */
            if (day > 0 && s->day_seen[day - 1] != 0)
            {
                delta = s->day_score[day] - s->day_score[day - 1];
            }
            if (cum_worst < s->day_score[day])
            {
                cum_worst = s->day_score[day];
            }
            /* Сравнимы ли соседние дни: измерены ли те же показатели. Если нет,
             * разница баллов говорит не о состоянии, а о полноте измерения. */
            comparable = (day > 0 && s->day_seen[day - 1] != 0
                          && s->day_flags[day] == s->day_flags[day - 1]) ? 1 : 0;
            fprintf(out, "%d,%d,%d,%d,%d,%d,%d,%d,%d\n", s->record_id, day, s->day_score[day], s->age,
                    died, delta, cum_worst, comparable, s->day_computable[day]);
            ++at_risk_days;
            events += died;
        }
    }
    fclose(out);

    /* Смерти в больнице считаем по пребываниям в больнице, а не по строкам:
     * одна больница - это несколько строк (переводы между отделениями). */
    {
        int seen[MAX_STAYS];

        for (int i = 0; i < records; ++i)
        {
            int known = 0;

            if (stays[i].hospital_death == 0)
            {
                continue;
            }
            for (int k = 0; k < hospital_death_count; ++k)
            {
                if (seen[k] == stays[i].hospital_id)
                {
                    known = 1;
                    break;
                }
            }
            if (known == 0 && hospital_death_count < MAX_STAYS)
            {
                seen[hospital_death_count++] = stays[i].hospital_id;
            }
        }
        hospital_deaths = hospital_death_count;
    }

    if (argc == 5)
    {
        report = fopen(argv[4], "wb");
        if (report == NULL)
        {
            fprintf(stderr, "build_eicu_hazard: не могу создать %s\n", argv[4]);
            return 1;
        }
        fprintf(report, "Риск по суткам: дни под риском и события (eICU-CRD Demo v2.0)\n");
        fprintf(report, "=========================================================\n\n");
        fprintf(report, "пребываний в patient.csv.gz: %d\n", records);
        fprintf(report, "умерли в ОРИТ: %d\n", icu_deaths);
        fprintf(report, "умерли в больнице: %d (строк со статусом Expired: %d)\n", hospital_deaths,
                hospital_death_rows);
        fprintf(report, "умерли в больнице по apachePatientResult: %d (строк EXPIRED: %d)\n",
                apache_deaths, apache_death_rows);
        fprintf(report, "(две таблицы исхода расходятся; считается то, что написано в источнике,\n");
        fprintf(report, " расхождение не сглаживается - измерение идёт по patient.csv.gz)\n");
        fprintf(report, "дней под риском с известным состоянием: %d\n", at_risk_days);
        fprintf(report, "смертей среди них: %d\n", events);
        fprintf(report, "дней под риском без состояния (пропущены): %d\n", without_state);
        fprintf(report, "\nзаписано: %s\n", argv[3]);
        fclose(report);
    }
    fprintf(stderr, "build_eicu_hazard: дней под риском=%d, смертей=%d, умерли в ОРИТ=%d\n",
            at_risk_days, events, icu_deaths);
    return 0;
}
