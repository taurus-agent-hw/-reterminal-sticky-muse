#!/usr/bin/env python3
"""Verify firmware version/MUSE_GIT_COMMIT sync and Sticky build-hygiene gates."""
import argparse
import os
import re
import sys


def read_version_txt(repo_root: str) -> str:
    p = os.path.join(repo_root, "version.txt")
    if not os.path.exists(p):
        return ""
    with open(p, "r", encoding="utf-8") as f:
        return f.read().strip().lstrip("vV")


def check_bin(bin_path: str, expected_ver: str, require_cff: bool = False) -> bool:
    with open(bin_path, "rb") as f:
        data = f.read()
    ok = True
    needle = f"v{expected_ver}".encode("ascii")
    if needle in data:
        print(f"PASS: found {needle.decode()} in {bin_path}")
    else:
        print(f"FAIL: expected {needle.decode()} not found in {bin_path}")
        ok = False
    if require_cff:
        for feat in (b"psaux", b"pshinter"):
            cnt = data.count(feat)
            if cnt >= 1:
                print(f"PASS: found {feat.decode()} ({cnt}) in {bin_path}")
            else:
                print(f"FAIL: missing {feat.decode()} in {bin_path} (P0-1 FreeType CFF regression!)")
                ok = False
    return ok


def check_cmake_logic(repo_root: str) -> bool:
    cmake_path = os.path.join(repo_root, "main", "CMakeLists.txt")
    if not os.path.exists(cmake_path):
        print(f"FAIL: missing {cmake_path}")
        return False
    with open(cmake_path, "r", encoding="utf-8") as f:
        txt = f.read()
    ok = (
        "DEFINED PROJECT_VER" in txt
        and 'string(REGEX REPLACE "^[vV]"' in txt
        and "MUSE_GIT_COMMIT_VAL" in txt
    )
    print(f"{'PASS' if ok else 'FAIL'}: main/CMakeLists.txt PROJECT_VER priority check")
    return ok


def check_sticky_hygiene(repo_root: str) -> bool:
    ok = True
    muse_cmake = os.path.join(repo_root, "components", "muse", "CMakeLists.txt")
    if os.path.exists(muse_cmake):
        with open(muse_cmake, "r", encoding="utf-8") as f:
            txt = f.read()
        for macro in ("FREEINK_FONT_ENABLE_CFF=1", "FREEINK_FONT_ENABLE_AUTOHINT=1"):
            if macro in txt:
                print(f"PASS: {macro} present in components/muse/CMakeLists.txt")
            else:
                print(f"FAIL: {macro} missing in components/muse/CMakeLists.txt")
                ok = False
    yml_path = os.path.join(repo_root, "components", "muse", "idf_component.yml")
    if os.path.exists(yml_path):
        with open(yml_path, "rb") as f:
            head = f.read(3)
        if head == b"\xef\xbb\xbf":
            print("FAIL: UTF-8 BOM detected in components/muse/idf_component.yml")
            ok = False
        else:
            print("PASS: no UTF-8 BOM in components/muse/idf_component.yml")
    return ok


def check_security_gates(repo_root: str) -> bool:
    ok = True
    secret_re = re.compile(r"(AIza[0-9A-Za-z_-]{20,}|sk-[0-9A-Za-z]{20,}|ghp_[0-9A-Za-z]{20,}|-----BEGIN (?:RSA |EC |)PRIVATE KEY-----)")
    unsafe_re = re.compile(r"\b(strcpy|strcat|sprintf|gets|vsprintf|atoi)\s*\(")
    bad_exts = (".orig", ".rej", ".pem", ".key", ".p12", ".pfx")
    junk = []
    secrets = []
    unsafe = []
    for dp, dns, fns in os.walk(repo_root):
        dns[:] = [d for d in dns if d not in ("build", "managed_components", "__pycache__", ".git")]
        for fn in fns:
            if fn.endswith(bad_exts):
                junk.append(os.path.relpath(os.path.join(dp, fn), repo_root))
    for sub in (os.path.join("components", "muse", "eink"), os.path.join("components", "muse", "boards"), "main"):
        base = os.path.join(repo_root, sub)
        if not os.path.isdir(base):
            continue
        for dp, _, fns in os.walk(base):
            for fn in fns:
                if not fn.endswith((".c", ".cpp", ".h", ".hpp")):
                    continue
                fp = os.path.join(dp, fn)
                relp = os.path.relpath(fp, repo_root)
                with open(fp, "r", encoding="utf-8", errors="ignore") as f:
                    for i, line in enumerate(f, 1):
                        if secret_re.search(line):
                            secrets.append(f"{relp}:{i}")
                        if not line.lstrip().startswith(("*", "//", "/*")) and unsafe_re.search(line):
                            unsafe.append(f"{relp}:{i}")
    for label, hits in (("stray/key files", junk), ("hardcoded secrets", secrets), ("unsafe C APIs", unsafe)):
        if hits:
            print(f"FAIL: {label} ({len(hits)}): {', '.join(hits[:5])}")
            ok = False
        else:
            print(f"PASS: 0 {label}")
    return ok


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--repo", default=".")
    ap.add_argument("--bin", default="")
    ap.add_argument("--expected", default="")
    ap.add_argument("--sticky-gates", action="store_true")
    ap.add_argument("--sec-gates", action="store_true")
    args = ap.parse_args()

    expected = (args.expected or read_version_txt(args.repo)).lstrip("vV")
    ok = check_cmake_logic(args.repo)
    if args.sticky_gates:
        ok = check_sticky_hygiene(args.repo) and ok
    if args.sec_gates or args.sticky_gates:
        ok = check_security_gates(args.repo) and ok
    if args.bin:
        ok = check_bin(args.bin, expected, require_cff=args.sticky_gates) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
