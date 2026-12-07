/**
 * @file dump.c
 * @brief Печать состава XPT-файла: переменные, типы и первые наблюдения.
 *
 * Использование: dump <файл.xpt> [строк]
 *
 * Файл читается целиком в память и отдаётся кирпичу lh/core/xpt: разбор
 * XPORT v5 — его дело, здесь только чтение файла и печать.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/memory/allocator.h>
#include <lh/core/memory/view.h>
#include <lh/core/str/view.h>
#include <lh/core/xpt.h>

#include "xpt_file.h"

int
main(int argc, char **argv)
{
    xpt_file_t x;
    long       rows  = 3;
    long       nobs  = 0;
    lh_usize_t nvars = 0;

    if (argc < 2)
    {
        fprintf(stderr, "usage: %s <file.xpt> [rows]\n", argv[0]);
        return 1;
    }
    if (argc > 2)
    {
        rows = strtol(argv[2], NULL, 10);
    }
    if (!xpt_file_open(&x, argv[1]))
    {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 1;
    }

    nvars = lh_xpt_get_variable_count(&x.xpt);
    nobs  = (long) lh_xpt_get_observation_count(&x.xpt);

    printf("file=%s nvars=%d nobs=%ld row_len=%ld data_off=%ld\n", argv[1], (int) nvars, nobs,
           (long) lh_xpt_get_row_size(&x.xpt), (long) lh_xpt_get_data_offset(&x.xpt));

    for (lh_usize_t i = 0; i < nvars; ++i)
    {
        const lh_xpt_variable_t *var     = lh_xpt_try_get_variable(&x.xpt, i);
        const lh_bool_t          is_char = lh_xpt_variable_is_character(var);
        char                     name[9];

        xpt_name_of(var, name, sizeof(name));
        printf("%3d %-9s %-5s len=%2d off=%4ld", (int) i, name, is_char ? "char" : "num",
               (int) lh_xpt_variable_get_length(var), (long) lh_xpt_variable_get_offset(var));
        for (long r = 0; r < rows && r < nobs; ++r)
        {
            if (is_char)
            {
                char text[256];

                xpt_text(&x.xpt, r, (int) i, text, sizeof(text));
                printf(" |%s|", text);
            }
            else
            {
                int          missing = 0;
                const double value   = xpt_number(&x.xpt, r, (int) i, &missing);

                if (missing)
                {
                    printf(" |.|");
                }
                else
                {
                    printf(" |%g|", value);
                }
            }
        }
        printf("\n");
    }

    xpt_file_close(&x);
    return 0;
}
