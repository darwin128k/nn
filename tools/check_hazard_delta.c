/**
 * @file check_hazard_delta.c
 * @brief Диагностика члена «изменение балла за сутки» в суточном риске.
 *
 * Зачем: в модели суточного риска коэффициент при изменении балла за сутки
 * вышел **отрицательным**: чем сильнее балл вырос за сутки, тем ниже риск
 * смерти сегодня. Это противоречит здравому смыслу, и прежде чем класть
 * член в дерево, надо проверить, что это не артефакт измерения.
 *
 * Гипотеза артефакта: в день смерти пациента измерений меньше (смерть
 * наступает до конца дня, часть анализов просто не взяли). Тогда балл дня
 * смерти считается по неполным данным и выходит *ниже* вчерашнего, а
 * модель учится на этом: «чем балл упал, тем выше риск смерти».
 *
 * Что проверяется:
 *
 *   - сколько из четырёх компонентов тела (тромбоциты, билирубин, давление,
 *     креатинин) измерены в день смерти против соседних дней;
 *   - как часто балл в день смерти ниже вчерашнего;
 *   - то же самое для дней, в которые никто не умер.
 *
 * Если в день смерти данных меньше, а балл там систематически ниже, то член
 * «изменение за сутки» в дерево не идёт: он кодирует не состояние тела, а
 * полноту измерения, которой в моделировании нет.
 *
 * Использование: check_hazard_delta <eicu_states.csv> <eicu_hazard.csv>
 *                 [<отчёт.txt>]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_LINE 65536
#define MAX_FIELDS 64
#define MAX_ROWS 60000

/** @brief Строка состояний: балл дня и полнота измерения. */
typedef struct
{
    int record_id;
    int day;
    int score;
    int measured; /**< сколько из четырёх компонентов тела измерено */
    int has_platelet;
    int has_bilirubin;
    int has_map;
    int has_creatinine;
} state_row_t;

/**
 * @brief Разбор строки CSV с кавычками.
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
 * @brief Порядок строк состояний: по пребыванию и номеру дня.
 *
 * @param a Первая строка.
 * @param b Вторая строка.
 * @return Отрицательное число, если a раньше b; иначе положительное.
 */
static int
compare_state(const void *a, const void *b)
{
    const state_row_t *x = (const state_row_t *) a;
    const state_row_t *y = (const state_row_t *) b;

    if (x->record_id != y->record_id)
    {
        return (x->record_id < y->record_id) ? -1 : 1;
    }
    if (x->day != y->day)
    {
        return (x->day < y->day) ? -1 : 1;
    }
    return 0;
}

/**
 * @brief Найти строку состояний по пребыванию и дню.
 *
 * @param rows Строки, отсортированные по ключу.
 * @param count Число строк.
 * @param record_id Идентификатор пребывания.
 * @param day Номер дня.
 * @return Указатель на строку или NULL.
 */
static const state_row_t *
find_state(const state_row_t *rows, int count, int record_id, int day)
{
    int left  = 0;
    int right = count - 1;

    while (left <= right)
    {
        const int mid = (left + right) / 2;

        if (rows[mid].record_id == record_id && rows[mid].day == day)
        {
            return &rows[mid];
        }
        if (rows[mid].record_id < record_id
            || (rows[mid].record_id == record_id && rows[mid].day < day))
        {
            left = mid + 1;
        }
        else
        {
            right = mid - 1;
        }
    }
    return NULL;
}

int
main(int argc, char **argv)
{
    static state_row_t rows[MAX_ROWS];
    char               line[MAX_LINE];
    char              *fields[MAX_FIELDS];
    FILE              *states = NULL;
    FILE              *hazard = NULL;
    FILE              *report = NULL;
    int                count = 0;
    /* Счётчики по двум группам: день смерти и обычный день. */
    long               died_days = 0;
    long               other_days = 0;
    double             died_measured = 0.0;
    double             other_measured = 0.0;
    double             died_score = 0.0;
    double             other_score = 0.0;
    long               died_lower = 0;
    long               other_lower = 0;
    long               died_higher = 0;
    long               other_higher = 0;
    long               died_same = 0;
    long               other_same = 0;
    long               died_all_four = 0;
    long               other_all_four = 0;
    long               died_missing_platelet = 0;
    long               other_missing_platelet = 0;
    long               died_missing_bilirubin = 0;
    long               other_missing_bilirubin = 0;
    long               died_missing_map = 0;
    long               other_missing_map = 0;
    long               died_missing_creatinine = 0;
    long               other_missing_creatinine = 0;

    if (argc < 3 || argc > 4)
    {
        fprintf(stderr, "usage: check_hazard_delta <eicu_states.csv> <eicu_hazard.csv> [<отчёт.txt>]\n");
        return 1;
    }

    states = fopen(argv[1], "rb");
    if (states == NULL)
    {
        fprintf(stderr, "check_hazard_delta: не могу открыть %s\n", argv[1]);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), states) == NULL)
    {
        fclose(states);
        return 1;
    }
    while (fgets(line, (int) sizeof(line), states) != NULL && count < MAX_ROWS)
    {
        const int n = split_csv(line, fields, MAX_FIELDS);
        state_row_t *row;

        if (n < 38)
        {
            continue;
        }
        row = &rows[count++];
        row->record_id = atoi(fields[0]);
        row->day       = atoi(fields[1]);
        /* Балл SOFA-4 как считает тело: свёртывание, печень, сердечно-сосудистая
         * система и почки по креатинину. Почки берём из суммы дня за вычетом
         * остальных компонентов. */
        {
            const int resp   = atoi(fields[29]);
            const int coag   = atoi(fields[30]);
            const int liver  = atoi(fields[31]);
            const int cardio = atoi(fields[32]);
            const int cns    = atoi(fields[33]);
            const int total  = atoi(fields[37]);

            row->score = coag + liver + cardio + (total - resp - coag - liver - cardio - cns);
        }
        /* Полнота измерения: сколько из четырёх показателей тела есть в этот
         * день (тромбоциты, билирубин, давление, креатинин). */
        row->measured = 0;
        row->has_platelet = (atof(fields[16]) >= 0.0) ? 1 : 0;
        row->has_bilirubin = (atof(fields[20]) >= 0.0) ? 1 : 0;
        row->has_map       = (atof(fields[19]) >= 0.0) ? 1 : 0;
        row->has_creatinine = (atof(fields[18]) >= 0.0) ? 1 : 0;
        row->measured = row->has_platelet + row->has_bilirubin + row->has_map + row->has_creatinine;
    }
    fclose(states);
    qsort(rows, (size_t) count, sizeof(state_row_t), compare_state);

    hazard = fopen(argv[2], "rb");
    if (hazard == NULL)
    {
        fprintf(stderr, "check_hazard_delta: не могу открыть %s\n", argv[2]);
        return 1;
    }
    if (fgets(line, (int) sizeof(line), hazard) == NULL)
    {
        fclose(hazard);
        return 1;
    }
    while (fgets(line, (int) sizeof(line), hazard) != NULL)
    {
        const int n = split_csv(line, fields, MAX_FIELDS);
        int       record_id;
        int       day;
        int       died;
        int       delta;
        const state_row_t *row;

        if (n < 7)
        {
            continue;
        }
        record_id = atoi(fields[0]);
        day       = atoi(fields[1]);
        died      = atoi(fields[4]);
        delta     = atoi(fields[5]);
        row       = find_state(rows, count, record_id, day);
        if (row == NULL)
        {
            continue;
        }
        if (died != 0)
        {
            ++died_days;
            died_measured += (double) row->measured;
            died_score += (double) row->score;
            if (row->measured == 4) { ++died_all_four; }
            if (row->has_platelet == 0) { ++died_missing_platelet; }
            if (row->has_bilirubin == 0) { ++died_missing_bilirubin; }
            if (row->has_map == 0) { ++died_missing_map; }
            if (row->has_creatinine == 0) { ++died_missing_creatinine; }
            if (delta < 0) { ++died_lower; }
            if (delta > 0) { ++died_higher; }
            if (delta == 0) { ++died_same; }
        }
        else
        {
            ++other_days;
            other_measured += (double) row->measured;
            other_score += (double) row->score;
            if (row->measured == 4) { ++other_all_four; }
            if (row->has_platelet == 0) { ++other_missing_platelet; }
            if (row->has_bilirubin == 0) { ++other_missing_bilirubin; }
            if (row->has_map == 0) { ++other_missing_map; }
            if (row->has_creatinine == 0) { ++other_missing_creatinine; }
            if (delta < 0) { ++other_lower; }
            if (delta > 0) { ++other_higher; }
            if (delta == 0) { ++other_same; }
        }
    }
    fclose(hazard);

    printf("check_hazard_delta: дней смерти %ld, обычных дней %ld\n", died_days, other_days);
    printf("  измерено компонентов в день: смерти %.3f, обычный %.3f\n",
           (died_days > 0) ? died_measured / (double) died_days : 0.0,
           (other_days > 0) ? other_measured / (double) other_days : 0.0);
    printf("  балл SOFA-4: смерти %.3f, обычный %.3f\n",
           (died_days > 0) ? died_score / (double) died_days : 0.0,
           (other_days > 0) ? other_score / (double) other_days : 0.0);
    printf("  изменение за сутки: ниже %.1f %% (дни смерти), %.1f %% (обычные)\n",
           (died_days > 0) ? 100.0 * (double) died_lower / (double) died_days : 0.0,
           (other_days > 0) ? 100.0 * (double) other_lower / (double) other_days : 0.0);
    printf("  изменение за сутки: выше %.1f %% (дни смерти), %.1f %% (обычные)\n",
           (died_days > 0) ? 100.0 * (double) died_higher / (double) died_days : 0.0,
           (other_days > 0) ? 100.0 * (double) other_higher / (double) other_days : 0.0);
    printf("  измерены все четыре компонента: %.1f %% (дни смерти), %.1f %% (обычные)\n",
           (died_days > 0) ? 100.0 * (double) died_all_four / (double) died_days : 0.0,
           (other_days > 0) ? 100.0 * (double) other_all_four / (double) other_days : 0.0);
    printf("  не измерен тромбоциты: %.1f %% / %.1f %%\n",
           (died_days > 0) ? 100.0 * (double) died_missing_platelet / (double) died_days : 0.0,
           (other_days > 0) ? 100.0 * (double) other_missing_platelet / (double) other_days : 0.0);
    printf("  не измерен билирубин: %.1f %% / %.1f %%\n",
           (died_days > 0) ? 100.0 * (double) died_missing_bilirubin / (double) died_days : 0.0,
           (other_days > 0) ? 100.0 * (double) other_missing_bilirubin / (double) other_days : 0.0);
    printf("  не измерен давление: %.1f %% / %.1f %%\n",
           (died_days > 0) ? 100.0 * (double) died_missing_map / (double) died_days : 0.0,
           (other_days > 0) ? 100.0 * (double) other_missing_map / (double) other_days : 0.0);
    printf("  не измерен креатинин: %.1f %% / %.1f %%\n",
           (died_days > 0) ? 100.0 * (double) died_missing_creatinine / (double) died_days : 0.0,
           (other_days > 0) ? 100.0 * (double) other_missing_creatinine / (double) other_days : 0.0);

    if (argc == 4)
    {
        report = fopen(argv[3], "wb");
        if (report == NULL)
        {
            fprintf(stderr, "check_hazard_delta: не могу создать %s\n", argv[3]);
            return 1;
        }
        fprintf(report, "Диагностика члена «изменение балла за сутки» (eICU-CRD Demo v2.0)\n");
        fprintf(report, "=========================================================\n\n");
        fprintf(report, "дней смерти: %ld, обычных дней: %ld\n", died_days, other_days);
        fprintf(report, "измерено компонентов тела (тромбоциты, билирубин, давление, креатинин):\n");
        fprintf(report, "  в день смерти: %.3f из 4\n",
                (died_days > 0) ? died_measured / (double) died_days : 0.0);
        fprintf(report, "  в обычный день: %.3f из 4\n",
                (other_days > 0) ? other_measured / (double) other_days : 0.0);
        fprintf(report, "балл SOFA-4:\n");
        fprintf(report, "  в день смерти: %.3f\n", (died_days > 0) ? died_score / (double) died_days : 0.0);
        fprintf(report, "  в обычный день: %.3f\n",
                (other_days > 0) ? other_score / (double) other_days : 0.0);
        fprintf(report, "изменение балла за сутки:\n");
        fprintf(report, "  ниже: %.1f %% в дни смерти, %.1f %% в обычные дни\n",
                (died_days > 0) ? 100.0 * (double) died_lower / (double) died_days : 0.0,
                (other_days > 0) ? 100.0 * (double) other_lower / (double) other_days : 0.0);
        fprintf(report, "  выше: %.1f %% в дни смерти, %.1f %% в обычные дни\n",
                (died_days > 0) ? 100.0 * (double) died_higher / (double) died_days : 0.0,
                (other_days > 0) ? 100.0 * (double) other_higher / (double) other_days : 0.0);
        fprintf(report, "  без изменений: %.1f %% в дни смерти, %.1f %% в обычные дни\n",
                (died_days > 0) ? 100.0 * (double) died_same / (double) died_days : 0.0,
                (other_days > 0) ? 100.0 * (double) other_same / (double) other_days : 0.0);
        fprintf(report, "\nзаписано: %s\n", argv[3]);
        fclose(report);
    }
    return 0;
}
