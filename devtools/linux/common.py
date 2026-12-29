"""Shared by the Linux cross-builds: clang-cl and lld-link against an `xwin splat` folder (XWIN_DIR; default: cargo-xwin's cache)."""
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
XW = os.environ.get('XWIN_DIR', os.path.expanduser('~/.cache/cargo-xwin/xwin'))
JOBS = int(os.environ.get('JOBS', '4'))   # few cores at low priority, so the desktop stays usable
INC = [a for i in ('crt/include', 'sdk/include/ucrt', 'sdk/include/um', 'sdk/include/shared', 'sdk/include/winrt') for a in ('/imsvc', f'{XW}/{i}')]
LIBPATHS = [f'/libpath:{XW}/{l}/x86_64' for l in ('crt/lib', 'sdk/lib/um', 'sdk/lib/ucrt')]
CL = ['clang-cl', '--target=x86_64-pc-windows-msvc', '/nologo', '/c', '/std:c++17', '/O2', '/MT', '/EHsc', '/w', '/D_CRT_SECURE_NO_WARNINGS',
      '/clang:-ftrivial-auto-var-init=zero']   # needed: for a local `D3D11_..._DESC s = {}` Clang clears only a union's first member, MSVC all of it (a default array view then began at slice 4 of 4)

def run(cmd):
    p = subprocess.run(['nice', '-n', '15', *cmd], capture_output=True, text=True)
    return p.returncode, cmd, p.stdout + p.stderr

def batch(cmds, what):
    with ThreadPoolExecutor(JOBS) as ex: res = list(ex.map(run, cmds))
    bad = [r for r in res if r[0]]
    print(f'{what}: {len(res) - len(bad)}/{len(res)} ok', flush=True)
    for _, c, o in bad[:8]: print('FAILED', c[-1], '\n' + ('\n'.join([l[:260] for l in o.splitlines() if 'error' in l][:15]) or o[-1500:]))
    if bad: sys.exit(1)

_one = ROOT + '/rhi/rt/one_query.ps1'   # the shaders whose rays share a query, where the tree has that list
ONE_QUERY = re.search(r"-match '([^']+)'", open(_one).read())[1] if os.path.exists(_one) else None
def dxc(src, entry, var, out, profile, defs=()):
    if ONE_QUERY and not os.environ.get('NO_ONE_QUERY') and re.match(ONE_QUERY, os.path.basename(out)): defs = [*defs, '-D', 'RT_ONE_QUERY']
    return ['dxc', '-nologo', '-T', profile, '-E', entry, '-O3', *defs, '-Vn', var, '-Fh', out, src]
