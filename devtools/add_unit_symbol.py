"""Add known-address symbols to one unit's entry in build/units, keeping the file's formatting.

usage: python devtools/add_unit_symbol.py <source file name> <symbol>=<0xaddress> [...]

custom_exe.py lets new code refer only to names whose address the unit's entry lists. This inserts the given names
into that unit's "symbols" object, next to an existing entry, as a plain text edit."""
import glob, json, re, sys

source, pairs = sys.argv[1], [a.split('=') for a in sys.argv[2:]]
for path in sorted(glob.glob('build/units/*.json')):
    text = open(path, encoding='utf-8', newline='').read()
    at = text.find(source)
    if at < 0: continue
    start = text.index('"symbols"', at); brace = text.index('{', start)
    first = re.compile(r'\s*"').match(text, brace + 1)
    sep = text[brace + 1:first.end() - 1]   # whatever separates entries in this file (newline and indentation)
    end = text.index('}', brace); body = text[brace:end]
    added = ''
    for name, address in pairs:
        if '"%s"' % name in body: print('already there:', name); continue
        added += '%s"%s":"%s",' % (sep, name, address)
    text = text[:brace + 1] + added + text[brace + 1:]
    open(path, 'w', encoding='utf-8', newline='').write(text)
    unit = [u for u in json.loads(text)['units'] if u['source'].endswith(source)][0]   # still parses, and the names are in
    assert all(unit['symbols'].get(n) == a for n, a in pairs)
    print('%s: %d symbols in %s' % (path, len(unit['symbols']), unit['source']))
    break
else:
    sys.exit('no unit for ' + source)
