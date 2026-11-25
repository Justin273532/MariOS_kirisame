#include "user/lib/userlib.h"

/* ============================================================================
 *  Compact POSIX-style Regex Engine (Book 3.4.2.2 Bonus)
 *  Supports: ^ $ . * + ? [abc] [a-z] [^...] \escape
 * ============================================================================ */
/*
 * Evaluates a bracketed regex character class (`[abc]`, `[a-z]`, or negated
 * `[^...]`) against character `ch`. Scans up to the closing `]` (expanding ASCII
 * ranges like `a-z`), outputs the consumed pattern length in `*pat_advance`, and
 * returns whether `ch` matches the class.
 */
static bool match_char_class(const char *pat, uint32_t *pat_advance, char ch) {
    bool negate = false;
    uint32_t i = 1; /* skip '[' */
    if (pat[i] == '^') { negate = true; ++i; }
    bool matched = false;
    while (pat[i] && pat[i] != ']') {
        if (pat[i + 1] == '-' && pat[i + 2] && pat[i + 2] != ']') {
            if ((uint8_t)ch >= (uint8_t)pat[i] && (uint8_t)ch <= (uint8_t)pat[i + 2])
                matched = true;
            i += 3;
        } else {
            if (ch == pat[i]) matched = true;
            ++i;
        }
    }
    if (pat[i] == ']') ++i;
    *pat_advance = i;
    return negate ? !matched : matched;
}

static bool match_atom(const char *pat, uint32_t *adv, char ch) {
    if (pat[0] == '\\' && pat[1]) {
        *adv = 2;
        return ch == pat[1];
    }
    if (pat[0] == '[')
        return match_char_class(pat, adv, ch);
    *adv = 1;
    if (pat[0] == '.') return ch != '\0';
    return ch == pat[0];
}

#define REGEX_MAX_DEPTH  128u
#define REGEX_STEP_BUDGET 50000u

/*
 * Recursive backtracking regex matcher for `grep` starting at the current
 * positions of `pat` and `text`. Supports `$` end anchors, escapes, `.`, `[...]`
 * classes, and `*`/`+`/`?` quantifiers while enforcing a recursion depth limit
 * (128) and step budget (50,000) to prevent catastrophic backtracking stalls.
 */
static bool match_here(const char *pat, const char *text, uint32_t depth, uint32_t *budget) {
    if (depth >= REGEX_MAX_DEPTH || *budget == 0) return false;
    (*budget)--;
    if (pat[0] == '\0') return true;
    if (pat[0] == '$' && pat[1] == '\0') return text[0] == '\0';

    /* Find length of current atom */
    uint32_t adv = 1;
    if (pat[0] == '\\' && pat[1]) adv = 2;
    else if (pat[0] == '[') {
        uint32_t tmp = 0;
        (void)match_char_class(pat, &tmp, 'a');
        adv = tmp;
    }

    char quant = pat[adv];
    if (quant == '*') {
        /* 0 or more matches */
        if (match_here(pat + adv + 1, text, depth + 1u, budget)) return true;
        uint32_t dummy = 0;
        while (*text && *budget > 0 && match_atom(pat, &dummy, *text)) {
            ++text;
            if (match_here(pat + adv + 1, text, depth + 1u, budget)) return true;
        }
        return false;
    }
    if (quant == '+') {
        /* 1 or more matches */
        uint32_t dummy = 0;
        while (*text && *budget > 0 && match_atom(pat, &dummy, *text)) {
            ++text;
            if (match_here(pat + adv + 1, text, depth + 1u, budget)) return true;
        }
        return false;
    }
    if (quant == '?') {
        /* 0 or 1 match */
        if (match_here(pat + adv + 1, text, depth + 1u, budget)) return true;
        uint32_t dummy = 0;
        if (*text && match_atom(pat, &dummy, *text))
            return match_here(pat + adv + 1, text + 1, depth + 1u, budget);
        return false;
    }
    if (*text) {
        uint32_t dummy = 0;
        if (match_atom(pat, &dummy, *text))
            return match_here(pat + adv, text + 1, depth + 1u, budget);
    }
    return false;
}

static bool regex_match_line(const char *pattern, const char *line) {
    uint32_t budget = REGEX_STEP_BUDGET;
    if (pattern[0] == '^') return match_here(pattern + 1, line, 0, &budget);
    do {
        if (match_here(pattern, line, 0, &budget)) return true;
    } while (*line++ && budget > 0);
    return false;
}

static void grep_buffer(const char *pattern, const uint8_t *data, uint32_t size) {
    uint32_t pos = 0;
    while (pos < size) {
        uint32_t start = pos;
        while (pos < size && data[pos] != '\n') ++pos;
        uint32_t len = pos - start;
        char *line = (char *)umalloc(len + 1u);
        if (line) {
            memcpy(line, data + start, len);
            line[len] = '\0';
            if (len > 0 && line[len - 1u] == '\r') line[len - 1u] = '\0';
            if (regex_match_line(pattern, line)) {
                u_puts_len((const char *)(data + start), len, U_COLOR_WHITE);
                u_putc('\n');
            }
            ufree(line);
        }
        if (pos < size && data[pos] == '\n') ++pos;
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        u_puts_color("usage: grep <regex> [file]\n", U_COLOR_RED);
        return 1;
    }
    const char *pattern = argv[1];
    uint32_t sz = 0;
    uint8_t *data = NULL;
    if (argc >= 3) {
        uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
        data = u_fs_read_all(cwd, argv[2], &sz);
        if (!data) {
            u_puts_color("error: cannot open file\n", U_COLOR_RED);
            return 1;
        }
    } else {
        data = u_read_all_stdin(&sz);
        if (!data) return 1;
    }
    grep_buffer(pattern, data, sz);
    ufree(data);
    return 0;
}
