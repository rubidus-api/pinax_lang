#!/usr/bin/env python3
"""move-or-else.py - rewrites `or_else` without `to` for Pinax 0.43.0.

  python3 docs/tools/move-or-else.py [--embedded] FILE...     rewrite the files in place

Before 0.43.0 the body of `or_else` without `to` began with the failure code on the stack. Now it begins
with nothing, and it takes nothing from below where it began. So:

  or_else drop BODY end   ->  or_else BODY end            (the code was let go at once)
  or_else BODY end        ->  or_else to e e BODY end     (the code was used: it is put back first)

The second form keeps the meaning exactly; where the body only let the code go later, shorten it by hand.
A file that already has a local `e` where the rewrite lands is refused at load: rename it there. `--embedded`
reads Pinax inside C string literals: a quote is \\", a newline is \\n, and the seam of two literals is white
space. Remarks and strings are left alone, and every newline stays where it was.
"""
import re
import sys


class Tok:
    __slots__ = ("kind", "text")

    def __init__(self, kind, text):
        self.kind, self.text = kind, text

    def __repr__(self):
        return "%s:%r" % (self.kind, self.text)


def lex(text, embedded):
    """Lossless: the tokens joined give the text back. Kinds: ws, rem, str, chr, w (a word, a path,
    a number), p (one punctuation byte), dot (a lone period)."""
    out = []
    i, n = 0, len(text)
    nl = r"(?:\\n|\n)" if embedded else r"\n"
    ws_re = re.compile(r"(?:[ \t\r\n]|\\n|\"[ \t\r\n]*\")+" if embedded else r"[ \t\r\n]+")
    str_re = re.compile(r'\\"(?:[^\\]|\\\\.|\\(?!"))*?\\"' if embedded else r'"(?:[^"\\\n]|\\.)*"')
    chr_re = re.compile(r"'(?:[^'\\]|\\.)'")
    word_re = re.compile(r"(?:[A-Za-z_0-9]|%[sdu])(?:[A-Za-z_0-9.]|%[sdu])*")
    while i < n:
        m = ws_re.match(text, i)
        if m:
            out.append(Tok("ws", m.group()))
            i = m.end()
            continue
        if embedded and text.startswith('\\"', i):
            m = str_re.match(text, i)
            if m:
                out.append(Tok("str", m.group()))
                i = m.end()
                continue
        if not embedded and text[i] == '"':
            m = str_re.match(text, i)
            if m:
                out.append(Tok("str", m.group()))
                i = m.end()
                continue
        if text[i] == "'":
            m = chr_re.match(text, i)
            if m:
                out.append(Tok("chr", m.group()))
                i = m.end()
                continue
        m = word_re.match(text, i)
        if m:
            w = m.group()
            if w == "rem" and (i + 3 >= n or not re.match(r"[A-Za-z_0-9.]", text[i + 3])):
                # a remark runs to the end of the line
                j = i
                while j < n and text[j] != "\n" and not (embedded and text.startswith("\\n", j)):
                    j += 1
                out.append(Tok("rem", text[i:j]))
                i = j
                continue
            # a trailing period that ends a statement is not part of the word
            if w.endswith("."):
                out.append(Tok("w", w[:-1]))
                out.append(Tok("dot", "."))
            else:
                out.append(Tok("w", w))
            i = m.end()
            continue
        if text[i] == "." :
            out.append(Tok("dot", "."))
            i += 1
            continue
        out.append(Tok("p", text[i]))
        i += 1
    assert "".join(t.text for t in out) == text
    return out


def move(text, embedded):
    toks = lex(text, embedded)
    out = []
    k = 0
    changed = 0
    while k < len(toks):
        t = toks[k]
        out.append(t.text)
        if t.kind == "w" and t.text == "or_else":
            j = k + 1
            while j < len(toks) and toks[j].kind == "ws":
                j += 1
            nxt = toks[j] if j < len(toks) else None
            if nxt is not None and nxt.kind == "w" and nxt.text == "to":
                k += 1
                continue
            if nxt is not None and nxt.kind == "w" and nxt.text == "drop":
                # keep the white space before drop (it may hold a line or the seam of two C literals); the
                # word goes, and the plain spaces after it
                out.extend(x.text for x in toks[k + 1:j])
                k = j + 1
                if k < len(toks) and toks[k].kind == "ws" and toks[k].text.strip(" ") == "":
                    k += 1
                changed += 1
                continue
            out.append(" to e e")
            changed += 1
        k += 1
    return "".join(out), changed


def main(argv):
    embedded = "--embedded" in argv
    files = [a for a in argv if not a.startswith("--")]
    if not files:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    total = 0
    for name in files:
        with open(name, encoding="utf-8") as fh:
            text = fh.read()
        new, n = move(text, embedded)
        if n:
            with open(name, "w", encoding="utf-8") as fh:
                fh.write(new)
            print("%s: %d or_else rewritten" % (name, n))
            total += n
    print("move-or-else: %d in all" % total)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
