// expr.c (v3): expressions by precedence climbing.
//
//     left = prefix();  while (prec < precedence(current)) left = infix(left);
//
// How tightly a token binds, and whether it is a plain binary operator, come from defs/token.def
// (token_info[kind].prec and .binary); which tokens start an expression and which continue one is
// the two switches below.
#include "v3/syntax/parser.h"

#include <string.h>

// Can an expression start with this token?
static int has_prefix(TokenKind k)
{
    switch (k)
    {
    case TOK_NUMBER:
    case TOK_STRING:
    case TOK_IDENTIFIER:
    case TOK_WRITE:
    case TOK_IMPORT:
    case TOK_IF:
    case TOK_LPAREN:
    case TOK_MINUS:
    case TOK_STAR:
    case TOK_BANG:
    case TOK_AMP:
        return 1;
    default:
        return 0;
    }
}

// Can this token continue an expression that has a value on its left?
static int has_infix(TokenKind k)
{
    switch (k)
    {
    case TOK_STRING:
    case TOK_LPAREN:
    case TOK_LBRACKET:
    case TOK_DOT:
    case TOK_EQ:
        return 1;
    default:
        return token_info[k].binary;
    }
}

static Node *infix(Parser *p, Node *left);
static Node *led_stage(Parser *p, Node *left);

// The operators that follow a value, from `left` on, while they bind tighter than prec.
static Node *parse_infix(Parser *p, Node *left, int prec, int *chain)
{
    while (left)
    {
        const Token *t = p->current;
        if (!has_infix((TokenKind)t->kind) || token_info[t->kind].prec <= prec)
        {
            break;
        }
        // A newline ends the expression, except inside ( ) / [ ] and before a leading '.'.
        if (t->nl && p->paren_depth == 0 && t->kind != TOK_DOT)
        {
            break;
        }
        left = infix(p, left);
        if (++*chain > PARSE_MAX_CHAIN)
        {
            parser_error(p, p->current, DIAG_EXPRESSION_TOO_DEEP, "2000", 0);
            return NULL;
        }
    }
    return left;
}

static Node *prefix(Parser *p);

Node *parse_precedence(Parser *p, int prec)
{
    if (p->current->kind == TOK_LBRACE && p->current[1].kind == TOK_RBRACE)
    {
        // `{}`: the zero value of the type it is given, `xs: vec(u8) = {}`, `c: [3]u16 = {}`. A
        // struct literal with no type and no member: aux 3 (1 and 2: a fork).
        const Token *open = p->current;
        parser_advance(p);
        parser_advance(p);
        Node *z = new_StructLit(tok_idx(p, open), NULL, NULL);
        z->aux = 3;
        return z;
    }
    if (!has_prefix((TokenKind)p->current->kind))
    {
        parser_error(p, p->current, DIAG_EXPECTED_EXPRESSION, 0, 0);
        return NULL;
    }
    if (!parser_enter(p))
    {
        return NULL;
    }
    // The depth of the tree this makes: its chain, plus the deepest tree inside it (its operands,
    // arguments and groups), which is an upper bound of what a walk of it will stack.
    int outer = p->chain_max, chain = 0;
    p->chain_max = 0;
    Node *left = parse_infix(p, prefix(p), prec, &chain);
    chain += p->chain_max;
    if (chain > PARSE_MAX_CHAIN && left)
    {
        parser_error(p, p->current, DIAG_EXPRESSION_TOO_DEEP, "2000", 0);
        left = NULL;
    }
    p->chain_max = chain > outer ? chain : outer;
    parser_leave(p);
    return left;
}

// An arm's condition (`k > a.len: ...`): an expression up to the ':' (which may open a block).
Node *parse_condition(Parser *p)
{
    return parse_precedence(p, P_NONE);
}

Node *parse_expression(Parser *p)
{
    Node *e = parse_precedence(p, P_NONE);
    // The earlier `value: { arms }`: say what a match is now.
    if (e && p->current->kind == TOK_COLON && p->current[1].kind == TOK_LBRACE &&
        !p->current[1].nl)
    {
        parser_error(p, p->current, DIAG_OLD_MATCH_FORM, 0, 0);
        return NULL;
    }
    return e;
}

// ---- prefix handlers -------------------------------------------------------------------------

static Node *nud_number(Parser *p)
{
    parser_advance(p);
    return new_NumberLit(tok_idx(p, p->previous));
}

static Node *nud_string(Parser *p)
{
    parser_advance(p);
    return new_StringLit(tok_idx(p, p->previous));
}

// `point{ x, y: e }`: a struct literal. Each member is `name: value`, or `name` alone for
// `name: name` (a local or parameter of the member's name). Members are separated by `,` or a
// newline.
Node *parse_struct_literal(Parser *p, const Token *type)
{
    List inits = {0};
    parser_advance(p); // '{'
    p->paren_depth++;
    int saved_lit = p->no_literal;
    p->no_literal = 0;
    while (p->current->kind != TOK_RBRACE && p->current->kind != TOK_EOF)
    {
        const Token *name = p->current;
        int named = name->kind == TOK_IDENTIFIER &&
                    (name[1].kind == TOK_COLON || name[1].kind == TOK_COMMA ||
                     name[1].kind == TOK_RBRACE || name[1].nl);
        if (!named) // `bag{ &a[..2], cap: 4 }`: a value without a name, the struct's nameless field
        {
            Node *value = parse_precedence(p, P_ASSIGN);
            if (!value)
            {
                break;
            }
            Node *init = new_FieldInit(tok_idx(p, name), value);
            init->aux = 2;
            list_push(&inits, init);
            if (!parser_match(p, TOK_COMMA) && p->current->kind != TOK_RBRACE && !p->current->nl)
            {
                parser_error(p, p->current, DIAG_EXPECTED_COMMA_LITERAL, 0, 0);
                break;
            }
            continue;
        }
        if (!parser_consume(p, TOK_IDENTIFIER, DIAG_EXPECTED_MEMBER_NAME))
        {
            break;
        }
        Node *value;
        uint16_t written = 0;
        if (parser_match(p, TOK_COLON))
        {
            value = parse_precedence(p, P_ASSIGN);
            written = 1;
        }
        else
        {
            value = new_Ident(tok_idx(p, name)); // `x`: the name x's value
        }
        if (!value)
        {
            break;
        }
        Node *init = new_FieldInit(tok_idx(p, name), value);
        init->aux = written;
        list_push(&inits, init);
        if (!parser_match(p, TOK_COMMA) && p->current->kind != TOK_RBRACE && !p->current->nl)
        {
            parser_error(p, p->current, DIAG_EXPECTED_COMMA_LITERAL, 0, 0);
            break;
        }
    }
    p->paren_depth--;
    p->no_literal = saved_lit;
    if (p->panic || !parser_consume(p, TOK_RBRACE, DIAG_EXPECTED_BRACE_LITERAL))
    {
        return NULL;
    }
    return new_StructLit(tok_idx(p, type), inits.head, NULL);
}

static Node *nud_ident(Parser *p)
{
    parser_advance(p);
    const Token *name = p->previous;
    const Token *next = p->current;
    // `point{`: the brace right after the name (`if c {` is a value then its block)
    if (next->kind == TOK_LBRACE && !next->nl && !p->no_literal &&
        name->start + name->len == next->start)
    {
        return parse_struct_literal(p, name);
    }
    const Token *close =
        next->kind == TOK_LPAREN && next->match > tok_idx(p, next) ? p->toks + next->match : NULL;
    if (close && close[1].kind == TOK_LBRACE && !close[1].nl && !p->no_literal &&
        close->start + 1 == close[1].start && name->start + name->len == next->start)
    {
        // `pair(u8){ a: 1, b: 2 }`: a literal of the struct a type function makes (the brace right
        // after the `)`, as after a name); its type, `pair(u8)`, is kept as the literal's second child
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
        if (!parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_TYPE_APPLY_LITERAL))
        {
            return NULL;
        }
        Node *type = new_TypeApply(tok_idx(p, name), args.head);
        Node *lit = parse_struct_literal(p, name);
        if (lit)
        {
            lit->StructLit.type = type;
        }
        return lit;
    }
    return new_Ident(tok_idx(p, name));
}

static Node *nud_unary(Parser *p)
{
    const Token *op = p->current;
    parser_advance(p);
    Node *operand = parse_precedence(p, P_UNARY);
    return operand ? new_UnaryOp(tok_idx(p, op), operand) : NULL;
}

// `(` opens either a grouped expression or a function literal `(params) [T] { ... }`. The scanner
// stored the index of the matching `)`, so one look at the token after it decides which, in O(1)
// and without parsing anything twice.
static int paren_opens_fn_literal(const Parser *p, const Token *open)
{
    if (!open->match || open == p->cond_open) // `if (c > 3) { ... }`: the value, grouped
    {
        return 0;
    }
    const Token *after = p->toks + open->match + 1;
    if (after->kind == TOK_LBRACE)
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
    return t->kind == TOK_IDENTIFIER && !t[1].nl && t[1].kind == TOK_LBRACE;
}

// The parameters of the function literal at the `(`, with the callee's types left to the checker.
static Node *parse_literal_params(Parser *p, int *has_self)
{
    p->untyped_params++; // `(best, p): ...`: the callee's `function(...)` types them
    Node *params = parse_params(p, has_self);
    p->untyped_params--;
    return params;
}

// (params) [T] { body }   or   (params): expression
static Node *parse_fn_literal(Parser *p)
{
    const Token *open = p->current;
    int has_self = 0;
    Node *ret = NULL;
    Node *params = parse_literal_params(p, &has_self);
    if (p->panic)
    {
        return NULL;
    }
    if (p->current->kind == TOK_COLON && p->current[1].kind == TOK_LBRACE)
    {
        parser_advance(p); // `(i, v): { ... }`: a body that gives nothing
    }
    else if (p->current->kind == TOK_COLON && !lit_result_type_at(p->current + 1))
    {
        parser_advance(p); // `(k: u64): k * limit`: one line, the result is its value
        Node *body = parse_expression(p);
        if (!body)
        {
            return NULL;
        }
        Node *fn = new_FnLit(tok_idx(p, open), params, new_Sig(tok_idx(p, open), NULL, body));
        fn->flags |= (uint8_t)(AST_F_ONELINE | (has_self ? AST_F_SELF : 0));
        return fn;
    }
    if (p->current->kind != TOK_LBRACE)
    {
        parser_match(p, TOK_COLON); // `(x: u64): u64 { ... }` or `(x: u64) u64 { ... }`
        ret = parse_type(p);
        if (!ret)
        {
            return NULL;
        }
    }
    Node *body = parse_block(p);
    if (!body)
    {
        return NULL;
    }
    Node *fn = new_FnLit(tok_idx(p, open), params, new_Sig(tok_idx(p, open), ret, body));
    fn->flags |= (uint8_t)(has_self ? AST_F_SELF : 0);
    return fn;
}

static Node *nud_paren(Parser *p)
{
    const Token *open = p->current;

    if (paren_opens_fn_literal(p, open))
    {
        return parse_fn_literal(p);
    }

    parser_advance(p);
    p->paren_depth++;
    Node *inner = parse_precedence(p, P_NONE);
    p->paren_depth--;
    if (!inner || !parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_GROUP))
    {
        return NULL;
    }
    return new_ParenGroup(tok_idx(p, open), inner);
}

// import("std")   import(std)   -- a comptime macro; selectors are applied by led_dot.
static Node *nud_import(Parser *p)
{
    parser_advance(p);
    if (!parser_consume(p, TOK_LPAREN, DIAG_EXPECTED_PAREN_IMPORT))
    {
        return NULL;
    }
    const Token *arg = p->current;
    if (arg->kind != TOK_STRING && arg->kind != TOK_IDENTIFIER)
    {
        parser_error(p, arg, DIAG_IMPORT_NEEDS_NAME, 0, 0);
        return NULL;
    }
    parser_advance(p);
    if (!parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_IMPORT_CLOSE))
    {
        return NULL;
    }
    return new_Import(tok_idx(p, arg));
}

static Node *prefix(Parser *p)
{
    switch (p->current->kind)
    {
    case TOK_NUMBER:
        return nud_number(p);
    case TOK_STRING:
        return nud_string(p);
    case TOK_IDENTIFIER:
    case TOK_WRITE: // write(...) parses as an ordinary call
        return nud_ident(p);
    case TOK_IMPORT:
        return nud_import(p);
    case TOK_IF:
        return parse_if(p, 1);
    case TOK_LPAREN:
        return nud_paren(p);
    default: // - * ! &
        return nud_unary(p);
    }
}

// ---- infix handlers --------------------------------------------------------------------------

static Node *led_binary(Parser *p, Node *left)
{
    const Token *op = p->current;
    parser_advance(p);
    Node *right = parse_precedence(p, token_info[op->kind].prec); // left-associative
    return right ? new_BinOp(tok_idx(p, op), left, right) : NULL;
}

static Node *led_assign(Parser *p, Node *left)
{
    const Token *op = p->current;
    parser_advance(p);
    Node *value = parse_precedence(p, P_ASSIGN - 1); // right-associative
    return value ? new_Assign(tok_idx(p, op), left, value) : NULL;
}

static Node *led_call(Parser *p, Node *left)
{
    const Token *open = p->current;
    List args = {0};

    parser_advance(p);
    p->paren_depth++;
    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
    {
        Node *arg;
        const Token *t = p->current;
        if (t->kind == TOK_IDENTIFIER && t[1].kind == TOK_COLON && !t[2].nl)
        {
            // `x: x * 2`: a literal of one parameter, x, whose type is the one the callee's
            // `function(T): U` gives it
            parser_advance(p);
            parser_advance(p);
            Node *param = new_Param(tok_idx(p, t), NULL, NULL);
            if (p->current->kind == TOK_LBRACE) // `v: { ... }`: a body that gives nothing
            {
                Node *body = parse_block(p);
                if (!body)
                {
                    break;
                }
                arg = new_FnLit(tok_idx(p, t), param, new_Sig(tok_idx(p, t), NULL, body));
                list_push(&args, arg);
                if (!parser_match(p, TOK_COMMA))
                {
                    break;
                }
                continue;
            }
            // `F: [1024]F`: a literal whose body is a type, a rule from a type to a type; no
            // expression starts with '['
            Node *body = p->current->kind == TOK_LBRACKET ? parse_type(p)
                                                          : parse_precedence(p, P_ASSIGN);
            if (!body)
            {
                break;
            }
            arg = new_FnLit(tok_idx(p, t), param, new_Sig(tok_idx(p, t), NULL, body));
            arg->flags |= AST_F_ONELINE;
        }
        else
        {
            arg = parse_precedence(p, P_ASSIGN);
        }
        if (!arg)
        {
            break;
        }
        list_push(&args, arg);
        if (!parser_match(p, TOK_COMMA))
        {
            break;
        }
    }
    p->paren_depth--;

    if (p->panic || !parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_ARGS))
    {
        return NULL;
    }
    return new_Call(tok_idx(p, open), left, args.head);
}

// Lua-style call with a single string argument: print "hello"
static Node *led_string_call(Parser *p, Node *left)
{
    if (left->kind != AST_Ident && left->kind != AST_Selector)
    {
        parser_error(p, p->current, DIAG_STRING_AFTER_EXPRESSION, 0, 0);
        return NULL;
    }
    Node *arg = nud_string(p);
    return new_Call(arg->tok, left, arg);
}

static Node *led_index(Parser *p, Node *left)
{
    const Token *open = p->current;
    parser_advance(p);
    p->paren_depth++;
    uint16_t slice = 0;
    if (parser_match(p, TOK_DOTDOT)) // `xs[..n]`: the first n
    {
        slice = INDEX_TO;
    }
    Node *index = parse_precedence(p, P_NONE);
    Node *end = NULL;
    if (index && !slice && p->current->kind == TOK_DOTDOT) // `xs[a..]`: from a to the end
    {
        parser_advance(p);
        slice = INDEX_FROM;
        if (p->current->kind != TOK_RBRACKET) // `xs[a..b]`: a to b, b included, as `for i: a..b`
        {
            end = parse_precedence(p, P_NONE);
            if (!end)
            {
                p->paren_depth--;
                return NULL;
            }
        }
    }
    p->paren_depth--;
    if (!index || !parser_consume(p, TOK_RBRACKET, DIAG_EXPECTED_BRACKET_INDEX))
    {
        return NULL;
    }
    if (end) // `xs[a..b]` is `xs[..b][a..]`: the first b + 1, then from a on
    {
        left = new_Index(tok_idx(p, open), left, end);
        left->aux = INDEX_TO;
    }
    Node *n = new_Index(tok_idx(p, open), left, index);
    n->aux = slice;
    return n;
}

// A stage without a pattern, applied to `value`: a name alone is a function given the value
// (`x.(f)` is `f(x)`); anything else runs after it, and its value goes on (`x.(f())`). The
// sequence is a match whose only arm is `_`.
static Node *stage_continue(Node *value, Node *e)
{
    if (e->kind == AST_Ident)
    {
        value->next = NULL; // the one argument
        Node *call = new_Call(e->tok, e, value);
        call->flags |= AST_F_STAGED;
        return call;
    }
    Node *any = new_Pattern(e->tok, NULL, NULL);
    any->aux = PAT_ANY;
    Node *arm = new_Arm(e->tok, any, e);
    return new_Match(e->tok, value, arm);
}

// value.( ... ): a pipe stage. Arms are tried on the chain's head: every pattern stage of a chain
// is an arm of one match, so `n.(0..10: a).(_: b)` is `if n { 0..10: a, _: b }`, and a stage is
// partial (what no arm takes goes on). A stage without a pattern continues the arm opened last, or,
// before any arm, the value itself.
//
// The stages that follow in the same chain are parsed here too, and the arms of all its pattern
// stages are gathered and chained once, when the chain ends.
typedef struct
{
    Node **data;
    uint32_t len, cap;
} ArmVec;

#include "v3/base/vec.h"

static void arms_add(ArmVec *v, Node *list)
{
    for (Node *a = list; a; a = a->next)
    {
        VEC_PUSH(&regions[REGION_PARSE], v, a);
    }
}

// The chain's match gets its arms, chained again as one list.
static void stage_close(Node *match, ArmVec *arms, int open)
{
    for (uint32_t i = 0; i < arms->len; i++)
    {
        arms->data[i]->next = i + 1 < arms->len ? arms->data[i + 1] : NULL;
    }
    match->Match.arms = arms->len ? arms->data[0] : NULL;
    match->aux = (uint16_t)((match->aux & 0xff) | MATCH_OPEN_AUX(open));
    arms->len = 0;
}

static Node *led_stage(Parser *p, Node *left)
{
    ArmVec arms = {0};
    Node *match = NULL; // the chain's match, once a pattern stage made it
    int open = 0;       // how many arms the last pattern stage opened
    int depth = 0;      // the levels this chain makes: a stage, and what it chains inside
    if (left->kind == AST_Match && (left->aux & MATCH_STAGE)) // more arms of it
    {
        match = left;
        arms_add(&arms, left->Match.arms);
        open = MATCH_OPEN(left->aux);
    }
    for (;;)
    {
        const Token *open_tok = p->current;
        if (++depth > PARSE_MAX_CHAIN)
        {
            parser_error(p, open_tok, DIAG_EXPRESSION_TOO_DEEP, "2000", 0);
            return NULL;
        }
        parser_advance(p); // '('
        p->paren_depth++;
        if (arm_at(p->current))
        {
            int count = 0;
            Node *list = parse_stage_arms(p, &count);
            p->paren_depth--;
            if (!list || !parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_STAGE_ARMS))
            {
                return NULL;
            }
            if (!match)
            {
                match = new_Match(tok_idx(p, open_tok), left, list);
                match->aux = (uint16_t)(MATCH_STAGE | MATCH_PARTIAL);
            }
            arms_add(&arms, list);
            open = count;
        }
        else if (token_info[p->current->kind].binary && !has_prefix((TokenKind)p->current->kind))
        {
            // `.(+ 2)`: an operator with nothing before it takes, on its left, the value the stage
            // would be given: the open arm's result, or the chain so far, evaluated once. `-` and
            // `*` start a value of their own (`x.(-2)` is -2) and stay so.
            if (match && open != 1 && open)
            {
                parser_error(p, open_tok, DIAG_STAGE_SEVERAL_ARMS, 0, 0);
                return NULL;
            }
            int in_arm = match && open;
            if (match && !open)
            {
                stage_close(match, &arms, open);
                left = match;
                match = NULL;
            }
            int stage_chain = 0;
            Node *e = parse_infix(p, in_arm ? arms.data[arms.len - 1]->Arm.result : left, P_NONE,
                                  &stage_chain);
            depth += stage_chain;
            p->paren_depth--;
            if (!e || !parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_STAGE))
            {
                return NULL;
            }
            if (in_arm)
            {
                arms.data[arms.len - 1]->Arm.result = e;
            }
            else
            {
                left = e;
            }
        }
        else
        {
            Node *e = parse_precedence(p, P_NONE);
            p->paren_depth--;
            if (!e || !parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_STAGE))
            {
                return NULL;
            }
            if (match && open)
            {
                if (open != 1)
                {
                    parser_error(p, open_tok, DIAG_STAGE_SEVERAL_ARMS, 0, 0);
                    return NULL;
                }
                Node *last = arms.data[arms.len - 1];
                last->Arm.result = stage_continue(last->Arm.result, e);
            }
            else
            {
                if (match) // a match no arm is open in: the stage takes its value
                {
                    stage_close(match, &arms, open);
                    left = match;
                    match = NULL;
                }
                left = stage_continue(left, e);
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
        stage_close(match, &arms, open);
        left = match;
    }
    if (depth > p->chain_max) // the enclosing chain counts these levels too
    {
        p->chain_max = depth;
    }
    return left;
}

// `bytes.summary{ crc: crc32, lines: count_lines }`: the fork in a struct. Each member is a stage
// of the value on the left: a name alone is a function given the value (`crc: crc32` is
// `crc: crc32(bytes)`, `crc32` alone is `crc32: crc32(bytes)`), any other expression is computed as
// written. The result is the struct summary, its members computed in the order written. Without its
// type, `bytes.{ ... }` makes the struct of the place it goes (a local's type, the result's, a
// field's): the checker finds it. The value is a name, so the stages read it and nothing else
// computes it.
static Node *parse_fork(Parser *p, Node *left, const Token *type)
{
    if (left->kind != AST_Ident)
    {
        parser_error(p, type, DIAG_FORK_FROM_NAME, 0, 0);
        return NULL;
    }
    if (type->kind != TOK_LBRACE)
    {
        parser_advance(p); // the struct's name: parse_struct_literal is at its '{'
    }
    Node *lit = parse_struct_literal(p, type);
    if (!lit)
    {
        return NULL;
    }
    for (Node *init = lit->StructLit.inits; init; init = init->next)
    {
        Node *value = init->FieldInit.value;
        if (value->kind != AST_Ident)
        {
            continue;
        }
        init->FieldInit.value = new_Call(value->tok, value, new_Ident(left->tok));
    }
    // a fork; 2: without its type, the one its value is given to
    lit->aux = type->kind == TOK_LBRACE ? 2 : 1;
    return lit;
}

// left.name   and, on an import chain only:   left.*   left.(a, b as c)
static Node *led_dot(Parser *p, Node *left)
{
    uint8_t left_kind = left->kind;
    parser_advance(p); // '.'
    const Token *t = p->current;

    if (left_kind == AST_ImportAll || left_kind == AST_ImportPick)
    {
        parser_error(p, t, DIAG_NOTHING_AFTER_IMPORT_LIST, 0, 0);
        return NULL;
    }

    if (t->kind == TOK_IDENTIFIER && t[1].kind == TOK_LBRACE && !t[1].nl && !p->no_literal &&
        t->start + t->len == t[1].start)
    {
        return parse_fork(p, left, t);
    }
    if (t->kind == TOK_IDENTIFIER)
    {
        parser_advance(p);
        return new_Selector(tok_idx(p, t), left);
    }
    if (t->kind == TOK_LBRACE && !ast_import_root(left) && !p->no_literal &&
        t[-1].start + t[-1].len == t->start)
    {
        return parse_fork(p, left, t); // `bytes.{ crc: crc32 }`: the struct of where it goes
    }
    if (t->kind == TOK_LBRACE && !ast_import_root(left) && !p->no_literal)
    {
        parser_error(p, t, DIAG_FORK_BRACE_AFTER_DOT, 0, 0);
        return NULL;
    }
    if (t->kind == TOK_LBRACE && !ast_import_root(left))
    {
        parser_error(p, t, DIAG_FORK_READ_AS_BLOCK, 0, 0);
        return NULL;
    }

    if (t->kind == TOK_LPAREN && !ast_import_root(left))
    {
        return led_stage(p, left);
    }
    if (t->kind == TOK_STAR || t->kind == TOK_LPAREN)
    {
        if (!ast_import_root(left))
        {
            parser_error(p, t, DIAG_STAR_ONLY_ON_IMPORT, 0, 0);
            return NULL;
        }
        parser_advance(p);
        if (t->kind == TOK_STAR)
        {
            return new_ImportAll(tok_idx(p, t), left);
        }

        p->paren_depth++;
        Node *items = parse_import_items(p, t);
        p->paren_depth--;
        if (!parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_IMPORT_LIST))
        {
            return NULL;
        }
        return new_ImportPick(tok_idx(p, t), left, items);
    }

    parser_error(p, t, DIAG_EXPECTED_MEMBER_AFTER_DOT, 0, 0);
    return NULL;
}

static Node *infix(Parser *p, Node *left)
{
    switch (p->current->kind)
    {
    case TOK_STRING:
        return led_string_call(p, left);
    case TOK_LPAREN:
        return led_call(p, left);
    case TOK_LBRACKET:
        return led_index(p, left);
    case TOK_DOT:
        return led_dot(p, left);
    case TOK_EQ:
        return led_assign(p, left);
    default:
        return led_binary(p, left);
    }
}
