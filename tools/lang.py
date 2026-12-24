#!/usr/bin/env python3
"""The menus' languages: romfs/lang.tsv against the text in the source.

  tools/lang.py           says what's missing, left over or malformed (CI runs it)
  tools/lang.py update    adds the new texts (their translations empty), takes
                          the ones nothing shows any more out, and sorts

Text to translate is T("...") in the app's and the overlay's source
(OC_TEXT("...") where T() gets it later), and tr("...") and the page's own
text in the WebUI's. romfs/lang.tsv has a line for
each: the parts that show it (a: the app, o: the overlay, w: the WebUI), the
English, then each language. {0}, {1} are filled in, \\n is a line break. To
add a language: a column here, and its name in src/core/lang.cpp.
"""
import glob
import html.parser
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TSV = os.path.join(ROOT, "romfs/lang.tsv")
PARTS = {
    "a": ["src/ui/*.cpp", "src/ui/*.hpp", "src/core/*.cpp", "src/switch/*.cpp", "src/platform/*.cpp", "src/server/*.cpp"],
    "o": ["overlay/source/*.cpp", "overlay/source/*.hpp"],
    "w": ["data/webui.html"],
}
STRINGS = r'\(\s*((?:"(?:[^"\\\n]|\\.)*"\s*)+)'
CALL = re.compile(r'(?<![A-Za-z0-9_])(?:T|OC_TEXT)' + STRINGS)
WEB_CALL = re.compile(r'(?<![A-Za-z0-9_])tr' + STRINGS)
CORE_TEXT = re.compile(r'(?<![A-Za-z0-9_])OC_TEXT' + STRINGS)   # the server hands it to the WebUI
LITERAL = re.compile(r'"((?:[^"\\\n]|\\.)*)"')


class Page(html.parser.HTMLParser):
    """The text and the tooltips the WebUI's page has before its script runs."""

    def __init__(self, page):
        super().__init__()
        self.texts = []
        self.feed(page[page.index("<body"):page.index("<script")])

    def handle_starttag(self, tag, attrs):
        self.texts += [v for k, v in attrs if k in ("title", "placeholder", "aria-label")]

    def handle_data(self, data):
        if re.search("[A-Za-z]{2}", data):
            self.texts.append(data.strip())


def decode(literal):
    """What a C++ or JavaScript string literal says."""
    out = bytearray()
    i = 0
    simple = {"n": "\n", "t": "\t", '"': '"', "'": "'", "\\": "\\", "/": "/"}
    while i < len(literal):
        if literal[i] != "\\":
            out += literal[i].encode()
            i += 1
            continue
        c = literal[i + 1]
        if c == "x":
            out.append(int(literal[i + 2:i + 4], 16))
            i += 4
        elif c == "u":
            out += chr(int(literal[i + 2:i + 6], 16)).encode()
            i += 6
        else:
            out += simple[c].encode()
            i += 2
    return out.decode()


def used():
    """Every text in the source: {English: parts}."""
    texts = {}
    for path in glob.glob(os.path.join(ROOT, "src/core/*.cpp")):
        with open(path, encoding="utf-8") as f:
            for m in CORE_TEXT.findall(f.read()):
                texts.setdefault("".join(decode(x) for x in LITERAL.findall(m)), set()).add("w")
    for part, globs in PARTS.items():
        for pattern in globs:
            for path in sorted(glob.glob(os.path.join(ROOT, pattern))):
                with open(path, encoding="utf-8") as f:
                    src = f.read()
                call = WEB_CALL if part == "w" else CALL
                found = ["".join(decode(x) for x in LITERAL.findall(m)) for m in call.findall(src)]
                if part == "w":
                    found += Page(src).texts
                for text in found:
                    texts.setdefault(text, set()).add(part)
    return texts


def cell(text):
    return text.replace("\\", "\\\\").replace("\n", "\\n").replace("\t", " ")


def uncell(text):
    return re.sub(r"\\(.)", lambda m: "\n" if m.group(1) == "n" else m.group(1), text)


def read():
    with open(TSV, encoding="utf-8") as f:
        lines = f.read().split("\n")
    head = lines[0].split("\t")
    rows = {}
    for line in lines[1:]:
        if line:
            cells = line.split("\t") + [""] * len(head)
            rows[uncell(cells[1])] = [cells[0]] + [uncell(c) for c in cells[2:len(head)]]
    return head[2:], rows


def main():
    texts = used()
    languages, rows = read()
    if sys.argv[1:] == ["update"]:
        with open(TSV, "w", encoding="utf-8", newline="\n") as f:
            f.write("\t".join(["", "en"] + languages) + "\n")
            for text in sorted(texts, key=lambda t: ("".join(sorted(texts[t])), t.lower(), t)):
                old = rows.get(text, [""] + [""] * len(languages))
                f.write("\t".join(["".join(sorted(texts[text]))] + [cell(c) for c in [text] + old[1:]]) + "\n")
        languages, rows = read()
    bad = 0

    def say(what, text):
        nonlocal bad
        bad += 1
        if bad <= 40:
            print(f"{what}: {cell(text)}")

    for text, parts in texts.items():
        if text not in rows:
            say("not in romfs/lang.tsv", text)
            continue
        row = rows[text]
        if set(row[0]) != parts:
            say(f"its parts are {''.join(sorted(parts))}, not {row[0]}", text)
        for language, to in zip(languages, row[1:]):
            if not to:
                say(f"not in {language} yet", text)
            elif sorted(set(re.findall(r"\{\d\}", text))) != sorted(set(re.findall(r"\{\d\}", to))):
                say(f"other blanks in {language}", text)
            elif "w" in parts and re.search(r'[<>&"\\\n]', re.sub(r"&[a-z]+;", "", to)) and not re.search(r'[<>&"\\]', text):
                say(f"HTML would break in {language}", text)
            elif (text[:1] == " ") != (to[:1] == " ") or (text[-1:] == " ") != (to[-1:] == " "):
                say(f"other spaces around it in {language}", text)
    for text in rows:
        if text not in texts:
            say("nothing shows it any more", text)
    print(f"{len(texts)} texts in {len(languages) + 1} languages, {bad} to fix")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
