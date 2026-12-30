// scan.h: the next word of a text. It answers: what is here, and where does it begin and end? A
// word is made when it is read and is never kept: who needs it again reads the text again.
#ifndef V4_TEXT_SCAN_H
#define V4_TEXT_SCAN_H

#include <stdint.h>

// What a word is: a sign of one byte is that byte, and the others are here.
typedef enum
{
    T_END = 128,
    T_NAME,
    T_NUMBER,
    T_TEXT,   // "..."
    T_DEFINE, // :=
    T_RANGE,  // ..
    T_EQ,     // ==
    T_NE,     // !=
    T_LE,     // <=
    T_GE,     // >=
    T_IF,     // the words that nothing may be called:
    T_ELSE,
    T_FOR,
    T_RETURN,
    T_AND,
    T_OR,
    T_IMPORT,
    T_RESERVED, // one more of them, that this compiler does not read yet
    T_STRANGE,  // a sign, or a number, that it does not read yet
} Token;

typedef struct
{
    const char *text; // the whole of it: there are 64 bytes of zero after it
    const char *p;    // after the word in hand
    uint32_t kind, at, len;
    uint8_t line;    // the word is the first of its line
    uint8_t type;    // of a name: the type it is, if nobody took the name for another thing
    uint64_t hash;   // of a name
    uint64_t number; // of a number
} Scan;

void scan_words(void); // once, before any: the table of the reserved words
void scan_next(Scan *s);
void scan_from(Scan *s, uint32_t at); // the word that begins at or after `at`
// The hash of the name at p, and how long it is (0: there is none).
uint32_t scan_name(const char *p, uint64_t *hash);
int scan_is_name(char c);             // may it be in a name?
uint64_t scan_hash(const char *name); // of a constant
void scan_over_type(Scan *s);         // a type that is written: to the word after it
// Where the `}` is that closes the `{` just before `at` (0: nowhere).
uint32_t scan_close(const char *text, uint32_t len, uint32_t at);

#endif
