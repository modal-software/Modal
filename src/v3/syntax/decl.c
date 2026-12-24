// decl.c (v3): declarations and types.
//
// One rule covers fields and methods: where the type is written decides mutability.
//
//   name: T                     immutable field            (type last)
//   a, b: T                     immutable fields, grouped
//   T name                      mutable field              (type first, one name)
//   name: struct { ... }        struct (a domain of fields and methods)
//   name(params): T { ... }     immutable method, defined once
//   T name(params) { ... }      mutable method, may be overloaded
//   T name(params): expr        mutable method, one-line body
//   name := value               binding (a function literal, an import, a constant)
//   val (a as b, c): import(x)  destructuring import
//   fun name(params) T { ... }  keyword profile of the immutable method
//
// The form is decided from the first two tokens, so nothing is ever re-parsed.
#include "v3/syntax/parser.h"

#include <string.h>

static Node *parse_struct_body(Parser *p);

// `[N + 1]T`, `[xs.len - 1]T`: a length written as an expression. From the '[' at t, the token
// after its ']' when what is between reads as a length, on one line, with no braces, no
// assignment and no comma (an array literal `[a, b]` has one); else NULL.
static const Token *length_bracket_end(const Token *t)
{
    int depth = 0;
    for (const Token *k = t; k->kind != TOK_EOF; k++)
    {
        if (k != t && k->nl)
        {
            return NULL;
        }
        switch (k->kind)
        {
        case TOK_LBRACKET:
        case TOK_LPAREN:
            depth++;
            break;
        case TOK_RPAREN:
            depth--;
            break;
        case TOK_RBRACKET:
            if (--depth == 0)
            {
                return k + 1;
            }
            break;
        case TOK_LBRACE:
        case TOK_RBRACE:
        case TOK_EQ:
        case TOK_DEFINE:
        case TOK_SEMICOLON:
        case TOK_COMMA:
        case TOK_COLON:
            return NULL;
        default:
            break;
        }
    }
    return NULL;
}

// `vec(u8) items`, `vec(u32) made(u32 n)`: at t, a type function's struct written type-first (the
// token after its ')' a name on the same line); then the name, else NULL. What is between the
// parentheses reads as types: none empty, no `:`, `=` or name after a name at the top (those are
// parameters: `get(self) u8 { }`, `f(n: u8) u8 { }`, the keyword profile's result).
static const Token *type_apply_end(const Token *t)
{
    if (t->kind != TOK_IDENTIFIER || t[1].kind != TOK_LPAREN || t[1].nl || t[2].kind == TOK_RPAREN)
    {
        return NULL;
    }
    int depth = 0;
    const Token *k = t + 1;
    for (; k->kind != TOK_EOF; k++)
    {
        if (k != t + 1 && k->nl)
        {
            return NULL;
        }
        depth += k->kind == TOK_LPAREN || k->kind == TOK_LBRACKET;
        depth -= k->kind == TOK_RPAREN || k->kind == TOK_RBRACKET;
        if (depth == 0)
        {
            break;
        }
        if (depth == 1 &&
            (k->kind == TOK_COLON || k->kind == TOK_EQ || k->kind == TOK_DEFINE ||
             k->kind == TOK_NUMBER || k->kind == TOK_STRING || k->kind == TOK_LBRACE ||
             (k->kind == TOK_IDENTIFIER && k[1].kind == TOK_IDENTIFIER) ||
             (k->kind == TOK_IDENTIFIER && is_self(k))))
        {
            return NULL;
        }
    }
    if (k->kind == TOK_EOF || k[1].kind != TOK_IDENTIFIER || k[1].nl)
    {
        return NULL;
    }
    return k + 1;
}

int type_starts_at(const Token *t)
{
    switch (t->kind)
    {
    case TOK_IDENTIFIER:
    case TOK_STAR:
    case TOK_STRUCT:
        return 1;
    case TOK_LBRACKET: // `[]T`, `[N]T` with N a number or a constant's name, or `[xs.len]T`
    {
        if (t[1].kind == TOK_RBRACKET ||
            ((t[1].kind == TOK_NUMBER || t[1].kind == TOK_IDENTIFIER || t[1].kind == TOK_DOT ||
              t[1].kind == TOK_DOTDOT) &&
             t[2].kind == TOK_RBRACKET) ||
            (t[1].kind == TOK_IDENTIFIER && t[2].kind == TOK_DOT && t[3].kind == TOK_IDENTIFIER &&
             t[4].kind == TOK_RBRACKET))
        {
            return 1;
        }
        const Token *after =
            (t[1].kind == TOK_NUMBER || t[1].kind == TOK_IDENTIFIER || t[1].kind == TOK_LPAREN)
                ? length_bracket_end(t)
                : NULL; // `[N + 1]T`: the element's type follows on the line
        return after && !after->nl && after > t + 2 && type_starts_at(after);
    }
    default:
        return 0;
    }
}

// type := '[' ']' type | '[' length ']' type | '*' type | 'struct' '{' members '}' | name ('.'
// name)*
Node *parse_type(Parser *p)
{
    const Token *t = p->current;
    Node *type = NULL;

    if (!parser_enter(p))
    {
        return NULL;
    }

    switch (t->kind)
    {
    case TOK_LBRACKET:
        parser_advance(p);
        if (p->current->kind == TOK_NUMBER || p->current->kind == TOK_IDENTIFIER ||
            p->current->kind == TOK_LPAREN) // [N]T, [N + 1]T: an array
        {
            Node *length = parse_expression(p);
            if (length && parser_consume(p, TOK_RBRACKET, DIAG_EXPECTED_BRACKET_LENGTH))
            {
                Node *elem = parse_type(p);
                type = elem ? new_TypeArray(tok_idx(p, t), elem, length) : NULL;
            }
            break;
        }
        if (p->current->kind == TOK_DOTDOT) // [..]T: a length only the run knows
        {
            parser_advance(p);
            if (parser_consume(p, TOK_RBRACKET, DIAG_EXPECTED_BRACKET_DOTDOT))
            {
                Node *elem = parse_type(p);
                type = elem ? new_TypeSlice(tok_idx(p, t), elem) : NULL;
                if (type)
                {
                    type->aux = 1;
                }
            }
            break;
        }
        if (p->current->kind == TOK_DOT) // [.]T: a result array whose length the body gives
        {
            parser_advance(p);
            if (parser_consume(p, TOK_RBRACKET, DIAG_EXPECTED_BRACKET_DOT))
            {
                Node *elem = parse_type(p);
                type = elem ? new_TypeArray(tok_idx(p, t), elem, NULL) : NULL;
            }
            break;
        }
        if (parser_consume(p, TOK_RBRACKET, DIAG_EXPECTED_BRACKET_SLICE))
        {
            Node *elem = parse_type(p);
            type = elem ? new_TypeSlice(tok_idx(p, t), elem) : NULL;
        }
        break;
    case TOK_STAR:
    {
        parser_advance(p);
        Node *elem = parse_type(p);
        type = elem ? new_TypePtr(tok_idx(p, t), elem) : NULL;
        break;
    }
    case TOK_STRUCT:
    {
        parser_advance(p);
        Node *members = parse_struct_body(p);
        type = p->panic ? NULL : new_TypeStruct(tok_idx(p, t), members);
        break;
    }
    case TOK_IDENTIFIER:
    {
        if (token_is(t, "function") && t[1].kind == TOK_LPAREN)
        {
            // `function(T, U): R`: a function given while compiling
            parser_advance(p);
            parser_advance(p); // '('
            List ps = {0};
            while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
            {
                Node *pt = parse_type(p);
                if (!pt)
                {
                    break;
                }
                list_push(&ps, pt);
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
            }
            if (!parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_FUNCTION_TYPE))
            {
                break;
            }
            Node *result = NULL;
            if (p->current->kind == TOK_COLON && !p->current->nl && type_starts_at(p->current + 1))
            {
                parser_advance(p);
                result = parse_type(p);
            }
            type = new_TypeFunc(tok_idx(p, t), ps.head, result);
            break;
        }
        if (t[1].kind == TOK_LPAREN && t[1].match > tok_idx(p, t + 1) &&
            p->toks[t[1].match + 1].kind != TOK_DOT)
        {
            // `vec(u8)`: the struct a type function makes, its arguments types (`*point`, `[4]u8`)
            parser_advance(p);
            parser_advance(p); // '('
            List args = {0};
            while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
            {
                Node *at = parse_type(p);
                if (!at)
                {
                    break;
                }
                list_push(&args, at);
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
            }
            if (!parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_TYPE_APPLY))
            {
                break;
            }
            type = new_TypeApply(tok_idx(p, t), args.head);
            break;
        }
        // `T.at(i).of`: a path with a call in it is a value known while compiling whose type is
        // std's type; it stands for the type it describes
        const Token *k = t + 1;
        int call = 0;
        while (!call &&
               ((k->kind == TOK_DOT && k[1].kind == TOK_IDENTIFIER) || k->kind == TOK_LPAREN))
        {
            if (k->kind == TOK_LPAREN)
            {
                call = 1;
            }
            k += 2;
        }
        if (call)
        {
            Node *value = parse_expression(p);
            type = value ? new_TypeExpr(tok_idx(p, t), value) : NULL;
            break;
        }
        uint16_t extra = 0;
        parser_advance(p);
        while (p->current->kind == TOK_DOT && !p->current->nl &&
               p->current[1].kind == TOK_IDENTIFIER)
        {
            parser_advance(p);
            parser_advance(p);
            extra++;
        }
        type = new_TypeName(tok_idx(p, t));
        type->aux = extra;
        break;
    }
    default:
        parser_error(p, t, DIAG_EXPECTED_TYPE, 0, 0);
        break;
    }

    parser_leave(p);
    return type;
}

// A parameter's default, after its `=`: a literal, which a call that leaves the parameter out gets
// in its place (`u64 i = 4`, `step: i32 = -1`, `[]u8 sep = ", "`).
static Node *parse_default(Parser *p)
{
    parser_advance(p); // =
    const Token *at = p->current;
    Node *v = parse_expression(p);
    if (!v)
    {
        return NULL;
    }
    const Token *t = &p->toks[v->tok];
    int literal = v->kind == AST_NumberLit || v->kind == AST_StringLit ||
                  (v->kind == AST_UnaryOp && t->kind == TOK_MINUS &&
                   v->UnaryOp.operand->kind == AST_NumberLit) ||
                  (v->kind == AST_Ident && (token_is(t, "true") || token_is(t, "false")));
    if (!literal)
    {
        parser_error(p, at, DIAG_DEFAULT_NOT_LITERAL, 0, 0);
        return NULL;
    }
    return v;
}

// A literal where a parameter's name would be: `u8 fact(u8 0): 1` and its ranges. The literal
// starts at `lit` (after its `-`, if any); returns the pattern's aux and moves past it.
static uint16_t parse_param_pattern(Parser *p, const Token *lit, int negative, int is_bool)
{
    if (negative)
    {
        parser_advance(p);
    }
    parser_advance(p);
    uint16_t aux = (uint16_t)(negative ? PAT_NEG : 0);
    if (lit->kind == TOK_STRING)
    {
        aux = PAT_TEXT;
    }
    else if (!is_bool && p->current->kind == TOK_DOTDOT) // a range: `0..9`, `10..`
    {
        parser_advance(p);
        aux |= PAT_RANGE;
        int neg_hi = p->current->kind == TOK_MINUS && p->current[1].kind == TOK_NUMBER;
        if (p->current->kind == TOK_NUMBER || neg_hi)
        {
            if (neg_hi)
            {
                parser_advance(p);
                aux |= PAT_NEG_HI;
            }
            parser_advance(p);
        }
        else
        {
            aux |= PAT_OPEN;
        }
    }
    return aux;
}

// params := '(' [ param (',' param)* ] ')'      param := name [ ':' type ] | type name
//
// The same rule as fields: where the type is written decides mutability.
//   a: u8     immutable parameter       u8 a     mutable parameter (it can be assigned to)
// A type applies backwards to the untyped names before it: (n3, n4: u8).
// `self` is the only parameter that may stay untyped, and it never joins a group:
// (self, n3: u8) leaves self as the owner.
Node *parse_params(Parser *p, int *has_self)
{
    int pending = -1; // first name still waiting for its type: an index in the list
    int index = 0;
    int defaults = 0; // a parameter with a default was seen: the ones after it need one

    *has_self = 0;
    if (!parser_consume(p, TOK_LPAREN, DIAG_EXPECTED_PAREN_PARAMS))
    {
        return NULL;
    }
    List params = {0};
    p->paren_depth++;

    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
    {
        // Type first: a name cannot be followed by another name, a '.' or start with '*' / '[]'.
        const Token *t = p->current;
        int type_first =
            type_apply_end(t) != NULL || // `vec(u32) xs`
            (t->kind == TOK_IDENTIFIER && !t[1].nl &&
             (t[1].kind == TOK_IDENTIFIER || t[1].kind == TOK_DOT || t[1].kind == TOK_NUMBER ||
              t[1].kind == TOK_STRING || (t[1].kind == TOK_MINUS && t[2].kind == TOK_NUMBER))) ||
            t->kind == TOK_STAR || (t->kind == TOK_LBRACKET && t[1].kind == TOK_RBRACKET) ||
            (t->kind == TOK_LBRACKET &&
             (t[1].kind == TOK_NUMBER || t[1].kind == TOK_IDENTIFIER || t[1].kind == TOK_DOTDOT) &&
             t[2].kind == TOK_RBRACKET); // [N]T: an array, passed by reference
        // A pattern alone (`(0..10) { ... }`, a literal's): its type is the first call's
        int bare = t->kind == TOK_NUMBER || (t->kind == TOK_MINUS && t[1].kind == TOK_NUMBER) ||
                   t->kind == TOK_STRING;
        if (type_first || bare)
        {
            if (pending >= 0)
            {
                const Token *wait = &p->toks[list_nth(&params, (uint32_t)pending)->tok];
                parser_error(p, wait, DIAG_PARAM_NEEDS_TYPE_BEFORE, tok_str(wait), 0);
                break;
            }
            Node *type = bare ? NULL : parse_type(p);
            if (!type && !bare)
            {
                break;
            }
            // A pattern: a literal where the name would be. It binds nothing.
            int negative = p->current->kind == TOK_MINUS && p->current[1].kind == TOK_NUMBER;
            const Token *lit = negative ? p->current + 1 : p->current;
            int is_bool = token_is(lit, "true") || token_is(lit, "false");
            if (lit->kind == TOK_NUMBER || is_bool || (lit->kind == TOK_STRING && !negative))
            {
                uint16_t aux = parse_param_pattern(p, lit, negative, is_bool);
                Node *param = new_Param(tok_idx(p, lit), type, NULL);
                param->flags |= AST_F_MUT | AST_F_PATTERN;
                param->aux = aux;
                list_push(&params, param);
                index++;
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
                continue;
            }
            if (bare)
            {
                parser_error(p, p->current, DIAG_EXPECTED_PATTERN, 0, 0);
                break;
            }
            const Token *name = p->current;
            if (!parser_consume(p, TOK_IDENTIFIER, DIAG_EXPECTED_PARAM_NAME_AFTER_TYPE))
            {
                break;
            }
            if (is_self(name))
            {
                parser_error(p, name, DIAG_SELF_NO_TYPE_FIRST, 0, 0);
                break;
            }
            const Token *tt = &p->toks[type->tok];
            if (type->kind == AST_TypeName && !type->aux && tt->len == name->len &&
                memcmp(text_of(tt), text_of(name), name->len) == 0)
            {
                parser_error(p, name, DIAG_CONTEXT_PARAM_IMMUTABLE, tok_str(name), 0);
                break;
            }
            Node *param = new_Param(tok_idx(p, name), type, NULL);
            param->flags |= AST_F_MUT;
            list_push(&params, param);
            index++;
            if (p->current->kind == TOK_EQ)
            {
                param->Param.deflt = parse_default(p);
                if (!param->Param.deflt)
                {
                    break;
                }
                defaults = 1;
            }
            else if (defaults)
            {
                parser_error(p, name, DIAG_NEEDS_DEFAULT, tok_str(name), 0);
                break;
            }
            // `u32 a, b`: a name alone after a type-first one takes its type, mutable too, as
            // `a, b: u32` gives both theirs. A run of names that ends in `: T` could take either
            // type: an error.
            while (!p->untyped_params && p->current->kind == TOK_COMMA &&
                   p->current[1].kind == TOK_IDENTIFIER &&
                   (p->current[2].kind == TOK_COMMA || p->current[2].kind == TOK_RPAREN))
            {
                const Token *k = p->current + 1;
                while (
                    k[1].kind == TOK_COMMA && k[2].kind == TOK_IDENTIFIER &&
                    (k[3].kind == TOK_COMMA || k[3].kind == TOK_COLON || k[3].kind == TOK_RPAREN))
                {
                    k += 2;
                }
                if (k[1].kind == TOK_COLON)
                {
                    const Token *b = p->current + 1;
                    parser_error(p, b, DIAG_AMBIGUOUS_TYPE, tok_str(b), 0);
                    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
                    {
                        parser_advance(p); // to the list's end: the rest is not read as a body
                    }
                    break;
                }
                parser_advance(p); // ,
                const Token *more = p->current;
                parser_advance(p);
                if (is_self(more))
                {
                    parser_error(p, more, DIAG_SELF_FIRST, 0, 0);
                    break;
                }
                Node *also = new_Param(tok_idx(p, more), type, NULL);
                also->flags |= AST_F_MUT;
                list_push(&params, also);
                index++;
            }
            if (p->panic)
            {
                break;
            }
            if (!parser_match(p, TOK_COMMA))
            {
                break;
            }
            continue;
        }

        const Token *name = p->current;
        if (!parser_consume(p, TOK_IDENTIFIER, DIAG_EXPECTED_PARAM_NAME))
        {
            break;
        }

        Node *param = new_Param(tok_idx(p, name), NULL, NULL);
        int self = is_self(name);
        list_push(&params, param);
        int mine = (int)params.count - 1; // the parameter is in the list: reached by index

        if (self)
        {
            if (index != 0)
            {
                parser_error(p, name, DIAG_SELF_FIRST, 0, 0);
                break;
            }
            *has_self = 1;
        }

        if (parser_match(p, TOK_COLON))
        {
            Node *type = parse_type(p);
            if (!type)
            {
                break;
            }
            param->Param.type = type;
            for (int i = pending; i >= 0 && i < mine; i++)
            {
                list_nth(&params, (uint32_t)i)->Param.type = type; // a type applies backwards
            }
            if (p->current->kind == TOK_EQ)
            {
                if (pending >= 0)
                {
                    parser_error(p, p->current, DIAG_DEFAULT_OF_ONE, 0, 0);
                    break;
                }
                param->Param.deflt = parse_default(p);
                if (!param->Param.deflt)
                {
                    break;
                }
                defaults = 1;
            }
            else if (defaults && !self)
            {
                parser_error(p, name, DIAG_NEEDS_DEFAULT, tok_str(name), 0);
                break;
            }
            pending = -1;
        }
        else if (!self && pending < 0)
        {
            pending = mine;
        }

        index++;
        if (!parser_match(p, TOK_COMMA))
        {
            break;
        }
    }

    p->paren_depth--;
    if (p->panic)
    {
        return NULL;
    }
    if (pending >= 0 && !p->untyped_params)
    {
        const Token *name = &p->toks[list_nth(&params, (uint32_t)pending)->tok];
        parser_error(p, name, DIAG_PARAM_NEEDS_TYPE, tok_str(name), 0);
        return NULL;
    }
    parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_AFTER_PARAMS);
    // A parameter named exactly like its (simple) type is a context parameter.
    for (Node *n = params.head; n; n = n->next)
    {
        const Node *type = n->Param.type;
        if (type && !(n->flags & AST_F_MUT) && type->kind == AST_TypeName && !type->aux)
        {
            const Token *name = &p->toks[n->tok], *tn = &p->toks[type->tok];
            if (name->len == tn->len && memcmp(text_of(name), text_of(tn), name->len) == 0)
            {
                n->flags |= AST_F_CONTEXT;
            }
        }
    }
    return params.head;
}

static int is_nil_type(const Parser *p, const Node *type)
{
    return type->kind == AST_TypeName && !type->aux && token_is(&p->toks[type->tok], "nil");
}

// The result after `:`. `T, error` can fail and `T, nil` is a value or nothing: a type and a
// flag. Any other list is a union with no name, which can fail too (`A, B, error`).
static Node *parse_result(Parser *p, int *fails, int *gives_nil)
{
    Node *type = parse_type(p);
    if (!type || p->current->kind != TOK_COMMA)
    {
        return type;
    }
    uint32_t tok = type->tok;
    List sides = {0};
    list_push(&sides, type);
    while (!*fails && p->current->kind == TOK_COMMA && type_starts_at(p->current + 1))
    {
        parser_advance(p);
        if (token_is(p->current, "error"))
        {
            parser_advance(p);
            *fails = 1;
            break;
        }
        Node *side = parse_type(p);
        if (!side)
        {
            return NULL;
        }
        list_push(&sides, side);
    }
    uint32_t n = sides.count;
    if (n == 2 && !*fails && is_nil_type(p, list_nth(&sides, 1)) &&
        !is_nil_type(p, list_nth(&sides, 0)))
    {
        *gives_nil = 1;
        n = 1;
    }
    if (n == 1)
    {
        sides.head->next = NULL;
        return sides.head;
    }
    for (const Node *side = sides.head; side; side = side->next)
    {
        if (side->kind != AST_TypeName || side->aux)
        {
            parser_error(p, &p->toks[side->tok], DIAG_UNNAMED_SIDE, 0, 0);
            return NULL;
        }
    }
    return new_TypeUnion(tok, sides.head);
}

static int is_body_start(const Token *t)
{
    return t->kind == TOK_LBRACE;
}

// Everything after the method name. `flags` carries AST_F_MUT for the type-first form, in which
// case `ret` is the type that was already parsed.
static Node *parse_method(Parser *p, const Token *name, Node *ret, uint8_t flags)
{
    int has_self = 0;
    Node *body = NULL;
    int fails = 0, gives_nil = 0;
    Node *params = parse_params(p, &has_self);

    if (p->panic)
    {
        return NULL;
    }

    if (flags & AST_F_MUT)
    {
        if (parser_match(p, TOK_COLON))
        {
            body = parse_expression(p); // T name(params): expr
            flags |= AST_F_ONELINE;
        }
        else if (is_body_start(p->current))
        {
            body = parse_block(p);
        }
        else
        {
            parser_error(p, p->current, DIAG_EXPECTED_BODY_TYPE_FIRST, tok_str(name), 0);
        }
    }
    else
    {
        if (parser_match(p, TOK_COLON))
        {
            if (p->current->nl || !type_starts_at(p->current))
            {
                parser_error(p, p->previous, DIAG_EXPECTED_RETURN_TYPE, 0, 0);
                return NULL;
            }
            ret = parse_result(p, &fails, &gives_nil);
        }
        else if (!is_body_start(p->current) && !p->current->nl && type_starts_at(p->current))
        {
            ret = parse_type(p); // keyword profile: fun name(params) T { ... }
        }
        if (!p->panic && ret && ret->kind == AST_TypeStruct && !is_body_start(p->current) &&
            !fails && !gives_nil)
        {
            // `vec(T: type): struct { ... }`: no body, the struct is what it gives (a type
            // function)
            return new_TypefnDecl(tok_idx(p, name), params, ret);
        }

        if (!p->panic && !is_body_start(p->current))
        {
            parser_error(p, p->current, DIAG_EXPECTED_BODY, tok_str(name), 0);
        }
        if (!p->panic)
        {
            body = parse_block(p);
        }
    }

    if (p->panic || !body)
    {
        return NULL;
    }

    Node *sig = new_Sig(tok_idx(p, name), ret, body);
    Node *method = new_MethodDecl(tok_idx(p, name), params, sig);
    method->flags |= (uint8_t)(flags | (has_self ? AST_F_SELF : 0));
    sig->aux |= (uint16_t)((fails ? SIG_FAILS : 0) | (gives_nil ? SIG_NIL : 0));
    return method;
}

static Node *parse_initializer(Parser *p)
{
    return parser_match(p, TOK_EQ) ? parse_expression(p) : NULL;
}

// `@ n`: where a field (an offset) or a device (an address) is placed. NULL if there is no `@`.
static Node *parse_place(Parser *p)
{
    if (p->current->kind != TOK_AT || p->current->nl)
    {
        return NULL;
    }
    parser_advance(p);
    if (p->current->kind != TOK_NUMBER || p->current->nl)
    {
        parser_error(p, p->previous, DIAG_EXPECTED_PLACE_NUMBER, 0, 0);
        return NULL;
    }
    Node *n = new_NumberLit(tok_idx(p, p->current));
    parser_advance(p);
    return n;
}

// name: A, B, nil    after its first side's type: the union, a struct with a field per side.
static Node *parse_union(Parser *p, const Token *name, const Token *colon, Node *type)
{
    List sides = {0};
    int nil_at = -1, count = 0;
    for (;;)
    {
        const Token *side = &p->toks[type->tok];
        if (token_is(side, "nil") && type->kind == AST_TypeName)
        {
            if (nil_at >= 0)
            {
                parser_error(p, side, DIAG_UNION_ONE_NIL, 0, 0);
                return NULL;
            }
            nil_at = count;
        }
        else if (type->kind != AST_TypeName || type->aux)
        {
            parser_error(p, side, DIAG_UNNAMED_SIDE, 0, 0);
            return NULL;
        }
        else
        {
            Node *f = new_FieldDecl(type->tok, type, NULL);
            f->flags |= AST_F_MUT; // whoever may write the union may write the side it has open
            list_push(&sides, f);
        }
        if (++count > MAX_SIDES)
        {
            parser_error(p, side, DIAG_UNION_TOO_MANY_SIDES, "60", 0);
            return NULL;
        }
        if (p->current->nl || !parser_match(p, TOK_COMMA))
        {
            break;
        }
        if (!type_starts_at(p->current))
        {
            parser_error(p, p->current, DIAG_UNION_EXPECTED_TYPE, 0, 0);
            return NULL;
        }
        type = parse_type(p);
        if (!type)
        {
            return NULL;
        }
    }
    Node *word = new_Side(tok_idx(p, colon));
    list_push(&sides, new_FieldDecl(tok_idx(p, colon), word, NULL));
    Node *decl = new_StructDecl(tok_idx(p, name), sides.head);
    decl->aux = (uint16_t)(DECL_UNION | (nil_at + 1));
    return decl;
}

// name: T    a, b: T    name: struct { ... }
// The names go straight onto `into`: a grouped declaration is several elements of that list.
static int parse_type_last(Parser *p, DeclContext ctx, List *into)
{
    uint32_t first_tok = tok_idx(p, p->current); // the names are every other token from here
    uint32_t count = 0;

    do
    {
        if (!parser_consume(p, TOK_IDENTIFIER, DIAG_EXPECTED_NAME))
        {
            return 0;
        }
        count++;
    } while (parser_match(p, TOK_COMMA));

    const Token *colon = p->current;
    if (!parser_consume(p, TOK_COLON, DIAG_EXPECTED_COLON_AFTER_NAME))
    {
        return 0;
    }
    if (p->current->nl || !type_starts_at(p->current))
    {
        parser_error(p, p->previous, DIAG_EXPECTED_TYPE_AFTER_COLON, 0, 0);
        return 0;
    }

    if (count == 1 && p->current->kind == TOK_STRUCT)
    {
        parser_advance(p);
        Node *members = parse_struct_body(p);
        if (p->panic)
        {
            return 0;
        }
        list_push(into, new_StructDecl(first_tok, members));
        return 1;
    }

    Node *type = parse_type(p);
    if (!type)
    {
        return 0;
    }
    if (ctx == DECL_TOP && count == 1 && p->current->kind == TOK_COMMA && !p->current->nl)
    {
        Node *u = parse_union(p, &p->toks[first_tok], colon, type);
        list_push(into, u);
        return u != NULL;
    }
    Node *place = parse_place(p);
    if (place && count > 1)
    {
        parser_error(p, p->previous, DIAG_PLACED_ONE_NAME, 0, 0);
        return 0;
    }
    Node *init = place ? place : parse_initializer(p);
    if (p->panic)
    {
        return 0;
    }
    const Token *tt = &p->toks[type->tok];
    int alias = ctx == DECL_TOP && !init &&
                !(type->kind == AST_TypeName && !type->aux &&
                  (token_is(tt, "error") || token_is(tt, "type")));
    // A grouped declaration shares one type (and initializer) node between its names.
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t tok = first_tok + 2 * i;
        Node *n = alias ? new_TypeAlias(tok, type) : new_FieldDecl(tok, type, init);
        n->flags |= place ? AST_F_PLACED : 0;
        list_push(into, n);
    }
    return 1;
}

// T name    T name(params) ...
static Node *parse_type_first(Parser *p)
{
    const Token *start = p->current;
    Node *type = parse_type(p);

    if (!type)
    {
        return NULL;
    }
    if (p->current->kind != TOK_IDENTIFIER || p->current->nl)
    {
        parser_error(p, start, DIAG_EXPECTED_DECLARATION, 0, 0);
        return NULL;
    }

    const Token *name = p->current;
    parser_advance(p);

    if (p->current->kind == TOK_LPAREN && !p->current->nl)
    {
        return parse_method(p, name, type, AST_F_MUT);
    }

    Node *place = parse_place(p);
    Node *init = place ? place : parse_initializer(p);
    if (p->panic)
    {
        return NULL;
    }
    Node *field = new_FieldDecl(tok_idx(p, name), type, init);
    field->flags |= (uint8_t)(AST_F_MUT | (place ? AST_F_PLACED : 0));
    return field;
}

// ---- locals --------------------------------------------------------------------------------
//
// In a block, a local is declared the way a module-level variable is, and the same rule says
// whether it can be assigned to:
//   name: T = value     immutable (type last); it needs its value
//   T name = value      mutable (type first)
//   T name              mutable, starting at zero
// (and `name := value`, the type taken from the value). The node is the module level's FieldDecl.

// Does a statement starting at `t` declare a local? `name:` or `name,` cannot start an
// expression; a type followed by a name on the same line (`u8 x`, `pkg.T x`, `[]u8 s`, `*T p`)
// cannot either. `*p = 3` stays an assignment: no name follows the type.
int local_decl_at(const Token *t)
{
    if (t->kind == TOK_IDENTIFIER && t[1].kind == TOK_COMMA && t[2].kind == TOK_IDENTIFIER &&
        t[3].kind == TOK_DEFINE)
    {
        return 0; // `n, e := f()`: a binding of a value and its error
    }
    if (t->kind == TOK_IDENTIFIER && !t[1].nl && (t[1].kind == TOK_COLON || t[1].kind == TOK_COMMA))
    {
        return !(t[1].kind == TOK_COLON && t[2].kind == TOK_LBRACE); // `c: {`: the old match form
    }
    const Token *k = t;
    for (;;)
    {
        if (k->kind == TOK_STAR)
        {
            k++;
        }
        else if (k->kind == TOK_LBRACKET && k[1].kind == TOK_RBRACKET)
        {
            k += 2;
        }
        else if (k->kind == TOK_LBRACKET &&
                 (k[1].kind == TOK_NUMBER || k[1].kind == TOK_IDENTIFIER || k[1].kind == TOK_DOT ||
                  k[1].kind == TOK_DOTDOT) &&
                 k[2].kind == TOK_RBRACKET) // [N]T, [.]T, [..]T
        {
            k += 3;
        }
        else if (k->kind == TOK_LBRACKET && k[1].kind == TOK_IDENTIFIER && k[2].kind == TOK_DOT &&
                 k[3].kind == TOK_IDENTIFIER && k[4].kind == TOK_RBRACKET) // [xs.len]T
        {
            k += 5;
        }
        else if (k->kind == TOK_LBRACKET &&
                 (k[1].kind == TOK_NUMBER || k[1].kind == TOK_IDENTIFIER ||
                  k[1].kind == TOK_LPAREN) &&
                 length_bracket_end(k) && !length_bracket_end(k)->nl) // [N + 1]T
        {
            k = length_bracket_end(k);
        }
        else
        {
            break;
        }
    }
    if (k->kind != TOK_IDENTIFIER)
    {
        return 0;
    }
    k++;
    if (k->kind == TOK_LPAREN && !k->nl) // `pair(u64) q`: a type function's struct, then a name
    {
        int depth = 0;
        for (; k->kind != TOK_EOF; k++)
        {
            if (k->nl && depth)
            {
                return 0;
            }
            depth += k->kind == TOK_LPAREN || k->kind == TOK_LBRACKET;
            depth -= k->kind == TOK_RPAREN || k->kind == TOK_RBRACKET;
            if (depth == 0)
            {
                break;
            }
        }
        if (k->kind == TOK_EOF)
        {
            return 0;
        }
        k++;
        return k->kind == TOK_IDENTIFIER && !k->nl &&
               (k[1].kind == TOK_EQ || k[1].kind == TOK_COMMA || k[1].nl ||
                k[1].kind == TOK_RBRACE || k[1].kind == TOK_SEMICOLON);
    }
    while (k->kind == TOK_DOT && !k->nl && k[1].kind == TOK_IDENTIFIER)
    {
        k += 2;
    }
    return k->kind == TOK_IDENTIFIER && !k->nl;
}

// One local onto `into` (see above). Returns 0 after reporting what is wrong with it.
int parse_local(Parser *p, List *into)
{
    uint32_t first = into->count;
    const Token *t = p->current;
    if (t->kind == TOK_IDENTIFIER && (t[1].kind == TOK_COLON || t[1].kind == TOK_COMMA))
    {
        if (!parse_type_last(p, DECL_STRUCT, into))
        {
            return 0;
        }
    }
    else
    {
        Node *decl = parse_type_first(p);
        if (!decl || p->panic)
        {
            return 0;
        }
        list_push(into, decl);
        // `u32 a, b`: more names of the same type, each mutable and starting at zero
        while (decl->kind == AST_FieldDecl && !decl->FieldDecl.init &&
               p->current->kind == TOK_COMMA && !p->current->nl &&
               p->current[1].kind == TOK_IDENTIFIER && !p->current[1].nl)
        {
            parser_advance(p); // ,
            Node *more = new_FieldDecl(tok_idx(p, p->current), decl->FieldDecl.type, NULL);
            more->flags |= AST_F_MUT;
            parser_advance(p);
            list_push(into, more);
        }
        if (into->count - first > 1 &&
            (p->current->kind == TOK_EQ || p->current->kind == TOK_COMMA))
        {
            parser_error(p, p->current, DIAG_LOCALS_START_AT_ZERO, 0, 0);
            list_truncate(into, first);
            return 0;
        }
    }

    DiagCode wrong = DIAG__COUNT;
    const Node *d = list_nth(into, first);
    if (into->count - first > 1 && !(d->flags & AST_F_MUT))
    {
        wrong = DIAG_LOCAL_ONE_NAME;
    }
    else if (d->kind == AST_StructDecl)
    {
        wrong = DIAG_LOCAL_STRUCT;
    }
    else if (d->kind == AST_MethodDecl)
    {
        wrong = DIAG_LOCAL_FUNCTION;
    }
    else if (d->flags & AST_F_PLACED)
    {
        wrong = DIAG_LOCAL_DEVICE;
    }
    else if (!(d->flags & AST_F_MUT) && !(d->kind == AST_FieldDecl && d->FieldDecl.init))
    {
        wrong = DIAG_LOCAL_NEEDS_VALUE;
    }
    if (wrong != DIAG__COUNT)
    {
        parser_error(p, &p->toks[d->tok], wrong, 0, 0);
        list_truncate(into, first);
        return 0;
    }
    return 1;
}

// name := value      name, error := value
Node *parse_define(Parser *p)
{
    const Token *name = p->current;
    Node *second = NULL;
    parser_advance(p);                 // name
    if (p->current->kind == TOK_COMMA) // `n, e := f()`: the value and the error
    {
        parser_advance(p);
        second = new_Ident(tok_idx(p, p->current));
        parser_advance(p);
    }
    parser_advance(p); // :=
    Node *value = parse_expression(p);
    if (!value)
    {
        return NULL;
    }
    return new_Define(tok_idx(p, name), value, second);
}

// items := item (',' item)*      item := name [ 'as' name ]
//
// Called just after the '(' token `open`; stops at the closing ')' without consuming it. A
// malformed item is reported and skipped on its own: the scanner already paired the parentheses,
// so the parser can always find the next ',' or the end of this list and carry on, instead of
// losing the rest of the file.
Node *parse_import_items(Parser *p, const Token *open)
{
    if (p->current->kind == TOK_RPAREN)
    {
        parser_error(p, open, DIAG_IMPORT_LIST_EMPTY, 0, 0);
        p->panic = 0;
        return NULL;
    }
    List items = {0};

    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
    {
        const Token *name = p->current;
        Node *item = NULL;

        if (name->kind == TOK_IDENTIFIER)
        {
            parser_advance(p);
            item = new_ImportItem(tok_idx(p, name), NULL);
            if (parser_match(p, TOK_AS))
            {
                if (p->current->kind == TOK_IDENTIFIER)
                {
                    item->ImportItem.alias = new_Ident(tok_idx(p, p->current));
                    parser_advance(p);
                }
                else
                {
                    parser_error(p, p->current, DIAG_EXPECTED_ALIAS, 0, 0);
                }
            }
        }
        else
        {
            parser_error(p, name, DIAG_EXPECTED_IMPORT_NAME, 0, 0);
        }

        if (!p->panic && p->current->kind != TOK_COMMA && p->current->kind != TOK_RPAREN)
        {
            parser_error(p, p->current, DIAG_EXPECTED_COMMA_IN_IMPORT, 0, 0);
        }

        if (p->panic)
        {
            while (p->current->kind != TOK_EOF && p->current->kind != TOK_COMMA &&
                   p->current->kind != TOK_RPAREN && !(open->match == 0 && p->current->nl))
            {
                parser_skip_one(p);
            }
            p->panic = 0;
        }
        else
        {
            list_push(&items, item);
        }

        if (!parser_match(p, TOK_COMMA))
        {
            break;
        }
    }
    return items.head;
}

// val (a as b, c): import(x).y
static Node *parse_val_decl(Parser *p)
{
    const Token *val = p->current;
    parser_advance(p);

    const Token *open = p->current;
    if (!parser_consume(p, TOK_LPAREN, DIAG_EXPECTED_PAREN_VAL))
    {
        return NULL;
    }
    p->paren_depth++;
    Node *items = parse_import_items(p, open);
    p->paren_depth--;

    if (!parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_VAL_CLOSE) ||
        !parser_consume(p, TOK_COLON, DIAG_EXPECTED_COLON_VAL))
    {
        return NULL;
    }

    Node *source = parse_expression(p);
    if (!source)
    {
        return NULL;
    }
    if (!ast_import_root(source))
    {
        parser_error(p, val, DIAG_VAL_NEEDS_IMPORT, 0, 0);
        return NULL;
    }
    return new_ValDecl(tok_idx(p, val), items, source);
}

// From t, a type that starts with `*` or `[` (`*[..]u8`, `[4]u32`, `**T`): the token after it,
// read without parsing; NULL when t starts no such type. A type alone in a struct is its body.
static const Token *alone_type_end(const Token *t)
{
    if (t->kind != TOK_STAR && t->kind != TOK_LBRACKET)
    {
        return NULL;
    }
    for (;;)
    {
        if (t->kind == TOK_STAR)
        {
            t++;
            continue;
        }
        if (t->kind == TOK_LBRACKET)
        {
            int depth = 0;
            const Token *k = t;
            for (; k->kind != TOK_EOF; k++)
            {
                if (k != t && k->nl)
                {
                    return NULL;
                }
                depth += k->kind == TOK_LBRACKET || k->kind == TOK_LPAREN;
                depth -= k->kind == TOK_RBRACKET || k->kind == TOK_RPAREN;
                if (depth == 0)
                {
                    break;
                }
            }
            if (k->kind == TOK_EOF)
            {
                return NULL;
            }
            t = k + 1;
            continue;
        }
        break;
    }
    if (t->kind != TOK_IDENTIFIER || t->nl)
    {
        return NULL;
    }
    t++;
    while (t->kind == TOK_DOT && !t->nl && t[1].kind == TOK_IDENTIFIER)
    {
        t += 2;
    }
    return t;
}

// '{' member* '}' with ',', ';' or a newline between members.
static Node *parse_struct_body(Parser *p)
{
    if (!parser_consume(p, TOK_LBRACE, DIAG_EXPECTED_BRACE_STRUCT) || !parser_enter(p))
    {
        return NULL;
    }
    List members = {0};
    int saved_paren_depth = p->paren_depth;
    p->paren_depth = 0;

    while (p->current->kind != TOK_RBRACE && p->current->kind != TOK_EOF)
    {
        if (parser_match(p, TOK_COMMA) || parser_match(p, TOK_SEMICOLON))
        {
            continue;
        }

        const Token *first = p->current;
        const Token *after = alone_type_end(first);
        if (after && (after->kind == TOK_COMMA || after->kind == TOK_RBRACE ||
                      after->kind == TOK_SEMICOLON || after->nl))
        {
            // `*[..]u8` alone: the struct's nameless field, its body (FIELD_BODY)
            Node *type = parse_type(p);
            if (type)
            {
                Node *body = new_FieldDecl(tok_idx(p, first), type, NULL);
                body->flags |= AST_F_MUT;
                body->aux = FIELD_BODY;
                list_push(&members, body);
                continue;
            }
            parser_synchronize(p);
            continue;
        }
        parse_declaration(p, DECL_STRUCT, &members);
        if (p->panic)
        {
            parser_synchronize(p);
            continue;
        }

        TokenKind k = (TokenKind)p->current->kind;
        if (k != TOK_RBRACE && k != TOK_COMMA && k != TOK_SEMICOLON && k != TOK_EOF &&
            !p->current->nl)
        {
            parser_error(p, p->current, DIAG_EXPECTED_COMMA_IN_STRUCT, 0, 0);
            parser_synchronize(p);
        }
    }

    p->paren_depth = saved_paren_depth;
    parser_leave(p);
    parser_consume(p, TOK_RBRACE, DIAG_EXPECTED_BRACE_STRUCT_CLOSE);
    return members.head;
}

// `assert(sizeof(header) == 16)`, `std.debug.assert(ok)`: a call that ends its line, at module
// level. It is a statement the compiler runs. A declaration of that shape would have no body, so
// the two never meet.
static int call_statement_at(Parser *p, const Token *t)
{
    while (t->kind == TOK_IDENTIFIER && t[1].kind == TOK_DOT && !t[1].nl)
    {
        t += 2;
    }
    if (t->kind != TOK_IDENTIFIER || t[1].kind != TOK_LPAREN || t[1].nl || !t[1].match)
    {
        return 0;
    }
    const Token *after = p->toks + t[1].match + 1;
    // (a body that opens on the next line still makes it a declaration)
    return after->kind == TOK_EOF || (after->nl && after->kind != TOK_LBRACE);
}

static Node *parse_declaration_one(Parser *p, DeclContext ctx)
{
    const Token *t = p->current;
    if (ctx == DECL_TOP && t->kind == TOK_IDENTIFIER && call_statement_at(p, t))
    {
        return parse_expression(p);
    }
    // `point{ x, y }` alone on its line: the face of point's data (the members seen outside it)
    if (ctx == DECL_TOP && t->kind == TOK_IDENTIFIER && t[1].kind == TOK_LBRACE &&
        t->start + t->len == t[1].start)
    {
        return parse_expression(p);
    }

    switch (t->kind)
    {
    case TOK_VAL:
    case TOK_IMPORT:
    case TOK_WRITE:
        if (ctx != DECL_TOP)
        {
            parser_error(p, t, DIAG_ONLY_MEMBERS_IN_STRUCT, 0, 0);
            return NULL;
        }
        return t->kind == TOK_VAL ? parse_val_decl(p) : parse_expression(p);

    case TOK_FUNCTION:
        parser_advance(p);
        t = p->current;
        if (!parser_consume(p, TOK_IDENTIFIER, DIAG_EXPECTED_FUN_NAME))
        {
            return NULL;
        }
        return parse_method(p, t, NULL, 0);

    case TOK_IDENTIFIER:
        switch (t[1].kind)
        {
        case TOK_DEFINE:
            return parse_define(p);
        case TOK_COLON:
        case TOK_COMMA:
            return NULL; // handled by parse_declaration
        case TOK_LPAREN:
            if (type_apply_end(t))
            {
                return parse_type_first(p); // `vec(u8) items`, `vec(u32) made(u32 n) { }`
            }
            if (!t[1].nl)
            {
                parser_advance(p);
                return parse_method(p, t, NULL, 0);
            }
            break;
        default:
            break;
        }
        return parse_type_first(p);

    case TOK_LBRACKET:
    case TOK_STAR:
        return parse_type_first(p);

    default:
        parser_error(p, t, DIAG_EXPECTED_DECLARATION, 0, 0);
        return NULL;
    }
}

// Parses one declaration into `into` (grouped fields, `a, b: T`, are several). 0 on an error,
// after which nothing of it is on the list.
int parse_declaration(Parser *p, DeclContext ctx, List *into)
{
    const Token *t = p->current;
    if (t->kind == TOK_IDENTIFIER && (t[1].kind == TOK_COLON || t[1].kind == TOK_COMMA))
    {
        return parse_type_last(p, ctx, into);
    }
    Node *decl = parse_declaration_one(p, ctx);
    if (p->panic || !decl)
    {
        return 0;
    }
    list_push(into, decl);
    // `u64 a, b, c`: type first, grouped. A bare name after a comma takes the same type (one type
    // node, as `a, b: T` shares); a name followed by ':' or '(' starts a member of its own.
    if (decl->kind == AST_FieldDecl && (decl->flags & AST_F_MUT) && !decl->FieldDecl.init)
    {
        Node *type = decl->FieldDecl.type;
        while (p->current->kind == TOK_COMMA && p->current[1].kind == TOK_IDENTIFIER)
        {
            const Token *after = &p->current[2];
            if (!(after->nl || after->kind == TOK_COMMA || after->kind == TOK_RBRACE ||
                  after->kind == TOK_SEMICOLON || after->kind == TOK_EOF))
            {
                break;
            }
            parser_advance(p); // ','
            const Token *name = p->current;
            parser_advance(p);
            Node *field = new_FieldDecl(tok_idx(p, name), type, NULL);
            field->flags |= AST_F_MUT;
            list_push(into, field);
        }
    }
    return 1;
}
