"""Lists an addon's Lua files in load order (its .toc, following <Script file> and
<Include file> in the XML files it lists) for `test_luavm corpus`.

    python tests/luavm_corpus.py <addon folder> [toc name] > list.txt
    build/tests/test_luavm.exe corpus <name> @list.txt
"""
import os
import re
import sys

BS = chr(92)


def find(folder, rel):
    """Case-insensitive path lookup under folder (the game's file system is)."""
    cur = folder
    for part in re.split(r'[/' + re.escape(BS) + ']', rel):
        if not part or part == '.':
            continue
        if part == '..':
            cur = os.path.dirname(cur)
            continue
        try:
            names = os.listdir(cur)
        except OSError:
            return None
        hit = [n for n in names if n.lower() == part.lower()]
        if not hit:
            return None
        cur = os.path.join(cur, hit[0])
    return cur if os.path.isfile(cur) else None


def from_xml(path, out, seen):
    if path in seen:
        return
    seen.add(path)
    text = open(path, encoding='latin1').read()
    text = re.sub(r'<!--.*?-->', '', text, flags=re.S)
    base = os.path.dirname(path)
    for m in re.finditer(r'<(Script|Include)\s[^>]*file\s*=\s*"([^"]+)"', text, flags=re.I):
        f = find(base, m.group(2))
        if not f:
            continue
        if f.lower().endswith('.lua'):
            if f not in seen:
                seen.add(f)
                out.append(f)
        elif f.lower().endswith('.xml'):
            from_xml(f, out, seen)


def main():
    folder = sys.argv[1]
    tocs = [n for n in os.listdir(folder) if n.lower().endswith('.toc')]
    name = os.path.basename(os.path.normpath(folder)).lower()
    tocs.sort(key=lambda n: (n.lower() != name + '.toc', n.lower()))
    if len(sys.argv) > 2:
        tocs = [sys.argv[2]]
    out, seen = [], set()
    for line in open(os.path.join(folder, tocs[0]), encoding='latin1').read().splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        f = find(folder, line)
        if not f:
            continue
        if f.lower().endswith('.lua') and f not in seen:
            seen.add(f)
            out.append(f)
        elif f.lower().endswith('.xml'):
            from_xml(f, out, seen)
    for f in out:
        print(f.replace(BS, '/'))


if __name__ == '__main__':
    main()
