/**
 * @file sofa.h
 * @brief Пороги шкалы SOFA-4 (Singer et al., JAMA 2016) — одно место для всех.
 *
 * Шкала SOFA-4: свёртывание (тромбоциты), печень (билирубин общий),
 * сердечно-сосудистая система (MAP), почки (креатинин). Не полная SOFA: в
 * наборах нет GCS и PaO₂, поэтому 0…16, а не 0…24, и сравнивать её с
 * официальной SOFA можно только по направлению. Вазопрессоров в наборах нет,
 * поэтому сердечно-сосудистый компонент выше одного балла не набирает.
 *
 * Границы взяты из публикации без округления: в мг/дл они переведены в
 * мкмоль/л тем же множителем, которым переведены и сами данные (88,4 для
 * креатинина, 17,104 для билирубина).
 *
 *   креатинин, мг/дл: 1,2 / 2,0 / 3,5 / 5,0  →  0 / 1 / 2 / 3 / 4 балла;
 *   билирубин, мг/дл: 1,2 / 2,0 / 6,0 / 12,0 →  0 / 1 / 2 / 3 / 4 балла;
 *   тромбоциты, ×10⁹/л: 150 / 100 / 50 / 20   →  0 / 1 / 2 / 3 / 4 балла;
 *   MAP, мм рт. ст.: 70                       →  0 / 1 балла.
 *
 * Полосы публикации заданы как «от границы следующей полосы»: значение, не
 * дотянувшее до 2,0 мг/дл креатинина, получает один балл, а не два.
 *
 * По этим порогам считают три инструмента: кривая течения инфекции, шаги
 * орган-дисфункции и тело в дереве eva. Одно место — чтобы числа не разошлись.
 */

#ifndef SOFA_H
#define SOFA_H

/** @brief Максимальный балл шкалы SOFA-4: 0…16. */
#define SOFA_MAX 16

/** @brief Свёртывание: тромбоциты, ×10⁹/л. */
#define SOFA_PLATELETS_B0 150.0
#define SOFA_PLATELETS_B1 100.0
#define SOFA_PLATELETS_B2 50.0
#define SOFA_PLATELETS_B3 20.0

/** @brief Печень: билирубин общий, мкмоль/л (1,2 / 2,0 / 6,0 / 12,0 мг/дл). */
#define SOFA_BILIRUBIN_B1 20.5248
#define SOFA_BILIRUBIN_B2 34.208
#define SOFA_BILIRUBIN_B3 102.624
#define SOFA_BILIRUBIN_B4 205.248

/** @brief Сердечно-сосудистая система: MAP, мм рт. ст. */
#define SOFA_MAP_B1 70.0

/** @brief Почки: креатинин, мкмоль/л (1,2 / 2,0 / 3,5 / 5,0 мг/дл). */
#define SOFA_CREATININE_B1 106.08
#define SOFA_CREATININE_B2 176.8
#define SOFA_CREATININE_B3 309.4
#define SOFA_CREATININE_B4 442.0

/**
 * @brief Балл свёртывания по тромбоцитам.
 * @param platelets Тромбоциты, ×10⁹/л.
 * @return Балл 0…4.
 */
static inline int
sofa_grade_coagulation(double platelets)
{
    if (platelets >= SOFA_PLATELETS_B0)
    {
        return 0;
    }
    if (platelets >= SOFA_PLATELETS_B1)
    {
        return 1;
    }
    if (platelets >= SOFA_PLATELETS_B2)
    {
        return 2;
    }
    if (platelets >= SOFA_PLATELETS_B3)
    {
        return 3;
    }
    return 4;
}

/**
 * @brief Балл печени по билирубину общему.
 * @param bilirubin Билирубин, мкмоль/л.
 * @return Балл 0…4.
 */
static inline int
sofa_grade_liver(double bilirubin)
{
    if (bilirubin < SOFA_BILIRUBIN_B1)
    {
        return 0;
    }
    if (bilirubin < SOFA_BILIRUBIN_B2)
    {
        return 1;
    }
    if (bilirubin < SOFA_BILIRUBIN_B3)
    {
        return 2;
    }
    if (bilirubin < SOFA_BILIRUBIN_B4)
    {
        return 3;
    }
    return 4;
}

/**
 * @brief Балл сердечно-сосудистой системы по MAP.
 *
 * Вазопрессоров в наборе нет, поэтому выше одного балла не набрать.
 *
 * @param map Среднее артериальное давление, мм рт. ст.
 * @return Балл 0 или 1.
 */
static inline int
sofa_grade_cardiovascular(double map)
{
    return (map >= SOFA_MAP_B1) ? 0 : 1;
}

/**
 * @brief Балл почек по креатинину.
 * @param creatinine Креатинин, мкмоль/л.
 * @return Балл 0…4.
 */
static inline int
sofa_grade_renal(double creatinine)
{
    if (creatinine < SOFA_CREATININE_B1)
    {
        return 0;
    }
    if (creatinine < SOFA_CREATININE_B2)
    {
        return 1;
    }
    if (creatinine < SOFA_CREATININE_B3)
    {
        return 2;
    }
    if (creatinine < SOFA_CREATININE_B4)
    {
        return 3;
    }
    return 4;
}

/* ------------------------------------------------------------------------- */
/* Полная SOFA: шесть компонентов                                               */
/*                                                                           */
/* В Sepsis-2019 и VitalDB не было GCS, PaO₂ и вазопрессоров, поэтому там     */
/* SOFA-4. В MIMIC-IV они есть, и шкала считается полной (0…24). Пороги взяты  */
/* из той же публикации (Vincent et al., Intensive Care Med 1996, таблица 1;  */
/* воспроизведена в PMC3776410, PMC9837980 и в факт-листе HHS TRACIE):        */
/*                                                                           */
/*   дыхание: PaO₂/FiO₂ ≥400 → 0, <400 → 1, <300 → 2, <200 → 3, <100 → 4;   */
/*            на респираторной поддерке <200 → 3 и <100 → 4;                  */
/*   ЦНС: GCS 15 → 0, 13–14 → 1, 10–12 → 2, 6–9 → 3, <6 → 4;                 */
/*   ССС: MAP <70 → 1; вазопрессор: допамин ≤5 или добутамин → 2,            */
/*        допамин >5 или адреналин/норадреналин ≤0,1 → 3, допамин >15 или   */
/*        адреналин/норадреналин >0,1 → 4 (дозы в мкг/кг/мин);               */
/*   почки: как SOFA-4 плюс диурез <500 мл/сут → 3 и <200 → 4 (берётся      */
/*        худший из двух - по креатинину и по диурезу).                       */
/* ------------------------------------------------------------------------- */

/** @brief Пороги дыхания: PaO₂/FiO₂, мм рт. ст. */
#define SOFA_RESP_RATIO_B1 400.0
#define SOFA_RESP_RATIO_B2 300.0
#define SOFA_RESP_RATIO_B3 200.0
#define SOFA_RESP_RATIO_B4 100.0

/** @brief Пороги ЦНС: шкала комы Глазго. */
#define SOFA_GCS_B1 15.0
#define SOFA_GCS_B2 13.0
#define SOFA_GCS_B3 10.0
#define SOFA_GCS_B4 6.0

/** @brief Дозы вазопрессоров, мкг/кг/мин: границы опубликованной таблицы. */
#define SOFA_DOPAMINE_B2 5.0
#define SOFA_DOPAMINE_B3 15.0
#define SOFA_VASO_B3 0.1

/** @brief Диурез за сутки, мл: границы почечного компонента. */
#define SOFA_URINE_B3 500.0
#define SOFA_URINE_B4 200.0

/**
 * @brief Балл дыхания по PaO₂/FiO₂.
 * @param pao2 PaO₂, мм рт. ст.
 * @param fio2 Доля кислорода (0…1) или процент (0…100).
 * @param ventilated Есть ли респираторная поддержка.
 * @return Балл 0…4.
 */
static inline int
sofa_grade_respiratory(double pao2, double fio2, int ventilated)
{
    double fraction = fio2;
    if (fraction > 1.0)
    {
        fraction = fraction / 100.0;
    }
    if (fraction <= 0.0)
    {
        return 0;
    }
    const double ratio = pao2 / fraction;

    int score;
    if (ratio >= SOFA_RESP_RATIO_B1)
    {
        score = 0;
    }
    else if (ratio >= SOFA_RESP_RATIO_B2)
    {
        score = 1;
    }
    else if (ratio >= SOFA_RESP_RATIO_B3)
    {
        score = 2;
    }
    else if (ratio >= SOFA_RESP_RATIO_B4)
    {
        score = 3;
    }
    else
    {
        score = 4;
    }
    if (ventilated != 0)
    {
        if (ratio < SOFA_RESP_RATIO_B4)
        {
            score = 4;
        }
        else if (ratio < SOFA_RESP_RATIO_B3)
        {
            score = 3;
        }
    }
    return score;
}

/**
 * @brief Балл центральной нервной системы по шкале комы Глазго.
 * @param gcs Балл Глазго.
 * @return Балл 0…4.
 */
static inline int
sofa_grade_cns(double gcs)
{
    if (gcs >= SOFA_GCS_B1)
    {
        return 0;
    }
    if (gcs >= SOFA_GCS_B2)
    {
        return 1;
    }
    if (gcs >= SOFA_GCS_B3)
    {
        return 2;
    }
    if (gcs >= SOFA_GCS_B4)
    {
        return 3;
    }
    return 4;
}

/**
 * @brief Балл сердечно-сосудистой системы полной SOFA: MAP и дозы
 *        вазопрессоров.
 * @param map Среднее артериальное давление, мм рт. ст.
 * @param norepinephrine Норадреналин, мкг/кг/мин (0 - не назначался).
 * @param dopamine Допамин, мкг/кг/мин (0 - не назначался).
 * @param epinephrine Адреналин, мкг/кг/мин (0 - не назначался).
 * @param dobutamine Добутамин назначался (в таблице доза не нужна).
 * @param other_vaso Прочий вазопрессор: вазопресин, фенилэфрин. В
 *        опубликованной таблице их нет, поэтому балл считается по нижней
 *        границе (2) - как при любом вазопрессоре без дозы в таблице.
 * @return Балл 0…4.
 */
static inline int
sofa_grade_cardiovascular_full(double map, double norepinephrine, double dopamine,
                               double epinephrine, int dobutamine, int other_vaso)
{
    const int has_vaso = (norepinephrine > 0.0) || (dopamine > 0.0) || (epinephrine > 0.0)
                       || (dobutamine != 0) || (other_vaso != 0);
    if (has_vaso == 0)
    {
        return (map >= SOFA_MAP_B1) ? 0 : 1;
    }

    int score = 2;
    if (dopamine > SOFA_DOPAMINE_B2)
    {
        score = 3;
    }
    if (dopamine > SOFA_DOPAMINE_B3)
    {
        score = 4;
    }
    if (norepinephrine > 0.0)
    {
        score = (score < 3) ? 3 : score;
    }
    if (norepinephrine > SOFA_VASO_B3)
    {
        score = 4;
    }
    if (epinephrine > 0.0)
    {
        score = (score < 3) ? 3 : score;
    }
    if (epinephrine > SOFA_VASO_B3)
    {
        score = 4;
    }
    return score;
}

/**
 * @brief Балл почек полной SOFA: худший из креатинина и диуреза.
 * @param creatinine Креатинин, мкмоль/л.
 * @param urine_ml Диурез за сутки, мл.
 * @return Балл 0…4.
 */
static inline int
sofa_grade_renal_full(double creatinine, double urine_ml)
{
    int score = sofa_grade_renal(creatinine);

    int by_urine;
    if (urine_ml < SOFA_URINE_B4)
    {
        by_urine = 4;
    }
    else if (urine_ml < SOFA_URINE_B3)
    {
        by_urine = 3;
    }
    else
    {
        by_urine = 0;
    }
    return (by_urine > score) ? by_urine : score;
}

#endif /* SOFA_H */
