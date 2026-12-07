/**
 * @file norms.h
 * @brief Выученные границы норм: восемнадцать показателей, функция от возраста и пола.
 *
 * Веса лежат в norms_weights.c (файл генерируется тренером train_norms).
 * Одна сеть на показатель (3 -> 16 -> 16 -> 2): на входе возраст и пол,
 * на выходе нижняя и верхняя граница.
 *
 * Границы восстановлены из данных NHANES: для каждой возрастной полосы и пола
 * считаются эмпирические 2.5-й и 97.5-й процентили (так строят клинические
 * референсные интервалы), а сеть обучается воспроизводить их как гладкую
 * функцию возраста.
 */

#ifndef NORMS_H
#define NORMS_H

/** @brief Число выученных показателей. */
#define NN_NORM_COUNT 18

/** @brief Идентификаторы показателей — в том же порядке, что в eva. */
typedef enum nn_norm_indicator
{
    nn_norm_systolic = 0,
    nn_norm_diastolic = 1,
    nn_norm_hemoglobin = 2,
    nn_norm_rbc = 3,
    nn_norm_wbc = 4,
    nn_norm_platelets = 5,
    nn_norm_glucose = 6,
    nn_norm_cholesterol = 7,
    nn_norm_creatinine = 8,
    nn_norm_heart_rate = 9,
    nn_norm_bilirubin = 10,
    nn_norm_mean_arterial = 11,
    /* Эндокринные и обменные: добавлены в конец, иначе поменяются seed-ы
     * сетей уже выученных показателей. */
    nn_norm_hba1c = 12,
    nn_norm_insulin = 13,
    nn_norm_vitamin_d = 14,
    nn_norm_transferrin = 15,
    /* Печёночные: добавлены в конец, иначе поменяются seed-ы сетей уже
     * выученных показателей. */
    nn_norm_albumin = 16,
    nn_norm_alkaline_phosphatase = 17
} nn_norm_indicator_t;

/**
 * @brief Веса сети одного показателя.
 */
typedef struct nn_norm_weights
{
    int         in;      /**< Число входов. */
    int         h1;      /**< Размер первого скрытого слоя. */
    int         h2;      /**< Размер второго скрытого слоя. */
    const float *w1;     /**< Веса первого слоя: h1 * in. */
    const float *b1;     /**< Смещения первого слоя: h1. */
    const float *w2;     /**< Веса второго слоя: h2 * h1. */
    const float *b2;     /**< Смещения второго слоя: h2. */
    const float *w3;     /**< Веса выхода: 2 * h2. */
    const float *b3;     /**< Смещения выхода: 2. */
    float        center; /**< Центр нормировки значений показателя. */
    float        scale;  /**< Масштаб нормировки значений показателя. */
} nn_norm_weights_t;

/** @brief Сети всех показателей (определены в norms_weights.c). */
extern const nn_norm_weights_t nn_norms[NN_NORM_COUNT];

/**
 * @brief Вход сети по возрасту: как возраст кладётся в сеть.
 *
 * Линейное деление на 80 делает возраста 1–14 почти одной точкой, и сеть
 * выдаёт для них одну норму. Насыщающаяся дробь разводит малые возраста.
 *
 * @param age_years Возраст, лет (0 — младше года).
 * @return Значение входа сети.
 */
static inline float
nn_norm_age_input(int age_years)
{
    const double a = (double) age_years;

    return (float) (a / (a + 20.0));
}

/**
 * @brief Границы нормы показателя.
 * @param indicator Показатель.
 * @param sex 1 — мужской, 2 — женский.
 * @param age_years Возраст, лет (80 означает 80 и старше).
 * @param lo Нижняя граница.
 * @param hi Верхняя граница.
 */
void nn_norms_get(int indicator, int sex, float age_years, float *lo, float *hi);

#endif /* NORMS_H */
