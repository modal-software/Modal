// placement.c (v3): register blocks and devices.
//
// `u32 dr @ 0x00` gives a field its offset; a struct whose fields all have one is a register
// block: its layout is exactly what it says, whatever the ABI, and every access to one of its
// fields is a real load or store of that field's width (volatile). `uart0: pl011 @ 0x0900_0000`
// places a register block at an address: a device. Mutability is the usual rule, so a read-only
// register is a type-last field (`fr: u32 @ 0x18`) and cannot be assigned.
#include "v3/sema/check_int.h"

#include <stdio.h>
#include <string.h>

static int place_value(const Mod *m, const Node *n, uint64_t *v)
{
    const Token *t = ck_tok(m, n->tok);
    int overflow = 0;
    return number_value(m->unit.src + t->start, t->len, v, &overflow) && !overflow;
}

static char *decimal(unsigned long long v)
{
    char *s = REGION_NEW(CHECK, char, 24);
    snprintf(s, 24, "%llu", v);
    return s;
}

// The fields of a register block each say where they are: all or none. The count is taken once per
// struct, not once per field (n² in a struct of n fields).
static int placed_in(Ck *c, Sym *owner)
{
    const Node *body = owner->decl->StructDecl.members;
    if (c->placed_owner != owner)
    {
        c->placed_owner = owner;
        c->placed_count = 0;
        for (const Node *m = body; m; m = m->next)
        {
            c->placed_count += m->kind == AST_FieldDecl && (m->flags & AST_F_PLACED);
        }
    }
    return c->placed_count;
}

void check_register(Ck *c, const Node *decl, Sym *owner, TypeId declared)
{
    const Mod *home = mod_at(c->ms, owner->unit);
    if (!(decl->flags & AST_F_PLACED))
    {
        if (placed_in(c, owner))
        {
            const char *name = ck_text(c->m, decl->tok);
            ck_error(c, DIAG_REGISTER_OTHERS_PLACED, decl->tok, name, NULL, NULL, NULL);
        }
        return;
    }
    if (!(type_is_int(declared) && declared != T_INT_LIT && declared != T_INT) &&
        declared != T_BOOL)
    {
        ck_error(c, DIAG_REGISTER_TYPE, decl->tok, ck_type(c, declared), NULL, NULL, NULL);
        return;
    }
    const Node *at = decl->FieldDecl.init;
    uint64_t off;
    if (!place_value(c->m, at, &off) || off > 0xffffffffu)
    {
        ck_error(c, DIAG_REGISTER_OFFSET, at->tok, NULL, NULL, NULL, NULL);
        return;
    }
    Layout l = layout_of(&c->lay, declared);
    if (l.align && off % l.align)
    {
        ck_error(c, DIAG_REGISTER_ALIGN, at->tok, decimal(off), decimal(l.align),
                 ck_type(c, declared), NULL);
        return;
    }
    // in order, without overlap: where the field before this one ends
    uint64_t end = 0;
    for (const Node *m = owner->decl->StructDecl.members; m && m != decl; m = m->next)
    {
        uint64_t pos;
        if (m->kind == AST_FieldDecl && (m->flags & AST_F_PLACED) &&
            place_value(home, m->FieldDecl.init, &pos))
        {
            Layout fl =
                layout_of(&c->lay, resolve_type(c, (Mod *)home, m->FieldDecl.type, owner, 0));
            end = pos + fl.size;
        }
    }
    if (off < end)
    {
        ck_error(c, DIAG_REGISTER_OVERLAP, at->tok, decimal(off), decimal(end), NULL, NULL);
    }
}

void check_device(Ck *c, const Node *decl, TypeId declared)
{
    const char *name = ck_text(c->m, decl->tok);
    if (decl->flags & AST_F_MUT)
    {
        ck_error(c, DIAG_DEVICE_MUTABLE, decl->tok, name, NULL, NULL, NULL);
        return;
    }
    if (type_kind(&c->ts, declared) != T_STRUCT)
    {
        ck_error(c, DIAG_DEVICE_NOT_STRUCT, decl->tok, ck_type(c, declared), NULL, NULL, NULL);
        return;
    }
    Sym *st = type_symbol(&c->ts, declared);
    if (!(st->flags & SYM_F_REGISTERS))
    {
        ck_error(c, DIAG_DEVICE_NOT_BLOCK, decl->tok, ck_type(c, declared), NULL, NULL, NULL);
        return;
    }
    const Node *where = decl->FieldDecl.init;
    uint64_t at;
    Layout l = layout_of(&c->lay, declared);
    if (!place_value(c->m, where, &at) || at == 0)
    {
        ck_error(c, DIAG_DEVICE_ADDRESS, where->tok, NULL, NULL, NULL, NULL);
    }
    else if (l.align && at % l.align)
    {
        char *hex = REGION_NEW(CHECK, char, 24);
        snprintf(hex, 24, "%llx", (unsigned long long)at);
        ck_error(c, DIAG_DEVICE_ALIGN, where->tok, hex, decimal(l.align), ck_type(c, declared),
                 NULL);
    }
}
