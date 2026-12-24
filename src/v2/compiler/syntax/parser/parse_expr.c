// parse_expr.c (v2): Pratt expression engine.
//
// Each token kind has at most one prefix handler (NUD), one infix handler (LED) and an infix
// precedence, held in a table indexed by TokenKind. The core loop is
//
//     left = nud();  while (prec < precedence(current)) left = led(left);
//
// so a chain of operators costs one loop iteration each instead of one call per grammar level.
#include "v2/compiler/syntax/parser/parser.h"
#include <stdio.h>
#include <stdlib.h>

typedef enum
{
    PREC_NONE,
    PREC_ASSIGN, // =
    PREC_OR,     // or
    PREC_AND,    // and
    PREC_CMP,    // == != < > <= >=
    PREC_TERM,   // + -
    PREC_FACTOR, // * /
    PREC_UNARY,  // - ! & *
    PREC_CALL,   // . () [] "string"
} Precedence;

typedef NodeId (*NudFn)(Parser *p);
typedef NodeId (*LedFn)(Parser *p, NodeId left);

typedef struct
{
    NudFn nud;
    LedFn led;
    uint8_t prec;
} ParseRule;

static const ParseRule rules[TOK__COUNT];

// The operators that follow a value, from `left` on, while they bind tighter than prec.
static NodeId parse_infix(Parser *p, NodeId left, int prec, int *chain)
{
    const ParseRule *rule;
    while (left)
    {
        const Token *t = p->current;
        rule = &rules[t->kind];
        if (!rule->led || rule->prec <= prec)
        {
            break;
        }
        // A newline ends the expression, except inside ( ) / [ ] and before a leading '.'.
        if ((t->nl) && p->paren_depth == 0 && t->kind != TOK_DOT)
        {
            break;
        }
        left = rule->led(p, left);
        if (++*chain > PARSE_MAX_CHAIN)
        {
            parser_error_at(p, p->current, "expression nested too deeply (limit is %d levels)", PARSE_MAX_CHAIN);
            return 0;
        }
    }
    return left;
}

static NodeId parse_precedence(Parser *p, int prec)
{
    const ParseRule *rule = &rules[p->current->kind];
    if (p->current->kind == TOK_LBRACE && p->current[1].kind == TOK_RBRACE)
    {
        // `{}`: the zero value of the type it is given, `xs: vec(u8) = {}`, `c: [3]u16 = {}` (the
        // owner, after R42). A struct literal with no type and no member: aux 3 (1 and 2: a fork).
        const Token *open = p->current;
        parser_advance(p);
        parser_advance(p);
        NodeId z = node_new(p->unit, AST_STRUCT_LIT, tok_idx(p, open), 0, 0);
        NODE(p->unit, z)->aux = 3;
        return z;
    }
    if (!rule->nud)
    {
        parser_error_at(p, p->current, "expected an expression");
        return 0;
    }
    if (!parser_enter(p))
    {
        return 0;
    }
    // The depth of the tree this makes: its chain, plus the deepest tree inside it (its operands,
    // arguments and groups), which is an upper bound of what a walk of it will stack.
    int outer = p->chain_max, chain = 0;
    p->chain_max = 0;
    NodeId left = parse_infix(p, rule->nud(p), prec, &chain);
    chain += p->chain_max;
    if (chain > PARSE_MAX_CHAIN && left)
    {
        parser_error_at(p, p->current, "expression nested too deeply (limit is %d levels)", PARSE_MAX_CHAIN);
        left = 0;
    }
    p->chain_max = chain > outer ? chain : outer;
    parser_leave(p);
    return left;
}

// An arm's condition (`k > a.len: ...`): an expression up to the ':' (which may open a block).
NodeId parse_condition(Parser *p)
{
    return parse_precedence(p, PREC_NONE);
}

NodeId parse_expression(Parser *p)
{
    NodeId e = parse_precedence(p, PREC_NONE);
    // The earlier `value: { arms }`: say what a match is now.
    if (e && p->current->kind == TOK_COLON && (p->current[1].kind == TOK_LBRACE || p->current[1].kind == TOK_BODY) &&
        !p->current[1].nl)
    {
        parser_error_at(p, p->current, "a match is written `if value { arms }`: `if c { 48..57: ...,  _: ... }`");
        return 0;
    }
    return e;
}

// ---- prefix handlers -------------------------------------------------------------------------

static NodeId nud_if(Parser *p)
{
    return parse_if(p, 1);
}

static NodeId nud_number(Parser *p)
{
    parser_advance(p);
    return node_new(p->unit, AST_NUMBER_LIT, tok_idx(p, p->previous), 0, 0);
}

static NodeId nud_string(Parser *p)
{
    parser_advance(p);
    return node_new(p->unit, AST_STRING_LIT, tok_idx(p, p->previous), 0, 0);
}

// `point{ x, y: e }`: a struct literal. Each member is `name: value`, or `name` alone for
// `name: name` (a local or parameter of the member's name). Members are separated by `,` or a
// newline.
static NodeId parse_struct_literal(Parser *p, const Token *type)
{
    Unit *u = p->unit;
    NodeList inits = list_begin();
    const Token *open = p->current;
    parser_advance(p); // '{'
    p->paren_depth++;
    int saved_lit = p->no_literal;
    p->no_literal = 0;
    while (p->current->kind != TOK_RBRACE && p->current->kind != TOK_EOF)
    {
        const Token *name = p->current;
        int named = name->kind == TOK_IDENTIFIER &&
                    (name[1].kind == TOK_COLON || name[1].kind == TOK_COMMA || name[1].kind == TOK_RBRACE || name[1].nl);
        if (!named) // `bag{ &a[..2], cap: 4 }`: a value without a name, the struct's nameless field
        {
            NodeId value = parse_precedence(p, PREC_ASSIGN);
            if (!value)
            {
                break;
            }
            NodeId init = node_new(u, AST_FIELD_INIT, tok_idx(p, name), value, 0);
            NODE(u, init)->aux = 2;
            node_list_push(u, &inits, init);
            if (!parser_match(p, TOK_COMMA) && p->current->kind != TOK_RBRACE && !p->current->nl)
            {
                parser_error_at(p, p->current, "expected ',' or a new line between the members of a literal");
                break;
            }
            continue;
        }
        if (!parser_consume(p, TOK_IDENTIFIER, "expected a member name in the literal (`point{ x, y: 0 }`)"))
        {
            break;
        }
        NodeId value;
        uint16_t written = 0;
        if (parser_match(p, TOK_COLON))
        {
            value = parse_precedence(p, PREC_ASSIGN);
            written = 1;
        }
        else
        {
            value = node_new(u, AST_IDENT, tok_idx(p, name), 0, 0); // `x`: the name x's value
        }
        if (!value)
        {
            break;
        }
        NodeId init = node_new(u, AST_FIELD_INIT, tok_idx(p, name), value, 0);
        NODE(u, init)->aux = written;
        node_list_push(u, &inits, init);
        if (!parser_match(p, TOK_COMMA) && p->current->kind != TOK_RBRACE && !p->current->nl)
        {
            parser_error_at(p, p->current, "expected ',' or a new line between the members of a literal");
            break;
        }
    }
    p->paren_depth--;
    p->no_literal = saved_lit;
    if (p->panic || !parser_consume(p, TOK_RBRACE, "expected '}' to close the literal"))
    {
        list_abort(&inits);
        return 0;
    }
    (void)open;
    return node_new(u, AST_STRUCT_LIT, tok_idx(p, type), list_finish(u, &inits), 0);
}

static NodeId nud_ident(Parser *p)
{
    parser_advance(p);
    const Token *name = p->previous;
    const Token *next = p->current;
    // `point{`: the brace right after the name (`if c {` is a value then its block)
    if (next->kind == TOK_LBRACE && !next->nl && !p->no_literal && name->off + name->len == next->off)
    {
        return parse_struct_literal(p, name);
    }
    const Token *close = next->kind == TOK_LPAREN && next->match > tok_idx(p, next) ? TOK(p->unit, next->match) : NULL;
    if (close && close[1].kind == TOK_LBRACE && !close[1].nl && !p->no_literal && close->off + 1 == close[1].off &&
        name->off + name->len == next->off)
    {
        // `pair(u8){ a: 1, b: 2 }`: a literal of the struct a type function makes (the brace right
        // after the `)`, as after a name); its type, `pair(u8)`, is kept in b
        Unit *u = p->unit;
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
        if (!parser_consume(p, TOK_RPAREN, "expected ')' after a type function's types (`pair(u8){ ... }`)"))
        {
            list_abort(&args);
            return 0;
        }
        NodeId type = node_new(u, AST_TYPE_APPLY, tok_idx(p, name), list_finish(u, &args), 0);
        NodeId lit = parse_struct_literal(p, name);
        if (lit)
        {
            NODE(u, lit)->b = type;
        }
        return lit;
    }
    return node_new(p->unit, AST_IDENT, tok_idx(p, name), 0, 0);
}

static NodeId nud_unary(Parser *p)
{
    const Token *op = p->current;
    parser_advance(p);
    NodeId operand = parse_precedence(p, PREC_UNARY);
    return operand ? node_new(p->unit, AST_UNARY_OP, tok_idx(p, op), operand, 0) : 0;
}

// `(` opens either a grouped expression or a function literal `(params) [T] { ... }`.
// The scanner stored the index of the matching `)`, so one look at the token after it decides
// which, in O(1) and without parsing anything twice.
static int paren_opens_fn_literal(const Parser *p, const Token *open)
{
    if (!open->match || open == p->cond_open) // `if (c > 3) { ... }`: the value, grouped
    {
        return 0;
    }
    const Token *after = TOK(p->unit, open->match) + 1;
    if (is_body_start(after))
    {
        return 1;
    }
    if (after->nl)
    {
        return 0;
    }
    if (after->kind == TOK_COLON && !after[1].nl)
    {
        // `(x: u64): u64 { ... }`, as a function is written, or `(k: u64): k * limit`, one line
        // whose value is the result (its type, the expression's). An arm `(0, _): acc` is read as
        // an arm before any expression is parsed.
        return 1;
    }
    return after->kind == TOK_IDENTIFIER ||
           (after->kind == TOK_LBRACKET && after[1].kind == TOK_RBRACKET);
}

// After a literal's `)` and `:`: a result type then its body (`u64 {`), not an expression.
static int lit_result_type_at(const Token *t)
{
    t += t->kind == TOK_STAR ? 1 : t->kind == TOK_LBRACKET && t[1].kind == TOK_RBRACKET ? 2 : 0;
    return t->kind == TOK_IDENTIFIER && !t[1].nl && is_body_start(t + 1);
}

// (params) [T] { body }   or   (params): expression
static NodeId parse_fn_literal(Parser *p)
{
    Unit *u = p->unit;
    const Token *open = p->current;
    int has_self = 0, deferred = 0;
    NodeId ret = 0;
    p->untyped_params++; // `(best, p): ...`: the callee's `function(...)` types them (else the checker says so)
    NodeId params = parse_params(p, &has_self);
    p->untyped_params--;
    if (p->panic)
    {
        return 0;
    }
    if (p->current->kind == TOK_COLON && p->current[1].kind == TOK_LBRACE)
    {
        parser_advance(p); // `(i, v): { ... }`: a body that gives nothing (study, I1)
    }
    else if (p->current->kind == TOK_COLON && !lit_result_type_at(p->current + 1))
    {
        parser_advance(p); // `(k: u64): k * limit`: one line, the result is its value
        NodeId body = parse_expression(p);
        if (!body)
        {
            return 0;
        }
        NodeId fn = node_new_fn(u, AST_FN_LIT, tok_idx(p, open), params, 0, body);
        NODE(u, fn)->flags |= (uint8_t)(AST_F_ONELINE | (has_self ? AST_F_SELF : 0));
        return fn;
    }
    if (!is_body_start(p->current))
    {
        parser_match(p, TOK_COLON); // `(x: u64): u64 { ... }` or `(x: u64) u64 { ... }`
        ret = parse_type(p);
        if (!ret)
        {
            return 0;
        }
    }
    NodeId body = parse_body(p, &deferred);
    if (!body)
    {
        return 0;
    }
    NodeId fn = node_new_fn(u, AST_FN_LIT, tok_idx(p, open), params, ret, body);
    NODE(u, fn)->flags |= (uint8_t)((has_self ? AST_F_SELF : 0) | (deferred ? AST_F_LAZY : 0));
    NODE(u, NODE(u, fn)->b)->flags |= deferred ? AST_F_LAZY : 0; // its signature node knows too
    return fn;
}

static NodeId nud_paren(Parser *p)
{
    Unit *u = p->unit;
    const Token *open = p->current;

    if (paren_opens_fn_literal(p, open))
    {
        return parse_fn_literal(p);
    }

    parser_advance(p);
    p->paren_depth++;
    NodeId inner = parse_precedence(p, PREC_NONE);
    p->paren_depth--;
    if (!inner || !parser_consume(p, TOK_RPAREN, "expected ')' to close the group"))
    {
        return 0;
    }
    return node_new(u, AST_PAREN_GROUP, tok_idx(p, open), inner, 0);
}

// import("std")   import(std)   -- a comptime macro; selectors are applied by led_dot.
static NodeId nud_import(Parser *p)
{
    parser_advance(p);
    if (!parser_consume(p, TOK_LPAREN, "expected '(' after import"))
    {
        return 0;
    }
    const Token *arg = p->current;
    if (arg->kind != TOK_STRING && arg->kind != TOK_IDENTIFIER)
    {
        parser_error_at(p, arg, "import takes a module name: import(\"std\") or import(std)");
        return 0;
    }
    parser_advance(p);
    if (!parser_consume(p, TOK_RPAREN, "expected ')' after the module name"))
    {
        return 0;
    }
    return node_new(p->unit, AST_IMPORT, tok_idx(p, arg), 0, 0);
}

// ---- infix handlers --------------------------------------------------------------------------

static NodeId led_binary(Parser *p, NodeId left)
{
    const Token *op = p->current;
    parser_advance(p);
    NodeId right = parse_precedence(p, rules[op->kind].prec); // left-associative
    return right ? node_new(p->unit, AST_BIN_OP, tok_idx(p, op), left, right) : 0;
}

static NodeId led_assign(Parser *p, NodeId left)
{
    const Token *op = p->current;
    parser_advance(p);
    NodeId value = parse_precedence(p, PREC_ASSIGN - 1); // right-associative
    return value ? node_new(p->unit, AST_ASSIGN, tok_idx(p, op), left, value) : 0;
}

static NodeId led_call(Parser *p, NodeId left)
{
    Unit *u = p->unit;
    const Token *open = p->current;
    NodeList args = list_begin();

    parser_advance(p);
    p->paren_depth++;
    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
    {
        NodeId arg;
        const Token *t = p->current;
        if (t->kind == TOK_IDENTIFIER && t[1].kind == TOK_COLON && !t[2].nl)
        {
            // `x: x * 2`: a literal of one parameter, x, whose type is the one the callee's
            // `function(T): U` gives it (context.md §61)
            parser_advance(p);
            parser_advance(p);
            NodeId param = node_new(u, AST_PARAM, tok_idx(p, t), 0, 0);
            // `F: [1024]F`: a literal whose body is a type, a rule from a type to a type
            // (type.each, std.md §11); no expression starts with '['
            if (p->current->kind == TOK_LBRACE) // `v: { ... }`: a body that gives nothing (study, I1)
            {
                int deferred = 0;
                NodeId body = parse_body(p, &deferred);
                if (!body)
                {
                    break;
                }
                arg = node_new_fn(u, AST_FN_LIT, tok_idx(p, t), param, 0, body);
                NODE(u, arg)->flags |= (uint8_t)(deferred ? AST_F_LAZY : 0);
                NODE(u, NODE(u, arg)->b)->flags |= deferred ? AST_F_LAZY : 0;
                node_list_push(u, &args, arg);
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
                continue;
            }
            NodeId body = p->current->kind == TOK_LBRACKET ? parse_type(p) : parse_precedence(p, PREC_ASSIGN);
            if (!body)
            {
                break;
            }
            arg = node_new_fn(u, AST_FN_LIT, tok_idx(p, t), param, 0, body);
            NODE(u, arg)->flags |= AST_F_ONELINE;
        }
        else
        {
            arg = parse_precedence(p, PREC_ASSIGN);
        }
        if (!arg)
        {
            break;
        }
        node_list_push(u, &args, arg);
        if (!parser_match(p, TOK_COMMA))
        {
            break;
        }
    }
    p->paren_depth--;

    if (p->panic || !parser_consume(p, TOK_RPAREN, "expected ')' after the arguments"))
    {
        list_abort(&args);
        return 0;
    }
    NodeId head = list_finish(u, &args);
    return node_new(u, AST_CALL, tok_idx(p, open), left, head);
}

// Lua-style call with a single string argument: print "hello"
static NodeId led_string_call(Parser *p, NodeId left)
{
    Unit *u = p->unit;
    uint8_t kind = NODE(u, left)->kind;

    if (kind != AST_IDENT && kind != AST_SELECTOR)
    {
        parser_error_at(p, p->current, "unexpected string after an expression");
        return 0;
    }
    NodeId arg = nud_string(p);
    uint32_t tok = NODE(u, arg)->tok;
    NodeList args = list_begin(); // a list of one: arguments are always a list
    node_list_push(u, &args, arg);
    NodeId head = list_finish(u, &args);
    return node_new(u, AST_CALL, tok, left, head);
}

static NodeId led_index(Parser *p, NodeId left)
{
    const Token *open = p->current;
    parser_advance(p);
    p->paren_depth++;
    uint16_t slice = 0;
    if (parser_match(p, TOK_DOTDOT)) // `xs[..n]`: the first n
    {
        slice = INDEX_TO;
    }
    NodeId index = parse_precedence(p, PREC_NONE);
    NodeId end = 0;
    if (index && !slice && p->current->kind == TOK_DOTDOT) // `xs[a..]`: from a to the end
    {
        parser_advance(p);
        slice = INDEX_FROM;
        if (p->current->kind != TOK_RBRACKET) // `xs[a..b]`: a to b, b included, as `for i: a..b`
        {
            end = parse_precedence(p, PREC_NONE);
            if (!end)
            {
                p->paren_depth--;
                return 0;
            }
        }
    }
    p->paren_depth--;
    if (!index || !parser_consume(p, TOK_RBRACKET, "expected ']' after the index"))
    {
        return 0;
    }
    if (end) // `xs[a..b]` is `xs[..b][a..]`: the first b + 1, then from a on (the owner, after R45)
    {
        left = node_new(p->unit, AST_INDEX, tok_idx(p, open), left, end);
        NODE(p->unit, left)->aux = INDEX_TO;
    }
    NodeId n = node_new(p->unit, AST_INDEX, tok_idx(p, open), left, index);
    NODE(p->unit, n)->aux = slice;
    return n;
}

// A stage without a pattern, applied to `value`: a name alone is a function given the value
// (`x.(f)` is `f(x)`); anything else runs after it, and its value goes on (`x.(f())`). The
// sequence is a match whose only arm is `_`.
static NodeId stage_continue(Parser *p, NodeId value, NodeId e)
{
    Unit *u = p->unit;
    if (NODE(u, e)->kind == AST_IDENT)
    {
        NODE(u, value)->flags |= AST_F_LAST; // the one argument
        NodeId call = node_new(u, AST_CALL, NODE(u, e)->tok, e, value);
        NODE(u, call)->flags |= AST_F_STAGED;
        return call;
    }
    NodeId any = node_new(u, AST_PATTERN, NODE(u, e)->tok, 0, 0);
    NODE(u, any)->aux = PAT_ANY;
    NodeId arm = node_new(u, AST_ARM, NODE(u, e)->tok, any, e);
    return node_new(u, AST_MATCH, NODE(u, e)->tok, value, arm);
}

// value.( ... ): a pipe stage (std.md §14). Arms are tried on the chain's head: every pattern stage
// of a chain is an arm of one match, so `n.(0..10: a).(_: b)` is `if n { 0..10: a, _: b }`, and a
// stage is partial (what no arm takes goes on). A stage without a pattern continues the arm opened
// last, or, before any arm, the value itself.
//
// The stages that follow in the same chain are parsed here too, and the arms of all its pattern
// stages are gathered as ids and laid out once, when the chain ends. Merging stage by stage copied
// every earlier arm at each stage: N one-arm stages copied N²/2 nodes (study §1.4).
typedef struct
{
    NodeId *at;
    uint32_t n, cap;
} ArmIds;

static void arm_ids_add(Unit *u, ArmIds *v, NodeId list)
{
    for (NodeId a = list; a; a = NEXT(u, a))
    {
        if (v->n == v->cap)
        {
            v->cap = v->cap ? v->cap * 2 : 16;
            v->at = (NodeId *)realloc(v->at, v->cap * sizeof(NodeId));
            if (!v->at)
            {
                fprintf(stderr, "fatal: out of memory\n");
                exit(2);
            }
        }
        v->at[v->n++] = a;
    }
}

// The chain's match gets its arms: laid out again only when they came from several stages.
static void stage_close(Unit *u, NodeId match, ArmIds *arms, int lists, int open)
{
    if (lists > 1)
    {
        NodeList all = list_begin();
        for (uint32_t i = 0; i < arms->n; i++)
        {
            node_list_push(u, &all, arms->at[i]);
        }
        NODE(u, match)->b = list_finish(u, &all);
    }
    NODE(u, match)->aux = (uint16_t)((NODE(u, match)->aux & 0xff) | MATCH_OPEN_AUX(open));
    arms->n = 0;
}

static NodeId led_stage(Parser *p, NodeId left)
{
    Unit *u = p->unit;
    ArmIds arms = {0};
    NodeId match = 0; // the chain's match, once a pattern stage made it
    int lists = 0;    // how many arm lists it has gathered
    int open = 0;     // how many arms the last pattern stage opened
    int depth = 0;    // the levels this chain makes: a stage, and what it chains inside
    if (NODE(u, left)->kind == AST_MATCH && (NODE(u, left)->aux & MATCH_STAGE)) // more arms of it
    {
        match = left;
        arm_ids_add(u, &arms, NODE(u, left)->b);
        lists = 1;
        open = MATCH_OPEN(NODE(u, left)->aux);
    }
    for (;;)
    {
        const Token *open_tok = p->current;
        if (++depth > PARSE_MAX_CHAIN)
        {
            parser_error_at(p, open_tok, "expression nested too deeply (limit is %d levels)", PARSE_MAX_CHAIN);
            free(arms.at);
            return 0;
        }
        parser_advance(p); // '('
        p->paren_depth++;
        if (arm_at(p->current))
        {
            int count = 0;
            NodeId list = parse_stage_arms(p, &count);
            p->paren_depth--;
            if (!list || !parser_consume(p, TOK_RPAREN, "expected ')' after the stage's arms"))
            {
                free(arms.at);
                return 0;
            }
            if (!match)
            {
                match = node_new(u, AST_MATCH, tok_idx(p, open_tok), left, list);
                NODE(u, match)->aux = (uint16_t)(MATCH_STAGE | MATCH_PARTIAL);
            }
            arm_ids_add(u, &arms, list);
            lists++;
            open = count;
        }
        else if (rules[p->current->kind].led == led_binary && !rules[p->current->kind].nud)
        {
            // `.(+ 2)`: an operator with nothing before it takes, on its left, the value the
            // stage would be given: the open arm's result, or the chain so far, evaluated once
            // (study §1.2). `-` and `*` start a value of their own (`x.(-2)` is -2) and stay so.
            if (match && open != 1 && open)
            {
                parser_error_at(p, open_tok, "this stage would continue several arms: put it inside the arm it is for");
                free(arms.at);
                return 0;
            }
            int in_arm = match && open;
            if (match && !open)
            {
                stage_close(u, match, &arms, lists, open);
                left = match;
                match = 0;
                lists = 0;
            }
            int stage_chain = 0;
            NodeId e = parse_infix(p, in_arm ? NODE(u, arms.at[arms.n - 1])->b : left, PREC_NONE, &stage_chain);
            depth += stage_chain;
            p->paren_depth--;
            if (!e || !parser_consume(p, TOK_RPAREN, "expected ')' after the stage"))
            {
                free(arms.at);
                return 0;
            }
            if (in_arm)
            {
                NODE(u, arms.at[arms.n - 1])->b = e;
            }
            else
            {
                left = e;
            }
        }
        else
        {
            NodeId e = parse_precedence(p, PREC_NONE);
            p->paren_depth--;
            if (!e || !parser_consume(p, TOK_RPAREN, "expected ')' after the stage"))
            {
                free(arms.at);
                return 0;
            }
            if (match && open)
            {
                if (open != 1)
                {
                    parser_error_at(p, open_tok, "this stage would continue several arms: put it inside the arm it is for");
                    free(arms.at);
                    return 0;
                }
                NodeId last = arms.at[arms.n - 1];
                NODE(u, last)->b = stage_continue(p, NODE(u, last)->b, e);
            }
            else
            {
                if (match) // a match no arm is open in: the stage takes its value
                {
                    stage_close(u, match, &arms, lists, open);
                    left = match;
                    match = 0;
                    lists = 0;
                }
                left = stage_continue(p, left, e);
            }
        }
        if (p->current->kind != TOK_DOT || p->current[1].kind != TOK_LPAREN)
        {
            break;
        }
        parser_advance(p); // '.': the chain's next stage
    }
    if (match)
    {
        stage_close(u, match, &arms, lists, open);
        left = match;
    }
    free(arms.at);
    if (depth > p->chain_max) // the enclosing chain counts these levels too
    {
        p->chain_max = depth;
    }
    return left;
}

// left.name   and, on an import chain only:   left.*   left.(a, b as c)
// `bytes.summary{ crc: crc32, lines: count_lines }`: the fork in a struct (study G7). Each member
// is a stage of the value on the left: a name alone is a function given the value
// (`crc: crc32` is `crc: crc32(bytes)`, `crc32` alone is `crc32: crc32(bytes)`), any other
// expression is computed as written. The result is the struct summary, its members computed in
// the order written (the serial reference: a parallel executor may only change the time, G6).
// Without its type, `bytes.{ ... }` makes the struct of the place it goes (a local's type, the
// result's, a field's): the checker finds it. The value is a name, so the stages read it and
// nothing else computes it.
static NodeId parse_fork(Parser *p, NodeId left, const Token *type)
{
    Unit *u = p->unit;
    if (NODE(u, left)->kind != AST_IDENT)
    {
        parser_error_at(p, type, "a fork starts from a name: bind the value first, `b := ...` then "
                                 "`b.summary{ crc: crc32 }`");
        return 0;
    }
    if (type->kind != TOK_LBRACE)
    {
        parser_advance(p); // the struct's name: parse_struct_literal is at its '{'
    }
    NodeId lit = parse_struct_literal(p, type);
    if (!lit)
    {
        return 0;
    }
    for (NodeId init = NODE(u, lit)->a; init; init = NEXT(u, init))
    {
        NodeId value = NODE(u, init)->a;
        if (NODE(u, value)->kind != AST_IDENT)
        {
            continue;
        }
        NodeList args = list_begin();
        node_list_push(u, &args, node_new(u, AST_IDENT, NODE(u, left)->tok, 0, 0));
        NodeId head = list_finish(u, &args);
        NODE(u, init)->a = node_new(u, AST_CALL, NODE(u, value)->tok, value, head);
    }
    // a fork (the checker's words for it); 2: without its type, the one its value is given to
    NODE(u, lit)->aux = type->kind == TOK_LBRACE ? 2 : 1;
    return lit;
}

static NodeId led_dot(Parser *p, NodeId left)
{
    Unit *u = p->unit;
    uint8_t left_kind = NODE(u, left)->kind;
    parser_advance(p); // '.'
    const Token *t = p->current;

    if (left_kind == AST_IMPORT_ALL || left_kind == AST_IMPORT_PICK)
    {
        parser_error_at(p, t, "nothing can follow `.*` or an import list");
        return 0;
    }

    if (t->kind == TOK_IDENTIFIER && t[1].kind == TOK_LBRACE && !t[1].nl && !p->no_literal &&
        t->off + t->len == t[1].off)
    {
        return parse_fork(p, left, t);
    }
    if (t->kind == TOK_IDENTIFIER)
    {
        parser_advance(p);
        return node_new(u, AST_SELECTOR, tok_idx(p, t), left, 0);
    }
    if (t->kind == TOK_LBRACE && !ast_import_root(u, left) && !p->no_literal && t[-1].off + t[-1].len == t->off)
    {
        return parse_fork(p, left, t); // `bytes.{ crc: crc32 }`: the struct of where it goes
    }
    if (t->kind == TOK_LBRACE && !ast_import_root(u, left) && !p->no_literal)
    {
        parser_error_at(p, t, "a fork is written with its brace right after the dot: `bytes.{ crc: crc32 }`");
        return 0;
    }
    if (t->kind == TOK_LBRACE && !ast_import_root(u, left))
    {
        parser_error_at(p, t, "a fork here would be read as a block: put it in parentheses, "
                              "`(bytes.{ crc: crc32 })`");
        return 0;
    }

    if (t->kind == TOK_LPAREN && !ast_import_root(u, left))
    {
        return led_stage(p, left);
    }
    if (t->kind == TOK_STAR || t->kind == TOK_LPAREN)
    {
        if (!ast_import_root(u, left))
        {
            parser_error_at(p, t, "`.*` and `.(...)` are only valid on an import");
            return 0;
        }
        parser_advance(p);
        if (t->kind == TOK_STAR)
        {
            return node_new(u, AST_IMPORT_ALL, tok_idx(p, t), left, 0);
        }

        p->paren_depth++;
        NodeId items = parse_import_items(p, t);
        p->paren_depth--;
        if (!parser_consume(p, TOK_RPAREN, "expected ')' to close the import list"))
        {
            return 0;
        }
        return node_new(u, AST_IMPORT_PICK, tok_idx(p, t), left, items);
    }

    parser_error_at(p, t, "expected a member name after '.'");
    return 0;
}

// ---- dispatch table --------------------------------------------------------------------------

static const ParseRule rules[TOK__COUNT] = {
    [TOK_NUMBER] = {nud_number, NULL, PREC_NONE},
    [TOK_STRING] = {nud_string, led_string_call, PREC_CALL},
    [TOK_IDENTIFIER] = {nud_ident, NULL, PREC_NONE},
    [TOK_WRITE] = {nud_ident, NULL, PREC_NONE}, // write(...) parses as an ordinary call
    [TOK_IMPORT] = {nud_import, NULL, PREC_NONE},
    [TOK_IF] = {nud_if, NULL, PREC_NONE},
    [TOK_LPAREN] = {nud_paren, led_call, PREC_CALL},
    [TOK_LBRACKET] = {NULL, led_index, PREC_CALL},
    [TOK_DOT] = {NULL, led_dot, PREC_CALL},
    [TOK_EQ] = {NULL, led_assign, PREC_ASSIGN},
    [TOK_OR] = {NULL, led_binary, PREC_OR},
    [TOK_AND] = {NULL, led_binary, PREC_AND},
    [TOK_CMP] = {NULL, led_binary, PREC_CMP},
    [TOK_NEQ] = {NULL, led_binary, PREC_CMP},
    [TOK_LT] = {NULL, led_binary, PREC_CMP},
    [TOK_GT] = {NULL, led_binary, PREC_CMP},
    [TOK_LE] = {NULL, led_binary, PREC_CMP},
    [TOK_GE] = {NULL, led_binary, PREC_CMP},
    [TOK_PLUS] = {NULL, led_binary, PREC_TERM},
    [TOK_MINUS] = {nud_unary, led_binary, PREC_TERM},
    [TOK_STAR] = {nud_unary, led_binary, PREC_FACTOR},
    [TOK_SLASH] = {NULL, led_binary, PREC_FACTOR},
    [TOK_BANG] = {nud_unary, NULL, PREC_NONE},
    [TOK_AMP] = {nud_unary, NULL, PREC_NONE},
};
