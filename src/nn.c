#include "nn.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

double
nn_rand(nn_net_t *net)
{
    uint64_t x = net->seed;

    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    net->seed = x;
    x *= 0x2545f4914f6cdd1dULL;
    return (double) (x >> 11) / 9007199254740992.0;
}

static int
layer_alloc(nn_layer_t *layer, int in, int out)
{
    layer->in = in;
    layer->out = out;
    layer->w = (float *) calloc((size_t) in * (size_t) out, sizeof(float));
    layer->b = (float *) calloc((size_t) out, sizeof(float));
    layer->gw = (float *) calloc((size_t) in * (size_t) out, sizeof(float));
    layer->gb = (float *) calloc((size_t) out, sizeof(float));
    layer->mw = (float *) calloc((size_t) in * (size_t) out, sizeof(float));
    layer->vw = (float *) calloc((size_t) in * (size_t) out, sizeof(float));
    layer->mb = (float *) calloc((size_t) out, sizeof(float));
    layer->vb = (float *) calloc((size_t) out, sizeof(float));
    if (layer->w == NULL || layer->b == NULL || layer->gw == NULL || layer->gb == NULL ||
        layer->mw == NULL || layer->vw == NULL || layer->mb == NULL || layer->vb == NULL)
    {
        return 0;
    }
    return 1;
}

static void
layer_free(nn_layer_t *layer)
{
    free(layer->w);
    free(layer->b);
    free(layer->gw);
    free(layer->gb);
    free(layer->mw);
    free(layer->vw);
    free(layer->mb);
    free(layer->vb);
    memset(layer, 0, sizeof(*layer));
}

/* Инициализация Xavier: масштаб sqrt(2 / (in + out)). */
static void
layer_init_weights(nn_layer_t *layer, nn_net_t *net)
{
    const double scale = sqrt(2.0 / (double) (layer->in + layer->out));
    const int    count = layer->in * layer->out;

    for (int i = 0; i < count; ++i)
    {
        const double u1 = nn_rand(net) + 1e-12;
        const double u2 = nn_rand(net);
        const double z = sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);

        layer->w[i] = (float) (z * scale);
    }
    for (int i = 0; i < layer->out; ++i)
    {
        layer->b[i] = 0.0f;
    }
}

int
nn_init(nn_net_t *net, const int *sizes, uint64_t seed, nn_loss_t loss, double tau, int upper)
{
    memset(net, 0, sizeof(*net));
    net->seed = (seed != 0u) ? seed : 0x9e3779b97f4a7c15ULL;
    net->loss = loss;
    net->tau = tau;
    net->upper = upper;

    if (!layer_alloc(&net->l1, sizes[0], sizes[1]) || !layer_alloc(&net->l2, sizes[1], sizes[2]) ||
        !layer_alloc(&net->l3, sizes[2], sizes[3]))
    {
        nn_free(net);
        return 0;
    }
    layer_init_weights(&net->l1, net);
    layer_init_weights(&net->l2, net);
    layer_init_weights(&net->l3, net);

    net->h1 = (float *) calloc((size_t) sizes[1], sizeof(float));
    net->h2 = (float *) calloc((size_t) sizes[2], sizeof(float));
    net->o = (float *) calloc((size_t) sizes[3], sizeof(float));
    net->go = (float *) calloc((size_t) sizes[3], sizeof(float));
    net->dh2 = (float *) calloc((size_t) sizes[2], sizeof(float));
    net->dh1 = (float *) calloc((size_t) sizes[1], sizeof(float));
    if (net->h1 == NULL || net->h2 == NULL || net->o == NULL || net->go == NULL || net->dh2 == NULL ||
        net->dh1 == NULL)
    {
        nn_free(net);
        return 0;
    }
    return 1;
}

void
nn_free(nn_net_t *net)
{
    layer_free(&net->l1);
    layer_free(&net->l2);
    layer_free(&net->l3);
    free(net->h1);
    free(net->h2);
    free(net->o);
    free(net->go);
    free(net->dh2);
    free(net->dh1);
    memset(net, 0, sizeof(*net));
}

static void
layer_forward(const nn_layer_t *layer, const float *in, float *out)
{
    for (int o = 0; o < layer->out; ++o)
    {
        const float *w = layer->w + (size_t) o * (size_t) layer->in;
        float        sum = layer->b[o];

        for (int i = 0; i < layer->in; ++i)
        {
            sum += w[i] * in[i];
        }
        out[o] = sum;
    }
}

static void
layer_backward(const nn_layer_t *layer, const float *in, const float *grad_out, float *grad_in)
{
    for (int o = 0; o < layer->out; ++o)
    {
        const float *w = layer->w + (size_t) o * (size_t) layer->in;
        float       *gw = layer->gw + (size_t) o * (size_t) layer->in;
        const float  g = grad_out[o];

        layer->gb[o] += g;
        for (int i = 0; i < layer->in; ++i)
        {
            gw[i] += g * in[i];
            if (grad_in != NULL)
        {
            grad_in[i] += w[i] * g;
        }
        }
    }
}

void
nn_forward(nn_net_t *net, const float *x)
{
    layer_forward(&net->l1, x, net->h1);
    for (int i = 0; i < net->l1.out; ++i)
    {
        net->h1[i] = (float) tanh((double) net->h1[i]);
    }
    layer_forward(&net->l2, net->h1, net->h2);
    for (int i = 0; i < net->l2.out; ++i)
    {
        net->h2[i] = (float) tanh((double) net->h2[i]);
    }
    layer_forward(&net->l3, net->h2, net->o);
}

void
nn_zero_grad(nn_net_t *net)
{
    nn_layer_t *layers[3] = {&net->l1, &net->l2, &net->l3};

    for (int l = 0; l < 3; ++l)
    {
        const size_t wn = (size_t) layers[l]->in * (size_t) layers[l]->out;

        memset(layers[l]->gw, 0, wn * sizeof(float));
        memset(layers[l]->gb, 0, (size_t) layers[l]->out * sizeof(float));
    }
}

void
nn_backward(nn_net_t *net, const float *x, const float *target)
{
    for (int i = 0; i < net->l2.out; ++i)
    {
        net->dh2[i] = 0.0f;
    }
    for (int i = 0; i < net->l1.out; ++i)
    {
        net->dh1[i] = 0.0f;
    }

    if (net->loss == nn_loss_pinball)
    {
        /* Один выход — одна граница. Нижняя и верхняя учатся разными сетями:
           общий выход смешивал бы градиенты квантилей (0.025 против 0.975)
           и обе границы схлопывались бы в одну. */
        const double y = (double) target[0];
        const double p = (double) net->o[0];
        const double q = net->tau;
        const double u = net->upper ? (p - y) : (y - p);

        net->last_loss = (u > 0.0) ? q * u : (q - 1.0) * u;
        net->go[0] = (float) ((u > 0.0) ? q : (q - 1.0));
        if (!net->upper)
        {
            net->go[0] = -net->go[0];
        }
    }
    else
    {
        double sum = 0.0;

        for (int i = 0; i < net->l3.out; ++i)
        {
            const double diff = (double) net->o[i] - (double) target[i];

            sum += diff * diff;
            net->go[i] = (float) (2.0 * diff / (double) net->l3.out);
        }
        net->last_loss = sum / (double) net->l3.out;
    }

    layer_backward(&net->l3, net->h2, net->go, net->dh2);
    for (int i = 0; i < net->l2.out; ++i)
    {
        net->dh2[i] = (float) (net->dh2[i] * (1.0 - (double) net->h2[i] * (double) net->h2[i]));
    }
    layer_backward(&net->l2, net->h1, net->dh2, net->dh1);
    for (int i = 0; i < net->l1.out; ++i)
    {
        net->dh1[i] = (float) (net->dh1[i] * (1.0 - (double) net->h1[i] * (double) net->h1[i]));
    }
    layer_backward(&net->l1, x, net->dh1, NULL);
}

static void
adam_update(nn_layer_t *layer, double lr, double beta1, double beta2, double eps, int step)
{
    const int   wn = layer->in * layer->out;
    const double bias1 = 1.0 - pow(beta1, (double) step);
    const double bias2 = 1.0 - pow(beta2, (double) step);

    for (int i = 0; i < wn; ++i)
    {
        const double g = (double) layer->gw[i];

        layer->mw[i] = (float) (beta1 * (double) layer->mw[i] + (1.0 - beta1) * g);
        layer->vw[i] = (float) (beta2 * (double) layer->vw[i] + (1.0 - beta2) * g * g);
        layer->w[i] =
            (float) ((double) layer->w[i] -
                     lr * ((double) layer->mw[i] / bias1) /
                         (sqrt((double) layer->vw[i] / bias2) + eps));
    }
    for (int i = 0; i < layer->out; ++i)
    {
        const double g = (double) layer->gb[i];

        layer->mb[i] = (float) (beta1 * (double) layer->mb[i] + (1.0 - beta1) * g);
        layer->vb[i] = (float) (beta2 * (double) layer->vb[i] + (1.0 - beta2) * g * g);
        layer->b[i] =
            (float) ((double) layer->b[i] -
                     lr * ((double) layer->mb[i] / bias1) /
                         (sqrt((double) layer->vb[i] / bias2) + eps));
    }
}

void
nn_step(nn_net_t *net, double lr, int step)
{
    adam_update(&net->l1, lr, 0.9, 0.999, 1e-8, step);
    adam_update(&net->l2, lr, 0.9, 0.999, 1e-8, step);
    adam_update(&net->l3, lr, 0.9, 0.999, 1e-8, step);
}

double
nn_train_step(nn_net_t *net, const float *x, const float *target, double lr)
{
    nn_zero_grad(net);
    nn_forward(net, x);
    nn_backward(net, x, target);
    ++net->step;
    nn_step(net, lr, net->step);
    return net->last_loss;
}

void
nn_quantiles(const nn_net_t *net, double *lo, double *hi)
{
    const double lower = (double) net->o[0];
    const double gap = log1p(exp((double) net->o[1]));

    if (lo != NULL)
    {
        *lo = lower;
    }
    if (hi != NULL)
    {
        *hi = lower + gap;
    }
}
