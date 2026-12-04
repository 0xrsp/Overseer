# Bundled scratch Python (multi-acc-ade, cmake/bundle.cmake). The ._pth file makes this interpreter isolated (no
# PYTHON* path variables, no user site, no site-packages folder) but also forces safe_path, so a script couldn't
# import a module sitting next to it. Put back the usual sys.path[0] unless -I / -P was given explicitly.
import os
import sys


def _ade_path0():
    for a in getattr(sys, "orig_argv", [])[1:]:
        if a in ("-c", "-m") or not a.startswith("-"):
            break
        if not a.startswith("--") and ("I" in a[1:] or "P" in a[1:]):
            return None
    argv0 = sys.argv[0] if sys.argv else ""
    if argv0 in ("", "-c"):
        return ""
    if argv0 == "-m":
        return os.getcwd()
    p = os.path.abspath(argv0)
    return p if os.path.isdir(p) or p.lower().endswith((".zip", ".pyz")) else os.path.dirname(p)


_p = _ade_path0()
if _p is not None and (not sys.path or sys.path[0] != _p):
    sys.path.insert(0, _p)
del _p, _ade_path0
