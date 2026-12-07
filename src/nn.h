/**
 * @file nn.h
 * @brief Минимальное ядро нейросети на C: полносвязный MLP, tanh, Adam.
 *
 * Общее ядро для задач проекта: учит границы норм (квантильный pinball-лосс)
 * и позже — динамику организма (MSE).
 *
 * Раскладка весов: w[out * in + in] — внутренний цикл непрерывный, поэтому
 * компилятор векторизует его (проверено: ~4.6 GFLOP/s на i7-3770K, портируемая
 * сборка -O3 не хуже -march=native).
 */

#ifndef NN_H
#define NN_H

#include <stdint.h>

/** @brief Вид потерь при обучении. */
typedef enum nn_loss
{
    nn_loss_mse = 0,     /**< Среднеквадратичная. */
    nn_loss_pinball = 1  /**< Квантильная: выход — нижняя и верхняя границы. */
} nn_loss_t;

/**
 * @brief Один полносвязный слой со своими градиентами и состоянием Адама.
 */
typedef struct nn_layer
{
    int    in;    /**< Число входов. */
    int    out;   /**< Число выходов. */
    float *w;     /**< Веса: out * in. */
    float *b;     /**< Смещения: out. */
    float *gw;    /**< Градиенты весов. */
    float *gb;    /**< Градиенты смещений. */
    float *mw;    /**< Первый момент Адама для весов. */
    float *vw;    /**< Второй момент Адама для весов. */
    float *mb;    /**< Первый момент Адама для смещений. */
    float *vb;    /**< Второй момент Адама для смещений. */
} nn_layer_t;

/**
 * @brief Сеть: два скрытых слоя с tanh и линейный выход.
 */
typedef struct nn_net
{
    nn_layer_t l1;
    nn_layer_t l2;
    nn_layer_t l3;
    float     *h1;    /**< Активация первого скрытого слоя. */
    float     *h2;    /**< Активация второго скрытого слоя. */
    float     *o;     /**< Выход: l3.out. */
    float     *go;    /**< Градиент выхода: l3.out. */
    float     *dh2;   /**< Градиент второго скрытого слоя: l2.out. */
    float     *dh1;   /**< Градиент первого скрытого слоя: l1.out. */
    uint64_t   seed;  /**< Состояние собственного генератора случайных чисел. */
    nn_loss_t  loss;  /**< Вид потерь. */
    double     tau;   /**< Квантиль для pinball-лосса. */
    int        upper; /**< 1 — верхняя граница (u = p - y), 0 — нижняя (u = y - p). */
    double     last_loss; /**< Потери последнего шага. */
    int        step;  /**< Номер шага обучения (для поправки Адама). */
} nn_net_t;

/**
 * @brief Создать сеть: размеры — вход, два скрытых, выход.
 * @param sizes Массив из четырёх размеров.
 * @param upper Для pinball: 1 — учим верхнюю границу, 0 — нижнюю.
 * @return 1 — успех, 0 — ошибка.
 */
int nn_init(nn_net_t *net, const int *sizes, uint64_t seed, nn_loss_t loss, double tau, int upper);

/** @brief Освободить память сети. */
void nn_free(nn_net_t *net);

/** @brief Прямой проход: x -> net->o. */
void nn_forward(nn_net_t *net, const float *x);

/**
 * @brief Обратное распространение: градиенты накапливаются в слоях.
 * @param target В MSE — целевые значения (длиной l3.out);
 *               в pinball — одно наблюдение @p y.
 */
void nn_backward(nn_net_t *net, const float *x, const float *target);

/** @brief Шаг Адама по накопленным градиентам. */
void nn_step(nn_net_t *net, double lr, int step);

/** @brief Обнулить накопленные градиенты. */
void nn_zero_grad(nn_net_t *net);

/**
 * @brief Один шаг обучения: прямой проход, обратное распространение, обновление.
 * @return Значение потерь.
 */
double nn_train_step(nn_net_t *net, const float *x, const float *target, double lr);

/**
 * @brief Границы из выхода сети в режиме pinball.
 * @param lo Нижняя граница.
 * @param hi Верхняя граница.
 */
void nn_quantiles(const nn_net_t *net, double *lo, double *hi);

/** @brief Случайное число из собственного генератора сети (xorshift64*). */
double nn_rand(nn_net_t *net);

#endif /* NN_H */
