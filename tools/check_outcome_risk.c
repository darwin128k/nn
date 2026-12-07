/**
 * @file check_outcome_risk.c
 * @brief Исход как функция состояния: наш SOFA против смерти в больнице.
 *
 * Зачем: мир спрашивает не «какой у тела балл», а «умрёт ли человек и когда».
 * Наборы с исходами уже собраны: CinC Challenge 2012 (8 000 коек, официальный
 * SOFA организаторов, длительность пребывания) и eICU-CRD Demo v2.0 (2 476
 * пребываний, балл APACHE IV, дни в ОРИТ). Инструмент отвечает на четыре
 * вопроса:
 *
 *   - насколько наш балл различает умерших и выживших (AUC);
 *   - как выглядит калибровка: предсказанная вероятность против наблюдаемой
 *     смертности в равных группах;
 *   - переносится ли модель между наборами: обучили на CinC - проверяем на eICU
 *     и наоборот;
 *   - сколько суток человек лежит при одном и том же балле (цена пребывания).
 *
 * Разбор данных и подгонка модели - в общем коде (tools/outcome_common.h):
 * три инструмента (этот, emit_eva_outcome и check_eva_outcome) должны считать
 * одно и то же, иначе сверка теряет смысл.
 *
 * Про балл SOFA-4: считается он **так же, как его считает тело eva** -
 * свёртывание, печень, сердечно-сосудистая система и почки по креатинину. В
 * nn-инструментах по данным почки считаются как худшее из креатинина и диуреза
 * (полная SOFA-6), и это другая величина - она в отчёте названа своим именем.
 *
 * Оговорки честные:
 *
 *   - определения балла в наборах разные: в CinC это худший компонент первых
 *     48 часов, в eICU - худший балл за всё пребывание;
 *   - смерть в больнице - это исход вообще, а не сепсис: в неё входят и другие
 *     причины;
 *   - в eICU APACHE IV есть не у всех пребываний, поэтому по APACHE выборка
 *     меньше.
 *
 * Использование: check_outcome_risk <cinc_rows.csv> <eicu_rows.csv>
 *                 <cinc_states.csv> <eicu_states.csv> <отчёт.txt>
 */

#include "outcome_common.h"

/**
 * @brief Рассчитать вероятность по модели «свободный член + два наклона».
 *
 * @param intercept Свободный член.
 * @param score_coef Наклон по баллу.
 * @param age_coef Наклон по возрасту (на десять лет).
 * @param score Балл.
 * @param age_years Возраст, лет.
 * @param age_first Первый измеренный возраст.
 * @param age_last Последний измеренный возраст.
 * @return Вероятность, 0…1.
 */
static double
risk_of(double intercept, double score_coef, double age_coef, int score, int age_years,
       int age_first, int age_last)
{
    const double clamped = (double) outcome_age_clamped(age_years, age_first, age_last);
    const double z = intercept + score_coef * (double) score + age_coef * (clamped / 10.0);

    return 1.0 / (1.0 + exp(-z));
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
 * @brief Напечатать полосы балла: сколько пребываний, сколько умерло, сутки.
 *
 * @param out Куда печатать.
 * @param stays Пребывания.
 * @param count Число пребываний.
 * @param title Заголовок полосы.
 * @param los_name Как называется длительность в этом наборе.
 */
static void
print_bands(FILE *out, const outcome_stay_t *stays, int count, const char *title,
            const char *los_name)
{
    static const char *names[OUTCOME_BAND_COUNT] = { "0-4", "5-9", "10 и выше" };
    int                 band_count[OUTCOME_BAND_COUNT];
    int                 band_deaths[OUTCOME_BAND_COUNT];
    double              band_los[OUTCOME_BAND_COUNT];
    int                 band_los_n[OUTCOME_BAND_COUNT];

    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        band_count[b]  = 0;
        band_deaths[b] = 0;
        band_los[b]    = 0.0;
        band_los_n[b]  = 0;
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
            band_los[band] += (double) stays[i].los;
            ++band_los_n[band];
        }
    }
    fprintf(out, "%s\n", title);
    for (int b = 0; b < OUTCOME_BAND_COUNT; ++b)
    {
        if (band_count[b] == 0)
        {
            continue;
        }
        fprintf(out, "  %-10s пребываний: %-6d умерло: %-5d (%.1f %%)", names[b], band_count[b],
                band_deaths[b], 100.0 * (double) band_deaths[b] / (double) band_count[b]);
        if (band_los_n[b] > 0)
        {
            fprintf(out, "  %s: среднее %.1f", los_name, band_los[b] / (double) band_los_n[b]);
        }
        fprintf(out, "\n");
    }
}

/**
 * @brief Обучить модель и напечатать её коэффициенты, AUC и калибровку.
 *
 * @param out Куда печатать.
 * @param stays Пребывания.
 * @param count Число пребываний.
 * @param use_score Брать ли балл (0 - полный SOFA-6, 1 - SOFA-4 как у тела).
 * @param title Название модели.
 * @param beta_out Куда записать коэффициенты (может быть NULL).
 * @param p_out Предсказанные вероятности на выходе (может быть NULL).
 * @param n_out Число пребываний в выборке (может быть NULL).
 */
static void
fit_and_print(FILE *out, const outcome_stay_t *stays, int count, int use_score, const char *title,
              double *beta_out, double *p_out, int *n_out)
{
    static double matrix[OUTCOME_MAX_STAYS * 3];
    static double labels[OUTCOME_MAX_STAYS];
    static double probs[OUTCOME_MAX_STAYS];
    double        beta[3] = { 0.0, 0.0, 0.0 };
    int           n       = 0;

    for (int i = 0; i < count; ++i)
    {
        const int score = (use_score != 0) ? stays[i].sofa4 : stays[i].sofa6;
        double   *row;

        if (score < 0 || stays[i].age <= 0)
        {
            continue;
        }
        row = matrix + (size_t) n * 3;
        row[0] = 1.0;
        row[1] = (double) score;
        row[2] = (double) stays[i].age / 10.0;
        labels[n] = (double) stays[i].death;
        ++n;
    }
    if (n == 0)
    {
        fprintf(out, "%s: выборка пуста\n", title);
        return;
    }
    if (outcome_fit_logistic(matrix, labels, n, 3, beta) < 0)
    {
        fprintf(out, "%s: модель не сошлась\n", title);
        return;
    }
    for (int i = 0; i < n; ++i)
    {
        const double z = beta[0] + beta[1] * matrix[(size_t) i * 3 + 1]
                         + beta[2] * matrix[(size_t) i * 3 + 2];

        probs[i] = 1.0 / (1.0 + exp(-z));
    }
    fprintf(out, "%s: пребываний %d, AUC %.3f, logit P = %.3f %+.3f * %s %+.3f * (возраст/10)\n",
            title, n, outcome_auc(probs, labels, n), beta[0], beta[1],
            (use_score != 0) ? "SOFA-4" : "SOFA-6", beta[2]);
    print_calibration(out, probs, labels, n, "  калибровка по группам предсказанной вероятности:");
    if (beta_out != NULL)
    {
        for (int k = 0; k < 3; ++k)
        {
            beta_out[k] = beta[k];
        }
    }
    if (p_out != NULL)
    {
        memcpy(p_out, probs, (size_t) n * sizeof(double));
    }
    if (n_out != NULL)
    {
        *n_out = n;
    }
}

int
main(int argc, char **argv)
{
    static outcome_stay_t   cinc[OUTCOME_MAX_STAYS];
    static outcome_stay_t   eicu[OUTCOME_MAX_STAYS];
    static outcome_record_t records_cinc[OUTCOME_MAX_RECORDS];
    static outcome_record_t records_eicu[OUTCOME_MAX_RECORDS];
    static double           scores_a[OUTCOME_MAX_STAYS];
    static double           scores_b[OUTCOME_MAX_STAYS];
    static double           scores_c[OUTCOME_MAX_STAYS];
    static double           labels[OUTCOME_MAX_STAYS];
    static double           probs[OUTCOME_MAX_STAYS];
    static double           probs_eicu[OUTCOME_MAX_STAYS];
    const outcome_columns_t columns_cinc = { 2, 18, 21, 31, 22, 33, 34, 35, 36, 37, 38, 41 };
    const outcome_columns_t columns_eicu = { 2, 16, 20, 19, 18, 29, 30, 31, 32, 33, 34, 37 };
    FILE                   *report = NULL;
    int                     cinc_count = 0;
    int                     eicu_count = 0;
    int                     records_cinc_count = 0;
    int                     records_eicu_count = 0;
    int                     age_first = 1000;
    int                     age_last  = 0;
    double                  beta_cinc[3] = { 0.0, 0.0, 0.0 };
    double                  beta_eicu[3] = { 0.0, 0.0, 0.0 };
    int                     n_cinc = 0;
    int                     n_eicu = 0;

    if (argc != 6)
    {
        fprintf(stderr, "usage: check_outcome_risk <cinc_rows.csv> <eicu_rows.csv> "
                        "<cinc_states.csv> <eicu_states.csv> <отчёт.txt>\n");
        return 1;
    }
    cinc_count = outcome_read_cinc_rows(argv[1], cinc, OUTCOME_MAX_STAYS);
    eicu_count = outcome_read_eicu_rows(argv[2], eicu, OUTCOME_MAX_STAYS);
    records_cinc_count = outcome_read_records(argv[3], &columns_cinc, records_cinc,
                                              OUTCOME_MAX_RECORDS);
    records_eicu_count = outcome_read_records(argv[4], &columns_eicu, records_eicu,
                                              OUTCOME_MAX_RECORDS);
    if (cinc_count < 0 || eicu_count < 0 || records_cinc_count < 0 || records_eicu_count < 0)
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

    report = fopen(argv[5], "wb");
    if (report == NULL)
    {
        fprintf(stderr, "check_outcome_risk: не могу создать %s\n", argv[5]);
        return 1;
    }
    fprintf(report, "Исход как функция состояния: наш SOFA против смерти в больнице\n");
    fprintf(report, "=========================================================\n\n");
    fprintf(report, "наборы: CinC Challenge 2012 (официальный SOFA организаторов) и eICU-CRD Demo\n");
    fprintf(report, "v2.0 (APACHE IV). Определения балла разные: в CinC это худший день первых\n");
    fprintf(report, "48 часов, в eICU - худший балл за пребывание.\n");
    fprintf(report, "SOFA-4 - балл как его считает тело eva (почки по креатинину);\n");
    fprintf(report, "SOFA-6 - полная шкала (почки по худшему из креатинина и диуреза).\n\n");

    fprintf(report, "--- CinC Challenge 2012: %d коек ---\n", cinc_count);
    {
        int deaths = 0;

        for (int i = 0; i < cinc_count; ++i)
        {
            scores_a[i] = (double) cinc[i].score;
            scores_b[i] = (double) cinc[i].score0;
            scores_c[i] = (double) cinc[i].official;
            labels[i]   = (double) cinc[i].death;
            deaths += cinc[i].death;
        }
        fprintf(report, "умерло в больнице: %d (%.1f %%)\n", deaths,
                100.0 * (double) deaths / (double) cinc_count);
        fprintf(report, "AUC нашего балла (худший день) против смерти: %.3f\n",
                outcome_auc(scores_a, labels, cinc_count));
        fprintf(report, "AUC нашего балла (день 0) против смерти: %.3f\n",
                outcome_auc(scores_b, labels, cinc_count));
        fprintf(report, "AUC официального SOFA организаторов против смерти: %.3f\n",
                outcome_auc(scores_c, labels, cinc_count));
        {
            int n4 = 0;
            int n6 = 0;

            for (int i = 0; i < cinc_count; ++i)
            {
                if (cinc[i].sofa4 >= 0)
                {
                    scores_a[n4] = (double) cinc[i].sofa4;
                    labels[n4]  = (double) cinc[i].death;
                    ++n4;
                }
                if (cinc[i].sofa6 >= 0)
                {
                    scores_b[n6] = (double) cinc[i].sofa6;
                    labels[n6]  = (double) cinc[i].death;
                    ++n6;
                }
            }
            fprintf(report, "AUC SOFA-4 по окну (как считает тело eva) против смерти: %.3f (%d)\n",
                    outcome_auc(scores_a, labels, n4), n4);
            fprintf(report, "AUC SOFA-6 по окну (полная шкала) против смерти: %.3f (%d)\n",
                    outcome_auc(scores_b, labels, n6), n6);
        }
        print_bands(report, cinc, cinc_count, "смертность по полосам SOFA-4 (как у тела):",
                    "сутки пребывания");
        fprintf(report, "\n");
        fit_and_print(report, cinc, cinc_count, 0, "логистическая модель SOFA-6", beta_cinc, NULL,
                      NULL);
        fit_and_print(report, cinc, cinc_count, 1, "логистическая модель SOFA-4 + возраст",
                      beta_cinc, probs, &n_cinc);
    }

    fprintf(report, "\n--- eICU-CRD Demo v2.0: %d пребываний ---\n", eicu_count);
    {
        int deaths = 0;

        for (int i = 0; i < eicu_count; ++i)
        {
            scores_a[i] = (double) eicu[i].score;
            labels[i]   = (double) eicu[i].death;
            deaths += eicu[i].death;
        }
        fprintf(report, "умерло в больнице: %d (%.1f %%)\n", deaths,
                100.0 * (double) deaths / (double) eicu_count);
        fprintf(report, "AUC нашего балла против смерти: %.3f\n",
                outcome_auc(scores_a, labels, eicu_count));
        {
            int n4 = 0;
            int n6 = 0;

            for (int i = 0; i < eicu_count; ++i)
            {
                if (eicu[i].sofa4 >= 0)
                {
                    scores_a[n4] = (double) eicu[i].sofa4;
                    labels[n4]  = (double) eicu[i].death;
                    ++n4;
                }
                if (eicu[i].sofa6 >= 0)
                {
                    scores_b[n6] = (double) eicu[i].sofa6;
                    labels[n6]  = (double) eicu[i].death;
                    ++n6;
                }
            }
            fprintf(report, "AUC SOFA-4 по окну (как считает тело eva) против смерти: %.3f (%d)\n",
                    outcome_auc(scores_a, labels, n4), n4);
            fprintf(report, "AUC SOFA-6 по окну (полная шкала) против смерти: %.3f (%d)\n",
                    outcome_auc(scores_b, labels, n6), n6);
        }
        {
            int   na = 0;
            int   with_apache = 0;

            for (int i = 0; i < eicu_count; ++i)
            {
                if (eicu[i].apache >= 0)
                {
                    scores_b[na] = (double) eicu[i].apache;
                    labels[na]   = (double) eicu[i].death;
                    ++na;
                    ++with_apache;
                }
            }
            fprintf(report, "пребываний с баллом APACHE IV: %d\n", with_apache);
            fprintf(report, "AUC APACHE IV против смерти (на тех, где он есть): %.3f\n",
                    outcome_auc(scores_b, labels, na));
        }
        print_bands(report, eicu, eicu_count, "смертность по полосам SOFA-4 (как у тела):",
                    "дней в ОРИТ");
        fprintf(report, "\n");
        fit_and_print(report, eicu, eicu_count, 1, "логистическая модель SOFA-4 + возраст",
                      beta_eicu, probs_eicu, &n_eicu);
    }

    fprintf(report, "\n--- перенос модели между наборами ---\n");
    fprintf(report, "AUC перенос не проверяет: логистика монотонна, поэтому AUC прогноза равен AUC\n");
    fprintf(report, "самого балла. Перенос виден по уровню: предсказанная вероятность против\n");
    fprintf(report, "наблюдаемой (базовые частоты смертности у наборов разные).\n");
    fprintf(report, "обучено на CinC (SOFA-4 + возраст), проверяется на eICU:\n");
    {
        double sum_p = 0.0;
        int    deaths = 0;

        for (int i = 0; i < eicu_count; ++i)
        {
            if (eicu[i].sofa4 < 0 || eicu[i].age <= 0)
            {
                continue;
            }
            sum_p += risk_of(beta_cinc[0], beta_cinc[1], beta_cinc[2], eicu[i].sofa4, eicu[i].age,
                             age_first, age_last);
            deaths += eicu[i].death;
        }
        fprintf(report, "  пребываний %-5d предсказано в среднем %.3f, наблюдаемо %.3f\n",
                eicu_count, sum_p / (double) eicu_count, (double) deaths / (double) eicu_count);
    }
    fprintf(report, "обучено на eICU (SOFA-4 + возраст), проверяется на CinC:\n");
    {
        double sum_p = 0.0;
        int    deaths = 0;

        for (int i = 0; i < cinc_count; ++i)
        {
            if (cinc[i].sofa4 < 0 || cinc[i].age <= 0)
            {
                continue;
            }
            sum_p += risk_of(beta_eicu[0], beta_eicu[1], beta_eicu[2], cinc[i].sofa4, cinc[i].age,
                             age_first, age_last);
            deaths += cinc[i].death;
        }
        fprintf(report, "  пребываний %-5d предсказано в среднем %.3f, наблюдаемо %.3f\n",
                cinc_count, sum_p / (double) cinc_count, (double) deaths / (double) cinc_count);
    }
    fclose(report);
    fprintf(stderr, "check_outcome_risk: коек=%d, пребываний=%d\n", cinc_count, eicu_count);
    return 0;
}
