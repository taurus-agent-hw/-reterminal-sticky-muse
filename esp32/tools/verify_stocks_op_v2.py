#!/usr/bin/env python3
"""verify_stocks_op_v2.py — Acceptance test harness for Sticky stocks.op v2.9.103+.

Usage:
  python3 verify_stocks_op_v2.py --selftest
"""
import argparse
import sys
from typing import Any, Callable, Dict, List


class MockStocksDevice:
    """In-memory mirror of muse_eink_stocks.cpp v3.0.19 contract (13-column positional rows)."""

    COLS = ["id", "s", "n", "tab", "order", "visible", "note", "p", "d", "pct", "cur", "v", "src"]

    def __init__(self) -> None:
        self.items: List[Dict[str, Any]] = []
        self.next_id = 1
        self.tabs = ["大盤指數", "台股權值", "美股重點"]
        self.page = 0

    @staticmethod
    def _to_row(it: Dict[str, Any]) -> List[Any]:
        return [
            it["id"], it["s"], it["n"], it["tab"], it["order"], it["visible"], it["note"],
            0.0, 0.0, 0.0, "", False, "yahoo",
        ]

    def call(self, params: Dict[str, Any]) -> Dict[str, Any]:
        action = params.get("action")
        if action == "ls":
            ftab = params.get("tab", params.get("page"))
            if ftab is not None:
                if not isinstance(ftab, int) or ftab < 0 or ftab > 2:
                    return {"ok": False, "error": "invalid_param"}
                rows = [self._to_row(it) for it in self.items if it["tab"] == ftab]
                return {
                    "ok": True, "page": ftab, "tab": ftab, "count": len(self.items),
                    "tab_count": len(rows), "tabs": list(self.tabs), "c": list(self.COLS), "r": rows,
                }
            return {
                "ok": True, "page": self.page, "count": len(self.items),
                "tabs": list(self.tabs), "c": list(self.COLS),
                "r": [self._to_row(it) for it in self.items],
            }
        if action != "patch":
            return {"ok": False, "error": "invalid_param"}
        op = params.get("op")
        if op == "tab":
            pg = params.get("tab", params.get("page", params.get("id")))
            if not isinstance(pg, int) or pg < 0 or pg > 2:
                return {"ok": False, "error": "invalid_param"}
            lbl = params.get("label") or params.get("name") or params.get("n")
            if not isinstance(lbl, str) or not lbl:
                return {"ok": False, "error": "missing_param"}
            self.tabs[pg] = lbl
            return {"ok": True, "page": pg, "label": lbl}
        if op == "add":
            if len(self.items) >= 20:
                return {"ok": False, "error": "limit_reached"}
            tab = params.get("tab", params.get("page", 0))
            if not isinstance(tab, int) or tab < 0 or tab > 2:
                return {"ok": False, "error": "invalid_param"}
            it = {
                "id": self.next_id,
                "s": params["s"],
                "n": params.get("n", params["s"]),
                "tab": tab,
                "order": params.get("order", len(self.items) * 10),
                "visible": params.get("visible", True),
                "note": params.get("note", params.get("label", "")),
            }
            self.next_id += 1
            self.items.append(it)
            return {"ok": True, **it}
        if op == "replace":
            if isinstance(params.get("items"), list):
                self.items = []
                for raw in params["items"][:20]:
                    if not isinstance(raw, dict) or not raw.get("s"):
                        continue
                    it = {
                        "id": raw.get("id", self.next_id),
                        "s": raw["s"],
                        "n": raw.get("n", raw["s"]),
                        "tab": raw.get("tab", 0),
                        "order": raw.get("order", len(self.items) * 10),
                        "visible": raw.get("visible", True),
                        "note": raw.get("note", ""),
                    }
                    if it["id"] >= self.next_id:
                        self.next_id = it["id"] + 1
                    self.items.append(it)
                return {"ok": True, "count": len(self.items)}
            rid = params.get("id")
            if not isinstance(rid, int) or rid < 1:
                return {"ok": False, "error": "missing_param"}
            target = next((x for x in self.items if x["id"] == rid), None)
            if not target:
                return {"ok": False, "error": "not_found"}
            ntab = params.get("tab", params.get("page"))
            if ntab is not None and (not isinstance(ntab, int) or ntab < 0 or ntab > 2):
                return {"ok": False, "error": "invalid_param"}
            if ntab is not None:
                target["tab"] = ntab
            if "s" in params and params["s"]:
                target["s"] = params["s"]
            if "n" in params and params["n"]:
                target["n"] = params["n"]
            if "note" in params:
                target["note"] = params["note"]
            return {"ok": True, **target}
        if op == "remove":
            rid = params.get("id")
            rsym = params.get("s", params.get("symbol"))
            for i, it in enumerate(self.items):
                if rid is not None and it["id"] == rid:
                    rem = self.items.pop(i)
                    return {"ok": True, "removed_id": rem["id"], "removed_s": rem["s"], "count": len(self.items)}
            if rsym:
                for i, it in enumerate(self.items):
                    if it["s"] == rsym:
                        rem = self.items.pop(i)
                        return {"ok": True, "removed_id": rem["id"], "removed_s": rem["s"], "count": len(self.items)}
            return {"ok": False, "error": "not_found"}
        if op == "clear":
            tab = params.get("tab")
            if tab is not None:
                if not isinstance(tab, int) or tab < 0 or tab > 2:
                    return {"ok": False, "error": "invalid_param"}
                before = len(self.items)
                self.items = [it for it in self.items if it["tab"] != tab]
                return {"ok": True, "tab": tab, "removed": before - len(self.items), "count": len(self.items)}
            if not params.get("confirm"):
                return {"ok": False, "error": "invalid_param"}
            removed = len(self.items)
            self.items.clear()
            return {"ok": True, "removed": removed, "count": 0}
        return {"ok": False, "error": "invalid_param"}


def run_acceptance(call: Callable[[Dict[str, Any]], Dict[str, Any]]) -> None:
    # 1. Add tab=1 and tab=2 with note, order, visible
    r1 = call({"action": "patch", "op": "add", "s": "2330.TW", "tab": 1, "note": "Muse競賽觀察", "order": 5, "visible": True})
    assert r1["ok"] and r1["tab"] == 1 and r1["note"] == "Muse競賽觀察" and r1["order"] == 5, r1
    r2 = call({"action": "patch", "op": "add", "s": "SPY", "tab": 2, "label": "US ETF", "visible": False})
    assert r2["ok"] and r2["tab"] == 2 and r2["note"] == "US ETF" and r2["visible"] is False, r2

    # 2. Out-of-range tab must fail instead of defaulting to 0
    r_bad = call({"action": "patch", "op": "add", "s": "0050.TW", "tab": 9})
    assert not r_bad["ok"] and r_bad["error"] == "invalid_param", r_bad

    # 3. ls tab=1 filters strictly and returns 13-element positional rows
    ls1 = call({"action": "ls", "tab": 1})
    assert ls1["ok"] and ls1["page"] == 1 and ls1["tab"] == 1 and ls1["tab_count"] == 1, ls1
    assert ls1["c"] == MockStocksDevice.COLS and len(ls1["r"][0]) == 13, ls1
    row0 = dict(zip(ls1["c"], ls1["r"][0]))
    assert row0["s"] == "2330.TW" and row0["note"] == "Muse競賽觀察", row0

    # 4. op=tab accepts 'tab' param; invalid replace does not mutate state
    rtab = call({"action": "patch", "op": "tab", "tab": 1, "label": "核心台股"})
    assert rtab["ok"] and rtab["label"] == "核心台股", rtab
    rrep_bad = call({"action": "patch", "op": "replace", "id": r1["id"], "s": "2317.TW", "tab": 9})
    assert not rrep_bad["ok"] and rrep_bad["error"] == "invalid_param", rrep_bad
    assert dict(zip(ls1["c"], call({"action": "ls", "tab": 1})["r"][0]))["s"] == "2330.TW"

    # 5. remove updates count accurately; clear(tab=None, confirm=True) clears all
    rm = call({"action": "patch", "op": "remove", "id": r1["id"]})
    assert rm["ok"] and rm["removed_id"] == r1["id"] and rm["count"] == 1, rm
    cl = call({"action": "patch", "op": "clear", "tab": None, "confirm": True})
    assert cl["ok"] and cl["removed"] == 1 and cl["count"] == 0, cl
    print("STOCKS_OP_V2_ACCEPTANCE_PASS (5/5)")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--selftest", action="store_true", help="Run acceptance assertions against local mock mirror")
    args = ap.parse_args()
    if args.selftest:
        run_acceptance(MockStocksDevice().call)
        return 0
    ap.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
