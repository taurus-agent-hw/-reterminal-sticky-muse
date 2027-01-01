#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../components/muse/eink/taurus/sticky_perf_engine.h"
#include "../components/muse/eink/muse_gesture.h"
#include "../components/muse/eink/muse_tch7_codec.h"

static void test_refresh_scheduler() {
    sticky_perf::PartialRefreshScheduler sched(18);
    assert(sched.partialCount() == 0);
    /* 6 weighted page turns (weight=3) reach threshold 18 */
    for (int i = 0; i < 6; ++i) {
        assert(!sched.shouldUseFullRefreshWeighted(false, false, 3));
    }
    assert(sched.partialCount() == 18);
    /* Next refresh triggers full clean and resets counter */
    assert(sched.shouldUseFullRefreshWeighted(false, false, 1));
    assert(sched.partialCount() == 0);
    /* Typing suppresses periodic full clean */
    sched.addWeight(20);
    assert(!sched.shouldUseFullRefreshWeighted(false, true, 1));
    /* Explicit forceClean always triggers full clean */
    assert(sched.shouldUseFullRefreshWeighted(true, true, 1));
    assert(sched.partialCount() == 0);
    std::printf("[PASS] PartialRefreshScheduler\n");
}

static void test_gesture_recognizer() {
    muse_eink_gesture::GestureRecognizer gr;
    /* Tap (<14 px) */
    auto e1 = gr.feed(100, 200, true, false, 1000);
    assert(e1.kind == muse_eink_gesture::GestureKind::None);
    auto e2 = gr.feed(105, 204, true, true, 50000);
    assert(e2.kind == muse_eink_gesture::GestureKind::None);
    auto e3 = gr.feed(105, 204, false, false, 100000);
    assert(e3.kind == muse_eink_gesture::GestureKind::Tap);

    /* SwipeLeft (>=36 px) — must NOT emit Tap */
    gr.feed(300, 200, true, false, 200000);
    gr.feed(260, 202, true, true, 250000);
    auto e4 = gr.feed(240, 202, false, false, 300000);
    assert(e4.kind == muse_eink_gesture::GestureKind::SwipeLeft);

    /* LongPress (>=550 ms without moving >=14 px) */
    gr.feed(120, 120, true, false, 1000000);
    auto e5 = gr.feed(122, 121, true, true, 1600000);
    assert(e5.kind == muse_eink_gesture::GestureKind::LongPress);
    auto e6 = gr.feed(122, 121, false, false, 1700000);
    assert(e6.kind == muse_eink_gesture::GestureKind::None);
    std::printf("[PASS] GestureRecognizer\n");
}

static void test_tch7_codec() {
    /* 1. Pack 100 realistic turns into a single 64 KB slot */
    std::vector<std::string> users, replies, titles;
    std::vector<muse_tch7::TurnView> views;
    for (int i = 0; i < 100; ++i) {
        users.push_back("第 " + std::to_string(i + 1) + " 題：請問今天台北天氣如何？");
        replies.push_back("回覆 #" + std::to_string(i + 1) + "：今天晴時多雲，氣溫約 22 至 27 度，降雨機率 10%。");
        titles.push_back(i % 5 == 0 ? ("推播卡片 #" + std::to_string(i)) : "");
    }
    for (int i = 0; i < 100; ++i) {
        muse_tch7::TurnView v{};
        v.seq_id = static_cast<uint32_t>(i + 1);
        v.ts = 1767000000LL + i * 60;
        v.source = (i % 5 == 0) ? 1 : 0;
        v.title = titles[i].c_str();
        v.user_text = users[i].c_str();
        v.reply_text = replies[i].c_str();
        views.push_back(v);
    }

    std::vector<uint8_t> slot_a(muse_tch7::kSlotSize, 0xFF);
    size_t kept = 0;
    size_t bytes = muse_tch7::encode_slot(slot_a.data(), slot_a.size(), views.data(), views.size(), 42u, 101u, &kept);
    assert(bytes > 0 && bytes <= muse_tch7::kSlotSize);
    assert(kept == 100);

    muse_tch7::Tch7Header hdr{};
    assert(muse_tch7::validate_slot(slot_a.data(), slot_a.size(), &hdr));
    assert(hdr.generation == 42u && hdr.count == 100u && hdr.next_seq == 101u);

    size_t decoded = 0;
    bool ok = muse_tch7::decode_slot(slot_a.data(), slot_a.size(), [&](const muse_tch7::Tch7Meta &m, const char *pool) {
        std::string u(pool + m.user_off, m.user_len);
        std::string r(pool + m.reply_off, m.reply_len);
        assert(u == users[decoded]);
        assert(r == replies[decoded]);
        ++decoded;
    });
    assert(ok && decoded == 100);

    /* 2. Corrupt 1 byte in Slot A -> validate fails (simulates brownout), Slot B survives */
    std::vector<uint8_t> slot_b = slot_a;
    slot_a[bytes - 1] ^= 0x5Au;
    assert(!muse_tch7::validate_slot(slot_a.data(), slot_a.size()));
    assert(muse_tch7::validate_slot(slot_b.data(), slot_b.size()));

    /* 3. Overflow trimming: 20 x 5000 B turns (>64 KB) auto-trims oldest and stays valid */
    std::string big_reply(5000, 'A');
    std::vector<muse_tch7::TurnView> big_views(20);
    for (int i = 0; i < 20; ++i) {
        big_views[i].seq_id = static_cast<uint32_t>(i + 1);
        big_views[i].user_text = "long";
        big_views[i].reply_text = big_reply.c_str();
    }
    size_t big_kept = 0;
    size_t big_bytes = muse_tch7::encode_slot(slot_a.data(), slot_a.size(), big_views.data(), big_views.size(), 43u, 200u, &big_kept);
    assert(big_bytes > 0 && big_bytes <= muse_tch7::kSlotSize);
    assert(big_kept >= 12 && big_kept < 20);
    assert(muse_tch7::validate_slot(slot_a.data(), slot_a.size(), &hdr));
    assert(hdr.count == big_kept);
    std::printf("[PASS] TCH7 Codec (100 turns in %zu B; overflow auto-trimmed 20 -> %zu turns)\n", bytes, big_kept);
}

int main() {
    test_refresh_scheduler();
    test_gesture_recognizer();
    test_tch7_codec();
    std::printf("ALL HOST UNIT TESTS PASSED (ASan+UBSan)\n");
    return 0;
}
