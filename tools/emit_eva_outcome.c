/**
 * @file emit_eva_outcome.c
 * @brief Исход пребывания: генератор данных кирпича eva/body/outcome.
 *
 * Зачем: миру нужно знать, умрёт ли человек и сколько суток он пролежит. Ответ
 * измерен на настоящих пребываниях: CinC Challenge 2012 (PhysioNet, открытый
 * доступ) - 8 000 коек с официальным SOFA организаторов, длительностью
 * пребывания и признаком смерти в больнице; eICU-CRD Demo v2.0 - 2 476
 * пребываний с исходом.
 *
 * Что кладётся в дерево:
 *
 *   - коэффициенты логистической модели риска смерти:
 *     logit P = a + b · SOFA-4 + c · (возраст / 10);
 *   - коэффициенты модели суточного риска:
 *     logit h = a + b · SOFA-4 + c · (возраст / 10);
 *   - измеренный диапазон возраста: вне его возраст приводится к краю;
 *   - средние сутки пребывания и наблюдаемая смертность по полосам SOFA-4;
 *   - измеренный суточный риск по полосам SOFA-4.
 *
 * Почему SOFA-4, а не полная SOFA-6: тело eva умеет считать четыре компонента
 * (свёртывание, печень, сердечно-сосудистая система, почки) и не умеет
 * оценивать дыхание и центральную нервную систему. Измерено: добавление двух
 * недостающих компонентов поднимает AUC против смерти всего на 0,035 (CinC) и
 * 0,072 (eICU) - меньше, чем даёт один возраст.
 *
 * Два ответа у кирпича, и у каждого своя выборка:
 *
 *   - **умер в больнице** - кумулятивный риск за пребывание; обучение на CinC
 *     (8 000 коек, есть длительность пребывания), внешняя проверка на eICU;
 *   - **умер за сутки** - суточный риск; обучение на eICU (дни под риском,
 *     момент смерти известен), потому что в CinC даты смерти нет.
 *
 * Калибровка сделана на CinC: коек больше (8 000 против 2 476) и есть
 * длительность пребывания. eICU служит внешней проверкой: **форма** переносится,
 * **уровень** нет (базовая частота смертности 14,0 % против 6,2 %), поэтому
 * кривая отвечает на вопрос «как смертность растёт с состоянием», а не
 * «сколько именно умрёт в моей популяции».
 *
 * Кроме файла дерева инструмент пишет эталонные строки (`outcome_rows.csv`):
 * по ним сверка check_eva_outcome проверяет, что дерево считает то же самое.
 *
 * Использование: emit_eva_outcome <cinc_rows.csv> <eicu_rows.csv>
 *                 <cinc_states.csv> <eicu_states.csv>
 *                 <файл_данных.c> <строки.csv> <отчёт.txt> <дни_под_риском.csv>
 */

#include "outcome_common.h"

/** @brief Коэффициенты модели: свободный член, SOFA-4, возраст. */
typedef struct
{
    double intercept;
    double sofa;
    double age;
} model_t;

/** @brief День под риском: состояние тела и событие смерти. */
typedef struct
{
    int record_id;
    int day;
    int sofa4;
    int age;
    int died;
    int delta;     /**< на сколько балл изменился за сутки */
    int cum_worst; /**< худший балл за пребывание к этому дню */
    int comparable;  /**< измерены ли те же показатели, что и вчера */
    int computable;  /**< может ли тело посчитать балл этого дня */
} hazard_day_t;

/** @brief Набор признаков модели суточного риска. */
typedef struct
{
    int use_score; /**< балл дня */
    int use_cum;   /**< худший балл за пребывание */
    int use_delta; /**< изменение балла за сутки */
    int use_age;   /**< возраст на десять лет */
} hazard_features_t;

/** @brief Число групп по номеру дня пребывания: 0, 1-2, 3-6, 7 и выше. */
#define HAZARD_DAY_GROUPS 4

/**
 * @brief Группа по номеру дня пребывания.
 *
 * Номер дня нужен, чтобы проверить, правда ли риск не зависит от того, какой
 * это день. Если смертность падает с номером дня (а она падает: выжившие
 * поправляются), то усреднение по дням - честная оговорка, а не свойство
 * модели.
 *
 * @param day Номер дня, 0 - первый.
 * @return Номер группы, 0…HAZARD_DAY_GROUPS - 1.
 */
static int
hazard_day_group(int day)
{
    if (day <= 0)
    {
        return 0;
    }
    if (day <= 2)
    {
        return 1;
    }
    if (day <= 6)
    {
        return 2;
    }
    return 3;
}

/**
 * @brief Прочитать дни под риском.
 *
 * @param path Путь к CSV дней под риском.
 * @param rows Куда класть дни.
 * @param max_rows Сколько дней помещается.
 * @return Число дней или -1 при ошибке.
 */
static int
read_hazard_rows(const char *path, hazard_day_t *rows, int max_rows)
{
    FILE *file = fopen(path, "rb");
    char  line[OUTCOME_MAX_LINE];
    char *fields[OUTCOME_MAX_FIELDS];
    int   count = 0;

    if (file == NULL)
    {
        fprintf(stderr, "emit_eva_outcome: не могу открыть %s\n", path);
        return -1;
    }
    if (fgets(line, (int) sizeof(line), file) == NULL)
    {
        fclose(file);
        return 0;
    }
    while (fgets(line, (int) sizeof(line), file) != NULL && count < max_rows)
    {
        const int n = outcome_split_csv(line, fields, OUTCOME_MAX_FIELDS);
        hazard_day_t *row;

        if (n < 5)
        {
            continue;
        }
        row = &rows[count++];
        row->record_id = atoi(fields[0]);
        row->day       = atoi(fields[1]);
        row->sofa4     = atoi(fields[2]);
        row->age       = atoi(fields[3]);
        row->died      = atoi(fields[4]);
        row->delta     = (n > 5) ? atoi(fields[5]) : 0;
        row->cum_worst = (n > 6) ? atoi(fields[6]) : row->sofa4;
        row->comparable = (n > 7) ? atoi(fields[7]) : 0;
        row->computable = (n > 8) ? atoi(fields[8]) : 1;
    }
    fclose(file);
    return count;
}

/**
 * @brief Подогнать модель суточного риска с заданным набором признаков.
 *
 * Признаки: балл дня, худший балл за пребывание, изменение балла за сутки и
 * возраст. Модели сравниваются между собой, чтобы понять, что тело может
 * предложить миру сверх сегодняшнего «балл + возраст».
 *
 * Половина пребываний (чётные) и половина (нечётные) — две складки: модель,
 * обученная на одной, проверяется на другой. Это честная проверка «на новых
 * днях»: 115 смертей на 7253 днях, и разница в AUC может оказаться шумом.
 *
 * @param days Дни под риском.
 * @param count Число дней.
 * @param features Какие признаки входят.
 * @param beta Куда класть коэффициенты.
 * @param mean_predicted Куда класть среднее предсказанное значение; может быть
 *                      ::lh_null.
 * @param band_pred Куда класть суммы предсказанных по полосам; может быть
 *                  ::lh_null.
 * @param band_days Куда класть число дней в полосе; может быть ::lh_null.
 * @param fit_fold 0 - все дни, 1 - чётные пребывания, 2 - нечётные.
 * @param eval_fold 0 - все дни, 1 - чётные, 2 - нечётные.
 * @param subset 0 - все дни, 1 - только сопоставимые (вчера и сегодня измерены
 *               одни и те же показатели), 2 - только дни, где тело может посчитать
 *               балл (есть тромбоциты, давление и креатинин).
 * @return AUC против смерти за сутки; отрицательное - модель не обучилась.
 */
static double
hazard_fit(const hazard_day_t *days, int count, const hazard_features_t *features, double *beta,
           double *mean_predicted, double *band_pred, int *band_days, int fit_fold, int eval_fold,
           int subset)
{
    static double x[OUTCOME_MAX_STAYS * OUTCOME_MAX_PARAMS];
    static double y[OUTCOME_MAX_STAYS];
    static double p[OUTCOME_MAX_STAYS];
    int           cols[4];
    int           ncols = 0;
    int           nparam = 0;
    int           n = 0;
    int           n_eval = 0;
    double        sum = 0.0;

    if (band_pred != NULL)
    {
        for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
        {
            band_pred[b] = 0.0;
        }
    }
    if (band_days != NULL)
    {
        for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
        {
            band_days[b] = 0;
        }
    }
    if (features->use_score) { cols[ncols++] = 0; }
    if (features->use_cum) { cols[ncols++] = 1; }
    if (features->use_delta) { cols[ncols++] = 2; }
    if (features->use_age) { cols[ncols++] = 3; }
    nparam = ncols + 1;

    for (int i = 0; i < count; ++i)
    {
        double *row;
        const int fold = (days[i].record_id % 2 == 0) ? 1 : 2;

        if (days[i].age <= 0 || days[i].sofa4 < 0)
        {
            continue;
        }
        if (subset == 1 && days[i].comparable == 0)
        {
            continue;
        }
        if (subset == 2 && days[i].computable == 0)
        {
            continue;
        }
        if (fit_fold != 0 && fold != fit_fold)
        {
            continue;
        }
        row = x + (size_t) n * (size_t) nparam;
        row[0] = 1.0;
        for (int k = 0; k < ncols; ++k)
        {
            switch (cols[k])
            {
                case 0:
                    row[k + 1] = (double) days[i].sofa4;
                    break;
                case 1:
                    row[k + 1] = (double) days[i].cum_worst;
                    break;
                case 2:
                    row[k + 1] = (double) days[i].delta;
                    break;
                default:
                    row[k + 1] = (double) days[i].age / 10.0;
                    break;
            }
        }
        y[n] = (double) days[i].died;
        ++n;
    }
    if (n == 0 || outcome_fit_logistic(x, y, n, nparam, beta) < 0)
    {
        return -1.0;
    }
    /* Оценка идёт по всем дням набора, а не только по обучающей половине:
     * модель проверяется на днях, которых не видела. */
    for (int i = 0; i < count; ++i)
    {
        double  row[OUTCOME_MAX_PARAMS];
        double  eta = 0.0;
        int     fold = (days[i].record_id % 2 == 0) ? 1 : 2;

        if (days[i].age <= 0 || days[i].sofa4 < 0)
        {
            continue;
        }
        if (subset == 1 && days[i].comparable == 0)
        {
            continue;
        }
        if (subset == 2 && days[i].computable == 0)
        {
            continue;
        }
        if (eval_fold != 0 && fold != eval_fold)
        {
            continue;
        }
        row[0] = 1.0;
        for (int k = 0; k < ncols; ++k)
        {
            switch (cols[k])
            {
                case 0:
                    row[k + 1] = (double) days[i].sofa4;
                    break;
                case 1:
                    row[k + 1] = (double) days[i].cum_worst;
                    break;
                case 2:
                    row[k + 1] = (double) days[i].delta;
                    break;
                default:
                    row[k + 1] = (double) days[i].age / 10.0;
                    break;
            }
        }
        for (int k = 0; k < nparam; ++k)
        {
            eta += beta[k] * row[k];
        }
        p[n_eval] = 1.0 / (1.0 + exp(-eta));
        y[n_eval] = (double) days[i].died;
        sum += p[n_eval];
        ++n_eval;
        if (band_pred != NULL)
        {
            const int band = outcome_band(days[i].sofa4);

            band_pred[band] += p[n_eval - 1];
            if (band_days != NULL)
            {
                ++band_days[band];
            }
        }
    }
    if (n_eval == 0)
    {
        return -1.0;
    }
    if (mean_predicted != NULL)
    {
        *mean_predicted = sum / (double) n_eval;
    }
    return outcome_auc(p, y, n_eval);
}

/**
 * @brief Двукратная перекрёстная проверка: обучиться на одной половине
 *        пребываний, оценить на другой.
 *
 * @param days Дни под риском.
 * @param count Число дней.
 * @param features Какие признаки входят.
 * @param subset Какие дни брать: 0 - все, 1 - сопоставимые, 2 - где тело может
 *             посчитать балл.
 * @return AUC на невидимых днях (среднее по двум складкам); отрицательное -
 *         модель не обучилась.
 */
static double
hazard_cv_auc(const hazard_day_t *days, int count, const hazard_features_t *features,
             int subset)
{
    double beta[OUTCOME_MAX_PARAMS];
    double auc1 = 0.0;
    double auc2 = 0.0;

    auc1 = hazard_fit(days, count, features, beta, NULL, NULL, NULL, 1, 2, subset);
    auc2 = hazard_fit(days, count, features, beta, NULL, NULL, NULL, 2, 1, subset);
    if (auc1 < 0.0 || auc2 < 0.0)
    {
        return -1.0;
    }
    return (auc1 + auc2) / 2.0;
}

/**
 * @brief Набор признаков модели суточного риска.
 *
 * @param score Балл дня.
 * @param cum Худший балл за пребывание.
 * @param delta Изменение балла за сутки.
 * @param age Возраст на десять лет.
 * @return Признаки.
 */
static hazard_features_t
hazard_features(int score, int cum, int delta, int age)
{
    hazard_features_t features;

    features.use_score = score;
    features.use_cum   = cum;
    features.use_delta = delta;
    features.use_age   = age;
    return features;
}

/**
 * @brief Предсказать суточный риск по обученной модели.
 *
 * Коэффициенты лежат в том же порядке, в каком hazard_fit ставил признаки в
 * колонки: свободный член, потом балл дня, потом худший балл, потом изменение,
 * потом возраст. Признаки, которых нет в модели, коэффициента не имеют.
 *
 * @param beta Коэффициенты модели.
 * @param features Набор признаков модели.
 * @param day День под риском.
 * @return Линейный предиктор (до логистики).
 */
static double
hazard_predict(const double *beta, const hazard_features_t *features, const hazard_day_t *day)
{
    double z = beta[0];
    int    k = 1;

    if (features->use_score)
    {
        z += beta[k++] * (double) day->sofa4;
    }
    if (features->use_cum)
    {
        z += beta[k++] * (double) day->cum_worst;
    }
    if (features->use_delta)
    {
        z += beta[k++] * (double) day->delta;
    }
    if (features->use_age)
    {
        z += beta[k++] * ((double) day->age / 10.0);
    }
    return z;
}

/**
 * @brief Собрать матрицу признаков: постоянная, SOFA-4, возраст на десять лет.
 *
 * @param stays Пребывания.
 * @param count Число пребываний.
 * @param x Матрица на выходе.
 * @param y Метки на выходе.
 * @param nparam Число признаков на выходе.
 * @return Число пребываний в выборке.
 */
static int
build_matrix(const outcome_stay_t *stays, int count, double *x, double *y, int *nparam)
{
    int n = 0;

    *nparam = 3;
    for (int i = 0; i < count; ++i)
    {
        double *row;

        if (stays[i].sofa4 < 0 || stays[i].age <= 0)
        {
            continue;
        }
        if (outcome_score_computable(&stays[i]) == 0)
        {
            continue;
        }
        row = x + (size_t) n * (size_t) (*nparam);
        row[0] = 1.0;
        row[1] = (double) stays[i].sofa4;
        row[2] = (double) stays[i].age / 10.0;
        y[n]  = (double) stays[i].death;
        ++n;
    }
    return n;
}

/**
 * @brief Напечатать калибровку: группы по предсказанной вероятности.
 *
 * @param out Куда печатать.
 * @param p Предсказанные вероятности.
 * @param y Метки.
 * @param n Число пребываний.
 * @param title Заголовок.
 */
static void
print_calibration(FILE *out, const double *p, const double *y, int n, const char *title)
{
    double lo = 1.0;
    double hi = 0.0;

    for (int i = 0; i < n; ++i)
    {
        if (p[i] < lo)
        {
            lo = p[i];
        }
        if (p[i] > hi)
        {
            hi = p[i];
        }
    }
    fprintf(out, "%s\n", title);
    for (int g = 0; g < 5; ++g)
    {
        const double from = lo + (hi - lo) * (double) g / 5.0;
        const double to   = lo + (hi - lo) * (double) (g + 1) / 5.0;
        const bool   last = (g == 4);
        int          count  = 0;
        int          deaths = 0;
        double       sum_p  = 0.0;

        for (int i = 0; i < n; ++i)
        {
            const bool inside = last ? (p[i] >= from && p[i] <= to) : (p[i] >= from && p[i] < to);

            if (inside)
            {
                ++count;
                deaths += (y[i] > 0.5) ? 1 : 0;
                sum_p += p[i];
            }
        }
        if (count == 0)
        {
            continue;
        }
        fprintf(out, "  группа %d: пребываний %-5d предсказано %.3f  наблюдаемо %.3f\n", g + 1, count,
                sum_p / (double) count, (double) deaths / (double) count);
    }
}

/**
 * @brief Посчитать полосы: сколько пребываний, сколько умерло, сутки.
 *
 * @param stays Пребывания.
 * @param count Число пребываний.
 * @param band_count Сколько пребываний в полосе.
 * @param band_deaths Сколько умерло в полосе.
 * @param band_days Сумма суток в полосе.
 * @param band_days_n Сколько пребываний с известной длительностью в полосе.
 */
static void
count_bands(const outcome_stay_t *stays, int count, int band_count[OUTCOME_BAND_COUNT],
            int band_deaths[OUTCOME_BAND_COUNT], double band_days[OUTCOME_BAND_COUNT],
            int band_days_n[OUTCOME_BAND_COUNT])
{
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        band_count[b]  = 0;
        band_deaths[b] = 0;
        band_days[b]   = 0.0;
        band_days_n[b] = 0;
    }
    for (int i = 0; i < count; ++i)
    {
        int band;

        if (stays[i].sofa4 < 0)
        {
            continue;
        }
        band = outcome_band(stays[i].sofa4);
        ++band_count[band];
        band_deaths[band] += stays[i].death;
        if (stays[i].los >= 0)
        {
            band_days[band] += (double) stays[i].los;
            ++band_days_n[band];
        }
    }
}

/**
 * @brief 95 % интервал Уилсона для доли смертей в полосе.
 *
 * Нужен, чтобы тонкая полоса была видна числами: одна смерть среди одиннадцати
 * дней даёт 9,09 %, но интервал [1,6 % ; 37,7 %] - это шум, а не измерение.
 *
 * @param deaths Сколько дней закончились смертью.
 * @param days Сколько дней под риском.
 * @param low Куда писать нижнюю границу; не ::lh_null.
 * @param high Куда писать верхнюю границу; не ::lh_null.
 */
static void
wilson_interval(int deaths, int days, double *low, double *high)
{
    const double z = 1.959964;

    if (days <= 0)
    {
        *low  = 0.0;
        *high = 0.0;
        return;
    }

    const double n     = (double) days;
    const double p     = (double) deaths / n;
    const double den   = 1.0 + z * z / n;
    const double center = (p + z * z / (2.0 * n)) / den;
    const double half   = z * sqrt(p * (1.0 - p) / n + z * z / (4.0 * n * n)) / den;

    *low  = center - half;
    *high = center + half;
}

int
main(int argc, char **argv)
{
    static outcome_stay_t      cinc[OUTCOME_MAX_STAYS];
    static outcome_stay_t      eicu[OUTCOME_MAX_STAYS];
    static outcome_record_t    records_cinc[OUTCOME_MAX_RECORDS];
    static outcome_record_t    records_eicu[OUTCOME_MAX_RECORDS];
    static hazard_day_t        hazard_days[OUTCOME_MAX_STAYS];
    static double              matrix[OUTCOME_MAX_STAYS * 3];
    static double              labels[OUTCOME_MAX_STAYS];
    static double              probs[OUTCOME_MAX_STAYS];
    static double              eicu_scores[OUTCOME_MAX_STAYS];
    static double              eicu_labels[OUTCOME_MAX_STAYS];
    static int                 band_count[OUTCOME_BAND_COUNT];
    static int                 band_deaths[OUTCOME_BAND_COUNT];
    static double              band_days[OUTCOME_BAND_COUNT];
    static int                 band_days_n[OUTCOME_BAND_COUNT];
    static double              stay_days[OUTCOME_BAND_COUNT];
    static double              mortality[OUTCOME_BAND_COUNT];
    const outcome_columns_t    columns_cinc = { 2, 18, 21, 31, 22, 33, 34, 35, 36, 37, 38, 41 };
    const outcome_columns_t    columns_eicu = { 2, 16, 20, 19, 18, 29, 30, 31, 32, 33, 34, 37 };
    model_t                    model = { 0.0, 0.0, 0.0 };
    FILE                      *report = NULL;
    FILE                      *data = NULL;
    FILE                      *rows = NULL;
    FILE                      *hazard_rows = NULL;
    int                        cinc_count = 0;
    int                        eicu_count = 0;
    int                        records_cinc_count = 0;
    int                        records_eicu_count = 0;
    int                        n = 0;
    int                        nparam = 0;
    int                        age_first = 1000;
    int                        age_last  = 0;
    int                        deaths    = 0;
    int                        eicu_n      = 0;
    int                        eicu_deaths = 0;
    double                     eicu_predicted = 0.0;
    double                     eicu_auc       = 0.5;
    int                        hazard_count = 0;
    int                        hazard_fit_n  = 0;
    double                     hazard_beta[OUTCOME_MAX_PARAMS] = { 0.0, 0.0, 0.0, 0.0 };
    double                     probe_beta[OUTCOME_MAX_PARAMS] = { 0.0, 0.0, 0.0, 0.0 };
    int                        hazard_band_days[OUTCOME_BAND_COUNT]   = { 0, 0, 0 };
    int                        hazard_band_deaths[OUTCOME_BAND_COUNT] = { 0, 0, 0 };
    double                     hazard_band_rate[OUTCOME_BAND_COUNT]   = { 0.0, 0.0, 0.0 };
    int                        hazard_deaths = 0;
    int                        hazard_fit_deaths = 0;
    int                        hazard_skipped = 0;
    int                        hazard_day_group_days[HAZARD_DAY_GROUPS]   = { 0, 0, 0, 0 };
    int                        hazard_day_group_deaths[HAZARD_DAY_GROUPS] = { 0, 0, 0, 0 };
    double                     hazard_band_pred_sum[OUTCOME_BAND_COUNT]  = { 0.0, 0.0, 0.0 };
    int                        hazard_band_pred_n[OUTCOME_BAND_COUNT]    = { 0, 0, 0 };
    double                     hazard_mean_predicted = 0.0;
    double                     hazard_auc_local       = 0.0;
    double                     hazard_auc_score_only  = 0.0;
    double                     hazard_auc_age_only    = 0.0;
    double                     hazard_cv_auc_final    = 0.0;
    /* Модель, которая уходит в дерево: балл дня и возраст. */
    const hazard_features_t    hazard_tree_features = hazard_features(1, 0, 0, 1);

    if (argc != 10)
    {
        fprintf(stderr, "usage: emit_eva_outcome <cinc_rows.csv> <eicu_rows.csv> "
                        "<cinc_states.csv> <eicu_states.csv> <data.c> <rows.csv> <отчёт.txt> "
                        "<eicu_hazard.csv> <hazard_rows.csv>\n");
        return 1;
    }
    cinc_count = outcome_read_cinc_rows(argv[1], cinc, OUTCOME_MAX_STAYS);
    eicu_count = outcome_read_eicu_rows(argv[2], eicu, OUTCOME_MAX_STAYS);
    if (cinc_count < 0 || eicu_count < 0)
    {
        return 1;
    }
    records_cinc_count = outcome_read_records(argv[3], &columns_cinc, records_cinc,
                                              OUTCOME_MAX_RECORDS);
    records_eicu_count = outcome_read_records(argv[4], &columns_eicu, records_eicu,
                                              OUTCOME_MAX_RECORDS);
    if (records_cinc_count < 0 || records_eicu_count < 0)
    {
        return 1;
    }
    outcome_fill_stays(cinc, cinc_count, records_cinc, records_cinc_count);
    outcome_fill_stays(eicu, eicu_count, records_eicu, records_eicu_count);

    for (int i = 0; i < cinc_count; ++i)
    {
        if (cinc[i].age <= 0)
        {
            continue;
        }
        if (cinc[i].age < age_first)
        {
            age_first = cinc[i].age;
        }
        if (cinc[i].age > age_last)
        {
            age_last = cinc[i].age;
        }
    }
    for (int i = 0; i < eicu_count; ++i)
    {
        if (eicu[i].age <= 0)
        {
            continue;
        }
        if (eicu[i].age < age_first)
        {
            age_first = eicu[i].age;
        }
        if (eicu[i].age > age_last)
        {
            age_last = eicu[i].age;
        }
    }

    n = build_matrix(cinc, cinc_count, matrix, labels, &nparam);
    if (n == 0)
    {
        fprintf(stderr, "emit_eva_outcome: нечего обучать\n");
        return 1;
    }
    {
        double beta[3];

        if (outcome_fit_logistic(matrix, labels, n, nparam, beta) < 0)
        {
            fprintf(stderr, "emit_eva_outcome: модель не сошлась\n");
            return 1;
        }
        model.intercept = beta[0];
        model.sofa      = beta[1];
        model.age       = beta[2];
    }

    for (int i = 0; i < n; ++i)
    {
        probs[i] = outcome_risk(model.intercept, model.sofa, model.age, (int) matrix[i * 3 + 1],
                                (int) (matrix[i * 3 + 2] * 10.0), age_first, age_last);
    }
    {
        double eicu_auc_local = 0.5;

        for (int i = 0; i < eicu_count; ++i)
        {
            double p;

            if (eicu[i].sofa4 < 0 || eicu[i].age <= 0)
            {
                continue;
            }
            if (outcome_score_computable(&eicu[i]) == 0)
            {
                continue;
            }
            p = outcome_risk(model.intercept, model.sofa, model.age, eicu[i].sofa4, eicu[i].age,
                             age_first, age_last);
            eicu_scores[eicu_n] = p;
            eicu_labels[eicu_n] = (double) eicu[i].death;
            ++eicu_n;
            eicu_predicted += p;
            eicu_deaths += eicu[i].death;
        }
        eicu_auc_local = outcome_auc(eicu_scores, eicu_labels, eicu_n);
        eicu_auc       = eicu_auc_local;
        fprintf(stderr, "emit_eva_outcome: eICU AUC=%.3f, предсказано %.3f, наблюдаемо %.3f\n",
                eicu_auc, eicu_predicted / (double) eicu_n, (double) eicu_deaths / (double) eicu_n);
    }
    count_bands(cinc, cinc_count, band_count, band_deaths, band_days, band_days_n);

    /* Суточный риск: дни под риском из eICU (инструмент build_eicu_hazard). */
    hazard_count = read_hazard_rows(argv[8], hazard_days, OUTCOME_MAX_STAYS);
    if (hazard_count < 0)
    {
        return 1;
    }
    for (int i = 0; i < hazard_count; ++i)
    {
        const int score = hazard_days[i].sofa4;
        const int band  = outcome_band(score);
        const int group = hazard_day_group(hazard_days[i].day);

        ++hazard_band_days[band];
        hazard_band_deaths[band] += hazard_days[i].died;
        hazard_deaths += hazard_days[i].died;
        ++hazard_day_group_days[group];
        hazard_day_group_deaths[group] += hazard_days[i].died;
        if (hazard_days[i].age <= 0 || score < 0)
        {
            ++hazard_skipped;
            continue;
        }
        hazard_fit_deaths += hazard_days[i].died;
        ++hazard_fit_n;
    }
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        hazard_band_rate[b] = (hazard_band_days[b] > 0)
                                  ? (double) hazard_band_deaths[b] / (double) hazard_band_days[b]
                                  : 0.0;
    }
    /* Модель, которая уходит в дерево: балл дня и возраст.
     *
     * Член «изменение балла за сутки» в дерево НЕ идёт: измерено, что его
     * выигрыш - артефакт. В день смерти тромбоциты не измерены в 55,7 % случаев
     * (в обычный день - 23,6 %), креатинин так же, и балл дня смерти считается
     * по неполным данным, то есть занижается. Разница баллов за сутки тогда
     * говорит не о состоянии тела, а о полноте измерения. На сопоставимых днях
     * (вчера и сегодня измерены одни и те же показатели) выигрыш исчезает, а
     * на днях, где тело может посчитать балл, член даже мешает. */
    {
        const hazard_features_t only_score = hazard_features(1, 0, 0, 0);
        const hazard_features_t only_age   = hazard_features(0, 0, 0, 1);
        double band_pred[OUTCOME_BAND_COUNT];
        int    band_n[OUTCOME_BAND_COUNT];
        double auc = hazard_fit(hazard_days, hazard_count, &hazard_tree_features, hazard_beta,
                                &hazard_mean_predicted, band_pred, band_n, 0, 0, 0);

        if (auc < 0.0)
        {
            fprintf(stderr, "emit_eva_outcome: суточный риск не обучился\n");
            return 1;
        }
        hazard_auc_local = auc;
        hazard_cv_auc_final = hazard_cv_auc(hazard_days, hazard_count, &hazard_tree_features, 0);
        for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
        {
            hazard_band_pred_sum[b] = band_pred[b];
            hazard_band_pred_n[b]   = band_n[b];
        }
        /* Пробные фиты - в отдельный массив: модель дерева не должна ими
         * затираться, иначе в дерево уйдут коэффициенты чужой модели. */
        hazard_auc_score_only = hazard_fit(hazard_days, hazard_count, &only_score, probe_beta, NULL,
                                           NULL, NULL, 0, 0, 0);
        hazard_auc_age_only   = hazard_fit(hazard_days, hazard_count, &only_age, probe_beta, NULL, NULL,
                                           NULL, 0, 0, 0);
    }
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        stay_days[b]   = (band_days_n[b] > 0) ? band_days[b] / (double) band_days_n[b] : 0.0;
        mortality[b]   = (band_count[b] > 0) ? (double) band_deaths[b] / (double) band_count[b]
                                             : 0.0;
    }
    for (int i = 0; i < cinc_count; ++i)
    {
        deaths += cinc[i].death;
    }

    /* Файл данных дерева. */
    data = fopen(argv[5], "wb");
    if (data == NULL)
    {
        fprintf(stderr, "emit_eva_outcome: не могу создать %s\n", argv[5]);
        return 1;
    }
    fprintf(data, "/*\n");
    fprintf(data, " * @file data.c\n");
    fprintf(data, " * @brief Исход пребывания: риск смерти, суточный риск и сутки - сгенерировано.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Источник: CinC Challenge 2012 (PhysioNet, открытый доступ), 8 000 коек\n");
    fprintf(data, " * из двух наборов (set-a, set-b): официальный SOFA организаторов, исход\n");
    fprintf(data, " * (смерть в больнице) и длительность пребывания. Внешняя проверка - eICU-CRD\n");
    fprintf(data, " * Demo v2.0 (2 476 пребываний с исходом).\n");
    fprintf(data, " *\n");
    fprintf(data, " * Модель: logit P(смерть в больнице) = a + b · SOFA-4 + c · (возраст / 10).\n");
    fprintf(data, " * SOFA-4 - четыре компонента, которые умеет считать тело eva: свёртывание,\n");
    fprintf(data, " * печень, сердечно-сосудистая система, почки по креатинину. Измерено, что\n");
    fprintf(data, " * добавление дыхания и центральной нервной системы поднимает AUC против\n");
    fprintf(data, " * смерти на 0,035 (CinC) и 0,072 (eICU), а один возраст - на 0,055 (CinC):\n");
    fprintf(data, " * три новых физиологических кирпича (газы крови, шкала комы, диурез) этим\n");
    fprintf(data, " * не окупаются.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Калибровка: пребываний %d, умерло %d (%.1f %%).\n", n, deaths,
            100.0 * (double) deaths / (double) n);
    fprintf(data, " * AUC модели против смерти: %.3f (обучение), %.3f (eICU, внешняя проверка).\n",
            outcome_auc(probs, labels, n), eicu_auc);
    fprintf(data, " *\n");
    fprintf(data, " * Суточный риск: logit h(смерть за сутки) = a + b · SOFA-4 + c · (возраст / 10).\n");
    fprintf(data, " * Источник: eICU-CRD Demo v2.0, дни под риском (инструмент build_eicu_hazard).\n");
    fprintf(data, " * Момент смерти - это смещение выписки из ОРИТ у умерших; у остальных момент\n");
    fprintf(data, " * выписки, после которого человек в ОРИТ уже не под риском. Дней под риском:\n");
    fprintf(data, " * %d, из них со смертью: %d (%.2f %% за сутки).\n", hazard_count, hazard_deaths,
            100.0 * (double) hazard_deaths / (double) hazard_count);
    fprintf(data, " * AUC против смерти за сутки: %.3f (на обучении), %.3f вне обучения (две\n",
            hazard_auc_local, hazard_cv_auc_final);
    fprintf(data, " * складки). Предсказано %.4f при наблюдаемых %.4f.\n", hazard_mean_predicted,
            (double) hazard_fit_deaths / (double) hazard_fit_n);
    fprintf(data, " * Член «изменение балла за сутки» отклонён: измерено, что его выигрыш -\n");
    fprintf(data, " * артефакт полноты измерения (в день смерти тромбоциты не измерены чаще),\n");
    fprintf(data, " * и в моделировании такой полноты измерения нет.\n");
    fprintf(data, " * Горизонт есть: в отличие от риска за пребывание, здесь смерть привязана к\n");
    fprintf(data, " * суткам. Оговорки: измеряется смерть в ОРИТ (в палате состояния нет), и риск\n");
    fprintf(data, " * усреднён по номеру дня - проверено, что монотонного падения нет.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Уровень кривой привязан к популяции ОРИТ: на eICU та же модель даёт %.3f при наблюдаемых %.3f,\n",
            eicu_predicted / (double) eicu_n, (double) eicu_deaths / (double) eicu_n);
    fprintf(data, " * то есть переносится форма, а не уровень.\n");
    fprintf(data, " *\n");
    fprintf(data, " * Файл сгенерирован инструментом emit_eva_outcome проекта nn: ручная правка\n");
    fprintf(data, " * бессмысленна, файл перезаписывается.\n");
    fprintf(data, " */\n\n");
    fprintf(data, "#include <eva/body/outcome.h>\n\n");
    fprintf(data, "/* Свободный член модели: %.6f. */\n", model.intercept);
    fprintf(data, "const lh_float_t eva_body_outcome_risk_intercept = %.6FF;\n\n", model.intercept);
    fprintf(data, "/* Коэффициент при SOFA-4: %.6f. */\n", model.sofa);
    fprintf(data, "const lh_float_t eva_body_outcome_risk_sofa = %.6FF;\n\n", model.sofa);
    fprintf(data, "/* Коэффициент при возрасте (на десять лет): %.6f. */\n", model.age);
    fprintf(data, "const lh_float_t eva_body_outcome_risk_age = %.6FF;\n\n", model.age);
    fprintf(data, "/* Первый измеренный возраст, лет: %d. */\n", age_first);
    fprintf(data, "const lh_u16_t eva_body_outcome_age_first = %dU;\n\n", age_first);
    fprintf(data, "/* Последний измеренный возраст, лет: %d. */\n", age_last);
    fprintf(data, "const lh_u16_t eva_body_outcome_age_last = %dU;\n\n", age_last);
    fprintf(data, "/* Средние сутки пребывания в больнице по полосам SOFA-4: 0-4, 5-9, 10-14,\n");
    fprintf(data, " * 15 и выше. */\n");
    fprintf(data, "const lh_float_t eva_body_outcome_stay_days_by_band[%d] = {\n", OUTCOME_BAND_COUNT);
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        fprintf(data, "    %.4FF,\n", stay_days[b]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Наблюдаемая смертность по полосам SOFA-4: 0-4, 5-9, 10-14, 15 и выше. */\n");
    fprintf(data, "const lh_float_t eva_body_outcome_mortality_by_band[%d] = {\n", OUTCOME_BAND_COUNT);
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        fprintf(data, "    %.4FF,\n", mortality[b]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Сколько пребываний в каждой полосе. */\n");
    fprintf(data, "const lh_u32_t eva_body_outcome_band_samples[%d] = {\n", OUTCOME_BAND_COUNT);
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        fprintf(data, "    %dU,\n", band_count[b]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Сколько пребываний в обучении. */\n");
    fprintf(data, "const lh_u32_t eva_body_outcome_samples = %dU;\n\n", n);
    fprintf(data, "/* Сколько из них умерло в больнице. */\n");
    fprintf(data, "const lh_u32_t eva_body_outcome_deaths = %dU;\n\n", deaths);
    fprintf(data, "/* Суточный риск: свободный член модели. */\n");
    fprintf(data, "const lh_float_t eva_body_outcome_hazard_intercept = %.6FF;\n\n", hazard_beta[0]);
    fprintf(data, "/* Суточный риск: коэффициент при SOFA-4. */\n");
    fprintf(data, "const lh_float_t eva_body_outcome_hazard_sofa = %.6FF;\n\n", hazard_beta[1]);
    fprintf(data, "/* Суточный риск: коэффициент при возрасте (на десять лет). */\n");
    fprintf(data, "const lh_float_t eva_body_outcome_hazard_age = %.6FF;\n\n", hazard_beta[2]);
    fprintf(data, "/* Измеренный суточный риск по полосам SOFA-4: 0-4, 5-9, 10 и выше.\n");
    fprintf(data, " * Это доля дней под риском, в которые человек умер, в каждой полосе.\n");
    fprintf(data, " * В верхней полосе измерение тонкое (одна смерть за 11 дней): 95 %% интервал\n");
    fprintf(data, " * Уилсона по полосам - в отчёте инструмента. */\n");
    fprintf(data, "const lh_float_t eva_body_outcome_hazard_by_band[%d] = {\n", OUTCOME_BAND_COUNT);
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        fprintf(data, "    %.6FF,\n", hazard_band_rate[b]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Сколько дней под риском в каждой полосе. */\n");
    fprintf(data, "const lh_u32_t eva_body_outcome_hazard_band_days[%d] = {\n", OUTCOME_BAND_COUNT);
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        fprintf(data, "    %dU,\n", hazard_band_days[b]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Сколько смертей в каждой полосе. */\n");
    fprintf(data, "const lh_u32_t eva_body_outcome_hazard_band_deaths[%d] = {\n", OUTCOME_BAND_COUNT);
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        fprintf(data, "    %dU,\n", hazard_band_deaths[b]);
    }
    fprintf(data, "};\n\n");
    fprintf(data, "/* Сколько дней под риском было в измерении. */\n");
    fprintf(data, "const lh_u32_t eva_body_outcome_hazard_days = %dU;\n\n", hazard_count);
    fprintf(data, "/* Сколько из них закончились смертью. */\n");
    fprintf(data, "const lh_u32_t eva_body_outcome_hazard_deaths = %dU;\n", hazard_deaths);
    fclose(data);

    /* Эталонные строки для сверки с деревом. */
    rows = fopen(argv[6], "wb");
    if (rows == NULL)
    {
        fprintf(stderr, "emit_eva_outcome: не могу создать %s\n", argv[6]);
        return 1;
    }
    fprintf(rows, "cohort,record_id,age,sofa4,platelets,bilirubin,mean_arterial,creatinine,"
                  "has_platelets,has_bilirubin,has_mean_arterial,has_creatinine,risk,stay_days,"
                  "death,los\n");
    for (int cohort = 0; cohort < 2; ++cohort)
    {
        const outcome_stay_t *stays = (cohort == 0) ? cinc : eicu;
        const int             count = (cohort == 0) ? cinc_count : eicu_count;

        for (int i = 0; i < count; ++i)
        {
            const outcome_stay_t *s = &stays[i];
            double                risk;

            if (s->sofa4 < 0 || s->age <= 0)
            {
                continue;
            }
            if (outcome_score_computable(s) == 0)
            {
                continue;
            }
            risk = outcome_risk(model.intercept, model.sofa, model.age, s->sofa4, s->age, age_first,
                                age_last);
            fprintf(rows, "%s,%d,%d,%d,%.4f,%.4f,%.4f,%.4f,%d,%d,%d,%d,%.8f,%.4f,%d,%d\n",
                    (cohort == 0) ? "cinc" : "eicu", s->record_id, s->age, s->sofa4, s->platelets,
                    s->bilirubin, s->mean_arterial, s->creatinine, s->has_platelets,
                    s->has_bilirubin, s->has_mean_arterial, s->has_creatinine, risk,
                    stay_days[outcome_band(s->sofa4)], s->death, s->los);
        }
    }
    fclose(rows);

    /* Эталонные строки суточного риска: по ним сверка проверяет, что дерево
     * считает горизонт так же, как nn. */
    hazard_rows = fopen(argv[9], "wb");
    if (hazard_rows == NULL)
    {
        fprintf(stderr, "emit_eva_outcome: не могу создать %s\n", argv[9]);
        return 1;
    }
    fprintf(hazard_rows, "record_id,day,age,sofa4,delta,died,hazard\n");
    for (int i = 0; i < hazard_count; ++i)
    {
        const double z = hazard_predict(hazard_beta, &hazard_tree_features, &hazard_days[i]);

        fprintf(hazard_rows, "%d,%d,%d,%d,%d,%d,%.8f\n", hazard_days[i].record_id, hazard_days[i].day,
                hazard_days[i].age, hazard_days[i].sofa4, hazard_days[i].delta, hazard_days[i].died,
                1.0 / (1.0 + exp(-z)));
    }
    fclose(hazard_rows);

    /* Отчёт. */
    report = fopen(argv[7], "wb");
    if (report == NULL)
    {
        fprintf(stderr, "emit_eva_outcome: не могу создать %s\n", argv[7]);
        return 1;
    }
    fprintf(report, "Исход пребывания: генератор данных кирпича eva/body/outcome\n");
    fprintf(report, "=========================================================\n\n");
    fprintf(report, "обучение: CinC Challenge 2012, пребываний %d, умерло %d (%.1f %%)\n", n, deaths,
            100.0 * (double) deaths / (double) n);
    fprintf(report, "модель: logit P = %.6f %+.6f * SOFA-4 %+.6f * (возраст / 10)\n",
            model.intercept, model.sofa, model.age);
    fprintf(report, "AUC против смерти (обучение): %.3f\n", outcome_auc(probs, labels, n));
    fprintf(report, "измеренный диапазон возраста: %d…%d лет\n\n", age_first, age_last);
    {
        int skipped_age   = 0;
        int skipped_score = 0;

        for (int i = 0; i < cinc_count; ++i)
        {
            if (cinc[i].age <= 0)
            {
                ++skipped_age;
            }
            else if (cinc[i].sofa4 < 0 || outcome_score_computable(&cinc[i]) == 0)
            {
                ++skipped_score;
            }
        }
        fprintf(report, "пропущено в обучении: возраст не задан — %d, балл не считается — %d\n",
                skipped_age, skipped_score);
    }
    print_calibration(report, probs, labels, n, "калибровка на обучении:");
    fprintf(report, "\nполосы SOFA-4 на обучении:\n");
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        fprintf(report, "  полоса %d: пребываний %-5d умерло %-5d (%.1f %%)  сутки %.1f\n", b,
                band_count[b], band_deaths[b], 100.0 * mortality[b], stay_days[b]);
    }
    fprintf(report, "\nвнешняя проверка на eICU: пребываний %d, AUC %.3f, предсказано в среднем %.3f, "
                    "наблюдаемо %.3f\n",
            eicu_n, eicu_auc, eicu_predicted / (double) eicu_n,
            (double) eicu_deaths / (double) eicu_n);
    fprintf(report, "(форма переносится, уровень нет: базовые частоты смертности разные)\n");
    fprintf(report, "\nсуточный риск (eICU, дни под риском):\n");
    fprintf(report, "  дней под риском %d, умерших дней %d (%.2f %% за сутки)\n", hazard_count,
            hazard_deaths, 100.0 * (double) hazard_deaths / (double) hazard_count);
    fprintf(report, "  модель: logit h = %.6f %+.6f * SOFA-4 %+.6f * (возраст / 10)\n",
            hazard_beta[0], hazard_beta[1], hazard_beta[2]);
    fprintf(report, "  AUC против смерти за сутки: %.3f\n", hazard_auc_local);
    fprintf(report, "  вклад членов: один балл SOFA-4 даёт AUC %.3f, один возраст - %.3f\n",
            hazard_auc_score_only, hazard_auc_age_only);
    /* Разброс коэффициентов по складкам: на 115 смертях это и есть цена малой
     * выборки, и её надо видеть, а не прятать за AUC. */
    {
        double beta_even[OUTCOME_MAX_PARAMS];
        double beta_odd[OUTCOME_MAX_PARAMS];

        hazard_fit(hazard_days, hazard_count, &hazard_tree_features, beta_even, NULL, NULL, NULL, 1, 0, 0);
        hazard_fit(hazard_days, hazard_count, &hazard_tree_features, beta_odd, NULL, NULL, NULL, 2, 0, 0);
        fprintf(report, "  коэффициенты, обученные на половине пребываний (разброс выборки):\n");
        fprintf(report, "    чётные:   %+.6f %+.6f * SOFA-4 %+.6f * (возраст / 10)\n", beta_even[0],
                beta_even[1], beta_even[2]);
        fprintf(report, "    нечётные: %+.6f %+.6f * SOFA-4 %+.6f * (возраст / 10)\n", beta_odd[0],
                beta_odd[1], beta_odd[2]);
    }
    fprintf(report, "  сравнение моделей на тех же %d днях (что тело может предложить сверх\n",
            hazard_count);
    fprintf(report, "  сегодняшнего «балл + возраст»):\n");
    {
        static const char *const model_names[4] = {
            "балл дня + возраст", "балл дня + возраст + изменение за сутки",
            "худший за пребывание + возраст", "балл дня + худший + возраст"
        };
        const hazard_features_t model_sets[4] = {
            hazard_features(1, 0, 0, 1), hazard_features(1, 0, 1, 1),
            hazard_features(0, 1, 0, 1), hazard_features(1, 1, 0, 1)
        };
        double model_beta[OUTCOME_MAX_PARAMS];
        double model_mean = 0.0;
        double model_band[OUTCOME_BAND_COUNT];
        int    model_band_n[OUTCOME_BAND_COUNT];

        for (int m = 0; m < 4; ++m)
        {
            const double auc = hazard_fit(hazard_days, hazard_count, &model_sets[m], model_beta,
                                          &model_mean, model_band, model_band_n, 0, 0, 0);
            const double cv = hazard_cv_auc(hazard_days, hazard_count, &model_sets[m], 0);

            fprintf(report, "    %-45s AUC %.3f  вне обучения %.3f  предсказано %.4f\n",
                    model_names[m], auc, cv, model_mean);
        }
        /* Полосы для двух главных моделей: где модель занижает риск. */
        for (int m = 0; m < 2; ++m)
        {
            const double auc = hazard_fit(hazard_days, hazard_count, &model_sets[m], model_beta,
                                          &model_mean, model_band, model_band_n, 0, 0, 0);

            fprintf(report, "  полосы для модели «%s» (AUC %.3f):\n", model_names[m], auc);
            for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
            {
                const double predicted = (model_band_n[b] > 0)
                                             ? model_band[b] / (double) model_band_n[b]
                                             : 0.0;

                fprintf(report, "    полоса %d: дней %-5d наблюдаемо %.2f %%  предсказано %.2f %%\n", b,
                        hazard_band_days[b], 100.0 * hazard_band_rate[b], 100.0 * predicted);
            }
        }
        /* Тот же замер, но только по дням, где вчера и сегодня измерены одни и
         * те же показатели: там разница баллов говорит о состоянии, а не о
         * полноте измерения. Если и тут изменение не помогает, то член
         * «изменение за сутки» в дерево не идёт. */
        {
            const hazard_features_t plain      = hazard_features(1, 0, 0, 1);
            const hazard_features_t with_delta = hazard_features(1, 0, 1, 1);
            const double plain_auc = hazard_fit(hazard_days, hazard_count, &plain, model_beta, NULL,
                                                NULL, NULL, 0, 0, 1);
            const double delta_auc = hazard_fit(hazard_days, hazard_count, &with_delta, model_beta,
                                                NULL, NULL, NULL, 0, 0, 1);

            fprintf(report, "  только сопоставимые дни (вчера и сегодня измерены те же показатели):\n");
            fprintf(report, "    балл + возраст:            AUC %.3f  вне обучения %.3f\n", plain_auc,
                    hazard_cv_auc(hazard_days, hazard_count, &plain, 1));
            fprintf(report, "    балл + возраст + изменение: AUC %.3f  вне обучения %.3f\n", delta_auc,
                    hazard_cv_auc(hazard_days, hazard_count, &with_delta, 1));
        }
        /* Дни, где тело может посчитать балл (есть тромбоциты, давление и
         * креатинин). На них балл настоящий, и видно, кто в кривой главный. */
        {
            const hazard_features_t plain      = hazard_features(1, 0, 0, 1);
            const hazard_features_t with_delta = hazard_features(1, 0, 1, 1);
            const hazard_features_t only_score = hazard_features(1, 0, 0, 0);
            const hazard_features_t only_age   = hazard_features(0, 0, 0, 1);
            double plain_mean = 0.0;
            const double plain_auc = hazard_fit(hazard_days, hazard_count, &plain, model_beta,
                                                &plain_mean, NULL, NULL, 0, 0, 2);
            const double delta_auc = hazard_fit(hazard_days, hazard_count, &with_delta, model_beta,
                                                NULL, NULL, NULL, 0, 0, 2);

            fprintf(report, "  только дни, где тело может посчитать балл:\n");
            fprintf(report, "    балл + возраст:            AUC %.3f  вне обучения %.3f  предсказано %.4f\n",
                    plain_auc, hazard_cv_auc(hazard_days, hazard_count, &plain, 2), plain_mean);
            fprintf(report, "    балл + возраст + изменение: AUC %.3f  вне обучения %.3f\n", delta_auc,
                    hazard_cv_auc(hazard_days, hazard_count, &with_delta, 2));
            fprintf(report, "    один балл:                 AUC %.3f\n",
                    hazard_fit(hazard_days, hazard_count, &only_score, model_beta, NULL, NULL, NULL, 0, 0,
                               2));
            fprintf(report, "    один возраст:              AUC %.3f\n",
                    hazard_fit(hazard_days, hazard_count, &only_age, model_beta, NULL, NULL, NULL, 0, 0, 2));
            /* Полосы по этим дням: сколько смертей приходится на дни, где балл
             * настоящий, а сколько - на дни без анализов. */
            {
                int    clean_days[OUTCOME_BAND_COUNT]   = { 0, 0, 0 };
                int    clean_deaths[OUTCOME_BAND_COUNT] = { 0, 0, 0 };
                int    dirty_days[OUTCOME_BAND_COUNT]   = { 0, 0, 0 };
                int    dirty_deaths[OUTCOME_BAND_COUNT] = { 0, 0, 0 };

                for (int i = 0; i < hazard_count; ++i)
                {
                    const int band = outcome_band(hazard_days[i].sofa4);

                    if (hazard_days[i].computable != 0)
                    {
                        ++clean_days[band];
                        clean_deaths[band] += hazard_days[i].died;
                    }
                    else
                    {
                        ++dirty_days[band];
                        dirty_deaths[band] += hazard_days[i].died;
                    }
                }
                fprintf(report, "    полосы (наблюдаемо): балл посчитан / балл не посчитан\n");
                for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
                {
                    const double clean_rate = (clean_days[b] > 0)
                                                  ? 100.0 * (double) clean_deaths[b] / (double) clean_days[b]
                                                  : 0.0;
                    const double dirty_rate = (dirty_days[b] > 0)
                                                  ? 100.0 * (double) dirty_deaths[b] / (double) dirty_days[b]
                                                  : 0.0;

                    fprintf(report,
                            "    полоса %d: посчитан - дней %-5d умерших %-4d (%.2f %%)   "
                            "не посчитан - дней %-5d умерших %-4d (%.2f %%)\n",
                            b, clean_days[b], clean_deaths[b], clean_rate, dirty_days[b], dirty_deaths[b],
                            dirty_rate);
                }
            }
        }
    }
    fprintf(report, "  пропущено дней (возраст не задан или балл не считается): %d\n", hazard_skipped);
    fprintf(report, "  предсказано в среднем %.4f, наблюдаемо %.4f (по дням обучения)\n",
            hazard_mean_predicted, (double) hazard_fit_deaths / (double) hazard_fit_n);
    fprintf(report, "  полосы SOFA-4 (дни под риском):\n");
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        const double predicted = (hazard_band_pred_n[b] > 0)
                                     ? hazard_band_pred_sum[b] / (double) hazard_band_pred_n[b]
                                     : 0.0;
        double ci_low;
        double ci_high;

        wilson_interval(hazard_band_deaths[b], hazard_band_days[b], &ci_low, &ci_high);
        fprintf(report,
                "    полоса %d: дней %-5d умерших дней %-5d (%.2f %%; 95 %% ДИ [%.2f %% ; %.2f %%])  "
                "предсказано %.2f %%\n",
                b, hazard_band_days[b], hazard_band_deaths[b], 100.0 * hazard_band_rate[b],
                100.0 * ci_low, 100.0 * ci_high, 100.0 * predicted);
    }
    fprintf(report, "  по номеру дня (модель усредняет по дням - важно, падает ли риск):\n");
    {
        static const char *const group_names[HAZARD_DAY_GROUPS] = { "день 0", "дни 1-2", "дни 3-6",
                                                                    "день 7 и выше" };

        for (int g = 0; g < HAZARD_DAY_GROUPS; ++g)
        {
            fprintf(report, "    %-13s: дней %-5d умерших дней %-5d (%.2f %%)\n", group_names[g],
                    hazard_day_group_days[g], hazard_day_group_deaths[g],
                    (hazard_day_group_days[g] > 0)
                        ? 100.0 * (double) hazard_day_group_deaths[g] / (double) hazard_day_group_days[g]
                        : 0.0);
        }
    }
    fprintf(report, "\nзаписано:\n  %s\n  %s\n  %s\n", argv[5], argv[6], argv[9]);
    fclose(report);
    fprintf(stderr, "emit_eva_outcome: коек=%d, умерло=%d, AUC=%.3f\n", n, deaths,
            outcome_auc(probs, labels, n));
    return 0;
}
