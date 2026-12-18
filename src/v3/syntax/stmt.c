// stmt.c (v3): blocks, statements and arms. A statement ends at a newline, a ';' or the '}'.
// A statement that declares a local (`name: T = v`, `T name`) is parsed by parse_local.
#include "v3/syntax/parser.h"

#include <string.h>

static int at_statement_end(const Parser *p)
{
    TokenKind k = (TokenKind)p->current->kind;
    return k == TOK_RBRACE || k == TOK_SEMICOLON || k == TOK_EOF || p->current->nl;
}

// A chain of pipe stages on its own line is a statement: its arms may give nothing (print).
static Node *stage_statement(Node *e)
{
    if (e && e->kind == AST_Match && (e->aux & MATCH_STAGE))
    {
        e->aux |= MATCH_STATEMENT;
    }
    return e;
}

// `for x: xs { }`, `for i, x: xs { }`, `for i: lo..hi { }`: the head is a ForHead (what is walked)
// and `aux` is how many names.
static Node *parse_for(Parser *p)
{
    const Token *t = p->current;
    parser_advance(p);
    int names = 1;
    if (!parser_consume(p, TOK_IDENTIFIER, DIAG_EXPECTED_FOR_NAME))
    {
        return NULL;
    }
    if (parser_match(p, TOK_COMMA))
    {
        if (!parser_consume(p, TOK_IDENTIFIER, DIAG_EXPECTED_FOR_VALUE_NAME))
        {
            return NULL;
        }
        names = 2;
    }
    if (!parser_consume(p, TOK_COLON, DIAG_EXPECTED_FOR_COLON))
    {
        return NULL;
    }
    int saved_lit = p->no_literal;
    p->no_literal = 1; // `xs {`: the body, not a struct literal
    Node *what = parse_expression(p);
    if (what && p->current->kind == TOK_DOTDOT)
    {
        const Token *dots = p->current;
        parser_advance(p);
        Node *hi = parse_expression(p);
        what = hi ? new_BinOp(tok_idx(p, dots), what, hi) : NULL;
    }
    p->no_literal = saved_lit;
    if (!what)
    {
        return NULL;
    }
    if (p->current->kind != TOK_LBRACE)
    {
        parser_error(p, p->current, DIAG_EXPECTED_FOR_BODY, 0, 0);
        return NULL;
    }
    Node *body = parse_block(p);
    if (!body)
    {
        return NULL;
    }
    Node *loop = new_For(tok_idx(p, t), new_ForHead(tok_idx(p, t), what, NULL), body);
    loop->aux = (uint16_t)names;
    return loop;
}

Node *parse_statement(Parser *p)
{
    const Token *t = p->current;

    switch (t->kind)
    {
    case TOK_RETURN:
    {
        parser_advance(p);
        Node *value = NULL;
        // (`xs.len: return, _: ...`: a bare return as an arm's result, the next arm after it)
        if (!at_statement_end(p) && p->current->kind != TOK_COMMA)
        {
            value = parse_expression(p);
            if (!value)
            {
                return NULL;
            }
        }
        return new_Return(tok_idx(p, t), value);
    }
    case TOK_LBRACE:
        return parse_block(p);
    case TOK_IF:
        return parse_if(p, 0);
    case TOK_FOR:
        return parse_for(p);
    case TOK_ELSE:
        parser_error(p, t, DIAG_ELSE_WITHOUT_IF, 0, 0);
        return NULL;
    case TOK_IDENTIFIER:
        if (t[1].kind == TOK_DEFINE ||
            (t[1].kind == TOK_COMMA && t[2].kind == TOK_IDENTIFIER && t[3].kind == TOK_DEFINE))
        {
            return parse_define(p);
        }
        return stage_statement(parse_expression(p));
    default:
        return stage_statement(parse_expression(p));
    }
}

// ---- arms ------------------------------------------------------------------------------------
//
// An arm is `pattern: result`. `:` takes a value, as everywhere (only `=` assigns). A pattern is a
// literal (a number, `-` and a number, a string, true, false), a range of numbers (`0..9`, `10..`)
// or `_`, every value, or a name that exists (a constant, a local, a parameter): the arm takes what
// equals it. Several values are matched with parentheses, one pattern each: `(0, _): acc`; a lone
// `_` takes every value of all of them. An arm binds no name: inside it the value keeps its own
// name. A match is `if value { arms }`; a function body whose first line is an arm is arms on the
// parameters.

static int is_bool_token(const Token *t)
{
    return token_is(t, "true") || token_is(t, "false");
}

static int is_any_token(const Token *t)
{
    return t->kind == TOK_IDENTIFIER && t->len == 1 && text_of(t)[0] == '_';
}

// A name as a pattern: an existing value the arm compares with (never a new variable).
static int is_name_token(const Token *t)
{
    return t->kind == TOK_IDENTIFIER && !is_any_token(t) && !is_bool_token(t);
}

static int is_builtin_type(const Token *t)
{
    static const char *const names[] = {"u8",  "u16", "u32",  "u64", "i8", "i16",
                                        "i32", "i64", "int", "bool", "nil"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    {
        if (token_is(t, names[i]))
        {
            return 1;
        }
    }
    return 0;
}

// `name: T = v`, `name: u8`, `name: []T ...`, `name: *T ...`, `name: struct`: a local declared, not
// an arm. (An arm whose result is an assignment after a name pattern reads the same: give it
// braces, `limit: { x = 1 }`.)
static int declaration_shape(const Token *t)
{
    const Token *k = t + 2;
    if (is_builtin_type(t)) // `u64: *p + 1`: a union's side (a type names no local)
    {
        return 0;
    }
    if (k->kind == TOK_STAR) // `p: *point = &q`, not `limit: *p + 1,`: what follows the type tells
    {
        while (k->kind == TOK_STAR)
        {
            k++;
        }
        if (k->kind != TOK_IDENTIFIER)
        {
            return 1; // `*[4]u8`
        }
        for (k++; k->kind == TOK_DOT && k[1].kind == TOK_IDENTIFIER; k += 2)
        {
        }
        return k->nl || k->kind == TOK_EQ || k->kind == TOK_LPAREN || k->kind == TOK_RBRACE;
    }
    if (k->kind == TOK_IDENTIFIER && k[1].kind == TOK_LPAREN && !k[1].nl) // `p: pair(u8) = {}`
    {
        int depth = 0;
        const Token *x = k + 1;
        for (; x->kind != TOK_EOF; x++)
        {
            if (x != k + 1 && x->nl)
            {
                return 0;
            }
            depth += x->kind == TOK_LPAREN || x->kind == TOK_LBRACKET;
            depth -= x->kind == TOK_RPAREN || x->kind == TOK_RBRACKET;
            if (depth == 0)
            {
                break;
            }
        }
        return x->kind != TOK_EOF && x[1].kind == TOK_EQ && !x[1].nl;
    }
    return (k->kind == TOK_IDENTIFIER && k[1].kind == TOK_EQ) || is_builtin_type(k) ||
           (k->kind == TOK_LBRACKET && type_starts_at(k)) || k->kind == TOK_STRUCT;
}

// One pattern's tokens from t: how many (0: not a pattern).
static int pattern_len(const Token *t)
{
    if (t->kind == TOK_MINUS && is_name_token(t + 1) && t[2].kind == TOK_DOTDOT) // `-limit..`
    {
        return 1 + pattern_len(t + 1);
    }
    if (is_name_token(t) && t[1].kind == TOK_DOTDOT) // `lo..`, `lo..hi`, `lo..9`
    {
        const Token *h = t + 2;
        return 2 + (is_name_token(h) || h->kind == TOK_NUMBER                              ? 1
                    : h->kind == TOK_MINUS && (h[1].kind == TOK_NUMBER || is_name_token(h + 1)) ? 2
                                                                                                : 0);
    }
    if (is_name_token(t) && t[1].kind == TOK_LPAREN) // `fieldsof(T)`: a constant made by a call
    {
        int depth = 0, k = 1;
        do
        {
            depth += t[k].kind == TOK_LPAREN;
            depth -= t[k].kind == TOK_RPAREN;
            if (t[k].kind == TOK_EOF || t[k].kind == TOK_LBRACE || t[k].kind == TOK_RBRACE)
            {
                return 0;
            }
            k++;
        } while (depth > 0);
        return k;
    }
    if (is_name_token(t) && t[1].kind == TOK_DOT && t[2].kind == TOK_IDENTIFIER) // `panic.division`
    {
        return 3;
    }
    if (is_any_token(t) || is_bool_token(t) || t->kind == TOK_STRING || is_name_token(t))
    {
        return 1;
    }
    int k = 0;
    if (t[k].kind == TOK_MINUS && t[k + 1].kind == TOK_NUMBER)
    {
        k++;
    }
    if (t[k].kind != TOK_NUMBER)
    {
        return 0;
    }
    k++;
    if (t[k].kind == TOK_DOTDOT)
    {
        k++;
        if (t[k].kind == TOK_MINUS && (t[k + 1].kind == TOK_NUMBER || is_name_token(&t[k + 1])))
        {
            k++;
        }
        if (t[k].kind == TOK_NUMBER || is_name_token(&t[k]))
        {
            k++;
        }
    }
    return k;
}

// A condition as a pattern (`k > a.len: ...`, `(a > b): ...`): the tokens from t up to a ',', ')'
// or ':' outside brackets, on one line, with a comparison (or `and` / `or`) outside brackets.
// Its length in tokens, or 0.
static int cond_len(const Token *t)
{
    int depth = 0, compares = 0;
    for (int k = 0;; k++)
    {
        const Token *x = t + k;
        if (x->kind == TOK_EOF || (k > 0 && x->nl && depth == 0))
        {
            return 0;
        }
        if (depth == 0 && (x->kind == TOK_COLON || x->kind == TOK_COMMA || x->kind == TOK_RPAREN))
        {
            return compares && k > 0 ? k : 0;
        }
        switch (x->kind)
        {
        case TOK_LPAREN:
        case TOK_LBRACKET:
            depth++;
            break;
        case TOK_RPAREN:
        case TOK_RBRACKET:
            depth--;
            break;
        case TOK_LBRACE:
        case TOK_RBRACE:
        case TOK_EQ:
        case TOK_DEFINE:
        case TOK_RETURN:
        case TOK_IF:
        case TOK_ELSE:
        case TOK_SEMICOLON:
            return 0; // a statement, not a condition
        case TOK_CMP:
        case TOK_NEQ:
        case TOK_LT:
        case TOK_GT:
        case TOK_LE:
        case TOK_GE:
        case TOK_AND:
        case TOK_OR:
            compares |= depth == 0;
            break;
        default:
            break;
        }
    }
}

int arm_at(const Token *t)
{
    if (t->kind == TOK_ELSE && t[1].kind == TOK_COLON) // `else:`, the last arm
    {
        return 1;
    }
    if (t->kind == TOK_LPAREN) // (p, p, ...):
    {
        const Token *k = t + 1;
        for (;;)
        {
            int n = cond_len(k); // (before a name: `k > 3` starts like the pattern `k`)
            n = n ? n : pattern_len(k);
            if (!n)
            {
                break;
            }
            k += n;
            if (k->kind == TOK_COMMA)
            {
                k++;
                continue;
            }
            if (k->kind == TOK_RPAREN && k[1].kind == TOK_COLON)
            {
                return 1;
            }
            break;
        }
    }
    int c = cond_len(t); // `(a + b) > c: ...`: a condition that starts with a group
    if (c && t[c].kind == TOK_COLON)
    {
        return 1;
    }
    int n = pattern_len(t);
    return n && t[n].kind == TOK_COLON && !(is_name_token(t) && declaration_shape(t));
}

static Node *pattern_number_end(Parser *p, const Token *at)
{
    if (is_name_token(at))
    {
        parser_advance(p);
        return new_Ident(tok_idx(p, at));
    }
    if (at->kind == TOK_MINUS)
    {
        parser_advance(p);
        parser_advance(p);
        Node *inner = is_name_token(at + 1) ? new_Ident(tok_idx(p, at + 1))
                                            : new_NumberLit(tok_idx(p, at + 1));
        return new_UnaryOp(tok_idx(p, at), inner);
    }
    parser_advance(p);
    return new_NumberLit(tok_idx(p, at));
}

static Node *parse_pattern(Parser *p)
{
    const Token *t = p->current;
    if (cond_len(t)) // a condition: the arm is taken when it is true (`k > a.len: "error"`)
    {
        p->paren_depth++; // (one line or not, it ends at the ':')
        Node *e = parse_condition(p);
        p->paren_depth--;
        if (!e)
        {
            return NULL;
        }
        Node *n = new_Pattern(tok_idx(p, t), e, NULL);
        n->aux = PAT_COND;
        return n;
    }
    // `else:` takes what the arms before it did not: a wildcard, kept with its own token so the
    // checker can say an arm after it never runs.
    if (is_any_token(t) || (t->kind == TOK_ELSE && t[1].kind == TOK_COLON))
    {
        parser_advance(p);
        Node *n = new_Pattern(tok_idx(p, t), NULL, NULL);
        n->aux = PAT_ANY;
        return n;
    }
    // A range with a constant's name at an end (`lo..hi`, `0..limit`, `limit..`): its ends are
    // kept as expressions, valued by the checker.
    {
        const Token *k = t;
        int named = is_name_token(k) || (k->kind == TOK_MINUS && is_name_token(k + 1));
        int lo_len = is_name_token(k)                                                   ? 1
                     : (k->kind == TOK_MINUS && (k[1].kind == TOK_NUMBER || named)) ? 2
                                                                                        : k->kind == TOK_NUMBER;
        if (lo_len && k[lo_len].kind == TOK_DOTDOT)
        {
            const Token *h = k + lo_len + 1;
            int hi_named = is_name_token(h) || (h->kind == TOK_MINUS && is_name_token(h + 1));
            if (named || hi_named)
            {
                Node *ends[2] = {NULL, NULL};
                for (int e = 0; e < 2; e++)
                {
                    const Token *at = p->current;
                    if (e == 1)
                    {
                        parser_advance(p); // `..`
                        at = p->current;
                        if (!is_name_token(at) && at->kind != TOK_NUMBER &&
                            !(at->kind == TOK_MINUS &&
                              (at[1].kind == TOK_NUMBER || is_name_token(at + 1))))
                        {
                            break; // open: `limit..`
                        }
                    }
                    ends[e] = pattern_number_end(p, at);
                }
                Node *n = new_Pattern(tok_idx(p, t), ends[0], ends[1]);
                n->aux = (uint16_t)(PAT_RANGE | PAT_ENDS | (ends[1] ? 0 : PAT_OPEN));
                return n;
            }
        }
    }
    if (is_name_token(t) && t[1].kind == TOK_LPAREN) // `fieldsof(T)`: the value of a call, a constant
    {
        Node *call = parse_expression(p);
        if (!call)
        {
            return NULL;
        }
        Node *n = new_Pattern(tok_idx(p, t), call, NULL);
        n->aux = PAT_NAME;
        return n;
    }
    if (is_name_token(t) && t[1].kind == TOK_DOT && t[2].kind == TOK_IDENTIFIER) // a module's value
    {
        parser_advance(p);
        parser_advance(p);
        parser_advance(p);
        Node *ident = new_Ident(tok_idx(p, t));
        Node *sel = new_Selector(tok_idx(p, t + 2), ident);
        Node *n = new_Pattern(tok_idx(p, t), sel, NULL);
        n->aux = PAT_NAME;
        return n;
    }
    if (is_name_token(t)) // an existing value: the arm takes what equals it
    {
        parser_advance(p);
        Node *n = new_Pattern(tok_idx(p, t), new_Ident(tok_idx(p, t)), NULL);
        n->aux = PAT_NAME;
        return n;
    }
    int negative = t->kind == TOK_MINUS && t[1].kind == TOK_NUMBER;
    const Token *lit = negative ? t + 1 : t;
    if (lit->kind != TOK_NUMBER && lit->kind != TOK_STRING && !is_bool_token(lit))
    {
        parser_error(p, t, DIAG_EXPECTED_PATTERN_ARM, 0, 0);
        return NULL;
    }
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
    else if (lit->kind == TOK_NUMBER && p->current->kind == TOK_DOTDOT)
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
    Node *n = new_Pattern(tok_idx(p, lit), NULL, NULL);
    n->aux = aux;
    return n;
}

static Node *parse_arm(Parser *p)
{
    const Token *first = p->current;
    List pats = {0};
    int whole = cond_len(first); // `(a + b) > c: ...`: one condition, not a group of patterns
    int grouped = !(whole && first[whole].kind == TOK_COLON) && parser_match(p, TOK_LPAREN);
    for (;;)
    {
        Node *pat = parse_pattern(p);
        if (!pat)
        {
            return NULL;
        }
        list_push(&pats, pat);
        if (!grouped || !parser_match(p, TOK_COMMA))
        {
            break;
        }
    }
    if (grouped && !parser_consume(p, TOK_RPAREN, DIAG_EXPECTED_PAREN_ARM))
    {
        return NULL;
    }
    if (!parser_consume(p, TOK_COLON, DIAG_EXPECTED_COLON_ARM))
    {
        return NULL;
    }
    Node *result = p->current->kind == TOK_LBRACE ? parse_block(p) : parse_statement(p);
    if (!result)
    {
        return NULL;
    }
    Node *arm = new_Arm(tok_idx(p, first), pats.head, result);
    arm->aux = (uint16_t)grouped;
    return arm;
}

// The arms of a pipe stage, `value.(p: a, q: b)`: after the '(', up to the ')' (not consumed).
// Returns the first; *count says how many.
Node *parse_stage_arms(Parser *p, int *count)
{
    List arms = {0};
    *count = 0;
    while (p->current->kind != TOK_RPAREN && p->current->kind != TOK_EOF)
    {
        Node *arm = parse_arm(p);
        if (!arm)
        {
            return NULL;
        }
        list_push(&arms, arm);
        (*count)++;
        if (!parser_match(p, TOK_COMMA) && p->current->kind != TOK_RPAREN)
        {
            parser_error(p, p->current, DIAG_EXPECTED_COMMA_STAGE, 0, 0);
            return NULL;
        }
    }
    return arms.head;
}

// `{ arms }`, matching `subject` (NULL: the parameters of the function whose body it is).
static Node *parse_arm_block(Parser *p, Node *subject)
{
    const Token *open = p->current;
    if (!parser_consume(p, TOK_LBRACE, DIAG_EXPECTED_BRACE_ARMS) || !parser_enter(p))
    {
        return NULL;
    }
    int saved_paren_depth = p->paren_depth, saved_if_then = p->if_then;
    p->paren_depth = 0;
    p->if_then = 0;
    List arms = {0};
    int count = 0;
    while (p->current->kind != TOK_RBRACE && p->current->kind != TOK_EOF)
    {
        if (parser_match(p, TOK_SEMICOLON))
        {
            continue;
        }
        const Token *t = p->current;
        if (count && !arm_at(t) && t->kind != TOK_LPAREN &&
            !(t->kind == TOK_IDENTIFIER && t[1].kind == TOK_COLON) &&
            (t->kind == TOK_IDENTIFIER || t->kind == TOK_RETURN || t->kind == TOK_IF ||
             t->kind == TOK_LBRACE))
        {
            // A second statement under an arm: one statement each, or braces.
            parser_error(p, t, DIAG_NOT_AN_ARM, 0, 0);
            parser_synchronize(p);
            continue;
        }
        count++;
        Node *arm = parse_arm(p);
        if (!arm || p->panic)
        {
            parser_synchronize(p);
            continue;
        }
        list_push(&arms, arm);
        if (!parser_match(p, TOK_COMMA) && !at_statement_end(p))
        {
            parser_error(p, p->current, DIAG_EXPECTED_COMMA_ARMS, 0, 0);
            parser_synchronize(p);
        }
    }
    p->paren_depth = saved_paren_depth;
    p->if_then = saved_if_then;
    parser_leave(p);
    if (!parser_consume(p, TOK_RBRACE, DIAG_EXPECTED_BRACE_ARMS_CLOSE))
    {
        return NULL;
    }
    if (!arms.head)
    {
        parser_error(p, open, DIAG_MATCH_NEEDS_ARM, 0, 0);
        return NULL;
    }
    return new_Match(tok_idx(p, open), subject, arms.head);
}

// if cond branch [else branch]: a branch is a block or one statement. `else` may start the next
// line; `else if ...` chains.
//
// if value { arms }: a match. The block holds arms when its first line is one (a pattern then
// `:`), which no statement can start with. As a value (`word := if c { ... }`) only this form is
// accepted: an `if` with a condition gives no value yet.
static Node *parse_branch(Parser *p)
{
    return p->current->kind == TOK_LBRACE ? parse_block(p) : parse_statement(p);
}

Node *parse_if(Parser *p, int value)
{
    const Token *t = p->current;
    parser_advance(p);
    const Token *saved_open = p->cond_open;
    p->cond_open = p->current->kind == TOK_LPAREN ? p->current : NULL;
    int saved_lit = p->no_literal;
    p->no_literal = 1;
    Node *cond = parse_expression(p);
    p->cond_open = saved_open;
    p->no_literal = saved_lit;
    if (!cond)
    {
        return NULL;
    }
    if (p->current->kind == TOK_COMMA) // `if a, b { (0, _): ... }`: several values, one column each
    {
        List values = {0};
        list_push(&values, cond);
        while (parser_match(p, TOK_COMMA))
        {
            p->no_literal = 1;
            Node *v = parse_expression(p);
            p->no_literal = saved_lit;
            if (!v)
            {
                return NULL;
            }
            list_push(&values, v);
        }
        if (!(p->current->kind == TOK_LBRACE && arm_at(p->current + 1)))
        {
            parser_error(p, p->current, DIAG_SEVERAL_VALUES, 0, 0);
            return NULL;
        }
        Node *match = parse_arm_block(p, values.head);
        if (match && !value)
        {
            match->aux |= MATCH_STATEMENT;
        }
        return match;
    }
    if (p->current->kind == TOK_LBRACE && arm_at(p->current + 1))
    {
        Node *subject = cond->kind == AST_ParenGroup ? cond->ParenGroup.expr : cond; // `if (c) {`
        Node *match = parse_arm_block(p, subject);
        if (match && p->current->kind == TOK_ELSE && !p->if_then)
        {
            parser_error(p, p->current, DIAG_ARMS_TAKE_NO_ELSE, 0, 0);
            return NULL;
        }
        if (match && !value) // a statement: it may leave values untaken
        {
            match->aux |= MATCH_STATEMENT;
        }
        return match; // (an `else` here belongs to the `if` this one is the branch of)
    }
    if (value)
    {
        parser_error(p, t, DIAG_IF_VALUE_NEEDS_ARMS, 0, 0);
        return NULL;
    }
    p->if_then++;
    Node *then = parse_branch(p);
    p->if_then--;
    if (!then)
    {
        return NULL;
    }
    Node *other = NULL;
    if (p->current->kind == TOK_ELSE && p->current[1].kind != TOK_COLON) // (`else:` is an arm's)
    {
        parser_advance(p);
        int chained = p->current->kind == TOK_IF;
        if (chained && ++p->else_if > PARSE_MAX_ELSE_IF)
        {
            parser_error(p, p->current, DIAG_TOO_MANY_ELSE_IF, "500", 0);
            p->else_if--;
            return NULL;
        }
        other = parse_branch(p);
        p->else_if -= chained;
        if (!other)
        {
            return NULL;
        }
    }
    return new_If(tok_idx(p, t), cond, new_Branch(tok_idx(p, t), then, other));
}

Node *parse_block(Parser *p)
{
    const Token *open = p->current;
    if (open->kind == TOK_LBRACE && arm_at(open + 1)) // a block of arms: they match the parameters
    {
        Node *match = parse_arm_block(p, NULL);
        if (!match)
        {
            return NULL;
        }
        return new_Block(tok_idx(p, open), match);
    }

    if (!parser_consume(p, TOK_LBRACE, DIAG_EXPECTED_BRACE_BLOCK) || !parser_enter(p))
    {
        return NULL;
    }
    List stmts = {0};
    int saved_paren_depth = p->paren_depth; // a block inside ( ) gets newline rules back
    int saved_if_then = p->if_then;         // an `else` inside the braces is theirs
    p->paren_depth = 0;
    p->if_then = 0;

    while (p->current->kind != TOK_RBRACE && p->current->kind != TOK_EOF)
    {
        if (parser_match(p, TOK_SEMICOLON))
        {
            continue;
        }

        if (local_decl_at(p->current))
        {
            parse_local(p, &stmts);
        }
        else
        {
            Node *stmt = parse_statement(p);
            if (!p->panic)
            {
                list_push(&stmts, stmt);
            }
        }
        if (p->panic)
        {
            parser_synchronize(p);
            continue;
        }

        if (!at_statement_end(p))
        {
            parser_error(p, p->current, DIAG_EXPECTED_NEWLINE_STATEMENTS, 0, 0);
            parser_synchronize(p);
        }
    }

    p->paren_depth = saved_paren_depth;
    p->if_then = saved_if_then;
    parser_leave(p);
    if (!parser_consume(p, TOK_RBRACE, DIAG_EXPECTED_BRACE_BLOCK_CLOSE))
    {
        return NULL;
    }
    return new_Block(tok_idx(p, open), stmts.head);
}
