/**
 * @file norms.c
 * @brief Прямой проход по выученным весам: границы нормы из возраста и пола.
 */

#include "norms.h"

#include <math.h>
#include <stddef.h>

static void
norm_forward(const nn_norm_weights_t *net, const float *x, float *out)
{
    float h1[64];
    float h2[64];

    for (int o = 0; o < net->h1; ++o)
    {
        const float *w = net->w1 + (size_t) o * (size_t) net->in;
        float        sum = net->b1[o];

        for (int i = 0; i < net->in; ++i)
        {
            sum += w[i] * x[i];
        }
        h1[o] = (float) tanh((double) sum);
    }
    for (int o = 0; o < net->h2; ++o)
    {
        const float *w = net->w2 + (size_t) o * (size_t) net->h1;
        float        sum = net->b2[o];

        for (int i = 0; i < net->h1; ++i)
        {
            sum += w[i] * h1[i];
        }
        h2[o] = (float) tanh((double) sum);
    }
    for (int o = 0; o < 2; ++o)
    {
        const float *w = net->w3 + (size_t) o * (size_t) net->h2;
        float        sum = net->b3[o];

        for (int i = 0; i < net->h2; ++i)
        {
            sum += w[i] * h2[i];
        }
        out[o] = sum;
    }
}

void
nn_norms_get(int indicator, int sex, float age_years, float *lo, float *hi)
{
    float x[3];
    float out[2];
    float low;
    float high;

    if (indicator < 0 || indicator >= NN_NORM_COUNT)
    {
        if (lo != NULL)
        {
            *lo = 0.0f;
        }
        if (hi != NULL)
        {
            *hi = 0.0f;
        }
        return;
    }

    x[0] = nn_norm_age_input(age_years);
    x[1] = (sex == 2) ? 0.0f : 1.0f;
    x[2] = (sex == 2) ? 1.0f : 0.0f;

    {
        const nn_norm_weights_t *net = &nn_norms[indicator];

        norm_forward(net, x, out);
        low = out[0] * net->scale + net->center;
        high = out[1] * net->scale + net->center;
    }

    if (high < low)
    {
        const float swap = low;

        low = high;
        high = swap;
    }
    if (lo != NULL)
    {
        *lo = low;
    }
    if (hi != NULL)
    {
        *hi = high;
    }
}
