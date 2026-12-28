#!/usr/bin/env python3
"""How well the committed profile (vita/app/pgo) and section order (order.ld) match what was just built.

    check_pgo.py --pgo-dir vita/app/pgo --log build.log [--log vitagl/make.log] [--order order.ld --elf infected] [--strict]

GCC says in the build log which unit found no profile (-Wmissing-profile) and which function's profile no longer fits its source
(-Wcoverage-mismatch); both are only counted for units the build compiles with a profile. Without any profile data this says so and
passes. --strict: fail on any of them, or when fewer than half of the functions order.ld names exist in the program.
"""
import argparse, glob, os, re, shutil, subprocess, sys

MISSING = re.compile(r"^(.*?): warning: .*\[-Wmissing-profile\]")
MISMATCH = re.compile(r"^(.*?): warning: (.*?)\[-Wcoverage-mismatch\]")


def scan_log(text):
    missing, mismatch = set(), set()
    for line in text.splitlines():
        m = MISSING.match(line)
        if m:
            missing.add(os.path.basename(m.group(1).split(':')[0]))
        m = MISMATCH.match(line)
        if m:
            mismatch.add('%s: %s' % (os.path.basename(m.group(1).split(':')[0]), m.group(2).strip()))
    return sorted(missing), sorted(mismatch)


def order_symbols(text):
    syms = re.findall(r"\.text\.hot\.([A-Za-z0-9_.$]+) ", text)
    return list(dict.fromkeys(syms))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--pgo-dir', required=True)
    ap.add_argument('--log', action='append', default=[])
    ap.add_argument('--order')
    ap.add_argument('--elf')
    ap.add_argument('--nm', default=shutil.which('arm-vita-eabi-nm') or 'nm')
    ap.add_argument('--strict', action='store_true')
    a = ap.parse_args()
    bad = False
    gcda = glob.glob(os.path.join(a.pgo_dir, '*.gcda'))
    if not gcda:
        print('PGO: no profile in %s: built without (nothing to check)' % os.path.basename(a.pgo_dir.rstrip('/')))
    else:
        text = ''
        for p in a.log:
            with open(p, errors='replace') as f:
                text += f.read() + '\n'
        missing, mismatch = scan_log(text)
        print('PGO: %d profile files; %d units without a profile, %d functions whose profile no longer matches' % (len(gcda), len(missing), len(mismatch)))
        for x in missing:
            print('  no profile: %s' % x)
        for x in mismatch:
            print('  mismatch:   %s' % x)
        if missing or mismatch:
            bad = True
            print('::warning title=PGO profile does not match::%d units without a profile, %d mismatched functions (capture a new profile)' % (len(missing), len(mismatch)))
    order = a.order or os.path.join(a.pgo_dir, 'order.ld')
    if not os.path.isfile(order):
        print('order.ld: none')
    elif a.elf:
        with open(order) as f:
            want = order_symbols(f.read())
        have = {l.split()[-1] for l in subprocess.check_output([a.nm, '--defined-only', a.elf], text=True).splitlines() if l.split()}
        found = sum(s in have for s in want)
        print('order.ld: %d of the %d functions it places are in the program' % (found, len(want)))
        if found * 2 < len(want):
            bad = True
            print('::warning title=order.ld does not match::only %d of %d functions exist (make a new one with gen_order_ld.py)' % (found, len(want)))
    return 1 if bad and a.strict else 0


def selftest():
    log = ("/x/a.cpp: warning: '/p/a.gcda' profile count data file not found [-Wmissing-profile]\n"
           "/x/b.cpp:3:1: warning: source locations for function 'f' have changed [-Wcoverage-mismatch]\n"
           "/x/c.cpp:1:1: warning: unused variable 'q' [-Wunused-variable]\n")
    assert scan_log(log) == (['a.cpp'], ["b.cpp: source locations for function 'f' have changed"])
    assert order_symbols("*(.text.hot.f .text.f)\n*(.text.hot.g .text.g)\n") == ['f', 'g']
    print('check_pgo: selftest ok')


if __name__ == '__main__':
    if sys.argv[1:] == ['--selftest']:
        selftest()
    else:
        sys.exit(main())
