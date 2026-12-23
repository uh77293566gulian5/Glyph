#define _POSIX_C_SOURCE 200809L

#include "internal.h"

#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CALL_DEPTH 512u
#define MAX_IOTA 1000000.0
#define MAX_LOOP_ITERATIONS 10000000u

/* ------------------------------------------------------------------------- */
/* Interpreter state and garbage-collected objects                            */
/* ------------------------------------------------------------------------- */

GcArray *gc_empty(GlyphInterp *interp)
{
    if (!interp->empty_array) {
        GcArray *empty = gc_new(interp, OBJ_ARRAY, sizeof(*empty));
        empty->header.immortal = 1;
        empty->items = NULL;
        empty->len = 0;
        interp->empty_array = empty;
    }
    return interp->empty_array;
}

void *gc_new(GlyphInterp *interp, ObjKind kind, size_t size)
{
    GcObj *object = calloc(1, size);
    if (!object) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    object->kind = kind;
    object->next = interp->objects;
    interp->objects = object;
    return object;
}

GcString *gc_string(GlyphInterp *interp, const char *data, size_t len)
{
    GcString *string = gc_new(interp, OBJ_STRING, sizeof(*string));
    string->data = malloc(len + 1);
    if (!string->data) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    if (len)
        memcpy(string->data, data, len);
    string->data[len] = '\0';
    string->len = len;
    return string;
}

GcArray *gc_array(GlyphInterp *interp, size_t len)
{
    if (len == 0)
        return gc_empty(interp);
    GcArray *array = gc_new(interp, OBJ_ARRAY, sizeof(*array));
    array->items = calloc(len, sizeof(Value));
    if (!array->items) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    array->len = len;
    return array;
}

GcArray *gc_array_take(GlyphInterp *interp, Value *items, size_t len)
{
    if (len == 0) {
        free(items);
        return gc_empty(interp);
    }
    GcArray *array = gc_new(interp, OBJ_ARRAY, sizeof(*array));
    array->items = items;
    array->len = len;
    return array;
}

GcFunction *gc_function(GlyphInterp *interp)
{
    return gc_new(interp, OBJ_FUNCTION, sizeof(GcFunction));
}

GcEnv *gc_env(GlyphInterp *interp, GcEnv *parent)
{
    GcEnv *env = gc_new(interp, OBJ_ENV, sizeof(*env));
    env->parent = parent;
    return env;
}

static void gc_free_object(GcObj *object)
{
    switch (object->kind) {
    case OBJ_STRING:
        free(((GcString *)object)->data);
        break;
    case OBJ_ARRAY:
        free(((GcArray *)object)->items);
        break;
    case OBJ_FUNCTION: {
        GcFunction *function = (GcFunction *)object;
        for (size_t i = 0; i < function->nparams; i++)
            free(function->params[i]);
        free(function->params);
        break;
    }
    case OBJ_ENV: {
        GcEnv *env = (GcEnv *)object;
        Binding *binding = env->bindings;
        while (binding) {
            Binding *next = binding->next;
            free(binding->name);
            free(binding);
            binding = next;
        }
        break;
    }
    }
    free(object);
}

GlyphInterp *glyph_interp_new(void)
{
    glyph_prepare_locale();
    GlyphInterp *interp = calloc(1, sizeof(*interp));
    if (!interp) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    buf_init(&interp->output);
    interp->env = gc_env(interp, NULL);
    gc_empty(interp);
    return interp;
}

void glyph_interp_free(GlyphInterp *interp)
{
    if (!interp)
        return;
    GcObj *object = interp->objects;
    while (object) {
        GcObj *next = object->next;
        gc_free_object(object);
        object = next;
    }
    ArenaBlock *block = interp->arena;
    while (block) {
        ArenaBlock *next = block->next;
        free(block);
        block = next;
    }
    buf_free(&interp->output);
    free(interp->echo);
    free(interp->error.msg);
    free(interp);
}

/* ------------------------------------------------------------------------- */
/* Mark-and-sweep GC                                                          */
/* ------------------------------------------------------------------------- */

static void mark_object(GcObj *object);

static void mark_value(Value value)
{
    switch (value.kind) {
    case V_STR: mark_object((GcObj *)value.as.string); break;
    case V_ARRAY: mark_object((GcObj *)value.as.array); break;
    case V_FUNC: mark_object((GcObj *)value.as.function); break;
    case V_NUM: break;
    }
}

static void mark_object(GcObj *object)
{
    if (!object || object->marked)
        return;
    object->marked = 1;
    switch (object->kind) {
    case OBJ_STRING:
        break;
    case OBJ_ARRAY: {
        GcArray *array = (GcArray *)object;
        for (size_t i = 0; i < array->len; i++)
            mark_value(array->items[i]);
        break;
    }
    case OBJ_FUNCTION:
        mark_object((GcObj *)((GcFunction *)object)->env);
        break;
    case OBJ_ENV: {
        GcEnv *env = (GcEnv *)object;
        mark_object((GcObj *)env->parent);
        for (Binding *b = env->bindings; b; b = b->next)
            mark_value(b->value);
        break;
    }
    }
}

void gc_collect(GlyphInterp *interp)
{
    mark_object((GcObj *)interp->env);
    mark_object((GcObj *)interp->empty_array);
    GcObj **link = &interp->objects;
    while (*link) {
        GcObj *object = *link;
        if (object->immortal || object->marked) {
            object->marked = 0;
            link = &object->next;
        } else {
            *link = object->next;
            gc_free_object(object);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Environments                                                               */
/* ------------------------------------------------------------------------- */

int env_lookup(GcEnv *env, const char *name, Value *out)
{
    for (GcEnv *scope = env; scope; scope = scope->parent) {
        for (Binding *binding = scope->bindings; binding;
             binding = binding->next) {
            if (strcmp(binding->name, name) == 0) {
                *out = binding->value;
                return 1;
            }
        }
    }
    return 0;
}

void env_set(GlyphInterp *interp, GcEnv *env, const char *name, Value value)
{
    (void)interp;
    for (Binding *binding = env->bindings; binding; binding = binding->next) {
        if (strcmp(binding->name, name) == 0) {
            binding->value = value;
            return;
        }
    }
    Binding *binding = malloc(sizeof(*binding));
    if (!binding) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    binding->name = malloc(strlen(name) + 1);
    if (!binding->name) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    strcpy(binding->name, name);
    binding->value = value;
    binding->next = env->bindings;
    env->bindings = binding;
}

/* ------------------------------------------------------------------------- */
/* Formatting and names                                                       */
/* ------------------------------------------------------------------------- */

const char *value_type_name(Value value)
{
    switch (value.kind) {
    case V_NUM: return "number";
    case V_STR: return "string";
    case V_ARRAY: return "array";
    case V_FUNC: return "function";
    }
    return "value";
}

const char *bin_symbol(BinOp op)
{
    switch (op) {
    case B_ADD: return "+";
    case B_SUB: return "-";
    case B_MUL: return "*";
    case B_DIV: return "/";
    case B_MOD: return "%";
    case B_POW: return "**";
    case B_EQ: return "=";
    case B_NE: return "<>";
    case B_LT: return "<";
    case B_GT: return ">";
    case B_LE: return "<=";
    case B_GE: return ">=";
    case B_CAT: return ",";
    case B_INDEX: return "@";
    case B_MAX: return "최대/";
    case B_MIN: return "최소/";
    }
    return "?";
}

static const char *reduce_symbol(ReduceOp op)
{
    switch (op) {
    case R_ADD: return "+/";
    case R_MUL: return "*/";
    case R_MAX: return "최대/";
    case R_MIN: return "최소/";
    }
    return "?";
}

static BinOp reduce_binop(ReduceOp op)
{
    switch (op) {
    case R_ADD: return B_ADD;
    case R_MUL: return B_MUL;
    case R_MAX: return B_MAX;
    case R_MIN: return B_MIN;
    }
    return B_ADD;
}

void format_value(GlyphBuf *out, Value value)
{
    switch (value.kind) {
    case V_NUM:
        format_number(out, value.as.num);
        break;
    case V_STR: {
        GcString *string = value.as.string;
        buf_putc(out, '"');
        for (size_t i = 0; i < string->len; i++) {
            char c = string->data[i];
            switch (c) {
            case '\\': buf_puts(out, "\\\\"); break;
            case '"': buf_puts(out, "\\\""); break;
            case '\n': buf_puts(out, "\\n"); break;
            case '\t': buf_puts(out, "\\t"); break;
            case '\r': buf_puts(out, "\\r"); break;
            case '\0': buf_puts(out, "\\0"); break;
            default: buf_putc(out, c); break;
            }
        }
        buf_putc(out, '"');
        break;
    }
    case V_ARRAY: {
        GcArray *array = value.as.array;
        buf_putc(out, '[');
        for (size_t i = 0; i < array->len; i++) {
            if (i)
                buf_putc(out, ' ');
            format_value(out, array->items[i]);
        }
        buf_putc(out, ']');
        break;
    }
    case V_FUNC:
        buf_puts(out, "<function>");
        break;
    }
}

void glyph_runtime_error(GlyphInterp *interp, unsigned long line,
                         const char *fmt, ...)
{
    if (interp->error.msg)
        return;
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) {
        va_end(ap);
        return;
    }
    char *message = malloc((size_t)n + 1);
    if (!message) {
        va_end(ap);
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    vsnprintf(message, (size_t)n + 1, fmt, ap);
    va_end(ap);
    interp->error.line = line;
    interp->error.msg = message;
}

/* ------------------------------------------------------------------------- */
/* Value operations                                                           */
/* ------------------------------------------------------------------------- */

static Value num_value(double number)
{
    Value value;
    value.kind = V_NUM;
    value.as.num = number;
    return value;
}

static Value array_value(GcArray *array)
{
    Value value;
    value.kind = V_ARRAY;
    value.as.array = array;
    return value;
}

static Value string_value(GcString *string)
{
    Value value;
    value.kind = V_STR;
    value.as.string = string;
    return value;
}

static Value function_value(GcFunction *function)
{
    Value value;
    value.kind = V_FUNC;
    value.as.function = function;
    return value;
}

static int truthy(GlyphInterp *interp, Value value, unsigned long line,
                  int *out)
{
    if (value.kind != V_NUM) {
        glyph_runtime_error(interp, line, "condition must be a scalar, got %s",
                            value_type_name(value));
        return 0;
    }
    *out = value.as.num != 0.0;
    return 1;
}

static int values_equal(Value a, Value b)
{
    if (a.kind != b.kind)
        return 0;
    switch (a.kind) {
    case V_NUM:
        return a.as.num == b.as.num;
    case V_STR: {
        GcString *x = a.as.string, *y = b.as.string;
        return x->len == y->len && memcmp(x->data, y->data, x->len) == 0;
    }
    case V_ARRAY: {
        GcArray *x = a.as.array, *y = b.as.array;
        if (x->len != y->len)
            return 0;
        for (size_t i = 0; i < x->len; i++) {
            if (!values_equal(x->items[i], y->items[i]))
                return 0;
        }
        return 1;
    }
    case V_FUNC:
        return 0;
    }
    return 0;
}

static int numeric_pair(GlyphInterp *interp, Value a, Value b, BinOp op,
                        unsigned long line, double *x, double *y)
{
    if (a.kind != V_NUM || b.kind != V_NUM) {
        glyph_runtime_error(interp, line,
                            "'%s' expects numbers, got %s and %s",
                            bin_symbol(op), value_type_name(a),
                            value_type_name(b));
        return 0;
    }
    *x = a.as.num;
    *y = b.as.num;
    return 1;
}

static int scalar_binary(GlyphInterp *interp, BinOp op, Value a, Value b,
                         unsigned long line, Value *out)
{
    if (op == B_EQ || op == B_NE) {
        int equal = values_equal(a, b);
        *out = num_value(op == B_EQ ? (double)equal : (double)!equal);
        return 1;
    }
    if (op == B_LT || op == B_GT || op == B_LE || op == B_GE) {
        int order = 0;
        int unordered = 0;
        if (a.kind == V_NUM && b.kind == V_NUM) {
            double x = a.as.num, y = b.as.num;
            if (x != x || y != y) {
                unordered = 1;
            } else if (x < y) {
                order = -1;
            } else if (x > y) {
                order = 1;
            }
        } else if (a.kind == V_STR && b.kind == V_STR) {
            GcString *x = a.as.string, *y = b.as.string;
            size_t common = x->len < y->len ? x->len : y->len;
            int cmp = memcmp(x->data, y->data, common);
            if (cmp == 0)
                cmp = x->len < y->len ? -1 : (x->len > y->len ? 1 : 0);
            order = cmp < 0 ? -1 : (cmp > 0 ? 1 : 0);
        } else {
            glyph_runtime_error(interp, line,
                                "'%s' expects two numbers or two strings, got %s and %s",
                                bin_symbol(op), value_type_name(a),
                                value_type_name(b));
            return 0;
        }
        int truth = 0;
        if (!unordered) {
            switch (op) {
            case B_LT: truth = order < 0; break;
            case B_GT: truth = order > 0; break;
            case B_LE: truth = order <= 0; break;
            case B_GE: truth = order >= 0; break;
            default: break;
            }
        }
        *out = num_value(truth ? 1.0 : 0.0);
        return 1;
    }
    if (op == B_MAX || op == B_MIN) {
        double x, y;
        if (!numeric_pair(interp, a, b, op, line, &x, &y))
            return 0;
        double result;
        if (op == B_MAX)
            result = x >= y ? x : y;
        else
            result = x <= y ? x : y;
        *out = num_value(result);
        return 1;
    }

    double x, y;
    if (!numeric_pair(interp, a, b, op, line, &x, &y))
        return 0;
    double result;
    switch (op) {
    case B_ADD: result = x + y; break;
    case B_SUB: result = x - y; break;
    case B_MUL: result = x * y; break;
    case B_DIV:
        if (y == 0.0) {
            glyph_runtime_error(interp, line, "division by zero");
            return 0;
        }
        result = x / y;
        break;
    case B_MOD:
        if (y == 0.0) {
            glyph_runtime_error(interp, line, "modulo by zero");
            return 0;
        }
        result = fmod(x, y);
        break;
    case B_POW:
        result = pow(x, y);
        break;
    default:
        glyph_runtime_error(interp, line, "unsupported operator");
        return 0;
    }
    *out = num_value(result);
    return 1;
}

static int elementwise(GlyphInterp *interp, BinOp op, Value a, Value b,
                       unsigned long line, Value *out);

static int elementwise_array_scalar(GlyphInterp *interp, BinOp op,
                                    GcArray *array, Value scalar, int scalar_left,
                                    unsigned long line, Value *out)
{
    GcArray *result = gc_array(interp, array->len);
    for (size_t i = 0; i < array->len; i++) {
        Value item;
        int ok = scalar_left
                     ? elementwise(interp, op, scalar, array->items[i], line,
                                   &item)
                     : elementwise(interp, op, array->items[i], scalar, line,
                                   &item);
        if (!ok)
            return 0;
        result->items[i] = item;
    }
    *out = array_value(result);
    return 1;
}

static int elementwise(GlyphInterp *interp, BinOp op, Value a, Value b,
                       unsigned long line, Value *out)
{
    if (a.kind == V_ARRAY && b.kind == V_ARRAY) {
        GcArray *x = a.as.array, *y = b.as.array;
        if (x->len != y->len) {
            glyph_runtime_error(interp, line,
                                "length mismatch in '%s': %zu vs %zu",
                                bin_symbol(op), x->len, y->len);
            return 0;
        }
        GcArray *result = gc_array(interp, x->len);
        for (size_t i = 0; i < x->len; i++) {
            if (!elementwise(interp, op, x->items[i], y->items[i], line,
                             &result->items[i]))
                return 0;
        }
        *out = array_value(result);
        return 1;
    }
    if (a.kind == V_ARRAY)
        return elementwise_array_scalar(interp, op, a.as.array, b, 0, line,
                                        out);
    if (b.kind == V_ARRAY)
        return elementwise_array_scalar(interp, op, b.as.array, a, 1, line,
                                        out);
    return scalar_binary(interp, op, a, b, line, out);
}

static int concatenate(GlyphInterp *interp, Value a, Value b, Value *out)
{
    if (a.kind == V_ARRAY && b.kind == V_ARRAY) {
        GcArray *x = a.as.array, *y = b.as.array;
        size_t total = x->len + y->len;
        if (total == 0) {
            *out = array_value(gc_empty(interp));
            return 1;
        }
        GcArray *result = gc_array(interp, total);
        if (x->len)
            memcpy(result->items, x->items, x->len * sizeof(Value));
        if (y->len)
            memcpy(result->items + x->len, y->items, y->len * sizeof(Value));
        *out = array_value(result);
        return 1;
    }
    if (a.kind == V_ARRAY) {
        GcArray *x = a.as.array;
        GcArray *result = gc_array(interp, x->len + 1);
        if (x->len)
            memcpy(result->items, x->items, x->len * sizeof(Value));
        result->items[x->len] = b;
        *out = array_value(result);
        return 1;
    }
    if (b.kind == V_ARRAY) {
        GcArray *y = b.as.array;
        GcArray *result = gc_array(interp, y->len + 1);
        result->items[0] = a;
        if (y->len)
            memcpy(result->items + 1, y->items, y->len * sizeof(Value));
        *out = array_value(result);
        return 1;
    }
    GcArray *result = gc_array(interp, 2);
    result->items[0] = a;
    result->items[1] = b;
    *out = array_value(result);
    return 1;
}

static int reduce_items(GlyphInterp *interp, ReduceOp op, const Value *items,
                        size_t len, unsigned long line, Value *out)
{
    if (len == 0) {
        if (op == R_ADD) {
            *out = num_value(0.0);
            return 1;
        }
        if (op == R_MUL) {
            *out = num_value(1.0);
            return 1;
        }
        glyph_runtime_error(interp, line, "%s of an empty array is undefined",
                            reduce_symbol(op));
        return 0;
    }
    Value accumulator = items[0];
    BinOp bin = reduce_binop(op);
    for (size_t i = 1; i < len; i++) {
        if (!elementwise(interp, bin, accumulator, items[i], line,
                         &accumulator))
            return 0;
    }
    *out = accumulator;
    return 1;
}

static int scan_add(GlyphInterp *interp, Value value, unsigned long line,
                    Value *out)
{
    if (value.kind != V_ARRAY) {
        *out = value;
        return 1;
    }
    GcArray *source = value.as.array;
    if (source->len == 0) {
        *out = array_value(gc_empty(interp));
        return 1;
    }
    GcArray *result = gc_array(interp, source->len);
    Value accumulator = source->items[0];
    result->items[0] = accumulator;
    for (size_t i = 1; i < source->len; i++) {
        if (!elementwise(interp, B_ADD, accumulator, source->items[i], line,
                         &accumulator))
            return 0;
        result->items[i] = accumulator;
    }
    *out = array_value(result);
    return 1;
}

static int index_scalar(GlyphInterp *interp, Value target, double n,
                        unsigned long line, Value *out)
{
    if (!isfinite(n) || trunc(n) != n) {
        GlyphBuf buf;
        buf_init(&buf);
        format_number(&buf, n);
        glyph_runtime_error(interp, line, "index must be an integer, got %s",
                            buf.data);
        buf_free(&buf);
        return 0;
    }
    if (target.kind != V_ARRAY) {
        glyph_runtime_error(interp, line,
                            "cannot index a scalar with '@'; expected an array, got %s",
                            value_type_name(target));
        return 0;
    }
    GcArray *array = target.as.array;
    if (n < 0.0 || n >= (double)array->len) {
        GlyphBuf buf;
        buf_init(&buf);
        format_number(&buf, n);
        glyph_runtime_error(interp, line,
                            "index out of bounds: %s (length %zu)",
                            buf.data, array->len);
        buf_free(&buf);
        return 0;
    }
    *out = array->items[(size_t)n];
    return 1;
}

static int index_value(GlyphInterp *interp, Value target, Value index,
                       unsigned long line, Value *out)
{
    if (index.kind == V_NUM)
        return index_scalar(interp, target, index.as.num, line, out);
    if (index.kind == V_ARRAY) {
        Value current = target;
        GcArray *indices = index.as.array;
        for (size_t i = 0; i < indices->len; i++) {
            Value item = indices->items[i];
            if (item.kind != V_NUM) {
                glyph_runtime_error(interp, line,
                                    "index array must contain only numbers, got %s",
                                    value_type_name(item));
                return 0;
            }
            if (!index_scalar(interp, current, item.as.num, line, &current))
                return 0;
        }
        *out = current;
        return 1;
    }
    glyph_runtime_error(interp, line,
                        "index must be a number or an array of numbers, got %s",
                        value_type_name(index));
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Unary operations                                                           */
/* ------------------------------------------------------------------------- */

typedef enum MapOp {
    M_NEG,
    M_ABS,
    M_SQRT,
    M_FLOOR,
    M_CEIL,
    M_NOT
} MapOp;

static const char *map_label(MapOp op)
{
    switch (op) {
    case M_NEG: return "negation";
    case M_ABS: return "abs";
    case M_SQRT: return "sqrt";
    case M_FLOOR: return "floor";
    case M_CEIL: return "ceil";
    case M_NOT: return "not";
    }
    return "operation";
}

static int map_numbers(GlyphInterp *interp, Value value, MapOp op,
                       unsigned long line, Value *out)
{
    if (value.kind == V_NUM) {
        double n = value.as.num;
        double result;
        switch (op) {
        case M_NEG: result = -n; break;
        case M_ABS: result = fabs(n); break;
        case M_FLOOR: result = floor(n); break;
        case M_CEIL: result = ceil(n); break;
        case M_NOT: result = n == 0.0 ? 1.0 : 0.0; break;
        case M_SQRT:
            if (n < 0.0) {
                GlyphBuf buf;
                buf_init(&buf);
                format_number(&buf, n);
                glyph_runtime_error(interp, line,
                                    "sqrt of a negative number (%s)",
                                    buf.data);
                buf_free(&buf);
                return 0;
            }
            result = sqrt(n);
            break;
        default:
            result = n;
            break;
        }
        *out = num_value(result);
        return 1;
    }
    if (value.kind == V_ARRAY) {
        GcArray *source = value.as.array;
        GcArray *result = gc_array(interp, source->len);
        for (size_t i = 0; i < source->len; i++) {
            if (!map_numbers(interp, source->items[i], op, line,
                             &result->items[i]))
                return 0;
        }
        *out = array_value(result);
        return 1;
    }
    glyph_runtime_error(interp, line, "%s expects numbers, got %s",
                        map_label(op), value_type_name(value));
    return 0;
}

typedef struct ShapeVec {
    double *items;
    size_t len;
    size_t cap;
} ShapeVec;

static void shape_push(ShapeVec *vec, double item)
{
    if (vec->len == vec->cap) {
        size_t cap = vec->cap ? vec->cap * 2 : 8;
        double *items = realloc(vec->items, cap * sizeof(*items));
        if (!items) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        vec->items = items;
        vec->cap = cap;
    }
    vec->items[vec->len++] = item;
}

static void collect_shape(Value value, ShapeVec *shape)
{
    if (value.kind != V_ARRAY)
        return;
    GcArray *array = value.as.array;
    shape_push(shape, (double)array->len);
    if (array->len)
        collect_shape(array->items[0], shape);
}

static int read_text_file(GlyphInterp *interp, Value value,
                          unsigned long line, Value *out)
{
    if (value.kind != V_STR) {
        glyph_runtime_error(interp, line,
                            "읽기 expects a string path, got %s",
                            value_type_name(value));
        return 0;
    }
    GcString *path = value.as.string;
    if (memchr(path->data, '\0', path->len)) {
        glyph_runtime_error(interp, line,
                            "cannot read file '%.*s': Invalid argument",
                            (int)path->len, path->data);
        return 0;
    }
    FILE *file = fopen(path->data, "rb");
    if (!file) {
        int saved = errno;
        glyph_runtime_error(interp, line,
                            "cannot read file '%.*s': %s (os error %d)",
                            (int)path->len, path->data, strerror(saved), saved);
        return 0;
    }
    GlyphBuf data;
    buf_init(&data);
    unsigned char chunk[8192];
    for (;;) {
        size_t got = fread(chunk, 1, sizeof(chunk), file);
        if (got)
            buf_append(&data, (const char *)chunk, got);
        if (got < sizeof(chunk)) {
            if (ferror(file)) {
                int saved = errno ? errno : EIO;
                fclose(file);
                glyph_runtime_error(interp, line,
                                    "cannot read file '%.*s': %s (os error %d)",
                                    (int)path->len, path->data,
                                    strerror(saved), saved);
                buf_free(&data);
                return 0;
            }
            break;
        }
    }
    fclose(file);
    if (!glyph_utf8_valid(data.data ? data.data : "", data.len)) {
        glyph_runtime_error(interp, line,
                            "cannot read file '%.*s': stream did not contain valid UTF-8",
                            (int)path->len, path->data);
        buf_free(&data);
        return 0;
    }
    GcString *string = gc_string(interp, data.data ? data.data : "", data.len);
    buf_free(&data);
    *out = string_value(string);
    return 1;
}

static int eval_unary(GlyphInterp *interp, UnaryOp op, Value value,
                      unsigned long line, Value *out)
{
    switch (op) {
    case U_IOTA:
        if (value.kind != V_NUM) {
            glyph_runtime_error(interp, line,
                                "iota expects a scalar integer, got %s",
                                value_type_name(value));
            return 0;
        } else {
            double n = value.as.num;
            if (!isfinite(n) || trunc(n) != n || n < 0.0) {
                GlyphBuf buf;
                buf_init(&buf);
                format_number(&buf, n);
                glyph_runtime_error(interp, line,
                                    "iota expects a non-negative integer, got %s",
                                    buf.data);
                buf_free(&buf);
                return 0;
            }
            if (n > MAX_IOTA) {
                glyph_runtime_error(interp, line,
                                    "iota size too large (maximum 1000000)");
                return 0;
            }
            size_t len = (size_t)n;
            GcArray *array = gc_array(interp, len);
            for (size_t i = 0; i < len; i++)
                array->items[i] = num_value((double)i);
            *out = array_value(array);
            return 1;
        }
    case U_SHAPE: {
        ShapeVec shape = {0};
        collect_shape(value, &shape);
        GcArray *array = gc_array(interp, shape.len);
        for (size_t i = 0; i < shape.len; i++)
            array->items[i] = num_value(shape.items[i]);
        free(shape.items);
        *out = array_value(array);
        return 1;
    }
    case U_REVERSE:
        if (value.kind != V_ARRAY) {
            *out = value;
            return 1;
        } else {
            GcArray *source = value.as.array;
            GcArray *result = gc_array(interp, source->len);
            for (size_t i = 0; i < source->len; i++)
                result->items[i] = source->items[source->len - 1 - i];
            *out = array_value(result);
            return 1;
        }
    case U_COUNT:
        *out = num_value(value.kind == V_ARRAY
                             ? (double)value.as.array->len : 1.0);
        return 1;
    case U_SUM:
        if (value.kind != V_ARRAY) {
            glyph_runtime_error(interp, line, "sum expects an array, got %s",
                                value_type_name(value));
            return 0;
        }
        return reduce_items(interp, R_ADD, value.as.array->items,
                            value.as.array->len, line, out);
    case U_ABS: return map_numbers(interp, value, M_ABS, line, out);
    case U_SQRT: return map_numbers(interp, value, M_SQRT, line, out);
    case U_FLOOR: return map_numbers(interp, value, M_FLOOR, line, out);
    case U_CEIL: return map_numbers(interp, value, M_CEIL, line, out);
    case U_NOT: return map_numbers(interp, value, M_NOT, line, out);
    case U_READ: return read_text_file(interp, value, line, out);
    }
    glyph_runtime_error(interp, line, "unsupported unary verb");
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Functions and evaluation                                                   */
/* ------------------------------------------------------------------------- */

typedef struct Flow {
    int returned;
    Value value;
    unsigned long line;
} Flow;

static Value empty_value(GlyphInterp *interp)
{
    return array_value(gc_empty(interp));
}

static int eval_expr(GlyphInterp *interp, Expr *expr, Value *out);
static int exec_stmt(GlyphInterp *interp, Stmt *stmt, Flow *out);
static int exec_block(GlyphInterp *interp, Stmt **statements, size_t count,
                      Flow *out);

static int call_with(GlyphInterp *interp, GcFunction *function,
                     Value *arguments, unsigned long line, Value *out)
{
    if (interp->call_depth >= MAX_CALL_DEPTH) {
        glyph_runtime_error(
            interp, line,
            "call depth limit exceeded (%u); possible runaway recursion",
            MAX_CALL_DEPTH);
        return 0;
    }
    interp->call_depth++;
    GcEnv *child = gc_env(interp, function->env);
    for (size_t i = 0; i < function->nparams; i++)
        env_set(interp, child, function->params[i], arguments[i]);

    GcEnv *saved = interp->env;
    interp->env = child;
    Value result;
    int ok;
    if (function->has_block) {
        Flow flow;
        ok = exec_block(interp, function->body.block.items,
                        function->body.block.len, &flow);
        result = flow.value;
    } else {
        ok = eval_expr(interp, function->body.expression, &result);
    }
    interp->env = saved;
    interp->call_depth--;
    if (ok)
        *out = result;
    return ok;
}

static int call_function(GlyphInterp *interp, GcFunction *function,
                         Value argument, unsigned long line, Value *out)
{
    /* A one-parameter function is pervasive: arrays map over every leaf. */
    if (function->nparams == 1) {
        if (argument.kind == V_ARRAY) {
            GcArray *source = argument.as.array;
            GcArray *result = gc_array(interp, source->len);
            for (size_t i = 0; i < source->len; i++) {
                if (!call_function(interp, function, source->items[i], line,
                                   &result->items[i]))
                    return 0;
            }
            *out = array_value(result);
            return 1;
        }
        return call_with(interp, function, &argument, line, out);
    }

    if (argument.kind != V_ARRAY) {
        glyph_runtime_error(
            interp, line,
            "function expects an array of %zu arguments, got %s",
            function->nparams, value_type_name(argument));
        return 0;
    }
    GcArray *args = argument.as.array;
    if (args->len != function->nparams) {
        glyph_runtime_error(interp, line,
                            "function expects %zu arguments, got %zu",
                            function->nparams, args->len);
        return 0;
    }
    return call_with(interp, function, args->items, line, out);
}

static int make_function_from_expr(GlyphInterp *interp, Expr *body,
                                   Value *out)
{
    GcFunction *function = gc_function(interp);
    function->nparams = 1;
    function->params = malloc(sizeof(char *));
    if (!function->params) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    function->params[0] = malloc(2);
    if (!function->params[0]) {
        fputs("glyph: out of memory\n", stderr);
        exit(1);
    }
    strcpy(function->params[0], "x");
    function->has_block = 0;
    function->body.expression = body;
    function->env = interp->env;
    *out = function_value(function);
    return 1;
}

static int make_function_from_stmt(GlyphInterp *interp, Stmt *stmt, Value *out)
{
    GcFunction *function = gc_function(interp);
    function->nparams = stmt->as.funcdef.nparams;
    if (function->nparams) {
        function->params = calloc(function->nparams, sizeof(char *));
        if (!function->params) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        for (size_t i = 0; i < function->nparams; i++) {
            size_t len = strlen(stmt->as.funcdef.params[i]);
            function->params[i] = malloc(len + 1);
            if (!function->params[i]) {
                fputs("glyph: out of memory\n", stderr);
                exit(1);
            }
            memcpy(function->params[i], stmt->as.funcdef.params[i], len + 1);
        }
    }
    function->has_block = 1;
    function->body.block.items = stmt->as.funcdef.body;
    function->body.block.len = stmt->as.funcdef.body_len;
    function->env = interp->env;
    *out = function_value(function);
    return 1;
}

static int eval_expr(GlyphInterp *interp, Expr *expr, Value *out)
{
    switch (expr->kind) {
    case E_NUM:
        *out = num_value(expr->as.number);
        return 1;
    case E_STR: {
        GcString *cached = expr->cache;
        if (!cached) {
            cached = gc_string(interp, expr->as.string.text,
                               expr->as.string.len);
            cached->header.immortal = 1;
            expr->cache = cached;
        }
        *out = string_value(cached);
        return 1;
    }
    case E_NIL:
        *out = empty_value(interp);
        return 1;
    case E_VAR: {
        Value value;
        if (!env_lookup(interp->env, expr->as.var.name, &value)) {
            glyph_runtime_error(interp, expr->line, "undefined name '%s'",
                                expr->as.var.name);
            return 0;
        }
        *out = value;
        return 1;
    }
    case E_ARRAY: {
        size_t len = expr->as.array.len;
        if (len == 0) {
            *out = empty_value(interp);
            return 1;
        }
        Value *items = malloc(len * sizeof(Value));
        if (!items) {
            fputs("glyph: out of memory\n", stderr);
            exit(1);
        }
        for (size_t i = 0; i < len; i++) {
            if (!eval_expr(interp, expr->as.array.items[i], &items[i])) {
                free(items);
                return 0;
            }
        }
        *out = array_value(gc_array_take(interp, items, len));
        return 1;
    }
    case E_NEG:
        {
            Value inner;
            if (!eval_expr(interp, expr->as.neg.inner, &inner))
                return 0;
            return map_numbers(interp, inner, M_NEG, expr->line, out);
        }
    case E_UNARY: {
        Value inner;
        if (!eval_expr(interp, expr->as.unary.inner, &inner))
            return 0;
        return eval_unary(interp, expr->as.unary.op, inner, expr->line, out);
    }
    case E_REDUCE: {
        Value inner;
        if (!eval_expr(interp, expr->as.reduce.inner, &inner))
            return 0;
        if (inner.kind != V_ARRAY) {
            glyph_runtime_error(
                interp, expr->line,
                "%s expects an array, got %s (reduction needs a first axis)",
                reduce_symbol(expr->as.reduce.op),
                value_type_name(inner));
            return 0;
        }
        return reduce_items(interp, expr->as.reduce.op,
                            inner.as.array->items, inner.as.array->len,
                            expr->line, out);
    }
    case E_SCAN: {
        Value inner;
        if (!eval_expr(interp, expr->as.scan.inner, &inner))
            return 0;
        return scan_add(interp, inner, expr->line, out);
    }
    case E_BIN: {
        Value left;
        if (!eval_expr(interp, expr->as.bin.left, &left))
            return 0;
        Value right;
        if (!eval_expr(interp, expr->as.bin.right, &right))
            return 0;
        if (expr->as.bin.op == B_CAT)
            return concatenate(interp, left, right, out);
        if (expr->as.bin.op == B_INDEX)
            return index_value(interp, left, right, expr->line, out);
        return elementwise(interp, expr->as.bin.op, left, right,
                           expr->line, out);
    }
    case E_APPLY: {
        Value function;
        if (!eval_expr(interp, expr->as.apply.callee, &function))
            return 0;
        Value argument;
        if (!eval_expr(interp, expr->as.apply.argument, &argument))
            return 0;
        if (function.kind != V_FUNC) {
            glyph_runtime_error(interp, expr->line,
                                "cannot call non-function (%s)",
                                value_type_name(function));
            return 0;
        }
        return call_function(interp, function.as.function, argument,
                             expr->line, out);
    }
    case E_IF: {
        Value condition;
        if (!eval_expr(interp, expr->as.ifx.condition, &condition))
            return 0;
        int truth;
        if (!truthy(interp, condition, expr->line, &truth))
            return 0;
        return eval_expr(interp,
                         truth ? expr->as.ifx.then_expr
                               : expr->as.ifx.else_expr,
                         out);
    }
    case E_FUNC:
        return make_function_from_expr(interp, expr->as.lambda.body, out);
    }
    glyph_runtime_error(interp, expr->line, "unsupported expression");
    return 0;
}

static int exec_block(GlyphInterp *interp, Stmt **statements, size_t count,
                      Flow *out)
{
    Flow last;
    last.returned = 0;
    last.value = empty_value(interp);
    last.line = 0;
    for (size_t i = 0; i < count; i++) {
        Flow flow;
        if (!exec_stmt(interp, statements[i], &flow))
            return 0;
        if (flow.returned) {
            *out = flow;
            return 1;
        }
        last = flow;
    }
    *out = last;
    return 1;
}

static int exec_stmt(GlyphInterp *interp, Stmt *stmt, Flow *out)
{
    out->returned = 0;
    out->line = stmt->line;
    out->value = empty_value(interp);

    switch (stmt->kind) {
    case S_ASSIGN: {
        Value value;
        if (!eval_expr(interp, stmt->as.assign.value, &value))
            return 0;
        env_set(interp, interp->env, stmt->as.assign.name, value);
        return 1;
    }
    case S_SHOW: {
        Value value;
        if (!eval_expr(interp, stmt->as.show.value, &value))
            return 0;
        format_value(&interp->output, value);
        buf_putc(&interp->output, '\n');
        return 1;
    }
    case S_EXPR:
        return eval_expr(interp, stmt->as.expr.value, &out->value);
    case S_RETURN: {
        Value value;
        if (!eval_expr(interp, stmt->as.ret.value, &value))
            return 0;
        out->value = value;
        out->returned = 1;
        return 1;
    }
    case S_WHILE: {
        unsigned long iterations = 0;
        for (;;) {
            Value condition;
            if (!eval_expr(interp, stmt->as.while_s.condition, &condition))
                return 0;
            int truth;
            if (!truthy(interp, condition, stmt->line, &truth))
                return 0;
            if (!truth)
                break;
            iterations++;
            if (iterations > MAX_LOOP_ITERATIONS) {
                glyph_runtime_error(
                    interp, stmt->line,
                    "loop iteration limit exceeded (%u); possible infinite loop",
                    MAX_LOOP_ITERATIONS);
                return 0;
            }
            Flow body;
            if (!exec_block(interp, stmt->as.while_s.body,
                            stmt->as.while_s.body_len, &body))
                return 0;
            if (body.returned) {
                *out = body;
                return 1;
            }
        }
        return 1;
    }
    case S_FUNCDEF: {
        Value function;
        make_function_from_stmt(interp, stmt, &function);
        env_set(interp, interp->env, stmt->as.funcdef.name, function);
        return 1;
    }
    }
    glyph_runtime_error(interp, stmt->line, "unsupported statement");
    return 0;
}

int glyph_eval_program(GlyphInterp *interp, Stmt **statements, size_t count,
                       int echo)
{
    for (size_t i = 0; i < count; i++) {
        Flow flow;
        if (!exec_stmt(interp, statements[i], &flow))
            return 0;
        if (flow.returned) {
            glyph_runtime_error(interp, flow.line,
                                "'돌려' is only allowed inside a function");
            return 0;
        }
        if (echo && i == count - 1 && statements[i]->kind == S_EXPR) {
            GlyphBuf buf;
            buf_init(&buf);
            format_value(&buf, flow.value);
            interp->echo_len = buf.len;
            free(interp->echo);
            interp->echo = buf_take(&buf, &interp->echo_len);
        }
    }
    return 1;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

GlyphResult glyph_interp_eval(GlyphInterp *interp, const char *source, int echo)
{
    GlyphResult result;
    memset(&result, 0, sizeof(result));

    free(interp->echo);
    interp->echo = NULL;
    interp->echo_len = 0;
    if (interp->output.data)
        interp->output.len = 0;
    free(interp->error.msg);
    interp->error.msg = NULL;
    interp->error.line = 0;
    interp->call_depth = 0;

    glyph_prepare_locale();
    Stmt **statements = NULL;
    size_t count = 0;
    GlyphError parse_error;
    memset(&parse_error, 0, sizeof(parse_error));
    if (!glyph_parse(interp, source, &statements, &count, &parse_error)) {
        result.error = parse_error;
    } else if (!glyph_eval_program(interp, statements, count, echo)) {
        result.error = interp->error;
        interp->error.msg = NULL;
        interp->error.line = 0;
    }

    gc_collect(interp);
    size_t output_len = 0;
    result.output = buf_take(&interp->output, &output_len);
    result.output_len = output_len;
    if (!result.error.msg) {
        result.echo = interp->echo;
        interp->echo = NULL;
        interp->echo_len = 0;
    } else {
        free(interp->echo);
        interp->echo = NULL;
        interp->echo_len = 0;
    }
    return result;
}

void glyph_result_free(GlyphResult *result)
{
    if (!result)
        return;
    free(result->output);
    free(result->echo);
    free(result->error.msg);
    memset(result, 0, sizeof(*result));
}

GlyphResult glyph_eval_once(const char *source)
{
    GlyphInterp *interp = glyph_interp_new();
    GlyphResult result = glyph_interp_eval(interp, source, 0);
    glyph_interp_free(interp);
    return result;
}

int glyph_check_source(const char *source, GlyphError *error)
{
    GlyphInterp *interp = glyph_interp_new();
    Stmt **statements = NULL;
    size_t count = 0;
    int ok = glyph_parse(interp, source, &statements, &count, error);
    glyph_interp_free(interp);
    return ok;
}
