/* Проверка ядра сети отдельно от тренера. */
#include <stdio.h>

#include "nn.h"

int
main(void)
{
    const int sizes[4] = {3, 16, 16, 2};
    nn_net_t  net;
    float     x[3] = {0.5f, 1.0f, 0.0f};
    float     target[1] = {0.1f};

    printf("nn_init...\n");
    fflush(stdout);
    if (!nn_init(&net, sizes, 12345u, nn_loss_pinball, 0.025))
    {
        printf("nn_init failed\n");
        return 1;
    }
    printf("nn_init ok\n");
    fflush(stdout);

    printf("forward...\n");
    fflush(stdout);
    nn_forward(&net, x);
    printf("o = %f %f\n", net.o[0], net.o[1]);
    fflush(stdout);

    printf("backward...\n");
    fflush(stdout);
    nn_zero_grad(&net);
    nn_backward(&net, x, target);
    printf("loss = %f\n", net.last_loss);
    fflush(stdout);

    printf("step...\n");
    fflush(stdout);
    nn_step(&net, 0.01, 1);
    printf("ok\n");
    nn_free(&net);
    return 0;
}
