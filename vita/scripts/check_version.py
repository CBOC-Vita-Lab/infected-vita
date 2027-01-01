#!/usr/bin/env python3
"""One version everywhere: the first CHANGELOG heading, VITA_VERSION, the documents and what was built.

    check_version.py [--root DIR] [--docs error|warn] [--vpk FILE] [--sfo FILE] [--kit-json FILE] [--print]

Version X.Y.Z of the changelog is VITA_VERSION "0X.YZ" (2.2 -> 02.20, 2.1.1 -> 02.11). The VPK's and the kit's param.sfo (APP_VER)
and kit.json / target.json (game.version) must say the same. Documents: the first "Version N" of INSTALL.md, START-HERE.txt and
KNOWN-ISSUES.md, and every infected-aot-vN.vpk name in them and in README.md. --docs warn reports these without failing (work branches;
pull requests and releases use error). --print writes only the changelog's version.
"""
import argparse, json, os, re, struct, sys, zipfile


def changelog_version(text):
    for line in text.splitlines():
        if line.startswith('## '):
            m = re.match(r"## +Version +(\d+(?:\.\d+){1,2})\b", line)
            if not m:
                raise ValueError('the first CHANGELOG heading is not "## Version X.Y ...": %r' % line)
            return m.group(1)
    raise ValueError('CHANGELOG.md has no "## " heading')


def vita_version(version):
    parts = [int(x) for x in version.split('.')] + [0]
    major, minor, patch = parts[:3]
    if major > 99 or minor > 9 or patch > 9:
        raise ValueError('version %s does not fit ##.##' % version)
    return '%02d.%d%d' % (major, minor, patch)


def sfo_value(data, key):
    magic, _, keys, values, count = struct.unpack_from('<4sIIII', data, 0)
    if magic != b'\0PSF':
        raise ValueError('not a param.sfo')
    for i in range(count):
        koff, _fmt, length, _max, voff = struct.unpack_from('<HHIII', data, 20 + 16 * i)
        name = data[keys + koff:data.index(b'\0', keys + koff)].decode()
        if name == key:
            return data[values + voff:values + voff + length].rstrip(b'\0').decode()
    raise ValueError('param.sfo has no %s' % key)


def doc_problems(root, version):
    out = []
    for name in ('INSTALL.md', 'START-HERE.txt', 'KNOWN-ISSUES.md', 'README.md'):
        path = os.path.join(root, name)
        if not os.path.isfile(path):
            out.append('%s is missing' % name)
            continue
        with open(path, encoding='utf-8') as f:
            text = f.read()
        if name != 'README.md':
            m = re.search(r"\bVersion\s+(\d+(?:\.\d+)+)", text)
            if m and m.group(1) != version:
                out.append('%s says Version %s' % (name, m.group(1)))
        for v in sorted(set(re.findall(r"infected-aot-v(\d+(?:\.\d+)+)\.vpk", text))):
            # README may still name an older release's file in its history
            if v != version and name != 'README.md':
                out.append('%s names infected-aot-v%s.vpk' % (name, v))
        if name == 'README.md' and 'infected-aot-v%s.vpk' % version not in text:
            out.append('README.md does not name infected-aot-v%s.vpk' % version)
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--root', default=os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
    ap.add_argument('--docs', choices=('error', 'warn'), default='error')
    ap.add_argument('--vpk')
    ap.add_argument('--sfo')
    ap.add_argument('--kit-json')
    ap.add_argument('--print', action='store_true', dest='print_only')
    a = ap.parse_args()

    def read(rel):
        with open(os.path.join(a.root, rel), encoding='utf-8') as f:
            return f.read()

    version = changelog_version(read('CHANGELOG.md'))
    if a.print_only:
        print(version)
        return 0
    want = vita_version(version)
    errors = []
    m = re.search(r'set\(VITA_VERSION "([^"]*)"', read('vita/app/CMakeLists.txt'))
    if not m or m.group(1) != want:
        errors.append('vita/app/CMakeLists.txt has VITA_VERSION %s, the changelog (%s) means %s' % (m.group(1) if m else 'nowhere', version, want))
    sfos = []
    if a.vpk:
        with zipfile.ZipFile(a.vpk) as z:
            sfos.append(('the VPK', z.read('sce_sys/param.sfo')))
    if a.sfo:
        with open(a.sfo, 'rb') as f:
            sfos.append((a.sfo, f.read()))
    for what, data in sfos:
        got = sfo_value(data, 'APP_VER')
        if got != want:
            errors.append('%s has APP_VER %s, expected %s' % (what, got, want))
    if a.kit_json:
        with open(a.kit_json, encoding='utf-8') as f:
            got = json.load(f).get('game', {}).get('version')
        if got != want:
            errors.append('%s has game.version %s, expected %s' % (os.path.basename(a.kit_json), got, want))
    docs = doc_problems(a.root, version)
    for d in docs:
        print('::%s title=Version in the documents::%s (the changelog says %s)' % (a.docs.replace('warn', 'warning'), d, version))
    for e in errors:
        print('::error title=Version::%s' % e)
    if errors or (docs and a.docs == 'error'):
        return 1
    print('version %s (%s): ok%s' % (version, want, ' except %d notes on the documents' % len(docs) if docs else ''))
    return 0


def selftest():
    assert changelog_version('x\n## Version 2.2 — y (z)\n## Version 2.1') == '2.2'
    assert changelog_version('## Version 2.2 — (unreleased)') == '2.2'
    assert (vita_version('2.2'), vita_version('2.1.1'), vita_version('2.0')) == ('02.20', '02.11', '02.00')
    keys, val = b'APP_VER\0', b'02.20\0\0\0'
    sfo = struct.pack('<4sIIII', b'\0PSF', 0x101, 36, 44, 1) + struct.pack('<HHIII', 0, 0x204, 6, 8, 0) + keys + val
    assert sfo_value(sfo, 'APP_VER') == '02.20'
    print('check_version: selftest ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--selftest']:
        selftest()
    else:
        sys.exit(main())
