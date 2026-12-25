// parse_decl.c (v2): declarations.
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
#include "v2/compiler/syntax/parser/parser.h"

static NodeId parse_struct_body(Parser *p);

// `[N + 1]T`, `[xs.len - 1]T`: a length written as an expression (the owner, after R41). From the
// '[' at t, the token after its ']' when what is between reads as a length, on one line, with no
// braces, no assignment and no comma (an array literal `[a, b]` has one); else NULL.
const Token *length_bracket_end(const Token *t)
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
const Token *type_apply_end(const Token *t)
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
        if (depth == 1 && (k->kind == TOK_COLON || k->kind == TOK_EQ || k->kind == TOK_DEFINE ||
                           k->kind == TOK_NUMBER || k->kind == TOK_STRING || k->kind == TOK_LBRACE ||
                           (k->kind == TOK_IDENTIFIER && k[1].kind == TOK_IDENTIFIER) ||
                           (k->kind == TOK_IDENTIFIER && is_self_token(TSTART(k), k->len))))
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
        const Token *after = (t[1].kind == TOK_NUMBER || t[1].kind == TOK_IDENTIFIER || t[1].kind == TOK_LPAREN)
                                 ? length_bracket_end(t)
                                 : NULL; // `[N + 1]T`: the element's type follows on the line
        return after && !after->nl && after > t + 2 && type_starts_at(after);
    }
    default:
        return 0;
    }
}

// type := '[' ']' type | '[' length ']' type | '*' type | 'struct' '{' members '}' | IDENT ('.' IDENT)*
NodeId parse_type(Parser *p)
{
    Unit *u = p->unit;
    const Token *t = p->current;
    NodeId type = 0;

    if (!parser_enter(p))
    {
        return 0;
    }

    switch (t->kind)
    {
    case TOK_LBRACKET:
        parser_advance(p);
        if (p->current->kind == TOK_NUMBER || p->current->kind == TOK_IDENTIFIER || p->current->kind == TOK_LPAREN) // [N]T, [N + 1]T: an array
        {
            NodeId length = parse_expression(p);
            if (length && parser_consume(p, TOK_RBRACKET, "expected ']' after the array's length"))
            {
                NodeId elem = parse_type(p);
                type = elem ? node_new(u, AST_TYPE_ARRAY, tok_idx(p, t), elem, length) : 0;
            }
            break;
        }
        if (p->current->kind == TOK_DOTDOT) // [..]T: a length only the run knows (the owner, after R39)
        {
            parser_advance(p);
            if (parser_consume(p, TOK_RBRACKET, "expected ']' after '[..' (an array whose length the run knows: [..]T)"))
            {
                NodeId elem = parse_type(p);
                type = elem ? node_new(u, AST_TYPE_SLICE, tok_idx(p, t), elem, 0) : 0;
                if (type)
                {
                    NODE(u, type)->aux = 1;
                }
            }
            break;
        }
        if (p->current->kind == TOK_DOT) // [.]T: a result array whose length the body gives (study, I3)
        {
            parser_advance(p);
            if (parser_consume(p, TOK_RBRACKET, "expected ']' after '[.' (a result array: [.]T)"))
            {
                NodeId elem = parse_type(p);
                type = elem ? node_new(u, AST_TYPE_ARRAY, tok_idx(p, t), elem, 0) : 0;
            }
            break;
        }
        if (parser_consume(p, TOK_RBRACKET, "expected ']' (a slice type is written []T, an array [N]T)"))
        {
            NodeId elem = parse_type(p);
            type = elem ? node_new(u, AST_TYPE_SLICE, tok_idx(p, t), elem, 0) : 0;
        }
        break;
    case TOK_STAR:
    {
        parser_advance(p);
        NodeId elem = parse_type(p);
        type = elem ? node_new(u, AST_TYPE_PTR, tok_idx(p, t), elem, 0) : 0;
        break;
    }
    case TOK_STRUCT:
    {
        parser_advance(p);
        NodeId members = parse_struct_body(p);
        type = p->panic ? 0 : node_new(u, AST_TYPE_STRUCT, tok_idx(p, t), members, 0);
        break;
    }
    case TOK_IDENTIFIER:
    {
        if (t->len == 8 && memcmp(TSTART(t), "function", 8) == 0 && t[1].kind == TOK_LPAREN)
        {
            // `function(T, U): R`: a function given while compiling (context.md §61)
            parser_advance(p);
            parser_advance(p); // '('
            NodeList ps = list_begin();
            while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
            {
                NodeId pt = parse_type(p);
                if (!pt)
                {
                    break;
                }
                node_list_push(u, &ps, pt);
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
            }
            if (!parser_consume(p, TOK_RPAREN, "expected ')' after a function type's parameters"))
            {
                list_abort(&ps);
                break;
            }
            NodeId params = list_finish(u, &ps);
            NodeId result = 0;
            if (p->current->kind == TOK_COLON && !p->current->nl && type_starts_at(p->current + 1))
            {
                parser_advance(p);
                result = parse_type(p);
            }
            type = node_new(u, AST_TYPE_FUNC, tok_idx(p, t), params, result);
            break;
        }
        if (t[1].kind == TOK_LPAREN && t[1].match > tok_idx(p, t + 1) &&
            TOK(u, t[1].match)[1].kind != TOK_DOT)
        {
            // `vec(u8)`: the struct a type function makes, its arguments types (`*point`, `[4]u8`)
            parser_advance(p);
            parser_advance(p); // '('
            NodeList args = list_begin();
            while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
            {
                NodeId at = parse_type(p);
                if (!at)
                {
                    break;
                }
                node_list_push(u, &args, at);
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
            }
            if (!parser_consume(p, TOK_RPAREN, "expected ')' after a type function's types (`vec(u8)`)"))
            {
                list_abort(&args);
                break;
            }
            type = node_new(u, AST_TYPE_APPLY, tok_idx(p, t), list_finish(u, &args), 0);
            break;
        }
        // `T.at(i).of`: a path with a call in it is a value known while compiling whose type is
        // std's type; it stands for the type it describes (std.md §11)
        const Token *k = t + 1;
        int call = 0;
        while (!call && ((k->kind == TOK_DOT && k[1].kind == TOK_IDENTIFIER) || k->kind == TOK_LPAREN))
        {
            if (k->kind == TOK_LPAREN)
            {
                call = 1;
            }
            k += 2;
        }
        if (call)
        {
            NodeId value = parse_expression(p);
            type = value ? node_new(u, AST_TYPE_EXPR, tok_idx(p, t), value, 0) : 0;
            break;
        }
        uint16_t extra = 0;
        parser_advance(p);
        while (p->current->kind == TOK_DOT && !(p->current->nl) &&
               p->current[1].kind == TOK_IDENTIFIER)
        {
            parser_advance(p);
            parser_advance(p);
            extra++;
        }
        type = node_new(u, AST_TYPE_NAME, tok_idx(p, t), 0, 0);
        NODE(u, type)->aux = extra;
        break;
    }
    default:
        parser_error_at(p, t, "expected a type");
        break;
    }

    parser_leave(p);
    return type;
}

// params := '(' [ param (',' param)* ] ')'      param := IDENT [ ':' type ] | type IDENT
//
// The same rule as fields: where the type is written decides mutability.
//   a: u8     immutable parameter       u8 a     mutable parameter (it can be assigned to)
// A type applies backwards to the untyped names before it: (n3, n4: u8).
// `self` is the only parameter that may stay untyped, and it never joins a group:
// (self, n3: u8) leaves self as the owner.
// A parameter's default, after its `=` (study, I6): a literal, which a call that leaves the
// parameter out gets in its place (`u64 i = 4`, `step: i32 = -1`, `[]u8 sep = ", "`).
static NodeId parse_default(Parser *p)
{
    Unit *u = p->unit;
    parser_advance(p); // =
    const Token *at = p->current;
    NodeId v = parse_expression(p);
    if (!v)
    {
        return 0;
    }
    const AstNode *n = NODE(u, v);
    const Token *t = TOK(u, n->tok);
    int literal = n->kind == AST_NUMBER_LIT || n->kind == AST_STRING_LIT ||
                  (n->kind == AST_UNARY_OP && t->kind == TOK_MINUS && NODE(u, n->a)->kind == AST_NUMBER_LIT) ||
                  (n->kind == AST_IDENT && ((t->len == 4 && memcmp(TSTART(t), "true", 4) == 0) ||
                                            (t->len == 5 && memcmp(TSTART(t), "false", 5) == 0)));
    if (!literal)
    {
        parser_error_at(p, at, "a parameter's default is a literal (`u64 i = 4`, `[]u8 sep = \", \"`): "
                               "a value computed at each call is an argument");
        return 0;
    }
    return v;
}

NodeId parse_params(Parser *p, int *has_self)
{
    Unit *u = p->unit;
    int pending = -1; // first name still waiting for its type: an index in the list
    int index = 0;
    int defaults = 0; // a parameter with a default was seen: the ones after it need one

    *has_self = 0;
    if (!parser_consume(p, TOK_LPAREN, "expected '(' to open the parameter list"))
    {
        return 0;
    }
    NodeList params = list_begin();
    p->paren_depth++;

    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
    {
        // Type first: a name cannot be followed by another name, a '.' or start with '*' / '[]'.
        const Token *t = p->current;
        // A literal after the type is a pattern (`u8 fact(u8 0): 1`).
        int type_first =
            type_apply_end(t) != NULL || // `vec(u32) xs`
            (t->kind == TOK_IDENTIFIER && !t[1].nl &&
             (t[1].kind == TOK_IDENTIFIER || t[1].kind == TOK_DOT || t[1].kind == TOK_NUMBER ||
              t[1].kind == TOK_STRING || (t[1].kind == TOK_MINUS && t[2].kind == TOK_NUMBER))) ||
            t->kind == TOK_STAR || (t->kind == TOK_LBRACKET && t[1].kind == TOK_RBRACKET) ||
            (t->kind == TOK_LBRACKET && (t[1].kind == TOK_NUMBER || t[1].kind == TOK_IDENTIFIER ||
                                         t[1].kind == TOK_DOTDOT) &&
             t[2].kind == TOK_RBRACKET); // [N]T: an array, passed by reference ([..]T: refused by the checker)
        // A pattern alone (`(0..10) { ... }`, a literal's): its type is the first call's (context.md §60)
        int bare = t->kind == TOK_NUMBER || (t->kind == TOK_MINUS && t[1].kind == TOK_NUMBER) ||
                   t->kind == TOK_STRING;
        if (type_first || bare)
        {
            if (pending >= 0)
            {
                const Token *wait = TOK(u, list_at(&params, (uint32_t)pending)->tok);
                parser_error_at(p, wait,
                                "parameter '%.*s' needs its type before a type-first parameter",
                                wait->len, TSTART(wait));
                break;
            }
            NodeId type = bare ? 0 : parse_type(p);
            if (!type && !bare)
            {
                break;
            }
            // A pattern: a literal where the name would be. It binds nothing.
            int negative = p->current->kind == TOK_MINUS && p->current[1].kind == TOK_NUMBER;
            const Token *lit = negative ? p->current + 1 : p->current;
            int is_bool = lit->kind == TOK_IDENTIFIER &&
                          ((lit->len == 4 && memcmp(TSTART(lit), "true", 4) == 0) ||
                           (lit->len == 5 && memcmp(TSTART(lit), "false", 5) == 0));
            if (lit->kind == TOK_NUMBER || is_bool || (lit->kind == TOK_STRING && !negative))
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
                NodeId param = node_new(u, AST_PARAM, tok_idx(p, lit), type, 0);
                NODE(u, param)->flags |= AST_F_MUT | AST_F_PATTERN;
                NODE(u, param)->aux = aux;
                node_list_push(u, &params, param);
                index++;
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
                continue;
            }
            if (bare)
            {
                parser_error_at(p, p->current, "expected a pattern: a number, a range or a string");
                break;
            }
            const Token *name = p->current;
            if (!parser_consume(p, TOK_IDENTIFIER, "expected a parameter name after its type"))
            {
                break;
            }
            if (is_self_token(TSTART(name), name->len))
            {
                parser_error_at(p, name, "'self' has no type-first form: write `self` or `self: T`");
                break;
            }
            const Token *tt = TOK(u, NODE(u, type)->tok);
            if (NODE(u, type)->kind == AST_TYPE_NAME && !NODE(u, type)->aux && tt->len == name->len &&
                memcmp(TSTART(tt), TSTART(name), name->len) == 0)
            {
                parser_error_at(p, name,
                                "a context parameter is immutable: write `%.*s: %.*s` (type last)",
                                name->len, TSTART(name), name->len, TSTART(name));
                break;
            }
            NodeId param = node_new(u, AST_PARAM, tok_idx(p, name), type, 0);
            NODE(u, param)->flags |= AST_F_MUT;
            node_list_push(u, &params, param);
            index++;
            if (p->current->kind == TOK_EQ)
            {
                list_at(&params, params.count - 1)->b = parse_default(p);
                if (!list_at(&params, params.count - 1)->b)
                {
                    break;
                }
                defaults = 1;
            }
            else if (defaults)
            {
                parser_error_at(p, name, "'%.*s' comes after a parameter with a default, so it needs one too",
                                name->len, TSTART(name));
                break;
            }
            // `u32 a, b`: a name alone after a type-first one takes its type, mutable too (study,
            // I5), as `a, b: u32` gives both theirs. A run of names that ends in `: T` could take
            // either type: an error.
            while (!p->untyped_params && p->current->kind == TOK_COMMA &&
                   p->current[1].kind == TOK_IDENTIFIER &&
                   (p->current[2].kind == TOK_COMMA || p->current[2].kind == TOK_RPAREN))
            {
                const Token *k = p->current + 1;
                while (k[1].kind == TOK_COMMA && k[2].kind == TOK_IDENTIFIER &&
                       (k[3].kind == TOK_COMMA || k[3].kind == TOK_COLON || k[3].kind == TOK_RPAREN))
                {
                    k += 2;
                }
                if (k[1].kind == TOK_COLON)
                {
                    const Token *b = p->current + 1;
                    parser_error_at(p, b,
                                    "'%.*s' could take the type before it or the one after: write its type "
                                    "(`T %.*s` or `%.*s: T`)",
                                    b->len, TSTART(b), b->len, TSTART(b), b->len, TSTART(b));
                    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
                    {
                        parser_advance(p); // to the list's end: the rest is not read as a body
                    }
                    break;
                }
                parser_advance(p); // ,
                const Token *more = p->current;
                parser_advance(p);
                if (is_self_token(TSTART(more), more->len))
                {
                    parser_error_at(p, more, "'self' must be the first parameter");
                    break;
                }
                NodeId also = node_new(u, AST_PARAM, tok_idx(p, more), type, 0);
                NODE(u, also)->flags |= AST_F_MUT;
                node_list_push(u, &params, also);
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
        if (!parser_consume(p, TOK_IDENTIFIER, "expected a parameter name"))
        {
            break;
        }

        NodeId param = node_new(u, AST_PARAM, tok_idx(p, name), 0, 0);
        int is_self = is_self_token(TSTART(name), name->len);
        node_list_push(u, &params, param);
        int mine = (int)params.count - 1; // the parameter is staged now: reached by index

        if (is_self)
        {
            if (index != 0)
            {
                parser_error_at(p, name, "'self' must be the first parameter");
                break;
            }
            *has_self = 1;
        }

        if (parser_match(p, TOK_COLON))
        {
            NodeId type = parse_type(p);
            if (!type)
            {
                break;
            }
            list_at(&params, (uint32_t)mine)->a = type;
            for (int i = pending; i >= 0 && i < mine; i++)
            {
                list_at(&params, (uint32_t)i)->a = type; // a type applies backwards
            }
            if (p->current->kind == TOK_EQ)
            {
                if (pending >= 0)
                {
                    parser_error_at(p, p->current, "a default is one parameter's: give the names their own types");
                    break;
                }
                list_at(&params, (uint32_t)mine)->b = parse_default(p);
                if (!list_at(&params, (uint32_t)mine)->b)
                {
                    break;
                }
                defaults = 1;
            }
            else if (defaults && !is_self)
            {
                parser_error_at(p, name, "'%.*s' comes after a parameter with a default, so it needs one too",
                                name->len, TSTART(name));
                break;
            }
            pending = -1;
        }
        else if (!is_self && pending < 0)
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
        list_abort(&params);
        return 0;
    }
    if (pending >= 0 && !p->untyped_params)
    {
        const Token *name = TOK(u, list_at(&params, (uint32_t)pending)->tok);
        parser_error_at(p, name, "parameter '%.*s' needs a type", name->len, TSTART(name));
        list_abort(&params);
        return 0;
    }
    parser_consume(p, TOK_RPAREN, "expected ')' after the parameters");
    NodeId head = list_finish(u, &params);
    // A parameter named exactly like its (simple) type is a context parameter.
    for (NodeId id = head; id; id = NEXT(u, id))
    {
        AstNode *n = NODE(u, id);
        if (n->a && !(n->flags & AST_F_MUT) && NODE(u, n->a)->kind == AST_TYPE_NAME &&
            !NODE(u, n->a)->aux)
        {
            const Token *name = TOK(u, n->tok), *type = TOK(u, NODE(u, n->a)->tok);
            if (name->len == type->len && memcmp(TSTART(name), TSTART(type), name->len) == 0)
            {
                n->flags |= AST_F_CONTEXT;
            }
        }
    }
    return head;
}

static int token_is(const Token *t, const char *s)
{
    size_t n = strlen(s);
    return t->kind == TOK_IDENTIFIER && t->len == n && memcmp(TSTART(t), s, n) == 0;
}

static int is_nil_type(const Unit *u, const AstNode *type)
{
    return type->kind == AST_TYPE_NAME && !type->aux && token_is(TOK(u, type->tok), "nil");
}

#define UNNAMED_SIDE \
    "a union's side is named by its type, and this type has no name: declare one, `text: []u8`, and write `text` here"

// The result after `:`. `T, error` can fail (guards.md §5) and `T, nil` is a value or nothing (U1):
// a type and a flag. Any other list is a union with no name (U2), which can fail too
// (`A, B, error`).
static NodeId parse_result(Parser *p, int *fails, int *gives_nil)
{
    Unit *u = p->unit;
    NodeId type = parse_type(p);
    if (!type || p->current->kind != TOK_COMMA)
    {
        return type;
    }
    uint32_t tok = NODE(u, type)->tok;
    NodeList sides = list_begin();
    node_list_push(u, &sides, type);
    while (!*fails && p->current->kind == TOK_COMMA && type_starts_at(p->current + 1))
    {
        parser_advance(p);
        if (token_is(p->current, "error"))
        {
            parser_advance(p);
            *fails = 1;
            break;
        }
        NodeId side = parse_type(p);
        if (!side)
        {
            list_abort(&sides);
            return 0;
        }
        node_list_push(u, &sides, side);
    }
    uint32_t n = sides.count;
    if (n == 2 && !*fails && is_nil_type(u, list_at(&sides, 1)) && !is_nil_type(u, list_at(&sides, 0)))
    {
        *gives_nil = 1;
        n = 1;
    }
    if (n == 1)
    {
        list_truncate(&sides, 1);
        return list_finish(u, &sides);
    }
    for (uint32_t i = 0; i < n; i++)
    {
        const AstNode *side = list_at(&sides, i);
        if (side->kind != AST_TYPE_NAME || side->aux)
        {
            parser_error_at(p, TOK(u, side->tok), UNNAMED_SIDE);
            list_abort(&sides);
            return 0;
        }
    }
    return node_new(u, AST_TYPE_UNION, tok, list_finish(u, &sides), 0);
}

// Everything after the method name. `flags` carries AST_F_MUT for the type-first form, in
// which case `ret` is the type that was already parsed.
static NodeId parse_method(Parser *p, const Token *name, NodeId ret, uint8_t flags)
{
    Unit *u = p->unit;
    int has_self = 0;
    NodeId body = 0;
    int deferred = 0, fails = 0, gives_nil = 0;
    NodeId params = parse_params(p, &has_self);

    if (p->panic)
    {
        return 0;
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
            body = parse_body(p, &deferred);
        }
        else
        {
            parser_error_at(p, p->current,
                            "expected '{' or ': expression' after the parameters of '%.*s'",
                            name->len, TSTART(name));
        }
    }
    else
    {
        if (parser_match(p, TOK_COLON))
        {
            if ((p->current->nl) || !type_starts_at(p->current))
            {
                parser_error_at(p, p->previous, "expected a return type after ':'");
                return 0;
            }
            ret = parse_result(p, &fails, &gives_nil);
        }
        else if (!is_body_start(p->current) && !(p->current->nl) && type_starts_at(p->current))
        {
            ret = parse_type(p); // keyword profile: fun name(params) T { ... }
        }
        if (!p->panic && ret && NODE(u, ret)->kind == AST_TYPE_STRUCT && !is_body_start(p->current) && !fails &&
            !gives_nil)
        {
            // `vec(T: type): struct { ... }`: no body, the struct is what it gives (a type function)
            return node_new(u, AST_TYPEFN_DECL, tok_idx(p, name), params, ret);
        }

        if (!p->panic && !is_body_start(p->current))
        {
            parser_error_at(p, p->current,
                            "expected '{' to open the body of '%.*s' (a one-line body needs the "
                            "type-first form: `T %.*s(...): expression`)",
                            name->len, TSTART(name), name->len, TSTART(name));
        }
        if (!p->panic)
        {
            body = parse_body(p, &deferred);
        }
    }

    if (p->panic || !body)
    {
        return 0;
    }

    NodeId method = node_new_fn(u, AST_METHOD_DECL, tok_idx(p, name), params, ret, body);
    NODE(u, method)->flags |=
        (uint8_t)(flags | (has_self ? AST_F_SELF : 0) | (deferred ? AST_F_LAZY : 0));
    NODE(u, NODE(u, method)->b)->flags |= deferred ? AST_F_LAZY : 0; // its signature node knows too
    NODE(u, NODE(u, method)->b)->aux |= (fails ? SIG_FAILS : 0) | (gives_nil ? SIG_NIL : 0);
    return method;
}

static NodeId parse_initializer(Parser *p)
{
    return parser_match(p, TOK_EQ) ? parse_expression(p) : 0;
}

// `@ n`: where a field (an offset) or a device (an address) is placed. 0 if there is no `@`.
static NodeId parse_place(Parser *p)
{
    if (p->current->kind != TOK_AT || p->current->nl)
    {
        return 0;
    }
    parser_advance(p);
    if (p->current->kind != TOK_NUMBER || p->current->nl)
    {
        parser_error_at(p, p->previous, "expected a number after '@': an offset or an address");
        return 0;
    }
    NodeId n = node_new(p->unit, AST_NUMBER_LIT, tok_idx(p, p->current), 0, 0);
    parser_advance(p);
    return n;
}

// name: A, B, nil    after its first side's type: into's last declaration becomes a union.
// (Its place in the list, not a pointer: the sides are staged on the same stack, which may move.)
static int parse_union(Parser *p, const Token *colon, NodeId type, NodeList *into)
{
    Unit *u = p->unit;
    NodeList sides = list_begin();
    int nil_at = -1, count = 0;
    for (;;)
    {
        const Token *side = TOK(u, NODE(u, type)->tok);
        if (token_is(side, "nil") && NODE(u, type)->kind == AST_TYPE_NAME)
        {
            if (nil_at >= 0)
            {
                parser_error_at(p, side, "a union has one `nil`");
                list_abort(&sides);
                return 0;
            }
            nil_at = count;
        }
        else if (NODE(u, type)->kind != AST_TYPE_NAME || NODE(u, type)->aux)
        {
            parser_error_at(p, side, UNNAMED_SIDE);
            list_abort(&sides);
            return 0;
        }
        else
        {
            NodeId f = node_new(u, AST_FIELD_DECL, NODE(u, type)->tok, type, 0);
            NODE(u, f)->flags |= AST_F_MUT; // whoever may write the union may write the side it has open
            node_list_push(u, &sides, f);
        }
        if (++count > MAX_SIDES)
        {
            parser_error_at(p, side, "a union has at most %d sides", MAX_SIDES);
            list_abort(&sides);
            return 0;
        }
        if (p->current->nl || !parser_match(p, TOK_COMMA))
        {
            break;
        }
        if (!type_starts_at(p->current))
        {
            parser_error_at(p, p->current, "expected a type: a union is `name: A, B, nil`");
            list_abort(&sides);
            return 0;
        }
        type = parse_type(p);
        if (!type)
        {
            list_abort(&sides);
            return 0;
        }
    }
    NodeId word = node_new(u, AST_SIDE, tok_idx(p, colon), 0, 0);
    node_list_push(u, &sides, node_new(u, AST_FIELD_DECL, tok_idx(p, colon), word, 0));
    NodeId first = list_finish(u, &sides);
    AstNode *decl = list_at(into, into->count - 1);
    decl->kind = AST_STRUCT_DECL;
    decl->aux = (uint16_t)(DECL_UNION | (nil_at + 1));
    decl->a = first;
    return 1;
}

// name: T    a, b: T    name: struct { ... }
// The names go straight onto `into`: a grouped declaration is several elements of that list.
static int parse_type_last(Parser *p, DeclContext ctx, NodeList *into)
{
    Unit *u = p->unit;
    uint32_t first = into->count;
    int count = 0;

    do
    {
        const Token *name = p->current;
        if (!parser_consume(p, TOK_IDENTIFIER, "expected a name"))
        {
            list_truncate(into, first);
            return 0;
        }
        node_list_push(u, into, node_new(u, AST_FIELD_DECL, tok_idx(p, name), 0, 0));
        count++;
    } while (parser_match(p, TOK_COMMA));

    const Token *colon = p->current;
    if (!parser_consume(p, TOK_COLON, "expected ':' and a type after the name"))
    {
        list_truncate(into, first);
        return 0;
    }
    if ((p->current->nl) || !type_starts_at(p->current))
    {
        parser_error_at(p, p->previous,
                        "expected a type after ':' on the same line (there are no `pub:` / "
                        "`mut:` sections: mutability is `T name`, exposure is declared in the "
                        "domain's mod.modal)");
        list_truncate(into, first);
        return 0;
    }

    if (count == 1 && p->current->kind == TOK_STRUCT)
    {
        parser_advance(p);
        NodeId members = parse_struct_body(p);
        if (p->panic)
        {
            list_truncate(into, first);
            return 0;
        }
        AstNode *decl = list_at(into, first);
        decl->kind = AST_STRUCT_DECL;
        decl->a = members;
        return 1;
    }

    NodeId type = parse_type(p);
    if (!type)
    {
        list_truncate(into, first);
        return 0;
    }
    if (ctx == DECL_TOP && count == 1 && p->current->kind == TOK_COMMA && !p->current->nl)
    {
        if (!parse_union(p, colon, type, into))
        {
            list_truncate(into, first);
            return 0;
        }
        return 1;
    }
    NodeId place = parse_place(p);
    if (place && count > 1)
    {
        parser_error_at(p, p->previous, "a placed field has one name: `name: T @ offset`");
        list_truncate(into, first);
        return 0;
    }
    NodeId init = place ? place : parse_initializer(p);
    if (p->panic)
    {
        list_truncate(into, first);
        return 0;
    }
    const AstNode *tn = NODE(u, type);
    const Token *tt = TOK(u, tn->tok);
    int alias = ctx == DECL_TOP && !init &&
                !(tn->kind == AST_TYPE_NAME && !tn->aux &&
                  ((tt->len == 5 && memcmp(TSTART(tt), "error", 5) == 0) ||
                   (tt->len == 4 && memcmp(TSTART(tt), "type", 4) == 0)));
    // A grouped declaration shares one type (and initializer) node between its names.
    for (uint32_t i = first; i < into->count; i++)
    {
        list_at(into, i)->a = type;
        list_at(into, i)->b = init;
        list_at(into, i)->flags |= place ? AST_F_PLACED : 0;
        list_at(into, i)->kind = alias ? AST_TYPE_ALIAS : AST_FIELD_DECL;
    }
    return 1;
}

// T name    T name(params) ...
static NodeId parse_type_first(Parser *p)
{
    Unit *u = p->unit;
    const Token *start = p->current;
    NodeId type = parse_type(p);

    if (!type)
    {
        return 0;
    }
    if (p->current->kind != TOK_IDENTIFIER || (p->current->nl))
    {
        parser_error_at(p, start,
                        "expected a declaration: `name: T`, `T name`, `name(...): T { }`, "
                        "`T name(...) { }` or `name := value`");
        return 0;
    }

    const Token *name = p->current;
    parser_advance(p);

    if (p->current->kind == TOK_LPAREN && !(p->current->nl))
    {
        return parse_method(p, name, type, AST_F_MUT);
    }

    NodeId place = parse_place(p);
    NodeId init = place ? place : parse_initializer(p);
    if (p->panic)
    {
        return 0;
    }
    NodeId field = node_new(u, AST_FIELD_DECL, tok_idx(p, name), type, init);
    NODE(u, field)->flags |= AST_F_MUT | (place ? AST_F_PLACED : 0);
    return field;
}

// ---- locals --------------------------------------------------------------------------------
//
// In a block, a local is declared the way a module-level variable is, and the same rule says
// whether it can be assigned to:
//   name: T = value     immutable (type last); it needs its value
//   T name = value      mutable (type first)
//   T name              mutable, starting at zero
// (and `name := value`, the type taken from the value). The node is the module level's
// AST_FIELD_DECL: a = type, b = value.

// Does a statement starting at `t` declare a local? `name:` or `name,` cannot start an
// expression; a type followed by a name on the same line (`u8 x`, `pkg.T x`, `[]u8 s`, `*T p`)
// cannot either. `*p = 3` stays an assignment: no name follows the type.
int local_decl_at(const Token *t)
{
    if (t->kind == TOK_IDENTIFIER && t[1].kind == TOK_COMMA && t[2].kind == TOK_IDENTIFIER && t[3].kind == TOK_DEFINE)
    {
        return 0; // `n, e := f()`: a binding of a value and its error
    }
    if (t->kind == TOK_IDENTIFIER && !t[1].nl && (t[1].kind == TOK_COLON || t[1].kind == TOK_COMMA))
    {
        return !(t[1].kind == TOK_COLON && t[2].kind == TOK_LBRACE); // `c: {`: the old match form, reported by parse_expression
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
                 (k[1].kind == TOK_NUMBER || k[1].kind == TOK_IDENTIFIER || k[1].kind == TOK_LPAREN) &&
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
        return k->kind == TOK_IDENTIFIER && !k->nl && (k[1].kind == TOK_EQ || k[1].kind == TOK_COMMA || k[1].nl ||
                                                       k[1].kind == TOK_RBRACE || k[1].kind == TOK_SEMICOLON);
    }
    while (k->kind == TOK_DOT && !k->nl && k[1].kind == TOK_IDENTIFIER)
    {
        k += 2;
    }
    return k->kind == TOK_IDENTIFIER && !k->nl;
}

// One local onto `into` (see above). Returns 0 after reporting what is wrong with it.
int parse_local(Parser *p, NodeList *into)
{
    Unit *u = p->unit;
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
        NodeId decl = parse_type_first(p);
        if (!decl || p->panic)
        {
            return 0;
        }
        node_list_push(u, into, decl);
        // `u32 a, b`: more names of the same type, each mutable and starting at zero (study, I5)
        const AstNode *d0 = NODE(u, decl);
        while (d0->kind == AST_FIELD_DECL && !d0->b && p->current->kind == TOK_COMMA && !p->current->nl &&
               p->current[1].kind == TOK_IDENTIFIER && !p->current[1].nl)
        {
            parser_advance(p); // ,
            NodeId more = node_new(u, AST_FIELD_DECL, tok_idx(p, p->current), d0->a, 0);
            NODE(u, more)->flags |= AST_F_MUT;
            parser_advance(p);
            node_list_push(u, into, more);
            d0 = NODE(u, decl); // (the node array may have moved)
        }
        if (into->count - first > 1 && (p->current->kind == TOK_EQ || p->current->kind == TOK_COMMA))
        {
            parser_error_at(p, p->current, "`T a, b` declares locals that start at zero: give a value "
                                           "to each on its own line (`T a = 1`)");
            list_truncate(into, first);
            return 0;
        }
    }

    const char *wrong = NULL;
    const AstNode *d = list_at(into, first);
    if (into->count - first > 1 && !(d->flags & AST_F_MUT))
    {
        wrong = "a local declares one name: `a: T = value`, then `b: T = value` (one value "
                "shared by several names would be computed again for each)";
    }
    else if (d->kind == AST_STRUCT_DECL)
    {
        wrong = "a struct is declared at module level, not inside a function";
    }
    else if (d->kind == AST_METHOD_DECL)
    {
        wrong = "a function inside a function is a literal: `name := (params) T { ... }`";
    }
    else if (d->flags & AST_F_PLACED)
    {
        wrong = "a device (`name: T @ address`) is declared at module level";
    }
    else if (!(d->flags & AST_F_MUT) && !d->b)
    {
        wrong = "an immutable local needs its value: `name: T = value` (or `T name`, mutable, "
                "for one that starts at zero)";
    }
    if (wrong)
    {
        parser_error_at(p, TOK(u, d->tok), "%s", wrong);
        list_truncate(into, first);
        return 0;
    }
    return 1;
}

// name := value
NodeId parse_define(Parser *p)
{
    const Token *name = p->current;
    uint32_t second = 0;
    parser_advance(p); // name
    if (p->current->kind == TOK_COMMA) // `n, e := f()`: the value and the error (guards.md §5)
    {
        parser_advance(p);
        second = tok_idx(p, p->current);
        parser_advance(p);
    }
    parser_advance(p); // :=
    NodeId value = parse_expression(p);
    if (!value)
    {
        return 0;
    }
    // b: the second name's token (not a node: nothing walks it)
    return node_new(p->unit, AST_DEFINE, tok_idx(p, name), value, second);
}

// items := item (',' item)*      item := IDENT [ 'as' IDENT ]
//
// Called just after the '(' token `open`; stops at the closing ')' without consuming it.
// A malformed item is reported and skipped on its own: the scanner already paired the
// parentheses, so the parser can always find the next ',' or the end of this list and carry
// on, instead of losing the rest of the file.
NodeId parse_import_items(Parser *p, const Token *open)
{
    Unit *u = p->unit;

    if (p->current->kind == TOK_RPAREN)
    {
        parser_error_at(p, open, "the import list is empty");
        p->panic = 0;
        return 0;
    }
    NodeList items = list_begin();

    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
    {
        const Token *name = p->current;
        NodeId item = 0;

        if (name->kind == TOK_IDENTIFIER)
        {
            parser_advance(p);
            item = node_new(u, AST_IMPORT_ITEM, tok_idx(p, name), 0, 0);
            if (parser_match(p, TOK_AS))
            {
                if (p->current->kind == TOK_IDENTIFIER)
                {
                    NODE(u, item)->b = tok_idx(p, p->current); // the alias token (not staged yet)
                    parser_advance(p);
                }
                else
                {
                    parser_error_at(p, p->current, "expected an alias name after 'as'");
                }
            }
        }
        else
        {
            parser_error_at(p, name, "expected a name in the import list");
        }

        if (!p->panic && p->current->kind != TOK_COMMA && p->current->kind != TOK_RPAREN)
        {
            parser_error_at(p, p->current, "expected ',' or ')' in the import list");
        }

        if (p->panic)
        {
            while (p->current->kind != TOK_EOF && p->current->kind != TOK_COMMA &&
                   p->current->kind != TOK_RPAREN && !(open->match == 0 && (p->current->nl)))
            {
                parser_skip_one(p);
            }
            p->panic = 0;
        }
        else
        {
            node_list_push(u, &items, item);
        }

        if (!parser_match(p, TOK_COMMA))
        {
            break;
        }
    }
    return list_finish(u, &items);
}

// val (a as b, c): import(x).y
static NodeId parse_val_decl(Parser *p)
{
    Unit *u = p->unit;
    const Token *val = p->current;
    parser_advance(p);

    const Token *open = p->current;
    if (!parser_consume(p, TOK_LPAREN, "expected '(' after 'val'"))
    {
        return 0;
    }
    p->paren_depth++;
    NodeId items = parse_import_items(p, open);
    p->paren_depth--;

    if (!parser_consume(p, TOK_RPAREN, "expected ')' to close the val list") ||
        !parser_consume(p, TOK_COLON, "expected ': import(...)' after the val list"))
    {
        return 0;
    }

    NodeId source = parse_expression(p);
    if (!source)
    {
        return 0;
    }
    if (!ast_import_root(u, source))
    {
        parser_error_at(p, val, "val (...) destructures an import: `val (a as b): import(x).y`");
        return 0;
    }
    return node_new(u, AST_VAL_DECL, tok_idx(p, val), items, source);
}

// '{' member* '}' with ',', ';' or a newline between members.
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

static NodeId parse_struct_body(Parser *p)
{
    Unit *u = p->unit;

    if (!parser_consume(p, TOK_LBRACE, "expected '{' to open the struct body") || !parser_enter(p))
    {
        return 0;
    }
    NodeList members = list_begin();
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
        if (after && (after->kind == TOK_COMMA || after->kind == TOK_RBRACE || after->kind == TOK_SEMICOLON ||
                      after->nl))
        {
            // `*[..]u8` alone: the struct's nameless field, its body (FIELD_BODY)
            NodeId type = parse_type(p);
            if (type)
            {
                NodeId body = node_new(u, AST_FIELD_DECL, tok_idx(p, first), type, 0);
                NODE(u, body)->flags |= AST_F_MUT;
                NODE(u, body)->aux = FIELD_BODY;
                node_list_push(u, &members, body);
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

        TokenKind k = p->current->kind;
        if (k != TOK_RBRACE && k != TOK_COMMA && k != TOK_SEMICOLON && k != TOK_EOF &&
            !(p->current->nl))
        {
            parser_error_at(p, p->current, "expected ',' or a newline between struct members");
            parser_synchronize(p);
        }
    }

    p->paren_depth = saved_paren_depth;
    parser_leave(p);
    parser_consume(p, TOK_RBRACE, "expected '}' to close the struct");
    return list_finish(u, &members);
}

static NodeId parse_declaration_one(Parser *p, DeclContext ctx);

int parse_declaration(Parser *p, DeclContext ctx, NodeList *into)
{
    const Token *t = p->current;
    if (t->kind == TOK_IDENTIFIER && (t[1].kind == TOK_COLON || t[1].kind == TOK_COMMA))
    {
        return parse_type_last(p, ctx, into);
    }
    NodeId decl = parse_declaration_one(p, ctx);
    if (p->panic || !decl)
    {
        return 0;
    }
    node_list_push(p->unit, into, decl);
    // `u64 a, b, c`: type first, grouped. A bare name after a comma takes the same type (one
    // type node, as `a, b: T` shares); a name followed by ':' or '(' starts a member of its own.
    const AstNode *d = NODE(p->unit, decl);
    if (d->kind == AST_FIELD_DECL && (d->flags & AST_F_MUT) && !d->b)
    {
        NodeId type = d->a;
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
            NodeId field = node_new(p->unit, AST_FIELD_DECL, tok_idx(p, name), type, 0);
            NODE(p->unit, field)->flags |= AST_F_MUT;
            node_list_push(p->unit, into, field);
        }
    }
    return 1;
}

// `assert(sizeof(header) == 16)`, `std.debug.assert(ok)`: a call that ends its line, at module
// level. It is a statement the compiler runs (docs/comptime.md §1). A declaration of that shape
// would have no body, so the two never meet.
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
    const Token *after = TOK(p->unit, t[1].match) + 1;
    // (a body that opens on the next line still makes it a declaration)
    return after->kind == TOK_EOF || (after->nl && after->kind != TOK_BODY && after->kind != TOK_LBRACE);
}

static NodeId parse_declaration_one(Parser *p, DeclContext ctx)
{
    const Token *t = p->current;
    if (ctx == DECL_TOP && t->kind == TOK_IDENTIFIER && call_statement_at(p, t))
    {
        return parse_expression(p);
    }
    // `point{ x, y }` alone on its line: the face of point's data (the members seen outside it)
    if (ctx == DECL_TOP && t->kind == TOK_IDENTIFIER && t[1].kind == TOK_LBRACE && t->off + t->len == t[1].off)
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
            parser_error_at(p, t, "only fields, methods and bindings can appear in a struct");
            return 0;
        }
        return t->kind == TOK_VAL ? parse_val_decl(p) : parse_expression(p);

    case TOK_FUNCTION:
        parser_advance(p);
        t = p->current;
        if (!parser_consume(p, TOK_IDENTIFIER, "expected a function name after 'fun'"))
        {
            return 0;
        }
        return parse_method(p, t, 0, 0);

    case TOK_IDENTIFIER:
        switch (t[1].kind)
        {
        case TOK_DEFINE:
            return parse_define(p);
        case TOK_COLON:
        case TOK_COMMA:
            return 0; // handled by parse_declaration
        case TOK_LPAREN:
            if (type_apply_end(t))
            {
                return parse_type_first(p); // `vec(u8) items`, `vec(u32) made(u32 n) { }`
            }
            if (!(t[1].nl))
            {
                parser_advance(p);
                return parse_method(p, t, 0, 0);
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
        parser_error_at(p, t,
                        "expected a declaration: `name: T`, `T name`, `name(...): T { }`, "
                        "`T name(...) { }` or `name := value`");
        return 0;
    }
}
