/**
 * @file outcome_common.h
 * @brief Общий код для инструментов исхода: разбор данных, подгонка, риск.
 *
 * Зачем: три инструмента nn работают с одними и теми же числами - считают
 * кривую исхода (check_outcome_risk), кладут её в дерево eva
 * (emit_eva_outcome) и сверяют дерево с этим же расчётом (check_eva_outcome).
 * Разбор наборов и подгонка модели должны быть одни и те же, иначе сверка
 * теряет смысл: расхождение будет не в дереве, а в инструментах.
 *
 * Главное правило этого кода: **балл считается так же, как его считает тело
 * eva**. Тело умеет четыре компонента - свёртывание (тромбоциты), печень
 * (билирубин), сердечно-сосудистая система (среднее артериальное давление) и
 * почки **по креатинину**. Полная SOFA-6 (шесть компонентов, почки по худшему
 * из креатинина и диуреза) - это то, что считают nn-инструменты на данных.
 * Модель риска строится по баллу тела, иначе дерево и данные будут говорить
 * о разных величинах.
 *
 * Что здесь есть:
 *
 *   - чтение строк пребываний из отчётов сверки (check_cinc2012_sofa и
 *     check_eicu_sofa): исход, длительность, официальный балл, APACHE;
 *   - чтение файлов состояний: возраст, компоненты SOFA по дням и худшие
 *     значения показателей за пребывание;
 *   - логистическая подгонка методом IRLS и расчёт AUC;
 *   - расчёт риска: logit P = a + b · SOFA-4 + c · (возраст / 10).
 *
 * Данные, с которыми работает этот код:
 *
 *   - CinC Challenge 2012 (PhysioNet, открытый доступ): 12 000 коек, в двух
 *     наборах 8 000 коек с официальным SOFA организаторов, длительностью
 *     пребывания и признаком смерти в больнице;
 *   - eICU-CRD Demo v2.0 (PhysioNet, открытый доступ): 2 520 пребываний, из
 *     них 2 476 с исходом.
 *
 * Оговорки, которые нельзя забывать:
 *
 *   - определения балла в наборах разные: в CinC это худший компонент первых
 *     48 часов, в eICU - худший балл за всё пребывание;
 *   - возраст в наборах ограничен: в eICU значения 90 и старше записаны как
 *     89. Возраст вне измеренного диапазона приводится к краю - кривая не
 *     выдумывает продолжение за пределами данных;
 *   - «худшее» значение показателя за пребывание здесь - это худшее из
 *     дневных значений, а не худшее из всех измерений за день: файлы состояний
 *     хранят по одному значению на день. Для баланса компонентов это не важно
 *     (балл монотонен по значению), но для точного воспроизведения балла
 *     организаторов годятся их собственные числа.
 */

#ifndef NN_TOOLS_OUTCOME_COMMON_H
#define NN_TOOLS_OUTCOME_COMMON_H

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief Максимальная длина строки CSV. */
#define OUTCOME_MAX_LINE 65536

/** @brief Максимальное число полей в строке CSV. */
#define OUTCOME_MAX_FIELDS 64

/** @brief Максимальное число пребываний. */
#define OUTCOME_MAX_STAYS 16000

/** @brief Максимальное число записей о пребываниях. */
#define OUTCOME_MAX_RECORDS 40000

/** @brief Максимальное число коэффициентов модели. */
#define OUTCOME_MAX_PARAMS 4

/** @brief Число полос балла SOFA: 0-4, 5-9, 10 и выше. */
#define OUTCOME_BAND_COUNT 3

/** @brief Одно пребывание: балл, признаки и исход. */
typedef struct
{
    int    record_id;
    int    score;    /**< наш балл из отчёта сверки (определение зависит от набора) */
    int    score0;   /**< наш балл за день 0 */
    int    official; /**< официальный балл организаторов (CinC), -1 если нет */
    int    apache;   /**< APACHE IV (eICU), -1 если нет */
    int    death;    /**< смерть в больнице: 1 - умер, 0 - выжил */
    int    los;      /**< сутки пребывания, -1 если нет */
    int    age;      /**< возраст, -1 если нет */
    int    sofa4;    /**< SOFA-4 как считает тело eva, -1 если балл не считается */
    int    sofa6;    /**< полная SOFA-6 по окну, -1 если нет */
    double platelets;     /**< худшие тромбоциты за пребывание, ×10⁹/л */
    double bilirubin;     /**< худший билирубин за пребывание, мкмоль/л */
    double mean_arterial; /**< худшее среднее артериальное давление, мм рт. ст. */
    double creatinine;    /**< худший креатинин за пребывание, мкмоль/л */
    int    has_platelets;
    int    has_bilirubin;
    int    has_mean_arterial;
    int    has_creatinine;
} outcome_stay_t;

/** @brief Запись о пребывании из файла состояний: возраст и компоненты SOFA. */
typedef struct
{
    int    record_id;
    int    age;     /**< возраст, -1 если нет */
    int    comp[6]; /**< худший балл каждого компонента за пребывание */
    int    renal_creat; /**< худший балл почек по креатинину */
    int    sofa4;   /**< SOFA-4 как считает тело eva */
    int    sofa6;   /**< полная SOFA-6 */
    double raw[4];  /**< худшие значения: тромбоциты, билирубин, давление, креатинин */
    int    has[4];  /**< измерено ли каждое из четырёх значений */
} outcome_record_t;

/** @brief Номера колонок файла состояний. */
typedef struct
{
    int age;
    int platelets;
    int bilirubin;
    int mean_arterial;
    int creatinine;
    int sofa_resp;
    int sofa_coag;
    int sofa_liver;
    int sofa_cv;
    int sofa_cns;
    int sofa_renal;
    int sofa_total_creat;
} outcome_columns_t;

/** @brief Пара «значение - метка» для подсчёта AUC. */
typedef struct
{
    double value;
    int    label;
} outcome_pair_t;

/**
 * @brief Разрезать строку CSV по запятым.
 *
 * @param line Строка; изменяется на месте: запятые заменяются нулями.
 * @param fields Куда класть поля.
 * @param max_fields Сколько полей помещается.
 * @return Число полей.
 */
static inline int
outcome_split_csv(char *line, char **fields, int max_fields)
{
    int   count = 0;
    char *p     = line;

    while (count < max_fields)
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
        size_t len  = strlen(last);

        while (len > 0 && (last[len - 1] == '\n' || last[len - 1] == '\r'))
        {
            last[--len] = '\0';
        }
    }
    return count;
}

/**
 * @brief Порядок записей по идентификатору: для поиска возраста.
 *
 * @param a Первая запись.
 * @param b Вторая запись.
 * @return Отрицательное число, если a раньше b; иначе положительное.
 */
static inline int
outcome_compare_record(const void *a, const void *b)
{
    const outcome_record_t *x = (const outcome_record_t *) a;
    const outcome_record_t *y = (const outcome_record_t *) b;

    if (x->record_id != y->record_id)
    {
        return (x->record_id < y->record_id) ? -1 : 1;
    }
    return 0;
}

/**
 * @brief Порядок пар для AUC: по значению.
 *
 * @param a Первая пара.
 * @param b Вторая пара.
 * @return Отрицательное число, если a меньше b; иначе положительное.
 */
static inline int
outcome_compare_pair(const void *a, const void *b)
{
    const outcome_pair_t *x = (const outcome_pair_t *) a;
    const outcome_pair_t *y = (const outcome_pair_t *) b;

    if (x->value < y->value)
    {
        return -1;
    }
    if (x->value > y->value)
    {
        return 1;
    }
    return 0;
}

/**
 * @brief Прочитать строки пребываний CinC.
 *
 * Колонки: record_id, official, ours_day0, ours_day1, ours_max, ours_max_creat,
 * parts_day0, parts_day1, length_of_stay, in_hospital_death, diff_max,
 * ours_window, ours_window_creat, diff_window.
 *
 * @param path Путь к CSV строк.
 * @param stays Куда класть пребывания.
 * @param max_stays Сколько пребываний помещается.
 * @return Число пребываний или -1 при ошибке.
 */
static inline int
outcome_read_cinc_rows(const char *path, outcome_stay_t *stays, int max_stays)
{
    FILE *file = fopen(path, "rb");
    char  line[OUTCOME_MAX_LINE];
    char *fields[OUTCOME_MAX_FIELDS];
    int   count = 0;

    if (file == NULL)
    {
        fprintf(stderr, "outcome: не могу открыть %s\n", path);
        return -1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL && count < max_stays)
    {
        const int n = outcome_split_csv(line, fields, OUTCOME_MAX_FIELDS);
        outcome_stay_t *s;

        if (n < 10)
        {
            continue;
        }
        s = &stays[count++];
        memset(s, 0, sizeof(*s));
        s->record_id = atoi(fields[0]);
        s->official  = atoi(fields[1]);
        s->score0    = atoi(fields[2]);
        s->score     = atoi(fields[4]);
        s->death     = atoi(fields[9]);
        s->los       = atoi(fields[8]);
        s->apache    = -1;
        s->age       = -1;
        s->sofa4     = -1;
        s->sofa6     = -1;
    }
    fclose(file);
    return count;
}

/**
 * @brief Прочитать строки пребываний eICU.
 *
 * Колонки: record_id, our_sofa, our_sofa_parts, apache_iv, in_hospital_death,
 * hospital_status_patient, icu_days.
 *
 * @param path Путь к CSV строк.
 * @param stays Куда класть пребывания.
 * @param max_stays Сколько пребываний помещается.
 * @return Число пребываний или -1 при ошибке.
 */
static inline int
outcome_read_eicu_rows(const char *path, outcome_stay_t *stays, int max_stays)
{
    FILE *file = fopen(path, "rb");
    char  line[OUTCOME_MAX_LINE];
    char *fields[OUTCOME_MAX_FIELDS];
    int   count = 0;

    if (file == NULL)
    {
        fprintf(stderr, "outcome: не могу открыть %s\n", path);
        return -1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL && count < max_stays)
    {
        const int n = outcome_split_csv(line, fields, OUTCOME_MAX_FIELDS);
        outcome_stay_t *s;

        if (n < 7)
        {
            continue;
        }
        s = &stays[count++];
        memset(s, 0, sizeof(*s));
        s->record_id = atoi(fields[0]);
        s->score     = atoi(fields[1]);
        s->apache    = atoi(fields[3]);
        s->death     = atoi(fields[4]);
        s->los       = atoi(fields[6]);
        s->score0    = -1;
        s->official  = -1;
        s->age       = -1;
        s->sofa4     = -1;
        s->sofa6     = -1;
    }
    fclose(file);
    return count;
}

/**
 * @brief Прочитать возраст и компоненты SOFA из файла состояний.
 *
 * Читаются дневные строки пребывания; по каждому компоненту берётся худший
 * балл за пребывание (так определена шкала: SOFA - это худший балл каждого
 * компонента, а не худший день целиком). Балл почек берётся в двух видах: по
 * худшему из креатинина и диуреза (полная SOFA-6) и только по креатинину (как
 * считает тело eva).
 *
 * @param path Путь к CSV состояний.
 * @param columns Номера нужных колонок.
 * @param records Куда класть записи.
 * @param max_records Сколько записей помещается.
 * @return Число записей или -1 при ошибке.
 */
static inline int
outcome_read_records(const char *path, const outcome_columns_t *columns,
                     outcome_record_t *records, int max_records)
{
    FILE *file = fopen(path, "rb");
    char  line[OUTCOME_MAX_LINE];
    char *fields[OUTCOME_MAX_FIELDS];
    int   count = 0;

    if (file == NULL)
    {
        fprintf(stderr, "outcome: не могу открыть %s\n", path);
        return -1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL)
    {
        const int n = outcome_split_csv(line, fields, OUTCOME_MAX_FIELDS);
        const int score_columns[6] = { columns->sofa_resp, columns->sofa_coag, columns->sofa_liver,
                                       columns->sofa_cv, columns->sofa_cns, columns->sofa_renal };
        const int raw_columns[4]   = { columns->platelets, columns->bilirubin,
                                       columns->mean_arterial, columns->creatinine };
        int       id;
        int       index = -1;

        if (n <= columns->sofa_total_creat)
        {
            continue;
        }
        id = atoi(fields[0]);
        for (int i = count - 1; i >= 0; --i)
        {
            if (records[i].record_id == id)
            {
                index = i;
                break;
            }
        }
        if (index < 0)
        {
            if (count >= max_records)
            {
                continue;
            }
            index = count++;
            records[index].record_id = id;
            records[index].age       = atoi(fields[columns->age]);
            for (int k = 0; k < 6; ++k)
            {
                records[index].comp[k] = 0;
            }
            records[index].renal_creat = 0;
            for (int k = 0; k < 4; ++k)
            {
                records[index].raw[k] = 0.0;
                records[index].has[k] = 0;
            }
        }
        {
            int day_comp[6];

            for (int c = 0; c < 6; ++c)
            {
                day_comp[c] = atoi(fields[score_columns[c]]);
                if (day_comp[c] > records[index].comp[c])
                {
                    records[index].comp[c] = day_comp[c];
                }
            }
            /* Балл почек по креатинину: из суммы дня вычитаются остальные
             * компоненты этого же дня. */
            {
                const int day_total = atoi(fields[columns->sofa_total_creat]);
                const int renal_creat = day_total - day_comp[0] - day_comp[1] - day_comp[2]
                                         - day_comp[3] - day_comp[4];

                if (renal_creat > records[index].renal_creat)
                {
                    records[index].renal_creat = renal_creat;
                }
            }
        }
        for (int k = 0; k < 4; ++k)
        {
            const double raw = atof(fields[raw_columns[k]]);

            if (raw < 0.0)
            {
                continue;
            }
            if (records[index].has[k] == 0)
            {
                records[index].has[k] = 1;
                records[index].raw[k] = raw;
                continue;
            }
            /* Худшее значение: тромбоциты и давление - меньше хуже, билирубин
             * и креатинин - больше хуже. */
            if ((k == 0 || k == 2) && raw < records[index].raw[k])
            {
                records[index].raw[k] = raw;
            }
            if ((k == 1 || k == 3) && raw > records[index].raw[k])
            {
                records[index].raw[k] = raw;
            }
        }
    }
    fclose(file);
    for (int i = 0; i < count; ++i)
    {
        records[i].sofa4 = records[i].comp[1] + records[i].comp[2] + records[i].comp[3]
                           + records[i].renal_creat;
        records[i].sofa6 = records[i].comp[0] + records[i].comp[1] + records[i].comp[2]
                           + records[i].comp[3] + records[i].comp[4] + records[i].comp[5];
    }
    qsort(records, (size_t) count, sizeof(outcome_record_t), outcome_compare_record);
    return count;
}

/**
 * @brief Найти запись о пребывании по идентификатору.
 *
 * @param records Записи, отсортированные по идентификатору.
 * @param count Число записей.
 * @param record_id Идентификатор пребывания.
 * @return Указатель на запись или NULL.
 */
static inline const outcome_record_t *
outcome_record_of(const outcome_record_t *records, int count, int record_id)
{
    int left  = 0;
    int right = count - 1;

    while (left <= right)
    {
        const int mid = (left + right) / 2;

        if (records[mid].record_id == record_id)
        {
            return &records[mid];
        }
        if (records[mid].record_id < record_id)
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

/**
 * @brief Дополнить пребывания возрастом, баллами SOFA и худшими значениями.
 *
 * @param stays Пребывания; изменяются на месте.
 * @param count Число пребываний.
 * @param records Записи о пребываниях, отсортированные по идентификатору.
 * @param records_count Число записей.
 */
static inline void
outcome_fill_stays(outcome_stay_t *stays, int count, const outcome_record_t *records,
                    int records_count)
{
    for (int i = 0; i < count; ++i)
    {
        const outcome_record_t *record = outcome_record_of(records, records_count,
                                                           stays[i].record_id);

        if (record == NULL)
        {
            continue;
        }
        stays[i].age   = record->age;
        stays[i].sofa4 = record->sofa4;
        stays[i].sofa6 = record->sofa6;
        stays[i].platelets         = record->raw[0];
        stays[i].bilirubin         = record->raw[1];
        stays[i].mean_arterial     = record->raw[2];
        stays[i].creatinine        = record->raw[3];
        stays[i].has_platelets     = record->has[0];
        stays[i].has_bilirubin     = record->has[1];
        stays[i].has_mean_arterial = record->has[2];
        stays[i].has_creatinine    = record->has[3];
    }
}

/**
 * @brief Решить систему линейных уравнений методом Гаусса.
 *
 * @param a Матрица коэффициентов (копируется внутри).
 * @param b Правая часть (копируется внутри).
 * @param out Решение.
 * @param n Размер системы.
 * @return 1, если решение найдено; 0 - матрица вырождена.
 */
static inline int
outcome_solve_system(double a[OUTCOME_MAX_PARAMS][OUTCOME_MAX_PARAMS], const double b[], double out[],
                     int n)
{
    double m[OUTCOME_MAX_PARAMS][OUTCOME_MAX_PARAMS];
    double rhs[OUTCOME_MAX_PARAMS];

    for (int i = 0; i < n; ++i)
    {
        rhs[i] = b[i];
        for (int j = 0; j < n; ++j)
        {
            m[i][j] = a[i][j];
        }
    }
    for (int col = 0; col < n; ++col)
    {
        int    pivot = col;
        double best  = fabs(m[col][col]);

        for (int r = col + 1; r < n; ++r)
        {
            if (fabs(m[r][col]) > best)
            {
                best  = fabs(m[r][col]);
                pivot = r;
            }
        }
        if (best < 1e-12)
        {
            return 0;
        }
        if (pivot != col)
        {
            for (int j = 0; j < n; ++j)
            {
                const double tmp = m[col][j];

                m[col][j] = m[pivot][j];
                m[pivot][j] = tmp;
            }
            const double tmp = rhs[col];

            rhs[col] = rhs[pivot];
            rhs[pivot] = tmp;
        }
        for (int r = col + 1; r < n; ++r)
        {
            const double factor = m[r][col] / m[col][col];

            for (int c = col; c < n; ++c)
            {
                m[r][c] -= factor * m[col][c];
            }
            rhs[r] -= factor * rhs[col];
        }
    }
    for (int r = n - 1; r >= 0; --r)
    {
        double s = rhs[r];

        for (int c = r + 1; c < n; ++c)
        {
            s -= m[r][c] * out[c];
        }
        out[r] = s / m[r][r];
    }
    return 1;
}

/**
 * @brief Обучить логистическую модель методом IRLS.
 *
 * @param x Матрица признаков, построчная: n строк по nparam значений.
 * @param y Метки: 1 - умер, 0 - выжил.
 * @param n Число пребываний.
 * @param nparam Число признаков (с постоянным).
 * @param beta Коэффициенты на входе и на выходе.
 * @return Число итераций или -1, если система не решилась.
 */
static inline int
outcome_fit_logistic(const double *x, const double *y, int n, int nparam, double *beta)
{
    double hess[OUTCOME_MAX_PARAMS][OUTCOME_MAX_PARAMS];
    double grad[OUTCOME_MAX_PARAMS];
    double delta[OUTCOME_MAX_PARAMS];

    for (int k = 0; k < nparam; ++k)
    {
        beta[k] = 0.0;
    }
    for (int iter = 0; iter < 100; ++iter)
    {
        double max_delta = 0.0;

        for (int k = 0; k < nparam; ++k)
        {
            grad[k] = 0.0;
            for (int l = 0; l < nparam; ++l)
            {
                hess[k][l] = 0.0;
            }
        }
        for (int i = 0; i < n; ++i)
        {
            double eta = 0.0;
            double p;
            double w;

            for (int k = 0; k < nparam; ++k)
            {
                eta += beta[k] * x[(size_t) i * (size_t) nparam + (size_t) k];
            }
            p = 1.0 / (1.0 + exp(-eta));
            w = p * (1.0 - p);
            for (int k = 0; k < nparam; ++k)
            {
                const double xk = x[(size_t) i * (size_t) nparam + (size_t) k];

                grad[k] += xk * (y[i] - p);
                for (int l = 0; l < nparam; ++l)
                {
                    hess[k][l] += xk * x[(size_t) i * (size_t) nparam + (size_t) l] * w;
                }
            }
        }
        for (int k = 0; k < nparam; ++k)
        {
            hess[k][k] += 1e-3 * ((double) n / 1000.0) + 1e-9;
        }
        if (!outcome_solve_system(hess, grad, delta, nparam))
        {
            return -1;
        }
        for (int k = 0; k < nparam; ++k)
        {
            beta[k] += delta[k];
            if (fabs(delta[k]) > max_delta)
            {
                max_delta = fabs(delta[k]);
            }
        }
        if (max_delta < 1e-9)
        {
            return iter + 1;
        }
    }
    return 100;
}

/**
 * @brief Площадь под кривой ROC по ranks: насколько признак различает классы.
 *
 * @param x Значения признака.
 * @param y Метки: 1 - положительный класс, 0 - отрицательный.
 * @param n Число пар.
 * @return AUC; 0.5 - признак не различает.
 */
static inline double
outcome_auc(const double *x, const double *y, int n)
{
    outcome_pair_t *pairs = (outcome_pair_t *) malloc((size_t) (n > 0 ? n : 1) * sizeof(*pairs));
    double          sum_ranks = 0.0;
    int             positives = 0;
    int             negatives = 0;
    double          result    = 0.5;

    if (pairs == NULL)
    {
        return 0.5;
    }
    for (int i = 0; i < n; ++i)
    {
        pairs[i].value = x[i];
        pairs[i].label = (y[i] > 0.5) ? 1 : 0;
        positives += pairs[i].label;
        negatives += (pairs[i].label == 0) ? 1 : 0;
    }
    if (positives == 0 || negatives == 0)
    {
        free(pairs);
        return 0.5;
    }
    qsort(pairs, (size_t) n, sizeof(*pairs), outcome_compare_pair);
    for (int i = 0; i < n;)
    {
        int    j        = i;
        double rank_sum = 0.0;

        while (j < n && pairs[j].value == pairs[i].value)
        {
            ++j;
        }
        for (int k = i; k < j; ++k)
        {
            rank_sum += (double) (k + 1);
        }
        for (int k = i; k < j; ++k)
        {
            if (pairs[k].label == 1)
            {
                sum_ranks += rank_sum / (double) (j - i);
            }
        }
        i = j;
    }
    result = (sum_ranks - (double) positives * (positives + 1) / 2.0)
             / ((double) positives * (double) negatives);
    free(pairs);
    return result;
}

/**
 * @brief Номер полосы балла SOFA: 0 - 0…4, 1 - 5…9, 2 - 10 и выше.
 *
 * Полосы выбраны по данным, а не по публикации: в CinC балл SOFA-4 (как его
 * считает тело eva) не поднимается выше 14, и в полосе 15 и выше не остаётся
 * ни одного пребывания. Значит, пустой полосы в кривой быть не должно.
 *
 * @param score Балл SOFA.
 * @return Номер полосы.
 */
static inline int
outcome_band(int score)
{
    if (score >= 10)
    {
        return 2;
    }
    if (score >= 5)
    {
        return 1;
    }
    return 0;
}

/**
 * @brief Считается ли балл SOFA-4 тела.
 *
 * Тело считает балл, только если измерены тромбоциты, среднее артериальное
 * давление и креатинин (::eva/body/dysfunction). Билирубина может не быть -
 * печени тогда засчитывается ноль.
 *
 * @param stay Пребывание.
 * @return 1, если балл считается; 0 - не считается.
 */
static inline int
outcome_score_computable(const outcome_stay_t *stay)
{
    return (stay->has_platelets != 0 && stay->has_mean_arterial != 0
            && stay->has_creatinine != 0)
               ? 1
               : 0;
}

/**
 * @brief Привести возраст к измеренному диапазону.
 *
 * @param age Возраст, лет.
 * @param age_first Первый измеренный возраст.
 * @param age_last Последний измеренный возраст.
 * @return Возраст внутри диапазона.
 */
static inline int
outcome_age_clamped(int age, int age_first, int age_last)
{
    if (age < age_first)
    {
        return age_first;
    }
    if (age > age_last)
    {
        return age_last;
    }
    return age;
}

/**
 * @brief Рассчитать риск смерти: logit P = a + b · SOFA-4 + c · (возраст / 10).
 *
 * @param intercept Свободный член.
 * @param sofa Коэффициент при SOFA-4.
 * @param age Коэффициент при возрасте (на десять лет).
 * @param sofa4 Балл SOFA-4.
 * @param age_years Возраст, лет; приводится к диапазону.
 * @param age_first Первый измеренный возраст.
 * @param age_last Последний измеренный возраст.
 * @return Вероятность смерти, 0…1.
 */
static inline double
outcome_risk(double intercept, double sofa, double age, int sofa4, int age_years, int age_first,
             int age_last)
{
    const double clamped = (double) outcome_age_clamped(age_years, age_first, age_last);
    const double z = intercept + sofa * (double) sofa4 + age * (clamped / 10.0);

    return 1.0 / (1.0 + exp(-z));
}

#endif /* NN_TOOLS_OUTCOME_COMMON_H */
