#!/usr/bin/env python3
"""strip_js.py FILE...: removes comments and indentation from JavaScript files
in place, for the NRO's romfs (the Makefile runs it before Brotli).

Every newline stays where it was, so line numbers in errors and stack traces
still point at the right line of the source in the repository. Strings,
template literals (and what ${} holds), and regular expression literals are
copied as they are; only comments, spaces at the start and end of lines and
runs of spaces between tokens go.
"""
import sys

KEYWORDS_BEFORE_REGEX = {
    'return', 'typeof', 'instanceof', 'in', 'of', 'new', 'delete', 'void', 'throw',
    'case', 'do', 'else', 'yield', 'await',
}


def strip(src):
    out = []
    i, n = 0, len(src)
    # What came before, to tell a regex from a division: 'start', 'punct',
    # 'close' (after ) or ]), 'brace' (after }), 'word' (identifier or
    # number) or a keyword.
    prev = 'start'
    prev_word = ''
    line_start = True
    pending_space = False
    # Template literals: a stack of brace depths at which a ${ ... } ends.
    tmpl = []
    depth = 0

    def emit(s):
        nonlocal pending_space, line_start
        if pending_space and not line_start and out and out[-1] not in ' \n':
            out.append(' ')
        pending_space = False
        line_start = False
        out.append(s)

    def regex_allowed():
        if prev in ('start', 'punct', 'brace'):
            return True
        if prev == 'word':
            return prev_word in KEYWORDS_BEFORE_REGEX
        return False

    def read_template(j):
        # From just after a backquote (or the } of a ${}) to the closing
        # backquote or the next ${. Returns (text, end, opened_expr).
        k = j
        while k < n:
            c = src[k]
            if c == '\\':
                k += 2
                continue
            if c == '`':
                return src[j:k + 1], k + 1, False
            if c == '$' and k + 1 < n and src[k + 1] == '{':
                return src[j:k + 2], k + 2, True
            k += 1
        raise ValueError('unterminated template literal')

    while i < n:
        c = src[i]
        if c == '\n':
            # Trailing spaces go; the newline stays.
            while out and out[-1] == ' ':
                out.pop()
            out.append('\n')
            line_start = True
            pending_space = False
            i += 1
            continue
        if c in ' \t\r\f\v ﻿':
            if not line_start:
                pending_space = True
            i += 1
            continue
        if c == '/' and i + 1 < n and src[i + 1] == '/':
            # A line comment: up to the newline, which stays.
            j = src.find('\n', i)
            i = n if j < 0 else j
            continue
        if c == '/' and i + 1 < n and src[i + 1] == '*':
            j = src.find('*/', i + 2)
            if j < 0:
                raise ValueError('unterminated comment')
            body = src[i:j + 2]
            nl = body.count('\n')
            if nl:
                while out and out[-1] == ' ':
                    out.pop()
                out.append('\n' * nl)
                line_start = True
                pending_space = False
            else:
                pending_space = True
            i = j + 2
            continue
        if c in '"\'':
            j = i + 1
            while j < n and src[j] != c:
                if src[j] == '\\':
                    j += 1
                elif src[j] == '\n':
                    raise ValueError('newline in a string')
                j += 1
            emit(src[i:j + 1])
            i = j + 1
            prev = 'word'
            prev_word = ''
            continue
        if c == '`':
            text, j, opened = read_template(i + 1)
            emit('`' + text)
            i = j
            if opened:
                tmpl.append(depth)
                depth += 1
                prev = 'punct'
            else:
                prev = 'word'
                prev_word = ''
            continue
        if c == '/' and regex_allowed():
            j = i + 1
            in_class = False
            while j < n:
                d = src[j]
                if d == '\\':
                    j += 2
                    continue
                if d == '\n':
                    raise ValueError('newline in a regular expression')
                if in_class:
                    if d == ']':
                        in_class = False
                elif d == '[':
                    in_class = True
                elif d == '/':
                    break
                j += 1
            j += 1
            while j < n and (src[j].isalnum() or src[j] in '_$'):
                j += 1
            emit(src[i:j])
            i = j
            prev = 'word'
            prev_word = ''
            continue
        if c.isalnum() or c in '_$\\' or ord(c) > 127:
            j = i
            while j < n and (src[j].isalnum() or src[j] in '_$\\' or ord(src[j]) > 127) and src[j] not in ' ﻿':
                j += 1
            # Numbers such as 1.5e+3 and 0x1F: the dot and the sign of an
            # exponent belong to them.
            word = src[i:j]
            if word[0].isdigit():
                while j < n and (src[j].isalnum() or src[j] in '._' or (src[j] in '+-' and src[j - 1] in 'eE' and not word.lower().startswith('0x'))):
                    j += 1
                word = src[i:j]
            emit(word)
            i = j
            prev = 'word'
            prev_word = word
            continue
        if c == '.' and i + 1 < n and src[i + 1].isdigit():
            j = i + 1
            while j < n and (src[j].isalnum() or src[j] in '._' or (src[j] in '+-' and src[j - 1] in 'eE')):
                j += 1
            emit(src[i:j])
            i = j
            prev = 'word'
            prev_word = ''
            continue
        # Punctuators.
        if c == '{':
            depth += 1
            emit(c)
            prev = 'punct'
            i += 1
            continue
        if c == '}':
            if tmpl and tmpl[-1] == depth - 1:
                # The end of a ${ ... }: the template goes on.
                depth -= 1
                tmpl.pop()
                text, j, opened = read_template(i + 1)
                emit('}' + text)
                i = j
                if opened:
                    tmpl.append(depth)
                    depth += 1
                    prev = 'punct'
                else:
                    prev = 'word'
                    prev_word = ''
                continue
            depth -= 1
            emit(c)
            prev = 'brace'
            i += 1
            continue
        if c in ')]':
            emit(c)
            prev = 'close'
            i += 1
            continue
        # Keep operators that would fuse apart: a + +b, a - -b.
        if c in '+-' and out and out[-1] == c and (pending_space or (out and out[-1] == ' ')):
            out.append(' ')
        emit(c)
        prev = 'punct'
        i += 1
    if tmpl:
        raise ValueError('unterminated template expression')
    while out and out[-1] == ' ':
        out.pop()
    return ''.join(out)


def main():
    for path in sys.argv[1:]:
        with open(path, encoding='utf-8') as f:
            src = f.read()
        try:
            res = strip(src)
        except ValueError as e:
            print(f'strip_js: {path}: {e}; left as it is', file=sys.stderr)
            continue
        if res.count('\n') != src.count('\n'):
            print(f'strip_js: {path}: lines changed; left as it is', file=sys.stderr)
            continue
        with open(path, 'w', encoding='utf-8') as f:
            f.write(res)


if __name__ == '__main__':
    main()
