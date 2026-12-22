#!/usr/bin/env python3
"""
Offline compiler for Sticky Taurus IME v2 (McBopomofo-derived Phrase + Bigram + Tone-less Dictionary).
Reads BPMFBase.txt, BPMFMappings.txt, and phrase.occ from McBopomofo Source/Data
and produces a compact, PSRAM-friendly binary `taurus_ime_v2.bin` (< 1.50 MB).
"""

import math
import struct
import sys
from collections import defaultdict
from pathlib import Path

MAGIC = b"TME2"
VERSION = 2

# Daqian (大千) layout mapping from Bopomofo character -> ASCII key
BOPOMOFO_TO_DAQIAN = {
    "ㄅ": "1", "ㄆ": "q", "ㄇ": "a", "ㄈ": "z",
    "ㄉ": "2", "ㄊ": "w", "ㄋ": "s", "ㄌ": "x",
    "ㄍ": "e", "ㄎ": "d", "ㄏ": "c",
    "ㄐ": "r", "ㄑ": "f", "ㄒ": "v",
    "ㄓ": "5", "ㄔ": "t", "ㄕ": "g", "ㄖ": "b",
    "ㄗ": "y", "ㄘ": "h", "ㄙ": "n",
    "ㄧ": "u", "ㄨ": "j", "ㄩ": "m",
    "ㄚ": "8", "ㄛ": "i", "ㄜ": "k", "ㄝ": ",",
    "ㄞ": "9", "ㄟ": "o", "ㄠ": "l", "ㄡ": ".",
    "ㄢ": "0", "ㄣ": "p", "ㄤ": ";", "ㄥ": "/",
    "ㄦ": "-",
}

TONE_MAP = {
    "": 1,
    "ˉ": 1,
    "ˊ": 2,
    "ˇ": 3,
    "ˋ": 4,
    "˙": 5,
}

INITIALS = "ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ"


def parse_bopomofo_syllable(syl: str):
    """Return (toneless_bpmf, daqian_toneless, tone_1_to_5, init_id) or None."""
    if not syl:
        return None
    tone = 1
    core = syl
    if core[-1] in TONE_MAP:
        tone = TONE_MAP[core[-1]]
        core = core[:-1]
    elif core[0] == "˙":
        tone = 5
        core = core[1:]
    if not core:
        return None
    daqian = []
    for ch in core:
        d = BOPOMOFO_TO_DAQIAN.get(ch)
        if not d:
            return None
        daqian.append(d)
    init_id = 0
    idx = INITIALS.find(core[0])
    if idx >= 0:
        init_id = idx + 1  # 1..21
    return core, "".join(daqian), tone, init_id


def main():
    if len(sys.argv) < 3:
        print("Usage: build_taurus_ime_v2.py <mcbopomofo_data_dir> <out_bin_path>")
        sys.exit(1)

    data_dir = Path(sys.argv[1])
    out_path = Path(sys.argv[2])

    # 1. Load phrase.occ frequencies
    occ = {}
    occ_path = data_dir / "phrase.occ"
    with occ_path.open("r", encoding="utf-8") as f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            parts = line.rsplit(" ", 1)
            if len(parts) == 2:
                w, c = parts
                try:
                    occ[w] = max(occ.get(w, 0), int(c))
                except ValueError:
                    pass

    # Curated conversational/AI/Sticky high-priority boosts
    curated_boost = {
        "再": 80000, "在": 90000, "的": 300000, "得": 70000, "地": 65000,
        "等一下": 120000, "一下": 150000, "馬上": 90000, "現在": 150000,
        "幫我": 120000, "請問": 100000, "謝謝": 120000, "好的": 120000,
        "沒問題": 100000, "可以": 180000, "需要": 140000, "今天": 150000,
        "明天": 120000, "昨天": 100000, "天氣": 100000, "時間": 140000,
        "行事曆": 90000, "提醒": 95000, "待辦": 80000, "筆記": 85000,
        "更新": 90000, "設定": 95000, "測試": 90000, "編譯": 80000,
        "鍵盤": 90000, "輸入法": 85000, "詞庫": 80000, "螢幕": 85000,
        "電池": 80000, "充電": 80000, "連線": 85000, "訊息": 90000,
        "回覆": 90000, "搜尋": 85000, "推薦": 90000, "統計": 85000,
        "條件": 85000, "提交": 80000, "確認": 100000, "取消": 95000,
        "我們": 160000, "你們": 100000, "他們": 120000, "什麼": 160000,
        "為什麼": 110000, "怎麼": 140000, "這樣": 130000, "那樣": 90000,
        "這個": 150000, "那個": 120000, "這裡": 110000, "那裡": 90000,
        "然後": 130000, "因為": 140000, "所以": 140000, "但是": 130000,
        "如果": 140000, "雖然": 100000, "不過": 120000, "其實": 120000,
        "已經": 140000, "應該": 130000, "可能": 140000, "一定": 120000,
        "知道": 150000, "覺得": 140000, "看到": 110000, "聽到": 90000,
        "台北": 110000, "新北": 90000, "板橋": 85000, "台灣": 130000,
        "再見": 90000, "再說": 90000, "再次": 90000, "再來": 95000,
        "再去": 85000, "再看": 85000, "再試": 85000, "還在": 110000,
        "正在": 120000, "不在": 100000, "存在": 100000, "在家": 95000,
    }
    for w, b in curated_boost.items():
        occ[w] = max(occ.get(w, 0), b)

    # 2. Collect base syllables & candidate entries from BPMFBase.txt + BPMFMappings.txt
    base_map = {}  # daqian_toneless -> (base_id, init_id, toneless_bpmf)
    base_list = []

    def get_base_id(toneless_bpmf, daqian_toneless, init_id):
        if daqian_toneless not in base_map:
            bid = len(base_list) + 1  # 1-based (0 = empty)
            base_map[daqian_toneless] = bid
            base_list.append((bid, init_id, daqian_toneless))
        return base_map[daqian_toneless]

    entries_raw = {}  # (word, tuple_of_syl_codes) -> freq

    # Single characters from BPMFBase.txt
    with (data_dir / "BPMFBase.txt").open("r", encoding="utf-8") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) < 2:
                continue
            ch, bpmf = parts[0], parts[1]
            if len(ch) != 1 or ord(ch) < 0x4E00 or ord(ch) > 0x9FFF:
                continue
            parsed = parse_bopomofo_syllable(bpmf)
            if not parsed:
                continue
            t_bpmf, dq, tone, init_id = parsed
            bid = get_base_id(t_bpmf, dq, init_id)
            code = (bid << 3) | tone
            freq = occ.get(ch, 1)
            # Keep single chars that appear in occ or common big5
            if freq >= 1 or "big5" in parts:
                key = (ch, (code,))
                entries_raw[key] = max(entries_raw.get(key, 0), max(freq, 2))

    # Multi-syllable phrases from BPMFMappings.txt
    with (data_dir / "BPMFMappings.txt").open("r", encoding="utf-8") as f:
        for line in f:
            parts = line.strip().split()
            if len(parts) < 2:
                continue
            word = parts[0]
            syls = parts[1:]
            if len(syls) > 5 or len(word) < 2 or len(word) > 5:
                continue
            if any(ord(c) < 0x4E00 or ord(c) > 0x9FFF for c in word):
                continue
            codes = []
            ok = True
            for s in syls:
                parsed = parse_bopomofo_syllable(s)
                if not parsed:
                    ok = False
                    break
                t_bpmf, dq, tone, init_id = parsed
                bid = get_base_id(t_bpmf, dq, init_id)
                codes.append((bid << 3) | tone)
            if not ok:
                continue
            freq = occ.get(word, 0)
            if freq >= 3:
                key = (word, tuple(codes))
                entries_raw[key] = max(entries_raw.get(key, 0), freq)

    print(f"Base syllables: {len(base_list)}")
    print(f"Raw qualified entries: {len(entries_raw)}")

    # 3. Rank and keep top 52,000 entries (always keeping top single chars per syllable + top phrases)
    # First ensure every syllable has its top single chars, then fill up to 52,000 by frequency
    by_syl = defaultdict(list)
    phrases = []
    for (word, codes), freq in entries_raw.items():
        if len(codes) == 1:
            by_syl[codes[0]].append((freq, word, codes))
        else:
            phrases.append((freq, word, codes))

    selected = {}
    for code, lst in by_syl.items():
        lst.sort(reverse=True)
        for freq, word, codes in lst[:12]:
            selected[(word, codes)] = freq

    phrases.sort(reverse=True)
    budget = 52000 - len(selected)
    for freq, word, codes in phrases[:max(0, budget)]:
        selected[(word, codes)] = freq

    print(f"Selected entries: {len(selected)} (single-char keys: {len(by_syl)})")

    # 4. Build Bigram table from 2-char & 3-char phrase.occ collocations + curated context rules
    bigrams = defaultdict(int)
    for word, freq in occ.items():
        if freq < 8 or len(word) < 2 or len(word) > 4:
            continue
        if any(ord(c) < 0x4E00 or ord(c) > 0x9FFF for c in word):
            continue
        for i in range(len(word) - 1):
            c1, c2 = ord(word[i]), ord(word[i + 1])
            if c1 <= 0xFFFF and c2 <= 0xFFFF:
                bigrams[(c1, c2)] += freq

    # Curated context disambiguation boosts (prev_char -> next_char)
    curated_bigrams = [
        ("下", "再", 500000), ("別", "再", 500000), ("要", "再", 300000),
        ("等", "再", 300000), ("請", "再", 300000), ("想", "再", 250000),
        ("能", "再", 250000), ("會", "再", 200000), ("不", "再", 250000),
        ("正", "在", 500000), ("還", "在", 400000), ("現", "在", 500000),
        ("存", "在", 400000), ("這", "裡", 400000), ("那", "裡", 400000),
        ("覺", "得", 500000), ("記", "得", 500000), ("值", "得", 400000),
        ("難", "得", 300000), ("捨", "得", 300000), ("慢", "地", 300000),
        ("快", "地", 300000), ("真", "的", 500000), ("好", "的", 500000),
        ("我", "的", 500000), ("你", "的", 500000), ("他", "的", 500000),
    ]
    for p, n, w in curated_bigrams:
        bigrams[(ord(p), ord(n))] = max(bigrams[(ord(p), ord(n))], w)

    top_bigrams = sorted(bigrams.items(), key=lambda kv: kv[1], reverse=True)[:18000]
    top_bigrams.sort(key=lambda kv: kv[0])  # sort by (prev_ucs2, next_ucs2)

    # 5. Quantize scores 0..255 and sort entries by (toneless_bases, exact_codes, -score)
    def quantize_score(freq: int) -> int:
        if freq <= 1:
            return 10
        s = int(min(255, max(10, round(math.log10(freq) * 42.0))))
        return s

    sorted_items = []
    for (word, codes), freq in selected.items():
        sc = quantize_score(freq)
        toneless = tuple((c >> 3) for c in codes) + (0,) * (5 - len(codes))
        exact = tuple(codes) + (0,) * (5 - len(codes))
        sorted_items.append((toneless, exact, -sc, word, codes, sc))

    sorted_items.sort(key=lambda x: (x[0], x[1], x[2]))

    # 6. Serialize string pool (deduplicated) + PhraseEntry[] + BigramEntry[] + BaseSyl[]
    str_pool = bytearray()
    str_cache = {}

    def intern_str(s: str) -> tuple[int, int]:
        if s in str_cache:
            return str_cache[s]
        b = s.encode("utf-8")
        off = len(str_pool)
        str_pool.extend(b)
        str_pool.append(0)
        val = (off, len(b))
        str_cache[s] = val
        return val

    # Header: 32 bytes
    # magic(4), version(u16), num_bases(u16), num_entries(u32), num_bigrams(u32),
    # bases_off(u32), entries_off(u32), bigrams_off(u32), str_off(u32)
    header_size = 32
    bases_blob = bytearray()
    for bid, init_id, dq in base_list:
        dq_b = dq.encode("ascii")[:7]
        bases_blob.extend(struct.pack("<HB", bid, init_id))
        bases_blob.extend(dq_b + b"\x00" * (9 - len(dq_b)))  # 12 bytes per base

    entries_blob = bytearray()
    for _, _, _, word, codes, sc in sorted_items:
        off, blen = intern_str(word)
        padded = list(codes) + [0] * (5 - len(codes))
        packed_off = (off & 0xFFFFFF) | ((blen & 0xFF) << 24)
        entries_blob.extend(struct.pack("<5HBB I",
                                        padded[0], padded[1], padded[2], padded[3], padded[4],
                                        len(codes), sc, packed_off))

    bigrams_blob = bytearray()
    for (c1, c2), freq in top_bigrams:
        boost = min(65535, int(round(math.log10(max(2, freq)) * 100.0)))
        bigrams_blob.extend(struct.pack("<HHH H", c1, c2, boost, 0))

    bases_off = header_size
    entries_off = bases_off + len(bases_blob)
    bigrams_off = entries_off + len(entries_blob)
    str_off = bigrams_off + len(bigrams_blob)

    header = struct.pack("<4sHH6I",
                         MAGIC, VERSION, len(base_list),
                         len(sorted_items), len(top_bigrams),
                         bases_off, entries_off, bigrams_off, str_off)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with out_path.open("wb") as f:
        f.write(header)
        f.write(bases_blob)
        f.write(entries_blob)
        f.write(bigrams_blob)
        f.write(str_pool)

    total = out_path.stat().st_size
    print(f"Wrote {out_path}: {total:,} bytes ({total/1024/1024:.2f} MB)")
    print(f"  bases={len(bases_blob):,}B, entries={len(entries_blob):,}B, bigrams={len(bigrams_blob):,}B, strings={len(str_pool):,}B")


if __name__ == "__main__":
    main()
