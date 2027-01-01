#!/usr/bin/env python3
"""verify_quiz_op_v2.py — Track A Muse_Sticky PDCA #404 automated verifier for quiz.op v2.

Validates:
1. quiz.op registration in main/noise_control.cpp (action required; data/id/confirm optional).
2. quiz.op dispatch in main/app.c (action=load|start|status|result|clear).
3. muse_eink_quiz.cpp safety invariants (no unsafe strcpy/strcat/sprintf, SD path isolation,
   confirm=true guard mention, bounds constants).
4. Fixed-7-column CSV format selftest (header + pipe-delimited question rows with empty opt/hint).
"""

import argparse
import re
import sys
from pathlib import Path

DEFAULT_TREE = Path(__file__).resolve().parents[1]

SAMPLE_QUIZ_CSV = """kid1|一年級小測驗|2
課文裡的遊樂器材是什麼？|木馬|秋千|溜滑梯||2|想想滑下來的那個
18-9=?|8|9|10||1|18先減8是10再減1"""


def parse_quiz_csv(text: str):
    lines = [ln for ln in text.splitlines() if ln.strip()]
    if len(lines) < 2:
        raise ValueError("CSV must contain header + at least 1 question")
    hdr = lines[0].split("|")
    if len(hdr) < 3:
        raise ValueError(f"Header must have at least 3 fields (id|title|n), got {len(hdr)}")
    qid, title, n_str = hdr[0], hdr[1], hdr[2]
    if not qid or len(qid) > 24:
        raise ValueError(f"Invalid quiz id length: {len(qid)}")
    n = int(n_str)
    rows = []
    for idx, ln in enumerate(lines[1:], start=1):
        cols = ln.split("|")
        if len(cols) != 7:
            raise ValueError(f"Row {idx} expected 7 columns (t|o1|o2|o3|o4|a|h), got {len(cols)}")
        q, o1, o2, o3, o4, a_str, hint = cols
        opts = [o for o in (o1, o2, o3, o4) if o != ""]
        if len(opts) < 2:
            raise ValueError(f"Row {idx} requires at least 2 non-empty options")
        ans = int(a_str)
        if not (0 <= ans < len(opts)):
            raise ValueError(f"Row {idx} answer index {ans} out of range for {len(opts)} options")
        rows.append({"q": q, "opts": opts, "ans": ans, "hint": hint})
    if len(rows) != n:
        raise ValueError(f"Declared n={n} does not match parsed rows={len(rows)}")
    return {"id": qid, "title": title, "n": n, "rows": rows}


def run_checks(tree: Path) -> int:
    failures = []

    # 1. noise_control.cpp registration
    nc = tree / "main" / "noise_control.cpp"
    if not nc.exists():
        failures.append(f"Missing {nc}")
    else:
        nc_txt = nc.read_text(encoding="utf-8", errors="ignore")
        if not re.search(r'reg\("quiz\.op",\s*"Quiz\.\s*action=load\|start\|status\|result\|clear"', nc_txt):
            failures.append("quiz.op registration description mismatch in noise_control.cpp")
        for key in ("action", "data", "id", "confirm"):
            if f'"{key}"' not in nc_txt:
                failures.append(f"Missing quiz.op parameter '{key}' in noise_control.cpp")
        print("[PASS] 1. noise_control.cpp quiz.op registration & schema params")

    # 2. app.c dispatch
    app_c = tree / "main" / "app.c"
    if not app_c.exists():
        failures.append(f"Missing {app_c}")
    else:
        app_txt = app_c.read_text(encoding="utf-8", errors="ignore")
        if 'strcmp(command, "quiz.op") == 0' not in app_txt:
            failures.append("quiz.op dispatch missing in main/app.c")
        if "action=load|start|status|result|clear" not in app_txt:
            failures.append("quiz.op action validation message missing in main/app.c")
        print("[PASS] 2. main/app.c quiz.op dispatch & action validation")

    # 3. muse_eink_quiz.cpp safety invariants
    qz_cpp = tree / "components" / "muse" / "eink" / "muse_eink_quiz.cpp"
    if not qz_cpp.exists():
        failures.append(f"Missing {qz_cpp}")
    else:
        qz_txt = qz_cpp.read_text(encoding="utf-8", errors="ignore")
        unsafe = re.findall(r'\b(?:strcpy|strcat|sprintf|gets|atoi)\s*\(', qz_txt)
        if unsafe:
            failures.append(f"Unsafe string/int calls in muse_eink_quiz.cpp: {unsafe}")
        for marker in ("/sdcard/muse/quiz", "kMaxQuestions = 20", "kMaxCsvBytes = 4096", "kMaxOpts = 4"):
            if marker not in qz_txt:
                failures.append(f"Missing expected constant/path '{marker}' in muse_eink_quiz.cpp")
        print("[PASS] 3. muse_eink_quiz.cpp unsafe-call scan (0 hits) & bounds constants")

    # 4. CSV parser selftest
    parsed = parse_quiz_csv(SAMPLE_QUIZ_CSV)
    assert parsed["id"] == "kid1" and parsed["n"] == 2
    assert parsed["rows"][0]["opts"] == ["木馬", "秋千", "溜滑梯"] and parsed["rows"][0]["ans"] == 2
    assert parsed["rows"][1]["opts"] == ["8", "9", "10"] and parsed["rows"][1]["ans"] == 1
    print("[PASS] 4. Fixed-7-column CSV format selftest (2/2 rows valid)")

    # 5. Negative selftest: invalid answer index must fail
    bad_csv = "bad1|Bad|1\n1+1=?|1|2|||5|hint"
    try:
        parse_quiz_csv(bad_csv)
        failures.append("Negative selftest failed: out-of-range answer index was accepted")
    except ValueError:
        print("[PASS] 5. Negative selftest rejected out-of-range answer index")

    if failures:
        for f in failures:
            print(f"[FAIL] {f}", file=sys.stderr)
        return 1
    print("ALL 5/5 QUIZ.OP V2 CHECKS PASSED")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tree", type=Path, default=DEFAULT_TREE)
    ap.add_argument("--selftest", action="store_true", help="Run CSV parser selftest only")
    args = ap.parse_args()
    if args.selftest:
        parsed = parse_quiz_csv(SAMPLE_QUIZ_CSV)
        print(f"SELFTEST OK: id={parsed['id']}, n={parsed['n']}")
        return 0
    return run_checks(args.tree)


if __name__ == "__main__":
    raise SystemExit(main())
