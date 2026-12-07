/* pkl_dump.c - razbor pickle (protocol 5) s pandas DataFrame, bez Python.
 *
 * usage: pkl_dump <file.pkl> [column ...]
 *
 * Zachem: nabor HealthRing otdan failami .pkl - eto pandas DataFrame, gde kazhdaya
 * stroka - okno 30 s s metkami (hr, resp_rr, spo2, Label, start, end). Python v
 * proekte net, poetomu pickle razbiraetsya zdes: svoj stekovyy interpretator
 * opkodov i vosstanovlenie numpy-massivov.
 *
 * Bez argumentov pechataet strukturu DataFrame: spisok kolonok, bloki, tipy.
 * S imenami kolonok pechataet ih znacheniya po strokam.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum
{
    VT_NONE,
    VT_BOOL,
    VT_INT,
    VT_FLOAT,
    VT_STR,
    VT_BYTES,
    VT_TUPLE,
    VT_LIST,
    VT_DICT,
    VT_GLOBAL,
    VT_OBJ,
    VT_ARR
} VT;

typedef struct Value Value;

typedef struct
{
    char          dtype[24];
    int           ndim;
    long long     shape[4];
    unsigned char *data;
    long long     nbytes;
    Value        **elems;
    int           nelems;
} Arr;

struct Value
{
    VT    t;
    long long vlen; /* длина байтов, если t == VT_BYTES */
    union
    {
        long long i;
        double    f;
        char     *s;
        struct
        {
            Value **v;
            int     n;
        } seq;
        struct
        {
            Value **k;
            Value **val;
            int     n;
        } dict;
        struct
        {
            char  *cls;
            Value *args;
            Value *state;
        } obj;
        Arr    arr;
    } u;
};

static FILE *g_trace = NULL;
typedef struct { unsigned char *p; long long n; } Blob;
static Blob  *g_blobs = NULL;
static int     g_nblobs = 0;
static int     g_blobcap = 0;

static void
register_blob(unsigned char *p, long long n)
{
    if (g_nblobs >= g_blobcap)
    {
        g_blobcap = g_blobcap ? g_blobcap * 2 : 256;
        g_blobs = (Blob *) realloc(g_blobs, (size_t) g_blobcap * sizeof *g_blobs);
    }
    g_blobs[g_nblobs].p = p;
    g_blobs[g_nblobs].n = n;
    g_nblobs++;
}

static long long
blob_size(const unsigned char *p)
{
    int i;

    for (i = g_nblobs - 1; i >= 0; --i)
    {
        if (g_blobs[i].p == p)
        {
            return g_blobs[i].n;
        }
    }
    return -1;
}

static char g_pkl_name[256] = "";
static const unsigned char *g_buf_start = NULL;
static const unsigned char *g_buf_end   = NULL;
static Value  **g_arrays = NULL;
static int     g_narrays = 0;
static int     g_cap = 0;

static void
register_array(Value *a)
{
    if (g_narrays >= g_cap)
    {
        g_cap = g_cap ? g_cap * 2 : 64;
        g_arrays = (Value **) realloc(g_arrays, (size_t) g_cap * sizeof *g_arrays);
    }
    g_arrays[g_narrays++] = a;
}

typedef struct
{
    const unsigned char *p;
    const unsigned char *end;
    Value              **stack;
    int                 sp;
    int                 cap;
    Value              **memo;
    int                 memo_cap;
    int                 memo_len;
    int                 errors;
} VM;

/* ------------------------------------------------------------------ pamyat */

static void *
xalloc(size_t n)
{
    void *p = calloc(1, n ? n : 1);

    if (p == NULL)
    {
        fprintf(stderr, "pkl_dump: konchilas pamyat\n");
        exit(1);
    }
    return p;
}

static Value *
new_value(VT t)
{
    Value *v = (Value *) xalloc(sizeof *v);

    v->t = t;
    return v;
}

static void
push(VM *vm, Value *v)
{
    if (vm->sp >= vm->cap)
    {
        vm->cap = vm->cap ? vm->cap * 2 : 256;
        vm->stack = (Value **) realloc(vm->stack, (size_t) vm->cap * sizeof *vm->stack);
        if (vm->stack == NULL)
        {
            fprintf(stderr, "pkl_dump: net mesta pod stek\n");
            exit(1);
        }
    }
    vm->stack[vm->sp++] = v;
}

static Value *
pop(VM *vm)
{
    if (vm->sp <= 0)
    {
        fprintf(stderr, "pkl_dump: stek pust\n");
        vm->errors++;
        return new_value(VT_NONE);
    }
    return vm->stack[--vm->sp];
}

/* ------------------------------------------------------------------ chtenie */

static unsigned int
rd_u8(const unsigned char **p)
{
    return *(*p)++;
}

static unsigned int
rd_u16(const unsigned char **p)
{
    unsigned int v = (unsigned int) (*p)[0] | ((unsigned int) (*p)[1] << 8);

    *p += 2;
    return v;
}

static unsigned long
rd_u32(const unsigned char **p)
{
    unsigned long v = (unsigned long) (*p)[0] | ((unsigned long) (*p)[1] << 8)
                      | ((unsigned long) (*p)[2] << 16) | ((unsigned long) (*p)[3] << 24);

    *p += 4;
    return v;
}

static unsigned long long
rd_u64(const unsigned char **p)
{
    unsigned long long v = 0UL;
    int                i;

    for (i = 7; i >= 0; --i)
    {
        v = (v << 8) | (unsigned long long) (*p)[i];
    }
    *p += 8;
    return v;
}

static double
rd_f64(const unsigned char **p)
{
    union
    {
        unsigned long long u;
        double            d;
    } c;

    c.u = rd_u64(p);
    return c.d;
}

/** @brief 8 байт big-endian double (опкод BINFLOAT). */
static double
rd_f64_be(const unsigned char **p)
{
    unsigned long long u = 0UL;
    int                i;

    for (i = 0; i < 8; ++i)
    {
        u = (u << 8) | (unsigned long long) (*p)[i];
    }
    *p += 8;
    union
    {
        unsigned long long u;
        double            d;
    } c;

    c.u = u;
    return c.d;
}

/* ------------------------------------------------------------------ znacheniya */

static Value *
make_str(const char *s, size_t n)
{
    Value *v = new_value(VT_STR);

    v->u.s = (char *) xalloc(n + 1);
    memcpy(v->u.s, s, n);
    v->u.s[n] = 0;
    return v;
}

static Value *
make_bytes(const unsigned char *s, long long n)
{
    Value *v = new_value(VT_BYTES);

    v->u.s = (char *) xalloc((size_t) (n > 0 ? n : 0) + 1);
    if (n > 0)
    {
        memcpy(v->u.s, s, (size_t) n);
    }
    register_blob((unsigned char *) v->u.s, n);
    v->vlen = n;
    return v;
}

static Value *
make_seq(VT t, Value **items, int n)
{
    Value *v = new_value(t);

    v->u.seq.v = (Value **) xalloc((size_t) (n > 0 ? n : 1) * sizeof *v->u.seq.v);
    if (n > 0)
    {
        memcpy(v->u.seq.v, items, (size_t) n * sizeof *v->u.seq.v);
    }
    v->u.seq.n = n;
    return v;
}

static void
dict_put(Value *d, Value *k, Value *v)
{
    Value **nk = (Value **) realloc(d->u.dict.k, (size_t) (d->u.dict.n + 1) * sizeof *nk);
    Value **nv = (Value **) realloc(d->u.dict.val, (size_t) (d->u.dict.n + 1) * sizeof *nv);

    if (nk == NULL || nv == NULL)
    {
        fprintf(stderr, "pkl_dump: net mesta pod slovar\n");
        exit(1);
    }
    d->u.dict.k   = nk;
    d->u.dict.val = nv;
    d->u.dict.k[d->u.dict.n]   = k;
    d->u.dict.val[d->u.dict.n] = v;
    d->u.dict.n++;
}

static Value *
dict_get(Value *d, const char *key)
{
    int i;

    if (d == NULL || d->t != VT_DICT)
    {
        return NULL;
    }
    for (i = 0; i < d->u.dict.n; ++i)
    {
        if (d->u.dict.k[i]->t == VT_STR && strcmp(d->u.dict.k[i]->u.s, key) == 0)
        {
            return d->u.dict.val[i];
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ numpy */

static void
set_shape(Arr *arr, Value *shape)
{
    int i;

    arr->ndim = 0;
    if (shape == NULL || shape->t != VT_TUPLE)
    {
        return;
    }
    for (i = 0; i < shape->u.seq.n && i < 4; ++i)
    {
        if (shape->u.seq.v[i]->t == VT_INT)
        {
            arr->shape[i] = shape->u.seq.v[i]->u.i;
            arr->ndim++;
        }
    }
}

static void
set_dtype(Arr *arr, Value *dtype)
{
    size_t n;

    if (dtype == NULL)
    {
        return;
    }
    if (dtype->t == VT_STR)
    {
        n = strlen(dtype->u.s);
    }
    else if (dtype->t == VT_OBJ && dtype->u.obj.args != NULL)
    {
        /* numpy.dtype('f8', ...) - достаём код типа из аргументов */
        int i;

        for (i = 0; i < dtype->u.obj.args->u.seq.n; ++i)
        {
            Value *a = dtype->u.obj.args->u.seq.v[i];

            if (a->t == VT_STR && a->u.s[0] != 0)
            {
                n = strlen(a->u.s);
                if (n >= sizeof arr->dtype)
                {
                    n = sizeof arr->dtype - 1;
                }
                memcpy(arr->dtype, a->u.s, n);
                arr->dtype[n] = 0;
                return;
            }
        }
        return;
    }
    else
    {
        return;
    }
    if (n >= sizeof arr->dtype)
    {
        n = sizeof arr->dtype - 1;
    }
    memcpy(arr->dtype, dtype->u.s, n);
    arr->dtype[n] = 0;
}

static Value *
make_frombuffer(Value *bytes, Value *dtype, Value *shape)
{
    Value *a = new_value(VT_ARR);
    Arr   *arr = &a->u.arr;

    set_dtype(arr, dtype);
    set_shape(arr, shape);
    register_array(a);
    if (bytes != NULL && bytes->t == VT_BYTES)
    {
        arr->nbytes = bytes->vlen;
        arr->data   = (unsigned char *) bytes->u.s;
    }
    return a;
}

static Value *
make_ndarray(Value *shape, Value *dtype)
{
    Value *a = new_value(VT_ARR);
    Arr   *arr = &a->u.arr;

    set_dtype(arr, dtype);
    set_shape(arr, shape);
    register_array(a);
    return a;
}

/* ------------------------------------------------------------------ interpreter */

static void run(VM *vm);

static Value *
call_reduce(Value *func, Value *args)
{
    const char *name = (func != NULL && func->t == VT_GLOBAL) ? func->u.s : "";

    if (strcmp(name, "numpy.core.numeric._frombuffer") == 0)
    {
        Value *b = (args != NULL && args->u.seq.n > 0) ? args->u.seq.v[0] : NULL;
        Value *d = (args != NULL && args->u.seq.n > 1) ? args->u.seq.v[1] : NULL;
        Value *s = (args != NULL && args->u.seq.n > 3) ? args->u.seq.v[3] : NULL;

        return make_frombuffer(b, d, s);
    }
    if (strcmp(name, "numpy.core.multiarray._reconstruct") == 0)
    {
        Value *s = (args != NULL && args->u.seq.n > 1) ? args->u.seq.v[1] : NULL;
        Value *d = (args != NULL && args->u.seq.n > 2) ? args->u.seq.v[2] : NULL;

        return make_ndarray(s, d);
    }

    if (getenv("PKL_REDUCE") != NULL)
    {
        fprintf(stderr, "REDUCE %s args=%d", name, (args != NULL) ? args->u.seq.n : -1);
        if (args != NULL)
        {
            int k;

            for (k = 0; k < args->u.seq.n && k < 6; ++k)
            {
                fprintf(stderr, " [%d]t=%d", k, (int) args->u.seq.v[k]->t);
            }
        }
        fprintf(stderr, "\n");
    }
    {
        Value *o = new_value(VT_OBJ);

        o->u.obj.cls   = (char *) xalloc(strlen(name) + 1);
        strcpy(o->u.obj.cls, name);
        o->u.obj.args  = args;
        o->u.obj.state = NULL;
        return o;
    }
}

static void
apply_build(Value *obj, Value *state)
{
    if (obj == NULL || state == NULL)
    {
        return;
    }
    if (obj->t == VT_ARR)
    {
        Arr *arr = &obj->u.arr;

        if (state->t == VT_TUPLE)
        {
            if (getenv("PKL_VERBOSE") != NULL && state->u.seq.n != 5)
            {
                int q;

                fprintf(stderr, "BUILD array: state n=%d", state->u.seq.n);
                for (q = 0; q < state->u.seq.n; ++q)
                {
                    fprintf(stderr, " [%d]t=%d", q, (int) state->u.seq.v[q]->t);
                }
                fprintf(stderr, "\n");
            }
            if (state->u.seq.n >= 5)
            {
            set_dtype(arr, state->u.seq.v[2]);
            set_shape(arr, state->u.seq.v[1]);
            if (state->u.seq.v[4]->t == VT_BYTES)
            {
                arr->nbytes = state->u.seq.v[4]->vlen;
                arr->data   = (unsigned char *) state->u.seq.v[4]->u.s;
            }
            else if (state->u.seq.v[4]->t == VT_LIST || state->u.seq.v[4]->t == VT_TUPLE)
            {
                /* массив объектов: элементы лежат в потоке pickle */
                arr->nelems = state->u.seq.v[4]->u.seq.n;
                arr->elems = state->u.seq.v[4]->u.seq.v;
            }
            }
        }
        return;
    }
    if (obj->t == VT_OBJ)
    {
        if (obj->u.obj.state == NULL)
        {
            obj->u.obj.state = state;
        }
        else if (obj->u.obj.state->t == VT_DICT && state->t == VT_DICT)
        {
            int i;

            for (i = 0; i < state->u.dict.n; ++i)
            {
                dict_put(obj->u.obj.state, state->u.dict.k[i], state->u.dict.val[i]);
            }
        }
        return;
    }
}

/** @brief Razobrat vложенный pickle iz baytov (massivy ob'ektov numpy). */
static Value *
parse_nested(const unsigned char *data, long long len)
{
    VM    sub;
    Value *result = NULL;

    memset(&sub, 0, sizeof sub);
    sub.p   = data;
    sub.end = data + len;
    run(&sub);
    if (sub.sp > 0)
    {
        result = sub.stack[sub.sp - 1];
    }
    free(sub.stack);
    free(sub.memo);
    return result;
}

static void
memoize(VM *vm, Value *v)
{
    if (vm->memo_len >= vm->memo_cap)
    {
        vm->memo_cap = vm->memo_cap ? vm->memo_cap * 2 : 64;
        vm->memo     = (Value **) realloc(vm->memo, (size_t) vm->memo_cap * sizeof *vm->memo);
        if (vm->memo == NULL)
        {
            fprintf(stderr, "pkl_dump: net mesta pod memo\n");
            exit(1);
        }
    }
    vm->memo[vm->memo_len++] = v;
}

static Value *
memo_get(VM *vm, unsigned long idx)
{
    if (idx < (unsigned long) vm->memo_len && vm->memo[idx] != NULL)
    {
        return vm->memo[idx];
    }
    return new_value(VT_NONE);
}

static void
run(VM *vm)
{
    const unsigned char *p = vm->p;
    int                 marks[128];
    int                 nmark = 0;

    while (p < vm->end)
    {
        long pos   = (long) (p - vm->p);
        unsigned char op = *p++;

        if (g_trace != NULL)
        {
            fprintf(g_trace, "%ld %02x\n", pos, op);
        }

        switch (op)
        {
            case 0x80: /* PROTO */
                p += 1;
                break;
            case 0x95: /* FRAME */
                p += 8;
                break;
            case 0x28: /* MARK */
                if (nmark < 128)
                {
                    marks[nmark++] = vm->sp;
                }
                break;
            case 0x2e: /* STOP */
                vm->p = p;
                return;
            case 0x4e: /* NONE */
                push(vm, new_value(VT_NONE));
                break;
            case 0x88: /* NEWTRUE */
            {
                Value *v = new_value(VT_BOOL);

                v->u.i = 1;
                push(vm, v);
                break;
            }
            case 0x89: /* NEWFALSE */
                push(vm, new_value(VT_BOOL));
                break;
            case 0x4a: /* BININT */
            {
                Value *v = new_value(VT_INT);

                v->u.i = (long long) (long) (unsigned long) rd_u32(&p);
                push(vm, v);
                break;
            }
            case 0x4b: /* BININT1 */
            {
                Value *v = new_value(VT_INT);

                v->u.i = (long long) rd_u8(&p);
                push(vm, v);
                break;
            }
            case 0x4d: /* BININT2 */
            {
                Value *v = new_value(VT_INT);

                v->u.i = (long long) (unsigned) rd_u16(&p);
                push(vm, v);
                break;
            }
            case 0x49: /* INT */
            {
                const unsigned char *s = p;

                while (p < vm->end && *p != '\n')
                {
                    p++;
                }
                {
                    Value *v = new_value(VT_INT);

                    v->u.i = strtoll((const char *) s, NULL, 10);
                    push(vm, v);
                }
                if (p < vm->end)
                {
                    p++;
                }
                break;
            }
            case 0x47: /* BINFLOAT: 8 байт, big-endian double */
            {
                Value *v = new_value(VT_FLOAT);

                v->u.f = rd_f64_be(&p);
                push(vm, v);
                break;
            }
            case 0x46: /* FLOAT: десятичная запись до перевода строки */
            {
                const unsigned char *s = p;

                while (p < vm->end && *p != '\n')
                {
                    p++;
                }
                {
                    Value *v = new_value(VT_FLOAT);

                    v->u.f = strtod((const char *) s, NULL);
                    push(vm, v);
                }
                if (p < vm->end)
                {
                    p++;
                }
                break;
            }
            case 0x8a: /* LONG1 */
            {
                unsigned int n = rd_u8(&p);
                Value       *v = new_value(VT_INT);
                long long    r = 0;
                unsigned int i;

                for (i = 0; i < n; ++i)
                {
                    r |= ((long long) p[i]) << (8 * i);
                }
                p += n;
                v->u.i = r;
                push(vm, v);
                break;
            }
            case 0x8b: /* LONG4 */
            {
                unsigned int n = (unsigned int) rd_u32(&p);
                Value       *v = new_value(VT_INT);
                long long    r = 0;
                unsigned int i;

                for (i = 0; i < n && i < 8; ++i)
                {
                    r |= ((long long) p[i]) << (8 * i);
                }
                p += n;
                v->u.i = r;
                push(vm, v);
                break;
            }
            case 0x58: /* BINUNICODE */
            {
                unsigned int n = (unsigned int) rd_u32(&p);

                push(vm, make_str((const char *) p, n));
                p += n;
                break;
            }
            case 0x8c: /* SHORT_BINUNICODE */
            {
                unsigned int n = rd_u8(&p);

                push(vm, make_str((const char *) p, n));
                p += n;
                break;
            }
            case 0x8d: /* BINUNICODE8 */
            {
                unsigned long long n = rd_u64(&p);

                push(vm, make_str((const char *) p, (size_t) n));
                p += n;
                break;
            }
            case 0x56: /* UNICODE (4-byte len, escapes) */
            {
                unsigned int n = (unsigned int) rd_u32(&p);

                push(vm, make_str((const char *) p, n));
                p += n;
                break;
            }
            case 0x42: /* BINBYTES */
            {
                unsigned int n = (unsigned int) rd_u32(&p);

                push(vm, make_bytes(p, (long long) n));
                p += n;
                break;
            }
            case 0x43: /* SHORT_BINBYTES */
            {
                unsigned int n = rd_u8(&p);

                push(vm, make_bytes(p, (long long) n));
                p += n;
                break;
            }
            case 0x8e: /* BINBYTES8 */
            {
                unsigned long long n = rd_u64(&p);

                push(vm, make_bytes(p, (long long) n));
                p += n;
                break;
            }
            case 0x96: /* BYTEARRAY8 */
            {
                unsigned long long n = rd_u64(&p);

                push(vm, make_bytes(p, (long long) n));
                p += n;
                break;
            }
            case 0x97: /* NEXT_BUFFER */
            case 0x98: /* READONLY_BUFFER */
                break;
            case 0x48: /* BYTEARRAY8 */
            {
                unsigned long long n = rd_u64(&p);

                push(vm, make_bytes(p, (long long) n));
                p += n;
                break;
            }
            case 0x29: /* EMPTY_TUPLE */
                push(vm, make_seq(VT_TUPLE, NULL, 0));
                break;
            case 0x5d: /* EMPTY_LIST */
                push(vm, make_seq(VT_LIST, NULL, 0));
                break;
            case 0x7d: /* EMPTY_DICT */
                push(vm, new_value(VT_DICT));
                break;
            case 0x8f: /* EMPTY_SET */
                push(vm, make_seq(VT_LIST, NULL, 0));
                break;
            case 0x74: /* TUPLE */
            case 0x6c: /* LIST */
            {
                VT      t = (op == 0x74) ? VT_TUPLE : VT_LIST;
                int     base = (nmark > 0) ? marks[--nmark] : 0;
                int     n = vm->sp - base;
                Value **items = (Value **) xalloc((size_t) (n > 0 ? n : 1) * sizeof *items);

                if (n > 0)
                {
                    memcpy(items, &vm->stack[base], (size_t) n * sizeof *items);
                }
                vm->sp = base;
                push(vm, make_seq(t, items, n));
                break;
            }
            case 0x64: /* DICT */
            {
                int    base = (nmark > 0) ? marks[--nmark] : 0;
                int    n = vm->sp - base;
                Value *d = new_value(VT_DICT);
                int    i;

                for (i = 0; i + 1 < n; i += 2)
                {
                    dict_put(d, vm->stack[base + i], vm->stack[base + i + 1]);
                }
                vm->sp = base;
                push(vm, d);
                break;
            }
            case 0x73: /* SETITEM */
            {
                Value *val  = pop(vm);
                Value *key  = pop(vm);
                Value *dict = pop(vm);

                if (dict != NULL && dict->t == VT_DICT)
                {
                    dict_put(dict, key, val);
                }
                push(vm, dict);
                break;
            }
            case 0x75: /* SETITEMS: словарь лежит под меткой */
            {
                int    base = (nmark > 0) ? marks[--nmark] : 0;
                int    n = vm->sp - base;
                Value *dict = (base > 0) ? vm->stack[base - 1] : pop(vm);

                if (dict != NULL && dict->t == VT_DICT)
                {
                    int i;

                    for (i = 0; i + 1 < n; i += 2)
                    {
                        dict_put(dict, vm->stack[base + i], vm->stack[base + i + 1]);
                    }
                }
                vm->sp = (base > 0) ? base - 1 : 0;
                push(vm, dict);
                break;
            }
            case 0x61: /* APPEND */
            {
                Value *item = pop(vm);
                Value *list = pop(vm);

                if (list != NULL && list->t == VT_LIST)
                {
                    Value **nv = (Value **) realloc(list->u.seq.v,
                                                    (size_t) (list->u.seq.n + 1) * sizeof *nv);

                    if (nv == NULL)
                    {
                        fprintf(stderr, "pkl_dump: net mesta pod spisok\n");
                        exit(1);
                    }
                    list->u.seq.v = nv;
                    list->u.seq.v[list->u.seq.n++] = item;
                }
                push(vm, list);
                break;
            }
            case 0x65: /* APPENDS: список лежит под меткой */
            {
                int    base = (nmark > 0) ? marks[--nmark] : 0;
                int    n = vm->sp - base;
                Value *list = (base > 0) ? vm->stack[base - 1] : pop(vm);

                if (list != NULL && list->t == VT_LIST)
                {
                    int i;

                    for (i = 0; i < n; ++i)
                    {
                        Value **nv = (Value **) realloc(list->u.seq.v,
                                                        (size_t) (list->u.seq.n + 1) * sizeof *nv);

                        if (nv == NULL)
                        {
                            fprintf(stderr, "pkl_dump: net mesta pod spisok\n");
                            exit(1);
                        }
                        list->u.seq.v = nv;
                        list->u.seq.v[list->u.seq.n++] = vm->stack[base + i];
                    }
                }
                vm->sp = (base > 0) ? base - 1 : 0;
                push(vm, list);
                break;
            }
            case 0x85: /* TUPLE1 */
            case 0x86: /* TUPLE2 */
            case 0x87: /* TUPLE3 */
            {
                int n = op - 0x85 + 1;
                Value **items = (Value **) xalloc((size_t) n * sizeof *items);
                int     i;

                for (i = n - 1; i >= 0; --i)
                {
                    items[i] = pop(vm);
                }
                push(vm, make_seq(VT_TUPLE, items, n));
                break;
            }
            case 0x63: /* GLOBAL */
            {
                const unsigned char *s = p;
                char                *mod;
                char                *name;
                size_t               len;

                while (p < vm->end && *p != '\n')
                {
                    p++;
                }
                mod = (char *) xalloc((size_t) (p - s) + 1);
                memcpy(mod, s, (size_t) (p - s));
                p++;
                s = p;
                while (p < vm->end && *p != '\n')
                {
                    p++;
                }
                len = (size_t) (p - s);
                name = (char *) xalloc(len + 2);
                memcpy(name, s, len);
                name[len]     = 0;
                name[len + 1] = 0;
                if (p < vm->end)
                {
                    p++;
                }
                {
                    Value *v = new_value(VT_GLOBAL);
                    size_t n = strlen(mod) + strlen(name) + 2;

                    v->u.s = (char *) xalloc(n);
                    snprintf(v->u.s, n, "%s.%s", mod, name);
                }
                {
                    Value *v = vm->stack[vm->sp - 1];

                    push(vm, v);
                }
                break;
            }
            case 0x93: /* STACK_GLOBAL */
            {
                Value *name = pop(vm);
                Value *mod  = pop(vm);
                Value *v    = new_value(VT_GLOBAL);
                size_t n;

                n = (mod != NULL && mod->t == VT_STR ? strlen(mod->u.s) : 0)
                    + (name != NULL && name->t == VT_STR ? strlen(name->u.s) : 0) + 2;
                v->u.s = (char *) xalloc(n);
                snprintf(v->u.s, n, "%s.%s",
                         (mod != NULL && mod->t == VT_STR) ? mod->u.s : "",
                         (name != NULL && name->t == VT_STR) ? name->u.s : "");
                push(vm, v);
                break;
            }
            case 0x52: /* REDUCE */
            {
                Value *args = pop(vm);
                Value *func = pop(vm);

                push(vm, call_reduce(func, args));
                break;
            }
            case 0x81: /* NEWOBJ */
            case 0x92: /* NEWOBJ_EX */
            {
                Value *args = pop(vm);
                Value *cls  = pop(vm);
                Value *o;

                if (op == 0x92 && vm->sp > 0)
                {
                    (void) pop(vm); /* kwargs */
                }
                o = new_value(VT_OBJ);
                o->u.obj.cls = (char *) xalloc((cls != NULL && cls->t == VT_GLOBAL)
                                               ? strlen(cls->u.s) + 1
                                               : 1);
                if (cls != NULL && cls->t == VT_GLOBAL)
                {
                    strcpy(o->u.obj.cls, cls->u.s);
                }
                o->u.obj.args  = args;
                o->u.obj.state = NULL;
                push(vm, o);
                break;
            }
            case 0x62: /* BUILD */
            {
                Value *state = pop(vm);
                Value *obj   = pop(vm);

                apply_build(obj, state);
                push(vm, obj);
                break;
            }
            case 0x69: /* INST: модуль\nимя\n, аргументы со стека */
            {
                const unsigned char *s;
                char                *mod;
                char                *name;
                size_t               len;
                int                  base = (nmark > 0) ? marks[--nmark] : 0;
                int                  n = vm->sp - base;
                Value              **items = (Value **) xalloc((size_t) (n > 0 ? n : 1)
                                                             * sizeof *items);
                Value               *o;

                if (n > 0)
                {
                    memcpy(items, &vm->stack[base], (size_t) n * sizeof *items);
                }
                vm->sp = base;

                s = p;
                while (p < vm->end && *p != '\n')
                {
                    p++;
                }
                mod = (char *) xalloc((size_t) (p - s) + 1);
                memcpy(mod, s, (size_t) (p - s));
                p++;
                s = p;
                while (p < vm->end && *p != '\n')
                {
                    p++;
                }
                len = (size_t) (p - s);
                name = (char *) xalloc(len + 1);
                memcpy(name, s, len);
                name[len] = 0;
                if (p < vm->end)
                {
                    p++;
                }

                o = new_value(VT_OBJ);
                o->u.obj.cls = (char *) xalloc(strlen(mod) + strlen(name) + 2);
                sprintf(o->u.obj.cls, "%s.%s", mod, name);
                o->u.obj.args  = make_seq(VT_TUPLE, items, n);
                o->u.obj.state = NULL;
                push(vm, o);
                break;
            }
            case 0x94: /* MEMOIZE */
                if (vm->sp > 0)
                {
                    memoize(vm, vm->stack[vm->sp - 1]);
                }
                break;
            case 0x68: /* BINGET */
            case 0x6a: /* LONG_BINGET */
            {
                unsigned long idx = (op == 0x6a) ? rd_u32(&p) : (unsigned long) rd_u8(&p);

                push(vm, memo_get(vm, idx));
                break;
            }
            case 0x70: /* BINSET */
            case 0x71: /* LONG_BINSET */
            {
                unsigned long idx = (op == 0x71) ? rd_u32(&p) : (unsigned long) rd_u8(&p);
                Value        *val = pop(vm);
                Value        *key = pop(vm);
                Value        *dict = pop(vm);

                if (dict != NULL && dict->t == VT_DICT)
                {
                    dict_put(dict, key, val);
                }
                push(vm, dict);
                break;
            }
            case 0x30: /* POP */
                (void) pop(vm);
                break;
            case 0x32: /* DUP */
                if (vm->sp > 0)
                {
                    push(vm, vm->stack[vm->sp - 1]);
                }
                break;
            case 0x31: /* POP_MARK */
                if (nmark > 0)
                {
                    vm->sp = marks[--nmark];
                }
                break;
            case 0x6f: /* OBJ */
            {
                Value *args = pop(vm);
                Value *cls  = pop(vm);
                Value *o    = new_value(VT_OBJ);

                o->u.obj.cls = (char *) xalloc((cls != NULL && cls->t == VT_GLOBAL)
                                               ? strlen(cls->u.s) + 1
                                               : 1);
                if (cls != NULL && cls->t == VT_GLOBAL)
                {
                    strcpy(o->u.obj.cls, cls->u.s);
                }
                o->u.obj.args  = args;
                o->u.obj.state = NULL;
                push(vm, o);
                break;
            }
            case 0x91: /* FROZENSET */
            {
                int base = (nmark > 0) ? marks[--nmark] : 0;
                int n = vm->sp - base;

                vm->sp = base;
                push(vm, make_seq(VT_LIST, NULL, 0));
                (void) n;
                break;
            }
            default:
                fprintf(stderr, "pkl_dump: neizvestnyi opkod 0x%02x na %ld\n", op, pos);
                vm->errors++;
                vm->p = p;
                return;
        }
    }

    vm->p = p;
}

/* ------------------------------------------------------------------ vyvod */

static void
print_value_short(FILE *out, Value *v, int depth);

static void
print_arr(FILE *out, Value *v, int depth)
{
    Arr *arr = &v->u.arr;
    int i;

    fprintf(out, "array dtype=%s ndim=%d shape=[", arr->dtype, arr->ndim);
    for (i = 0; i < arr->ndim; ++i)
    {
        fprintf(out, "%s%lld", (i > 0) ? "," : "", arr->shape[i]);
    }
    fprintf(out, "] bytes=%lld", arr->nbytes);
    if (arr->ndim == 1 && arr->nbytes > 0 && arr->data != NULL && arr->dtype[0] != 0
        && strcmp(arr->dtype, "O") != 0)
    {
        /* первые значения числового массива */
        if (strstr(arr->dtype, "f8") != NULL)
        {
            double *d = (double *) arr->data;
            long long n = arr->shape[0];

            if (n > (long long) (arr->nbytes / 8))
            {
                n = arr->nbytes / 8;
            }
            fprintf(out, " first=[");
            for (i = 0; i < (n < 4 ? n : 4); ++i)
            {
                fprintf(out, "%s%.6g", (i > 0) ? "," : "", d[i]);
            }
            fprintf(out, "]");
        }
        else if (strstr(arr->dtype, "i8") != NULL || strstr(arr->dtype, "i4") != NULL)
        {
            long long *d = (long long *) arr->data;
            long long n = arr->shape[0];

            if (n > (long long) (arr->nbytes / 8))
            {
                n = arr->nbytes / 8;
            }
            fprintf(out, " first=[");
            for (i = 0; i < (n < 4 ? n : 4); ++i)
            {
                fprintf(out, "%s%lld", (i > 0) ? "," : "", d[i]);
            }
            fprintf(out, "]");
        }
    }
    fprintf(out, "\n");
}

static void
print_value_short(FILE *out, Value *v, int depth)
{
    if (v == NULL)
    {
        fprintf(out, "(null)\n");
        return;
    }
    switch (v->t)
    {
        case VT_NONE:
            fprintf(out, "None\n");
            break;
        case VT_BOOL:
            fprintf(out, "%s\n", v->u.i ? "True" : "False");
            break;
        case VT_INT:
            fprintf(out, "%lld\n", v->u.i);
            break;
        case VT_FLOAT:
            fprintf(out, "%.10g\n", v->u.f);
            break;
        case VT_STR:
            fprintf(out, "'%s'\n", v->u.s);
            break;
        case VT_BYTES:
            fprintf(out, "bytes[%lld]\n", v->vlen);
            break;
        case VT_GLOBAL:
            fprintf(out, "GLOBAL %s\n", v->u.s);
            break;
        case VT_TUPLE:
            fprintf(out, "tuple(%d)\n", v->u.seq.n);
            break;
        case VT_LIST:
            fprintf(out, "list(%d)\n", v->u.seq.n);
            break;
        case VT_DICT:
            fprintf(out, "dict(%d)\n", v->u.dict.n);
            break;
        case VT_ARR:
            print_arr(out, v, depth);
            break;
        case VT_OBJ:
            fprintf(out, "obj %s\n", v->u.obj.cls ? v->u.obj.cls : "?");
            break;
    }
}

static void
dump(FILE *out, Value *v, int depth, int maxdepth)
{
    int i;

    if (v == NULL)
    {
        return;
    }
    if (depth > maxdepth)
    {
        return;
    }
    switch (v->t)
    {
        case VT_DICT:
            for (i = 0; i < v->u.dict.n; ++i)
            {
                fprintf(out, "%*skey: ", depth * 2, "");
                print_value_short(out, v->u.dict.k[i], depth);
                fprintf(out, "%*sval: ", depth * 2, "");
                if (v->u.dict.val[i]->t == VT_OBJ || v->u.dict.val[i]->t == VT_DICT
                    || v->u.dict.val[i]->t == VT_ARR || v->u.dict.val[i]->t == VT_LIST
                    || v->u.dict.val[i]->t == VT_TUPLE)
                {
                    dump(out, v->u.dict.val[i], depth + 1, maxdepth);
                }
                else
                {
                    print_value_short(out, v->u.dict.val[i], depth);
                }
            }
            break;
        case VT_LIST:
        case VT_TUPLE:
            for (i = 0; i < v->u.seq.n; ++i)
            {
                fprintf(out, "%*s[%d]: ", depth * 2, "", i);
                if (v->u.seq.v[i]->t == VT_OBJ || v->u.seq.v[i]->t == VT_DICT
                    || v->u.seq.v[i]->t == VT_ARR || v->u.seq.v[i]->t == VT_LIST
                    || v->u.seq.v[i]->t == VT_TUPLE)
                {
                    dump(out, v->u.seq.v[i], depth + 1, maxdepth);
                }
                else
                {
                    print_value_short(out, v->u.seq.v[i], depth);
                }
            }
            break;
        case VT_OBJ:
            fprintf(out, "%*sOBJ %s\n", depth * 2, "", v->u.obj.cls ? v->u.obj.cls : "?");
            if (v->u.obj.args != NULL && v->u.obj.args->t == VT_TUPLE
                && v->u.obj.args->u.seq.n > 0)
            {
                fprintf(out, "%*sargs:\n", (depth + 1) * 2, "");
                dump(out, v->u.obj.args, depth + 1, maxdepth);
            }
            if (v->u.obj.state != NULL)
            {
                fprintf(out, "%*sstate:\n", (depth + 1) * 2, "");
                dump(out, v->u.obj.state, depth + 1, maxdepth);
            }
            break;
        case VT_ARR:
            print_arr(out, v, depth);
            break;
        default:
            print_value_short(out, v, depth);
            break;
    }
}

/* ------------------------------------------------------------------ pandas */

/** @brief Элемент массива объектов по индексу. */
static Value *
arr_elem(Value *a, long long idx)
{
    Arr *arr;

    if (a == NULL || a->t != VT_ARR)
    {
        return NULL;
    }
    arr = &a->u.arr;
    if (arr->nelems > 0 && idx >= 0 && idx < arr->nelems)
    {
        return arr->elems[idx];
    }
    return NULL;
}

/** @brief Числовое значение элемента массива (float64 или int64). */
static int
arr_num(Value *a, long long idx, double *out)
{
    Arr *arr;

    if (a == NULL || a->t != VT_ARR)
    {
        return 0;
    }
    arr = &a->u.arr;
    if (arr->data == NULL || arr->nbytes <= 0 || arr->nbytes > (1 << 20))
    {
        return 0;
    }
    if (blob_size(arr->data) < arr->nbytes)
    {
        /* данные неизвестного происхождения - читать нельзя */
        if (getenv("PKL_VERBOSE") != NULL)
        {
            static int shown = 0;

            if (shown < 6)
            {
                shown++;
                fprintf(stderr, "arr_num: data=%p blob=%lld nbytes=%lld dtype=%s\n",
                        (void *) arr->data, blob_size(arr->data), arr->nbytes, arr->dtype);
            }
        }
        return 0;
    }
    if (strstr(arr->dtype, "f8") != NULL)
    {
        const double *d = (const double *) arr->data;
        long long       n = arr->nbytes / 8;

        if (idx < 0 || idx >= n)
        {
            return 0;
        }
        *out = d[idx];
        return 1;
    }
    if (strstr(arr->dtype, "i8") != NULL || strstr(arr->dtype, "i4") != NULL)
    {
        const long long *d = (const long long *) arr->data;
        long long        n = arr->nbytes / 8;

        if (idx < 0 || idx >= n)
        {
            return 0;
        }
        *out = (double) d[idx];
        return 1;
    }
    return 0;
}

/** @brief Имя колонки по индексу из массива объектов. */


/** @brief Достать массив значений из объекта Index (pandas). */
static Value *
index_values(Value *idx)
{
    Value *v = NULL;

    if (idx == NULL)
    {
        return NULL;
    }
    if (idx->t == VT_ARR || idx->t == VT_LIST)
    {
        return idx;
    }
    if (idx->t == VT_OBJ)
    {
        if (idx->u.obj.state != NULL)
        {
            v = dict_get(idx->u.obj.state, "_data");
            if (v == NULL)
            {
                v = dict_get(idx->u.obj.state, "data");
            }
        }
        if (v == NULL && idx->u.obj.args != NULL && idx->u.obj.args->t == VT_TUPLE)
        {
            int i;

            for (i = 0; i < idx->u.obj.args->u.seq.n && v == NULL; ++i)
            {
                Value *a = idx->u.obj.args->u.seq.v[i];

                if (a->t == VT_DICT)
                {
                    v = dict_get(a, "_data");
                    if (v == NULL)
                    {
                        v = dict_get(a, "data");
                    }
                }
            }
            if (v == NULL && idx->u.obj.args->u.seq.n > 0)
            {
                v = idx->u.obj.args->u.seq.v[0];
            }
        }
    }
    return v;
}

/** @brief Размер элемента массива по строке типа. */
static long long
arr_itemsize(const char *dtype)
{
    if (dtype == NULL || dtype[0] == 0)
    {
        return 0;
    }
    if (strstr(dtype, "f8") != NULL || strstr(dtype, "i8") != NULL
        || strstr(dtype, "u8") != NULL)
    {
        return 8;
    }
    if (strstr(dtype, "f4") != NULL || strstr(dtype, "i4") != NULL
        || strstr(dtype, "u4") != NULL)
    {
        return 4;
    }
    if (strstr(dtype, "i2") != NULL || strstr(dtype, "u2") != NULL)
    {
        return 2;
    }
    if (strstr(dtype, "i1") != NULL || strstr(dtype, "u1") != NULL)
    {
        return 1;
    }
    return 8;
}

/** @brief Число элементов в наборе значений индекса. */
static long long
index_count(Value *v)
{
    if (v == NULL)
    {
        return 0;
    }
    if (v->t == VT_LIST || v->t == VT_TUPLE)
    {
        return v->u.seq.n;
    }
    if (v->t == VT_ARR)
    {
        long long is = arr_itemsize(v->u.arr.dtype);

        if (v->u.arr.nelems > 0)
        {
            return v->u.arr.nelems;
        }
        if (v->u.arr.shape[0] > 0)
        {
            return v->u.arr.shape[0];
        }
        if (is > 0 && v->u.arr.nbytes > 0)
        {
            return v->u.arr.nbytes / is;
        }
    }
    return 0;
}

/** @brief Имя колонки по индексу. */
static const char *
index_name(Value *cols, long long idx)
{
    Value *e = NULL;

    if (cols == NULL)
    {
        return "?";
    }
    if (cols->t == VT_LIST || cols->t == VT_TUPLE)
    {
        e = (idx >= 0 && idx < cols->u.seq.n) ? cols->u.seq.v[idx] : NULL;
    }
    else
    {
        e = arr_elem(cols, idx);
    }
    if (e != NULL && e->t == VT_STR)
    {
        return e->u.s;
    }
    return "?";
}

/**
 * @brief Найти колонку по имени: вернуть блок, позицию и массив значений.
 * @return 1 — найдена, 0 — нет.
 */
static int
find_column(Value *cols, Value *blocks, const char *name, Value **out_vals, Value **out_plac,
            long long *out_pos)
{
    int bi;

    for (bi = 0; bi < (blocks != NULL ? blocks->u.seq.n : 0); ++bi)
    {
        Value *blk = blocks->u.seq.v[bi];
        Value *vals = NULL;
        Value *plac = NULL;
        long long np;
        long long j;

        if (blk->t == VT_OBJ && blk->u.obj.args != NULL && blk->u.obj.args->t == VT_TUPLE
            && blk->u.obj.args->u.seq.n >= 2)
        {
            vals = blk->u.obj.args->u.seq.v[0];
            plac = blk->u.obj.args->u.seq.v[1];
        }
        else if (blk->t == VT_TUPLE && blk->u.seq.n >= 2)
        {
            vals = blk->u.seq.v[0];
            plac = blk->u.seq.v[1];
        }
        else
        {
            continue;
        }
        if (plac == NULL || plac->t != VT_ARR)
        {
            continue;
        }
        np = index_count(plac);
        for (j = 0; j < np; ++j)
        {
            double pos = 0;
            long long ci;

            if (!arr_num(plac, j, &pos))
            {
                continue;
            }
            ci = (long long) pos;
            if (strcmp(index_name(cols, ci), name) != 0)
            {
                continue;
            }
            *out_vals = vals;
            *out_plac = plac;
            *out_pos = j;
            return 1;
        }
    }
    return 0;
}

/**
 * @brief Значение ячейки в виде текста.
 */
static void
cell_text(Value *vals, long long pos, long long row, long long nrow, char *out, size_t outsz)
{
    Value *cell = NULL;

    out[0] = 0;
    if (vals == NULL || vals->t != VT_ARR)
    {
        return;
    }
    if (vals->u.arr.nelems > 0)
    {
        cell = arr_elem(vals, pos * nrow + row);
    }
    else
    {
        /* числовой блок: значения лежат в сырых данных */
        double num = 0;

        if (arr_num(vals, pos * nrow + row, &num))
        {
            snprintf(out, outsz, "%.10g", num);
            return;
        }
    }
    if (cell != NULL && cell->t == VT_FLOAT)
    {
        snprintf(out, outsz, "%.10g", cell->u.f);
        return;
    }
    if (cell != NULL && cell->t == VT_INT)
    {
        snprintf(out, outsz, "%lld", cell->u.i);
        return;
    }
    if (cell != NULL && cell->t == VT_STR)
    {
        snprintf(out, outsz, "%s", cell->u.s);
        return;
    }
    if (cell != NULL && cell->t == VT_ARR)
    {
        double num = 0;

        if (arr_num(cell, 0, &num))
        {
            snprintf(out, outsz, "%.10g", num);
            return;
        }
    }
    if (cell != NULL && cell->t == VT_OBJ && cell->u.obj.args != NULL
        && cell->u.obj.args->t == VT_TUPLE && cell->u.obj.args->u.seq.n >= 2
        && cell->u.obj.args->u.seq.v[1]->t == VT_BYTES)
    {
        const unsigned char *bb = (const unsigned char *) cell->u.obj.args->u.seq.v[1]->u.s;
        long long nb = cell->u.obj.args->u.seq.v[1]->vlen;

        if (nb >= 8)
        {
            double raw;

            memcpy(&raw, bb, 8);
            snprintf(out, outsz, "%.10g", raw);
            return;
        }
    }
    if (cell != NULL && cell->t == VT_NONE)
    {
        out[0] = 0;
        return;
    }
    snprintf(out, outsz, "?");
}

/**
 * @brief Разобрать DataFrame: напечатать колонки и, если задана колонка, её значения.
 */
static void
describe_dataframe(Value *df, const char *want)
{
    Value *state = df->u.obj.state;
    Value *mgr   = dict_get(state, "_mgr");
    Value *blocks = NULL;
    Value *axes   = NULL;
    Value *cols   = NULL;
    long long ncol = 0;
    long long nrow = 0;
    int      bi;

    if (mgr == NULL || mgr->t != VT_OBJ)
    {
        fprintf(stderr, "describe: нет BlockManager\n");
        return;
    }
    if (getenv("PKL_VERBOSE") != NULL)
    {
        fprintf(stderr, "describe: mgr args t=%d n=%d state t=%d\n",
                (mgr->u.obj.args != NULL) ? (int) mgr->u.obj.args->t : -1,
                (mgr->u.obj.args != NULL && mgr->u.obj.args->t == VT_TUPLE)
                    ? mgr->u.obj.args->u.seq.n : -1,
                (mgr->u.obj.state != NULL) ? (int) mgr->u.obj.state->t : -1);
        if (mgr->u.obj.state != NULL && mgr->u.obj.state->t == VT_DICT)
        {
            int q;

            for (q = 0; q < mgr->u.obj.state->u.dict.n; ++q)
            {
                fprintf(stderr, "  ключ: %s\n",
                        mgr->u.obj.state->u.dict.k[q]->t == VT_STR
                            ? mgr->u.obj.state->u.dict.k[q]->u.s : "?");
            }
        }
        if (mgr->u.obj.args != NULL && mgr->u.obj.args->t == VT_TUPLE)
        {
            int q;

            for (q = 0; q < mgr->u.obj.args->u.seq.n; ++q)
            {
                fprintf(stderr, "  arg[%d] t=%d\n", q, (int) mgr->u.obj.args->u.seq.v[q]->t);
            }
        }
    }
    if (mgr->u.obj.state != NULL)
    {
        blocks = dict_get(mgr->u.obj.state, "blocks");
        axes   = dict_get(mgr->u.obj.state, "axes");
    }
    if ((blocks == NULL || axes == NULL) && mgr->u.obj.args != NULL
        && mgr->u.obj.args->t == VT_TUPLE && mgr->u.obj.args->u.seq.n >= 2)
    {
        blocks = mgr->u.obj.args->u.seq.v[0];
        axes   = mgr->u.obj.args->u.seq.v[1];
    }
    if (axes == NULL || axes->t != VT_LIST || axes->u.seq.n < 2)
    {
        fprintf(stderr, "describe: нет axes\n");
        return;
    }

    /* axes[0] - индекс колонок, axes[1] - индекс строк */
    if (getenv("PKL_VERBOSE") != NULL)
    {
        int q;

        for (q = 0; q < axes->u.seq.n; ++q)
        {
            Value *ax = axes->u.seq.v[q];

            fprintf(stderr, "axes[%d] t=%d\n", q, (int) ax->t);
            if (ax->t == VT_OBJ)
            {
                fprintf(stderr, "  cls=%s state t=%d\n", ax->u.obj.cls ? ax->u.obj.cls : "?",
                        (ax->u.obj.state != NULL) ? (int) ax->u.obj.state->t : -1);
                if (ax->u.obj.state != NULL && ax->u.obj.state->t == VT_DICT)
                {
                    int r;

                    for (r = 0; r < ax->u.obj.state->u.dict.n; ++r)
                    {
                        fprintf(stderr, "  ключ %s -> t=%d\n",
                                ax->u.obj.state->u.dict.k[r]->t == VT_STR
                                    ? ax->u.obj.state->u.dict.k[r]->u.s : "?",
                                (int) ax->u.obj.state->u.dict.val[r]->t);
                    }
                }
                if (ax->u.obj.args != NULL && ax->u.obj.args->t == VT_TUPLE)
                {
                    int r;

                    for (r = 0; r < ax->u.obj.args->u.seq.n; ++r)
                    {
                        Value *av = ax->u.obj.args->u.seq.v[r];

                        fprintf(stderr, "  arg[%d] t=%d", r, (int) av->t);
                        if (av->t == VT_GLOBAL)
                        {
                            fprintf(stderr, " GLOBAL=%s", av->u.s);
                        }
                        else if (av->t == VT_DICT)
                        {
                            int q2;

                            for (q2 = 0; q2 < av->u.dict.n; ++q2)
                            {
                                fprintf(stderr, " {%s:", av->u.dict.k[q2]->t == VT_STR
                                                      ? av->u.dict.k[q2]->u.s : "?");
                                if (av->u.dict.val[q2]->t == VT_INT)
                                {
                                    fprintf(stderr, "%lld", av->u.dict.val[q2]->u.i);
                                }
                                else if (av->u.dict.val[q2]->t == VT_NONE)
                                {
                                    fprintf(stderr, "None");
                                }
                                fprintf(stderr, "}");
                            }
                        }
                        else if (av->t == VT_ARR)
                        {
                            fprintf(stderr, " array dtype=%s bytes=%lld elems=%d shape=%lldx%lld",
                                    av->u.arr.dtype, av->u.arr.nbytes, av->u.arr.nelems,
                                    av->u.arr.shape[0], av->u.arr.shape[1]);
                        }
                        fprintf(stderr, "\n");
                    }
                }
            }
        }
    }
    cols = index_values(axes->u.seq.v[0]);
    ncol = index_count(cols);

    /* число строк: из индекса строк */
    {
        Value *v = index_values(axes->u.seq.v[1]);

        nrow = index_count(v);
        if (nrow == 0 && axes->u.seq.v[1]->t == VT_OBJ)
        {
            /* RangeIndex: start/stop/step в kwargs */
            Value *args = axes->u.seq.v[1]->u.obj.args;

            if (args != NULL && args->t == VT_TUPLE)
            {
                int i;

                for (i = 0; i < args->u.seq.n; ++i)
                {
                    Value *d = args->u.seq.v[i];
                    Value *s1;
                    Value *s2;
                    Value *s3;

                    if (d->t != VT_DICT)
                    {
                        continue;
                    }
                    s1 = dict_get(d, "start");
                    s2 = dict_get(d, "stop");
                    s3 = dict_get(d, "step");
                    if (s1 != NULL && s1->t == VT_INT && s2 != NULL && s2->t == VT_INT)
                    {
                        long long step = (s3 != NULL && s3->t == VT_INT) ? s3->u.i : 1;

                        nrow = (step > 0) ? ((s2->u.i - s1->u.i + step - 1) / step) : 0;
                    }
                }
            }
        }
    }

    fprintf(stderr, "describe: колонок %lld, строк %lld, блоков %d\n", ncol, nrow,
            (blocks != NULL) ? blocks->u.seq.n : -1);

    if (getenv("PKL_VERBOSE") != NULL && blocks != NULL)
    {
        int bi2;

        for (bi2 = 0; bi2 < blocks->u.seq.n; ++bi2)
        {
            Value *blk = blocks->u.seq.v[bi2];

            fprintf(stderr, "blk %d t=%d n=%d\n", bi2, (int) blk->t,
                    (blk->t == VT_TUPLE || blk->t == VT_LIST) ? blk->u.seq.n : -1);
            if (blk->t == VT_OBJ && blk->u.obj.args != NULL
                && blk->u.obj.args->t == VT_TUPLE)
            {
                int q;

                for (q = 0; q < blk->u.obj.args->u.seq.n; ++q)
                {
                    Value *bv = blk->u.obj.args->u.seq.v[q];

                    if (bv->t == VT_ARR)
                    {
                        fprintf(stderr, "  arg[%d] array dtype=%s bytes=%lld elems=%d shape=%lldx%lld\n",
                                q, bv->u.arr.dtype, bv->u.arr.nbytes, bv->u.arr.nelems,
                                bv->u.arr.shape[0], bv->u.arr.shape[1]);
                    }
                    else
                    {
                        fprintf(stderr, "  arg[%d] t=%d\n", q, (int) bv->t);
                    }
                }
                /* содержимое массива-размещения */
                if (blk->u.obj.args->u.seq.n >= 2)
                {
                    Value *pl = blk->u.obj.args->u.seq.v[1];
                    long long k;
                    long long m = 0;

                    if (pl->t == VT_ARR)
                    {
                        m = pl->u.arr.nbytes / 8;
                        fprintf(stderr, "  placement:");
                        for (k = 0; k < m && k < 70; ++k)
                        {
                            double d = 0;

                            if (arr_num(pl, k, &d))
                            {
                                fprintf(stderr, " %lld", (long long) d);
                            }
                        }
                        fprintf(stderr, "\n");
                    }
                }
            }
            if (blk->t == VT_TUPLE || blk->t == VT_LIST)
            {
                int q;

                for (q = 0; q < blk->u.seq.n; ++q)
                {
                    Value *bv = blk->u.seq.v[q];

                    if (bv->t == VT_ARR)
                    {
                        fprintf(stderr, "  [%d] array dtype=%s ndim=%d shape=%lldx%lld bytes=%lld elems=%d\n",
                                q, bv->u.arr.dtype, bv->u.arr.ndim, bv->u.arr.shape[0],
                                bv->u.arr.shape[1], bv->u.arr.nbytes, bv->u.arr.nelems);
                    }
                    else
                    {
                        fprintf(stderr, "  [%d] t=%d\n", q, (int) bv->t);
                    }
                }
            }
        }
    }

    if (want != NULL)
    {
        for (bi = 0; bi < (int) (blocks != NULL ? blocks->u.seq.n : 0); ++bi)
        {
            Value *blk = blocks->u.seq.v[bi];
            Value *vals = NULL;
            Value *plac = NULL;
            long long np = 0;
            long long j;

            if (blk->t == VT_OBJ && blk->u.obj.args != NULL && blk->u.obj.args->t == VT_TUPLE
                && blk->u.obj.args->u.seq.n >= 2)
            {
                vals = blk->u.obj.args->u.seq.v[0];
                plac = blk->u.obj.args->u.seq.v[1];
            }
            else if (blk->t == VT_TUPLE && blk->u.seq.n >= 2)
            {
                vals = blk->u.seq.v[0];
                plac = blk->u.seq.v[1];
            }
            else
            {
                continue;
            }
            if (plac == NULL || plac->t != VT_ARR)
            {
                continue;
            }
            np = index_count(plac);
            for (j = 0; j < np; ++j)
            {
                double pos = 0;
                long long ci;

                if (!arr_num(plac, j, &pos))
                {
                    continue;
                }
                ci = (long long) pos;
                if (getenv("PKL_VERBOSE") != NULL)
                {
                    fprintf(stderr, "search blk %d j=%lld ci=%lld name=%s want=%s\n", bi, j, ci,
                            index_name(cols, ci), want);
                }
                if (strcmp(index_name(cols, ci), want) != 0)
                {
                    continue;
                }
                fprintf(stderr, "col %s: block %d, pos %lld, dtype %s\n", want, bi, j,
                        (vals != NULL && vals->t == VT_ARR) ? vals->u.arr.dtype : "?");
                {
                    long long r;

                    for (r = 0; r < nrow; ++r)
                    {
                        Value *cell = NULL;
                        double  num = 0;

                        if (vals != NULL && vals->t == VT_ARR)
                        {
                            if (vals->u.arr.nelems > 0)
                            {
                                cell = arr_elem(vals, j * nrow + r);
                            }
                            else if (arr_num(vals, j * nrow + r, &num))
                            {
                                fprintf(stderr, "%lld\t%.10g\n", r, num);
                                continue;
                            }
                        }
                        if (cell != NULL && cell->t == VT_FLOAT)
                        {
                            fprintf(stderr, "%lld\t%.10g\n", r, cell->u.f);
                        }
                        else if (cell != NULL && cell->t == VT_INT)
                        {
                            fprintf(stderr, "%lld\t%lld\n", r, cell->u.i);
                        }
                        else if (cell != NULL && cell->t == VT_STR)
                        {
                            fprintf(stderr, "%lld\t%s\n", r, cell->u.s);
                        }
                        else if (cell != NULL && cell->t == VT_NONE)
                        {
                            fprintf(stderr, "%lld\t-\n", r);
                        }
                        else if (cell != NULL && cell->t == VT_OBJ && cell->u.obj.args != NULL
                                 && cell->u.obj.args->t == VT_TUPLE
                                 && cell->u.obj.args->u.seq.n >= 2
                                 && cell->u.obj.args->u.seq.v[1]->t == VT_BYTES)
                        {
                            /* numpy-скаляр: 8 байт значения, порядок как в памяти */
                            const unsigned char *bb =
                                (const unsigned char *) cell->u.obj.args->u.seq.v[1]->u.s;
                            long long nb = cell->u.obj.args->u.seq.v[1]->vlen;
                            double d = 0;

                            if (nb >= 8)
                            {
                                double raw;

                                memcpy(&raw, bb, 8); /* numpy кладёт значение в память как есть */
                                d = raw;
                            }
                            fprintf(stderr, "%lld\t%.10g\n", r, d);
                        }
                        else
                        {
                            fprintf(stderr, "%lld\t?\n", r);
                        }
                    }
                }
                return;
            }
        }
        fprintf(stderr, "col %s not found\n", want);
        return;
    }

    /* список колонок */
    {
        long long i;

        for (i = 0; i < ncol; ++i)
        {
            fprintf(stderr, "col %lld: %s\n", i, index_name(cols, i));
        }
    }
}

/**
 * @brief Выгрузить метки окна в CSV: start, end, label, experiment, hr, rr, spo2.
 */
static void
export_csv(Value *df)
{
    static const char *wanted[] = { "start", "end", "Experiment", "Label", "hr", "resp_rr",
                                    "spo2", "fs" };
    Value *state = df->u.obj.state;
    Value *mgr   = dict_get(state, "_mgr");
    Value *blocks = NULL;
    Value *axes   = NULL;
    Value *cols   = NULL;
    long long nrow = 0;
    long long r;
    int      w;

    if (mgr == NULL || mgr->t != VT_OBJ)
    {
        return;
    }
    if (mgr->u.obj.state != NULL)
    {
        blocks = dict_get(mgr->u.obj.state, "blocks");
        axes   = dict_get(mgr->u.obj.state, "axes");
    }
    if ((blocks == NULL || axes == NULL) && mgr->u.obj.args != NULL
        && mgr->u.obj.args->t == VT_TUPLE && mgr->u.obj.args->u.seq.n >= 2)
    {
        blocks = mgr->u.obj.args->u.seq.v[0];
        axes   = mgr->u.obj.args->u.seq.v[1];
    }
    if (axes == NULL || axes->t != VT_LIST || axes->u.seq.n < 2)
    {
        return;
    }
    cols = index_values(axes->u.seq.v[0]);

    /* строки: RangeIndex */
    {
        Value *ri = axes->u.seq.v[1];

        nrow = index_count(index_values(ri));
        if (nrow == 0 && ri->t == VT_OBJ && ri->u.obj.args != NULL
            && ri->u.obj.args->t == VT_TUPLE)
        {
            int i;

            for (i = 0; i < ri->u.obj.args->u.seq.n; ++i)
            {
                Value *d = ri->u.obj.args->u.seq.v[i];
                Value *s1;
                Value *s2;
                Value *s3;

                if (d->t != VT_DICT)
                {
                    continue;
                }
                s1 = dict_get(d, "start");
                s2 = dict_get(d, "stop");
                s3 = dict_get(d, "step");
                if (s1 != NULL && s1->t == VT_INT && s2 != NULL && s2->t == VT_INT)
                {
                    long long step = (s3 != NULL && s3->t == VT_INT) ? s3->u.i : 1;

                    nrow = (step > 0) ? ((s2->u.i - s1->u.i + step - 1) / step) : 0;
                }
            }
        }
    }

    for (r = 0; r < nrow; ++r)
    {
        printf("%s,", g_pkl_name);
        for (w = 0; w < (int) (sizeof wanted / sizeof wanted[0]); ++w)
        {
            Value *vals = NULL;
            Value *plac = NULL;
            long long pos = 0;
            char buf[256];

            if (!find_column(cols, blocks, wanted[w], &vals, &plac, &pos))
            {
                snprintf(buf, sizeof buf, "-");
            }
            else
            {
                cell_text(vals, pos, r, nrow, buf, sizeof buf);
            }
            printf("%s%s", (w > 0) ? "," : "", buf);
        }
        printf("\n");
    }
}

/* ------------------------------------------------------------------ main */

int
main(int argc, char **argv)
{
    FILE               *f;
    int                 i;
    long                size;
    unsigned char      *buf;
    VM                  vm;
    Value              *top;

    if (argc < 2)
    {
        fprintf(stderr, "usage: pkl_dump <file.pkl> [column ...]\n");
        return 1;
    }

    f = fopen(argv[1], "rb");
    if (f == NULL)
    {
        fprintf(stderr, "pkl_dump: ne mogu otkryt %s\n", argv[1]);
        return 1;
    }
    fseek(f, 0L, SEEK_END);
    size = ftell(f);
    fseek(f, 0L, SEEK_SET);
    buf = (unsigned char *) xalloc((size_t) size);
    if (fread(buf, 1, (size_t) size, f) != (size_t) size)
    {
        fprintf(stderr, "pkl_dump: ne prochital fайл\n");
        fclose(f);
        return 1;
    }
    fclose(f);

    if (getenv("PKL_TRACE") != NULL)
    {
        g_trace = fopen(getenv("PKL_TRACE"), "w");
    }
    g_buf_start = buf;
    g_buf_end   = buf + size;
    memset(&vm, 0, sizeof vm);
    vm.p   = buf;
    vm.end = buf + size;
    run(&vm);

    if (vm.sp <= 0)
    {
        fprintf(stderr, "pkl_dump: pickle ne razobran (oshibok: %d)\n", vm.errors);
        return 1;
    }
    top = vm.stack[vm.sp - 1];

    fprintf(stderr, "pkl_dump: %s, %ld байт, ошибок %d, в стеке %d\n", argv[1], size, vm.errors,
            vm.sp);
    for (i = 0; i < vm.sp; ++i)
    {
        fprintf(stderr, "  стек[%d]: ", i);
        print_value_short(stderr, vm.stack[i], 0);
    }
    if (getenv("PKL_DUMP") != NULL) { dump(stdout, vm.stack[0], 0, 4); }
    if (getenv("PKL_CSV") != NULL)
    {
        {
            const char *base = strrchr(argv[1], '/');
            const char *base2 = strrchr(argv[1], '\\');

            if (base2 != NULL && (base == NULL || base2 > base))
            {
                base = base2;
            }
            snprintf(g_pkl_name, sizeof g_pkl_name, "%s", (base != NULL) ? base + 1 : argv[1]);
        }
        export_csv(vm.stack[0]);
        return 0;
    }
    if (getenv("PKL_COLS") != NULL)
    {
        static char colbuf[256];
        const char *src = getenv("PKL_COL");
        size_t      len = 0;

        if (src != NULL)
        {
            while (src[len] != 0 && len < sizeof colbuf - 1)
            {
                colbuf[len] = src[len];
                ++len;
            }
            while (len > 0 && (colbuf[len - 1] == ' ' || colbuf[len - 1] == '\t'
                               || colbuf[len - 1] == '\r' || colbuf[len - 1] == '\n'))
            {
                --len;
            }
            colbuf[len] = 0;
            describe_dataframe(vm.stack[0], colbuf);
        }
    }
    fprintf(stderr, "arrays: %d\n", g_narrays);
    for (i = 0; i < g_narrays; ++i)
    {
        Arr *ar = &g_arrays[i]->u.arr;
        fprintf(stderr, "  [%d] dtype=%s ndim=%d shape=[%lld,%lld] bytes=%lld data=%s elems=%d\n", i, ar->dtype,
                ar->ndim, ar->shape[0], ar->shape[1], ar->nbytes,
                (ar->data == NULL) ? "null" : "ok", ar->nelems);
    }
    return 0;
}
