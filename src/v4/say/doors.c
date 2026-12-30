// doors.c: see doors.h. The numbers of the system are those of Linux on x86-64.
#include "v4/say/doors.h"

#include "tear/finish/finish.h"
#include "v4/body/read.h"

#include <string.h>

enum
{
    SYS_WRITE = 1,
    SYS_SIGACTION = 13,
    SYS_EXIT = 60,
    SYS_GETRLIMIT = 97,
    SYS_SIGALTSTACK = 131,
    SYS_SETRLIMIT = 160,
    SIGNAL_REFUSED = 4,  // SIGILL
    SIGNAL_DIVISION = 8, // SIGFPE
    SIGNAL_MEMORY = 11,  // SIGSEGV
    LIMIT_STACK = 3,
    // SA_SIGINFO, SA_ONSTACK, and SA_RESTORER with none: nobody comes back from there
    HEARS_HOW = 4 | 0x08000000 | 0x04000000,
    INFO_ADDRESS = 16, // in what the system says of the signal
    CONTEXT_AT = 168,  // the instruction, in the registers it keeps
};

typedef struct
{
    Gate *g;
    const Program *p;
} Door;

static GateVal num(int64_t n)
{
    return gate_number(TY_U64, n);
}

static uint64_t door(const Door *d, uint32_t which)
{
    return d->p->nitem + which;
}

static GateVal data(const Door *d, uint32_t which)
{
    return gate_ref(TY_U64, REF_DATA | (d->p->nitem + which));
}

static void call(const Door *d, uint32_t which, GateVal a, GateVal b, uint32_t n)
{
    GateVal v[2] = {a, b};
    gate_call(d->g, TY_NIL, door(d, which), v, n);
}

static void text(const Door *d, const char *s)
{
    call(d, DOOR_TEXT, gate_text(d->g, s, (uint32_t)strlen(s)), num((int64_t)strlen(s)), 2);
}

static GateVal sys(const Door *d, int64_t which, GateVal a, GateVal b, GateVal c, GateVal e,
                   uint32_t n)
{
    GateVal v[5] = {num(which), a, b, c, e};
    return gate_system(d->g, v, n + 1);
}

static GateVal plus(const Door *d, GateVal a, int64_t n)
{
    return gate_op(d->g, OP_ADD, TY_U64, a, num(n));
}

// ---- printing -----------------------------------------------------------------------------------

static void flush(const Door *d)
{
    Gate *g = d->g;
    GateVal waits = data(d, DATA_WAITS), fd = plus(d, gate_load(g, TY_U64, waits, 8), 1);
    uint32_t left = gate_var(g, TY_U64, gate_load(g, TY_U64, waits, 0));
    uint32_t at = gate_var(g, TY_U64, gate_address(g, data(d, DATA_WAITING).a, 0));
    gate_store(g, TY_U64, waits, 0, num(0));
    GateWhile w;
    gate_while(g, &w);
    uint32_t out = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_NE, TY_U64, gate_get(g, left), num(0)), out);
    gate_while_body(g, &w, out);
    GateVal went = sys(d, SYS_WRITE, fd, gate_get(g, at), gate_get(g, left), num(0), 3);
    gate_jump_false(g, gate_op(g, OP_GT, TY_I64, went, gate_number(TY_I64, 0)), out);
    went = gate_to(g, TY_U64, went);
    gate_set(g, at, gate_op(g, OP_ADD, TY_U64, gate_get(g, at), went));
    gate_set(g, left, gate_op(g, OP_SUB, TY_U64, gate_get(g, left), went));
    gate_while_end(g, &w);
}

static void print_text(const Door *d)
{
    Gate *g = d->g;
    GateVal from = gate_param(g, TY_U64), n = gate_param(g, TY_U64), waits = data(d, DATA_WAITS);
    uint32_t i = gate_var(g, TY_U64, num(0));
    GateWhile w;
    gate_while(g, &w);
    uint32_t out = gate_label(g), room = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_LT, TY_U64, gate_get(g, i), n), out);
    gate_while_body(g, &w, out);
    GateVal full = gate_op(g, OP_EQ, TY_U64, gate_load(g, TY_U64, waits, 0), num(WAITING_SIZE));
    gate_jump_false(g, full, room);
    call(d, DOOR_FLUSH, num(0), num(0), 0);
    gate_place(g, room);
    GateVal at = gate_load(g, TY_U64, waits, 0);
    GateVal byte = gate_load(g, TY_U8, gate_op(g, OP_ADD, TY_U64, from, gate_get(g, i)), 0);
    gate_store_at(g, TY_U8, data(d, DATA_WAITING).a, at, byte);
    gate_store(g, TY_U64, waits, 0, plus(d, at, 1));
    gate_set(g, i, plus(d, gate_get(g, i), 1));
    gate_while_end(g, &w);
}

static void digit(const Door *d, TearRef digits, uint32_t at, GateVal n)
{
    Gate *g = d->g;
    gate_set(g, at, gate_op(g, OP_SUB, TY_U64, gate_get(g, at), num(1)));
    gate_store_at(g, TY_U8, digits, gate_get(g, at), gate_to(g, TY_U8, plus(d, n, '0')));
}

static void print_count(const Door *d)
{
    enum
    {
        MOST = 24
    };
    Gate *g = d->g;
    uint32_t v = gate_var(g, TY_U64, gate_param(g, TY_U64)), at = gate_var(g, TY_U64, num(MOST));
    TearRef digits = gate_area(g, MOST);
    GateWhile w;
    gate_while(g, &w);
    uint32_t out = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_GE, TY_U64, gate_get(g, v), num(10)), out);
    gate_while_body(g, &w, out);
    GateVal tenth = gate_div(g, TY_U64, gate_get(g, v), num(10), (GateSite){0});
    GateVal tens = gate_op(g, OP_MUL, TY_U64, tenth, num(10));
    digit(d, digits, at, gate_op(g, OP_SUB, TY_U64, gate_get(g, v), tens));
    gate_set(g, v, tenth);
    gate_while_end(g, &w);
    digit(d, digits, at, gate_get(g, v));
    GateVal from = gate_op(g, OP_ADD, TY_U64, gate_address(g, digits, 0), gate_get(g, at));
    call(d, DOOR_TEXT, from, gate_op(g, OP_SUB, TY_U64, num(MOST), gate_get(g, at)), 2);
}

static void print_number(const Door *d)
{
    Gate *g = d->g;
    GateVal v = gate_param(g, TY_I64);
    uint32_t positive = gate_label(g), n = gate_var(g, TY_U64, gate_to(g, TY_U64, v));
    gate_jump_false(g, gate_op(g, OP_LT, TY_I64, v, gate_number(TY_I64, 0)), positive);
    text(d, "-");
    gate_set(g, n, gate_op(g, OP_SUB, TY_U64, num(0), gate_get(g, n)));
    gate_place(g, positive);
    call(d, DOOR_COUNT, gate_get(g, n), num(0), 1);
}

static void print_bool(const Door *d)
{
    Gate *g = d->g;
    GateVal v = gate_param(g, TY_BOOL);
    uint32_t no = gate_label(g);
    gate_jump_false(g, v, no);
    text(d, "true");
    gate_return(g, (GateVal){0});
    gate_place(g, no);
    text(d, "false");
}

static void print_error(const Door *d)
{
    Gate *g = d->g;
    const GateVal v = gate_param(g, TY_U64);
    for (uint32_t i = 0; i < d->p->nitem; i++)
    {
        const Item *it = &d->p->item[i];
        if (it->kind == ITEM_ERROR)
        {
            const uint32_t other = gate_label(g);
            gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, v, num(ERROR_OF(i))), other);
            call(d, DOOR_TEXT, gate_text(g, d->p->text + it->name, it->len), num(it->len), 2);
            gate_return(g, (GateVal){0});
            gate_place(g, other);
        }
    }
    text(d, "nil");
}

static void same(const Door *d)
{
    Gate *g = d->g;
    GateVal a = gate_param(g, TY_U64), b = gate_param(g, TY_U64), n = gate_param(g, TY_U64);
    uint32_t i = gate_var(g, TY_U64, num(0)), out = gate_label(g), no = gate_label(g);
    for (int step = 8; step > 0; step -= 7) // eight at a time, and then the last ones
    {
        const int ty = step == 8 ? TY_U64 : TY_U8;
        GateWhile w;
        gate_while(g, &w);
        out = gate_label(g);
        GateVal next = plus(d, gate_get(g, i), step);
        gate_jump_false(g, gate_op(g, OP_LE, TY_U64, next, n), out);
        gate_while_body(g, &w, out);
        GateVal x = gate_load(g, ty, gate_op(g, OP_ADD, TY_U64, a, gate_get(g, i)), 0);
        GateVal y = gate_load(g, ty, gate_op(g, OP_ADD, TY_U64, b, gate_get(g, i)), 0);
        gate_jump_false(g, gate_op(g, OP_EQ, ty, x, y), no);
        gate_set(g, i, plus(d, gate_get(g, i), step));
        gate_while_end(g, &w);
    }
    gate_return(g, gate_number(TY_BOOL, 1));
    gate_place(g, no);
    gate_return(g, gate_number(TY_BOOL, 0));
}

// ---- a refusal ----------------------------------------------------------------------------------

#define SAY(which) ((int32_t)(offsetof(TearPlace, say) + (which) * sizeof(uint32_t)))

static GateVal of_place(const Door *d, GateVal place, int32_t up)
{
    return gate_to(d->g, TY_U64, gate_load(d->g, TY_U32, place, up));
}

// The last function that begins at or before the address, unless it is a door or the end.
static void whose(const Door *d)
{
    Gate *g = d->g;
    GateVal at = gate_param(g, TY_U64), table = gate_address(g, data(d, DATA_WHO).a, 0);
    uint32_t p = gate_var(g, TY_U64, table), nobody = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_LE, TY_U64, of_place(d, table, 0), at), nobody);
    GateWhile w;
    gate_while(g, &w);
    uint32_t out = gate_label(g);
    GateVal is = of_place(d, gate_get(g, p), SAY(3)); // (the end has 0, and nothing after it)
    gate_jump_false(g, gate_op(g, OP_NE, TY_U64, is, num(0)), out);
    GateVal next = of_place(d, gate_get(g, p), sizeof(TearPlace));
    gate_jump_false(g, gate_op(g, OP_LE, TY_U64, next, at), out);
    gate_while_body(g, &w, out);
    gate_set(g, p, plus(d, gate_get(g, p), sizeof(TearPlace)));
    gate_while_end(g, &w);
    GateVal line = of_place(d, gate_get(g, p), SAY(0));
    gate_jump_false(g, gate_op(g, OP_NE, TY_U64, line, num(0)), nobody);
    gate_return(g, gate_get(g, p));
    gate_place(g, nobody);
    gate_return(g, num(0));
}

static void say_place(const Door *d, GateVal place)
{
    text(d, d->p->file);
    text(d, ":");
    call(d, DOOR_COUNT, of_place(d, place, SAY(0)), num(0), 1);
    text(d, ":");
    call(d, DOOR_COUNT, of_place(d, place, SAY(1)), num(0), 1);
}

static void leave(const Door *d, GateVal status)
{
    sys(d, SYS_EXIT, status, num(0), num(0), num(0), 1);
}

static void say_full(const Door *d, GateVal at, GateVal info)
{
    Gate *g = d->g;
    GateVal who[1] = {at};
    uint32_t place = gate_var(g, TY_U64, gate_call(g, TY_U64, door(d, DOOR_WHOSE), who, 1));
    // It was in a door: the first address of the program that the stack has is who called it.
    GateVal page = gate_op(g, OP_SHR, TY_U64, gate_load(g, TY_U64, info, INFO_ADDRESS), num(12));
    uint32_t up = gate_var(g, TY_U64, gate_op(g, OP_SHL, TY_U64, plus(d, page, 1), num(12)));
    GateWhile w;
    gate_while(g, &w);
    uint32_t out = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, gate_get(g, place), num(0)), out);
    gate_while_body(g, &w, out);
    who[0] = gate_load(g, TY_U64, gate_get(g, up), 0);
    gate_set(g, up, plus(d, gate_get(g, up), 8));
    gate_set(g, place, gate_call(g, TY_U64, door(d, DOOR_WHOSE), who, 1));
    gate_while_end(g, &w);
    say_place(d, gate_get(g, place));
    text(d, ": the stack is full\n");
}

static void say_stop(const Door *d, GateVal at)
{
    Gate *g = d->g;
    uint32_t p = gate_var(g, TY_U64, gate_address(g, data(d, DATA_PLACES).a, 0));
    GateWhile w;
    gate_while(g, &w);
    uint32_t out = gate_label(g), division = gate_label(g), end = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_NE, TY_U64, of_place(d, gate_get(g, p), 0), at), out);
    gate_while_body(g, &w, out);
    gate_set(g, p, plus(d, gate_get(g, p), sizeof(TearPlace)));
    gate_while_end(g, &w);
    say_place(d, gate_get(g, p));
    GateVal why = of_place(d, gate_get(g, p), SAY(2));
    gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, why, num(STOP_INDEX)), division);
    GateVal many = of_place(d, gate_get(g, p), SAY(3));
    uint32_t text_end = gate_label(g), array_end = gate_label(g);
    gate_jump_false(g, gate_op(g, OP_NE, TY_U64, many, num(0)), text_end);
    gate_jump_false(g, gate_op(g, OP_NE, TY_U64, many, num(UINT32_MAX)), array_end);
    text(d, ": index out of range (0 to ");
    call(d, DOOR_COUNT, gate_op(g, OP_SUB, TY_U64, many, num(1)), num(0), 1);
    text(d, ")\n");
    gate_jump(g, end);
    gate_place(g, text_end);
    text(d, ": index out of range (past the string's end)\n");
    gate_jump(g, end);
    gate_place(g, array_end);
    text(d, ": index out of range (past the array's length)\n");
    gate_jump(g, end);
    gate_place(g, division);
    static const struct
    {
        int why;
        const char *says;
    } slice[] = {{STOP_START, ": slice out of range (its start is past the end)\n"},
                 {STOP_END, ": slice out of range (its end is past the end)\n"}};
    for (int i = 0; i < 2; i++)
    {
        uint32_t other = gate_label(g);
        gate_jump_false(g, gate_op(g, OP_EQ, TY_U64, why, num(slice[i].why)), other);
        text(d, slice[i].says);
        gate_jump(g, end);
        gate_place(g, other);
    }
    text(d, ": division by zero\n");
    gate_place(g, end);
}

static void hears(const Door *d, int stops, int full)
{
    Gate *g = d->g;
    GateVal signal = gate_param(g, TY_U64), info = gate_param(g, TY_U64);
    GateVal at = gate_load(g, TY_U64, gate_param(g, TY_U64), CONTEXT_AT);
    call(d, DOOR_FLUSH, num(0), num(0), 0);
    gate_store(g, TY_U64, data(d, DATA_WAITS), 8, num(1));
    uint32_t other = gate_label(g), end = gate_label(g);
    if (stops && full)
    {
        signal = gate_to(g, TY_U32, signal);
        gate_jump_false(g, gate_op(g, OP_EQ, TY_U32, signal, gate_number(TY_U32, SIGNAL_MEMORY)),
                        other);
    }
    if (full)
    {
        say_full(d, at, info);
    }
    if (stops && full)
    {
        gate_jump(g, end);
        gate_place(g, other);
    }
    if (stops)
    {
        say_stop(d, at);
    }
    gate_place(g, end);
    call(d, DOOR_FLUSH, num(0), num(0), 0);
    leave(d, num(1));
}

static void fails(const Door *d)
{
    const GateVal at = gate_param(d->g, TY_U64), n = gate_param(d->g, TY_U64);
    call(d, DOOR_FLUSH, num(0), num(0), 0);
    gate_store(d->g, TY_U64, data(d, DATA_WAITS), 8, num(1));
    call(d, DOOR_TEXT, at, n, 2);
    call(d, DOOR_FLUSH, num(0), num(0), 0);
    leave(d, num(1));
}

// ---- the way in ---------------------------------------------------------------------------------

static void hear(const Door *d, TearRef area, uint32_t who, int64_t signal)
{
    Gate *g = d->g;
    GateVal at = gate_ref(TY_U64, area);
    gate_store(g, TY_U64, at, 0, gate_function(g, door(d, who)));
    gate_store(g, TY_U64, at, 8, num(HEARS_HOW));
    gate_store(g, TY_U64, at, 16, num(0));
    gate_store(g, TY_U64, at, 24, num(0));
    sys(d, SYS_SIGACTION, num(signal), gate_address(g, area, 0), num(0), num(8), 4);
}

static void more_stack(const Door *d, TearRef area) // if the system lets it
{
    Gate *g = d->g;
    GateVal at = gate_ref(TY_U64, area), place = gate_address(g, area, 0);
    uint32_t no = gate_label(g);
    sys(d, SYS_GETRLIMIT, num(LIMIT_STACK), place, num(0), num(0), 2);
    GateVal enough = gate_op(g, OP_GE, TY_U64, gate_load(g, TY_U64, at, 8), num(STACK_SIZE));
    gate_jump_false(g, enough, no);
    gate_store(g, TY_U64, at, 0, num(STACK_SIZE));
    sys(d, SYS_SETRLIMIT, num(LIMIT_STACK), place, num(0), num(0), 2);
    gate_place(g, no);
    gate_store(g, TY_U64, at, 0, gate_address(g, data(d, DATA_ALTERNATE).a, 0));
    gate_store(g, TY_U64, at, 8, num(0));
    gate_store(g, TY_U64, at, 16, num(ALTERNATE_SIZE));
    sys(d, SYS_SIGALTSTACK, place, num(0), num(0), num(0), 2);
}

static int way_in(const Door *d, TearAt *a, int prints, int stops, int full)
{
    Gate *g = d->g;
    const Program *p = d->p;
    if (p->main == UINT32_MAX || p->item[p->main].kind != ITEM_FUNCTION)
    {
        return 0;
    }
    const Face *f = tear_ask(a, tear_numbered(a, p->main), STEP_FACE);
    if (f->fault || f->np)
    {
        return 0;
    }
    if (stops || full)
    {
        TearRef area = gate_area(g, 32);
        uint32_t who = stops && full ? DOOR_HEARS_FULL : full ? DOOR_HEARS + 1 : DOOR_HEARS;
        if (full)
        {
            more_stack(d, area);
            hear(d, area, who, SIGNAL_MEMORY);
        }
        if (stops)
        {
            hear(d, area, who, SIGNAL_REFUSED);
            hear(d, area, who, SIGNAL_DIVISION);
        }
    }
    GateVal status = gate_call(g, f->gives->ty, p->main, NULL, 0);
    status = f->gives->ty ? gate_to(g, TY_U64, gate_to(g, TY_U8, status)) : num(0);
    if (prints)
    {
        call(d, DOOR_FLUSH, num(0), num(0), 0);
    }
    leave(d, status);
    return 1;
}

int door_read(Gate *g, TearAt *a, const Program *p, uint32_t which)
{
    Door d = {g, p};
    int ok = 1;
    switch (which)
    {
    case DOOR_TEXT:
        print_text(&d);
        break;
    case DOOR_COUNT:
        print_count(&d);
        break;
    case DOOR_NUMBER:
        print_number(&d);
        break;
    case DOOR_BOOL:
        print_bool(&d);
        break;
    case DOOR_ERROR:
        print_error(&d);
        break;
    case DOOR_SAME:
        same(&d);
        return 1;
    case DOOR_FLUSH:
        flush(&d);
        break;
    case DOOR_FAILS:
        fails(&d);
        break;
    case DOOR_WHOSE:
        whose(&d);
        return 1;
    case DOOR_HEARS:
        hears(&d, 1, 0);
        break;
    case DOOR_HEARS + 1:
        hears(&d, 0, 1);
        break;
    case DOOR_HEARS_FULL:
        hears(&d, 1, 1);
        break;
    default:
        ok = way_in(&d, a, which != DOOR_QUIET, which == DOOR_IN_STOPS || which == DOOR_IN_BOTH,
                    which == DOOR_IN_FULL || which == DOOR_IN_BOTH);
    }
    if (!g->dead)
    {
        gate_return(g, (GateVal){0});
    }
    return ok;
}
