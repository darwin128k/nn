/**
 * @file xpt_file.h
 * @brief Мост от файла на диске к кирпичу lh/core/xpt.
 *
 * Здесь нет разбора XPORT и не должно появиться: файл читается целиком в
 * память и отдаётся кирпичу lh/core/xpt, который и разбирает набор данных.
 * Обёртки ниже только переводят типы инструментов (long, int, const char *)
 * в типы кирпича и обратно.
 *
 * Зачем один заголовок: до 05.12.2026 эта связка лежала в четырёх
 * инструментах nn дословно одинаковой копией.
 *
 * Аллокатор — libc malloc/free: своего аллокатора для хоста у lh нет.
 *
 * Все функции — static inline: инструмент берёт только то, что использует,
 * неиспользованные обёртки не дают предупреждений.
 */

#ifndef NN_XPT_FILE_H
#define NN_XPT_FILE_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lh/core/memory/allocator.h>
#include <lh/core/memory/view.h>
#include <lh/core/str/view.h>
#include <lh/core/xpt.h>

/* ── чтение файла и аллокатор кирпича ─────────────────────────────────────── */

/** @brief Аллокатор кирпича: libc malloc/free (своего аллокатора для хоста у lh нет). */
static inline lh_ptr
xpt_alloc(lh_self_ptr self, lh_usize_t size)
{
    (void) self;
    return malloc((size_t) size);
}

static inline lh_void
xpt_free(lh_self_ptr self, lh_ptr ptr)
{
    (void) self;
    free(ptr);
}

/** @brief Открытый файл XPORT: байты файла и разобранный набор данных. */
typedef struct
{
    unsigned char *bytes;
    lh_xpt_t       xpt;
} xpt_file_t;

/** @brief Освободить набор данных и байты файла. */
static inline void
xpt_file_close(xpt_file_t *self)
{
    lh_xpt_deinit(&self->xpt);
    if (self->bytes != NULL)
    {
        free(self->bytes);
        self->bytes = NULL;
    }
}

/**
 * @brief Прочитать файл целиком и разобрать его кирпичом.
 * @return 1 — успех, 0 — файла нет или это не XPORT v5.
 */
static inline int
xpt_file_open(xpt_file_t *self, const char *path)
{
    lh_memory_allocator_t allocator;
    lh_memory_view_t      view;
    FILE                *file  = NULL;
    long                 size  = 0;
    unsigned char       *bytes = NULL;

    self->bytes = NULL;
    lh_xpt_clear(&self->xpt);

    file = fopen(path, "rb");
    if (file == NULL)
    {
        fprintf(stderr, "xpt: %s: cannot open\n", path);
        return 0;
    }
    if (fseek(file, 0, SEEK_END) != 0)
    {
        fclose(file);
        return 0;
    }
    size = ftell(file);
    if (size <= 0)
    {
        fclose(file);
        return 0;
    }
    rewind(file);
    bytes = (unsigned char *) malloc((size_t) size);
    if (bytes == NULL)
    {
        fclose(file);
        return 0;
    }
    if (fread(bytes, 1, (size_t) size, file) != (size_t) size)
    {
        free(bytes);
        fclose(file);
        return 0;
    }
    fclose(file);

    self->bytes = bytes;

    lh_memory_allocator_init(&allocator, xpt_alloc, xpt_free);
    lh_memory_view_init(&view, bytes, (lh_usize_t) size);

    if (!lh_xpt_try_init(&self->xpt, &allocator, view))
    {
        fprintf(stderr, "xpt: %s: not an XPORT v5 dataset\n", path);
        xpt_file_close(self);
        return 0;
    }
    return 1;
}

/* ── чтение ячеек ─────────────────────────────────────────────────────────── */

/** @brief Сколько наблюдений в файле. */
static inline long
xpt_rows(const xpt_file_t *self)
{
    return (long) lh_xpt_get_observation_count(&self->xpt);
}

/**
 * @brief Индекс переменной по имени.
 * @return Индекс или -1, если такой переменной нет.
 */
static inline int
xpt_find_var(const lh_xpt_t *xpt, const char *name)
{
    lh_str_view_t view;
    lh_usize_t    index;

    lh_str_view_init(&view, name);
    index = lh_xpt_find_variable(xpt, view);

    return (index == LH_XPT_INVALID) ? -1 : (int) index;
}

/**
 * @brief Символьная ли переменная.
 * @return 1 — символьная, 0 — числовая или такой переменной нет.
 */
static inline int
xpt_is_char(const lh_xpt_t *xpt, int var)
{
    const lh_xpt_variable_t *descriptor;

    if (var < 0)
    {
        return 0;
    }
    descriptor = lh_xpt_try_get_variable(xpt, (lh_usize_t) var);

    return (descriptor == lh_null) ? 0 : (lh_xpt_variable_is_character(descriptor) ? 1 : 0);
}

/**
 * @brief Число в ячейке.
 *
 * Символьная переменная, переменная не найдена и ячейка, которой нет, дают
 * `0` и `missing = 0` — так же, как прежний собственный разбор nn.
 *
 * @param missing Выход: 1 — значение отсутствует (точка в ячейке).
 */
static inline double
xpt_number(const lh_xpt_t *xpt, long row, int var, int *missing)
{
    lh_real_t value      = 0.0;
    lh_bool_t is_missing = lh_bool_false;

    if (missing != NULL)
    {
        *missing = 0;
    }
    if (var < 0)
    {
        return 0.0;
    }
    if (!lh_xpt_try_get_number(xpt, (lh_usize_t) row, (lh_usize_t) var, &value, &is_missing))
    {
        return 0.0;
    }
    if (is_missing)
    {
        if (missing != NULL)
        {
            *missing = 1;
        }
        return 0.0;
    }
    return (double) value;
}

/**
 * @brief Текст ячейки как строка: копия без хвостовых пробелов.
 * @param buf Буфер не меньше 256 байт.
 */
static inline void
xpt_text(const lh_xpt_t *xpt, long row, int var, char *buf, size_t cap)
{
    lh_str_view_t text;
    size_t        size;

    if (cap == 0)
    {
        return;
    }
    buf[0] = '\0';
    if (var < 0 || !lh_xpt_try_get_text(xpt, (lh_usize_t) row, (lh_usize_t) var, &text))
    {
        return;
    }
    size = (size_t) lh_str_view_get_size(&text);
    if (size > cap - 1)
    {
        size = cap - 1;
    }
    if (size > 0)
    {
        memcpy(buf, lh_str_view_get_data(&text), size);
    }
    buf[size] = '\0';
}

/** @brief Имя переменной как строка; буфер не меньше 9 байт. */
static inline void
xpt_name_of(const lh_xpt_variable_t *var, char *buf, size_t cap)
{
    const lh_str_view_t name = lh_xpt_variable_get_name(var);
    size_t              size = (size_t) lh_str_view_get_size(&name);

    if (cap == 0)
    {
        return;
    }
    if (size > cap - 1)
    {
        size = cap - 1;
    }
    if (size > 0)
    {
        memcpy(buf, lh_str_view_get_data(&name), size);
    }
    buf[size] = '\0';
}

#endif /* NN_XPT_FILE_H */
