#pragma once

/* Lightweight, zero-heap Markdown subset parser & line-layout engine for Muse Sticky
 * display.text / chat history on 4-gray E-Ink.
 *
 * Supported block syntax:
 *   # text     -> H1 (Title font, pseudo-bold, extra spacing)
 *   ## text    -> H2 (Body font, pseudo-bold, extra spacing)
 *   - text     -> Bullet list item (dot + indent)
 *   1. text    -> Numbered list item (number + indent)
 *   > text     -> Blockquote (left vertical bar + indent + DarkGray text)
 *   ---        -> Horizontal divider line
 *
 * Supported inline syntax (mixable on the same line):
 *   **text**   -> Bold (pseudo-bold double-strike)
 *   *text*     -> Italic (DarkGray + subtle underline on E-Ink without italic CJK font)
 *   `text`     -> Inline code (smaller FONT_M16 + subtle pill)
 *   ~~text~~   -> Strikethrough
 *
 * Any unrecognized or unclosed delimiter is emitted verbatim without dropping text.
 */

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace muse_eink_md {

enum class BlockKind : uint8_t {
    Paragraph = 0,
    H1,
    H2,
    H3,
    Bullet,
    Numbered,
    Quote,
    Rule,
};

enum SpanStyle : uint8_t {
    STYLE_NONE   = 0,
    STYLE_BOLD   = 1 << 0,
    STYLE_ITALIC = 1 << 1,
    STYLE_CODE   = 1 << 2,
    STYLE_STRIKE = 1 << 3,
    STYLE_LINK   = 1 << 4,
};

struct BlockInfo {
    BlockKind kind = BlockKind::Paragraph;
    const char *content = nullptr;  /* points past block prefix */
    size_t content_len = 0;         /* excludes trailing '\n' / '\r' */
    char num_label[12] = {};        /* for BlockKind::Numbered, e.g. "1." */
    uint8_t indent_level = 0;       /* 0 = top-level, 1+ = nested list item */
};

struct Span {
    const char *ptr = nullptr;
    size_t len = 0;
    uint8_t style = STYLE_NONE;
};

/* Returns true if `line` (of length `len`, without newline) is a horizontal rule (`---`, `***`, `___`). */
inline bool is_rule_line(const char *line, size_t len) {
    size_t i = 0;
    while (i < len && (line[i] == ' ' || line[i] == '\t')) ++i;
    if (i >= len) return false;
    const char ch = line[i];
    if (ch != '-' && ch != '*' && ch != '_') return false;
    size_t count = 0;
    while (i < len) {
        if (line[i] == ch) {
            ++count;
        } else if (line[i] != ' ' && line[i] != '\t') {
            return false;
        }
        ++i;
    }
    return count >= 3;
}

/* Parse a single source line [line, line+len) into a BlockInfo without modifying input. */
inline BlockInfo parse_block(const char *line, size_t len) {
    BlockInfo b{};
    b.content = line;
    b.content_len = len;
    if (!line || len == 0) return b;

    if (is_rule_line(line, len)) {
        b.kind = BlockKind::Rule;
        b.content = line + len;
        b.content_len = 0;
        return b;
    }
    /* H1: "# text" */
    if (len >= 2 && line[0] == '#' && line[1] == ' ') {
        b.kind = BlockKind::H1;
        b.content = line + 2;
        b.content_len = len - 2;
        return b;
    }
    /* H2: "## text" */
    if (len >= 3 && line[0] == '#' && line[1] == '#' && line[2] == ' ') {
        b.kind = BlockKind::H2;
        b.content = line + 3;
        b.content_len = len - 3;
        return b;
    }
    /* H3: "### text" */
    if (len >= 4 && line[0] == '#' && line[1] == '#' && line[2] == '#' && line[3] == ' ') {
        b.kind = BlockKind::H3;
        b.content = line + 4;
        b.content_len = len - 4;
        return b;
    }
    /* Blockquote: "> text" or ">" */
    if (line[0] == '>' && (len == 1 || line[1] == ' ')) {
        const size_t skip = (len >= 2 && line[1] == ' ') ? 2 : 1;
        b.kind = BlockKind::Quote;
        b.content = line + skip;
        b.content_len = len - skip;
        return b;
    }
    /* Bullet: "- text" or "* text" (including leading-space nested sub-items) */
    {
        size_t sp = 0;
        while (sp < len && (line[sp] == ' ' || line[sp] == '\t')) ++sp;
        if (sp + 1 < len && (line[sp] == '-' || line[sp] == '*') && line[sp + 1] == ' ') {
            b.kind = BlockKind::Bullet;
            b.indent_level = (sp >= 2) ? static_cast<uint8_t>((sp / 2) > 2 ? 2 : (sp / 2)) : 0;
            b.content = line + sp + 2;
            b.content_len = len - (sp + 2);
            return b;
        }
    }
    /* Numbered list: "1. text" (1..3 digits, including leading-space nested sub-items) */
    {
        size_t sp = 0;
        while (sp < len && (line[sp] == ' ' || line[sp] == '\t')) ++sp;
        size_t d = 0;
        while (sp + d < len && d < 3 && line[sp + d] >= '0' && line[sp + d] <= '9') ++d;
        if (d >= 1 && sp + d + 1 < len && line[sp + d] == '.' && line[sp + d + 1] == ' ') {
            b.kind = BlockKind::Numbered;
            b.indent_level = (sp >= 2) ? static_cast<uint8_t>((sp / 2) > 2 ? 2 : (sp / 2)) : 0;
            const size_t lbl_len = d + 1; /* include '.' */
            if (lbl_len < sizeof(b.num_label)) {
                std::memcpy(b.num_label, line + sp, lbl_len);
                b.num_label[lbl_len] = '\0';
            }
            b.content = line + sp + d + 2;
            b.content_len = len - (sp + d + 2);
            return b;
        }
    }
    return b;
}

/* Quick check: does text contain any supported Markdown syntax? */
inline bool has_markdown_hint(const char *s) {
    if (!s) return false;
    bool line_start = true;
    for (const char *p = s; *p; ++p) {
        const char c = *p;
        if (c == '\n') { line_start = true; continue; }
        if (c == '*' || c == '`' || c == '~' || c == '[') return true;
        if (line_start) {
            if (c == '#' || c == '-' || c == ' ' || c == '\t' || c == '>' || c == '_' ||
                (c >= '0' && c <= '9')) {
                /* Verify actual prefix to avoid false positives on plain numbers/dashes */
                const char *nl = std::strchr(p, '\n');
                const size_t llen = nl ? static_cast<size_t>(nl - p) : std::strlen(p);
                if (parse_block(p, llen).kind != BlockKind::Paragraph) return true;
            }
            line_start = false;
        }
    }
    return false;
}

/* Find matching closing delimiter starting at `pos` inside [s, s+len).
 * Returns index of closing delimiter, or `len` if not found (or empty inner content). */
inline size_t find_closing(const char *s, size_t len, size_t pos, const char *delim, size_t dlen) {
    for (size_t i = pos; i + dlen <= len; ++i) {
        if (std::memcmp(s + i, delim, dlen) == 0) {
            if (i > pos) return i;
            return len; /* empty delimiters like "****" -> treat literally */
        }
    }
    return len;
}

/* Parse inline spans from a single block line [s, s+len) into `out[0..out_cap)`.
 * Returns number of spans emitted. Unclosed delimiters are preserved literally. */
inline size_t parse_inline_spans(const char *s, size_t len, Span *out, size_t out_cap) {
    if (!s || len == 0 || !out || out_cap == 0) return 0;
    size_t count = 0;
    size_t plain_start = 0;
    size_t i = 0;

    auto flush_plain = [&](size_t end) {
        if (end > plain_start && count < out_cap) {
            out[count++] = Span{s + plain_start, end - plain_start, STYLE_NONE};
        }
    };

    while (i < len && count < out_cap) {
        /* Markdown link: [label](url) -> emit label with STYLE_LINK */
        if (s[i] == '[') {
            const size_t rb = find_closing(s, len, i + 1, "](", 2);
            if (rb < len) {
                const size_t rp = find_closing(s, len, rb + 2, ")", 1);
                if (rp < len) {
                    flush_plain(i);
                    if (count < out_cap) out[count++] = Span{s + i + 1, rb - (i + 1), STYLE_LINK};
                    i = rp + 1;
                    plain_start = i;
                    continue;
                }
            }
        }
        /* Inline code: `...` */
        if (s[i] == '`') {
            const size_t close = find_closing(s, len, i + 1, "`", 1);
            if (close < len) {
                flush_plain(i);
                if (count < out_cap) out[count++] = Span{s + i + 1, close - (i + 1), STYLE_CODE};
                i = close + 1;
                plain_start = i;
                continue;
            }
        }
        /* Bold+Italic: ***...*** (must precede **...** and *...*) */
        if (i + 2 < len && s[i] == '*' && s[i + 1] == '*' && s[i + 2] == '*') {
            const size_t close = find_closing(s, len, i + 3, "***", 3);
            if (close < len) {
                flush_plain(i);
                if (count < out_cap) out[count++] = Span{s + i + 3, close - (i + 3),
                                                           static_cast<uint8_t>(STYLE_BOLD | STYLE_ITALIC)};
                i = close + 3;
                plain_start = i;
                continue;
            }
        }
        /* Bold: **...** */
        if (i + 1 < len && s[i] == '*' && s[i + 1] == '*') {
            const size_t close = find_closing(s, len, i + 2, "**", 2);
            if (close < len) {
                flush_plain(i);
                if (count < out_cap) out[count++] = Span{s + i + 2, close - (i + 2), STYLE_BOLD};
                i = close + 2;
                plain_start = i;
                continue;
            }
        }
        /* Strikethrough: ~~...~~ */
        if (i + 1 < len && s[i] == '~' && s[i + 1] == '~') {
            const size_t close = find_closing(s, len, i + 2, "~~", 2);
            if (close < len) {
                flush_plain(i);
                if (count < out_cap) out[count++] = Span{s + i + 2, close - (i + 2), STYLE_STRIKE};
                i = close + 2;
                plain_start = i;
                continue;
            }
        }
        /* Italic: *...* (must not be followed by another '*') */
        if (s[i] == '*' && (i + 1 >= len || s[i + 1] != '*')) {
            size_t close = len;
            for (size_t j = i + 1; j < len; ++j) {
                if (s[j] == '*' && (j + 1 >= len || s[j + 1] != '*') && s[j - 1] != '*') {
                    close = j;
                    break;
                }
            }
            if (close < len) {
                flush_plain(i);
                if (count < out_cap) out[count++] = Span{s + i + 1, close - (i + 1), STYLE_ITALIC};
                i = close + 1;
                plain_start = i;
                continue;
            }
        }
        ++i;
    }
    flush_plain(len);
    return count;
}

/* Iterate lines of `text`, yielding [line, line+len) without '\r' or '\n'. */
template <typename Fn>
inline void for_each_line(const char *text, Fn &&fn) {
    if (!text || !text[0]) return;
    const char *p = text;
    while (*p) {
        const char *nl = std::strchr(p, '\n');
        size_t len = nl ? static_cast<size_t>(nl - p) : std::strlen(p);
        while (len > 0 && p[len - 1] == '\r') --len;
        fn(p, len);
        if (!nl) break;
        p = nl + 1;
        if (*p == '\0') break;
    }
}

}  /* namespace muse_eink_md */
