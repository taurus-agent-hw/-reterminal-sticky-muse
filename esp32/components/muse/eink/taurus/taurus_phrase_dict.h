#pragma once
/* Compact Taiwan Traditional Chinese Associative Phrase Dictionary,
 * 2-Char Zhuyin Initialism (聲母簡拼), SD-Card Expanded Dictionary (PSRAM),
 * Conversational Context Learning, & Quick Prompts. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

namespace taurus_phrase {

struct AssocEntry {
    const char *lead;       /* Single UTF-8 CJK character or 2-char key */
    const char *followers;  /* Space-separated associative completions */
};

static constexpr const char *kQuickPromptsIdle[] = {
    "今日行程",
    "重要未讀",
    "台美股況",
    "幫我記：",
};
static constexpr const char *kQuickPromptsReply[] = {
    "精簡一點",
    "加到待辦",
    "下一步？",
    "翻成中文",
};
static constexpr size_t kQuickPromptIdleCount = sizeof(kQuickPromptsIdle) / sizeof(kQuickPromptsIdle[0]);
static constexpr size_t kQuickPromptReplyCount = sizeof(kQuickPromptsReply) / sizeof(kQuickPromptsReply[0]);

static constexpr AssocEntry kAssocTable[] = {
    {"今", "天 年 晚 日 早"},
    {"明", "天 白 年 確 顯"},
    {"昨", "天 晚 日"},
    {"台", "灣 北 中 南 積電"},
    {"臺", "灣 北 中 南"},
    {"新", "北 聞 增 竹 年 版本"},
    {"高", "雄 度 興 效率"},
    {"請", "問 幫我 整理 說明 翻譯 告訴我"},
    {"幫", "我 忙 助 我查 我整理"},
    {"整", "理 個 合 體 理重點"},
    {"天", "氣 天 空 堂"},
    {"電", "子紙 池 腦 話 源 量"},
    {"可", "以 能 惜 愛 靠"},
    {"謝", "謝 謝你"},
    {"時", "間 候 鐘 期 差"},
    {"工", "作 程 具 廠"},
    {"系", "統 列"},
    {"資", "料 訊 源 格"},
    {"問", "題 候 答"},
    {"回", "覆 家 答 去 顧"},
    {"翻", "譯 頁 成中文 成英文"},
    {"說", "明 話 法 明一下"},
    {"知", "道 識"},
    {"覺", "得 醒"},
    {"應", "該 用 該可以"},
    {"沒", "問題 關係 有 錯 事"},
    {"不", "過 錯 用 行 好 知道 會"},
    {"這", "個 樣 裡 些 次 種"},
    {"那", "個 裡 樣 麼 些"},
    {"什", "麼 麼時候 麼意思"},
    {"怎", "麼 樣 麼辦 麼做"},
    {"為", "什麼 了 何"},
    {"所", "以 有 在"},
    {"因", "為 此 素"},
    {"但", "是"},
    {"如", "果 何 此 今"},
    {"還", "有 是 好 要 可以"},
    {"已", "經 經完成"},
    {"正", "在 常 確 式"},
    {"非", "常 凡"},
    {"真", "的 是 正 實"},
    {"很", "好 多 快 棒 清楚"},
    {"太", "好了 棒了 多 快 慢"},
    {"需", "要 求"},
    {"希", "望"},
    {"建", "議 立 築"},
    {"計", "畫 算 劃 時"},
    {"準", "備 確 時"},
    {"完", "成 整 全 美"},
    {"開", "始 機 啟 關 發 心"},
    {"關", "於 閉 機 係 鍵"},
    {"連", "線 接 續 結"},
    {"設", "定 計 備 置"},
    {"更", "新 多 簡短 好 快"},
    {"測", "試 量 驗"},
    {"顯", "示 然 著"},
    {"輸", "入 出"},
    {"手", "寫 機 動 錶"},
    {"語", "音 言 氣 句"},
    {"對", "話 了 方 比 齊"},
    {"歷", "史 程"},
    {"清", "除 楚 理 單"},
    {"確", "認 定 實 保"},
    {"選", "擇 項 單 字"},
    {"使", "用 者 用方式"},
    {"方", "法 便 向 案 式"},
    {"結", "果 束 構 論 合"},
    {"重", "點 要 新 啟 置"},
    {"簡", "單 短 介 報 化"},
    {"詳", "細 情 盡"},
    {"總", "結 共 體 算"},
    {"例", "如 子 外"},
    {"比", "較 例 賽 如"},
    {"最", "近 好 新 大 快 佳"},
    {"第", "一 二 三 次 頁"},
    {"每", "天 個 次 週 月"},
    {"下", "午 次 載 一頁 班 週"},
    {"上", "午 次 傳 一頁 班 週"},
    {"晚", "上 安 餐 點"},
    {"早", "上 安 餐 點"},
    {"中", "午 文 國 心 間"},
    {"英", "文 語 國"},
    {"日", "文 本 期 程 常"},
    {"繁", "體 中 忙"},
    {"家", "裡 人 庭 具"},
    {"朋", "友"},
    {"老", "師 闆 婆 公"},
    {"同", "事 學 意 時 步"},
    {"公", "司 園 車 開 告"},
    {"會", "議 員 不會 嗎"},
    {"報", "告 價 導 表"},
    {"專", "案 業 門 注"},
    {"行", "程 動 業 為"},
    {"提", "醒 示 供 升 問"},
    {"記", "錄 得 事 本 憶"},
    {"查", "詢 看 找 一下"},
    {"買", "東西 單 賣"},
    {"吃", "飯 飽 什麼 早餐 午餐 晚餐"},
    {"喝", "水 咖啡 茶 飲料"},
    {"休", "息 眠 假"},
    {"睡", "覺 眠 著"},
    {"出", "門 發 現 錯 差"},
    {"感", "謝 覺 冒 興趣"},
    {"辛", "苦了 苦"},
    {"麻", "煩你 煩"},
    {"拜", "託 訪"},
    {"條", "列 件事 件 例"},
    {"繼", "續 續說 承"},
    {"大", "家 小 概 約 量"},
    {"小", "時 程式 孩 心 巧"},
    {"好", "的 嗎 棒 像 處"},
    {"看", "看 起來 見 到 一下"},
    {"想", "要 問 知道 一下 法"},
    {"我", "們 想 要 需要 覺得"},
    {"你", "好 們 覺得 可以 幫我"},
    {"他", "們 說"},
};

/* 2-character contextual phrase completions (checked before 1-char table) */
static constexpr AssocEntry kAssoc2Table[] = {
    {"明天", "天氣 行程 提醒 早上 幾點"},
    {"今天", "天氣 行程 新聞 怎麼樣 星期幾"},
    {"昨天", "新聞 晚上 發生"},
    {"幫我", "整理 翻譯 查一下 寫一封信 提醒 摘要"},
    {"請問", "一下 這是 怎麼 如何 明天"},
    {"可以", "幫我 嗎 告訴我 翻譯 整理"},
    {"我要", "查詢 記錄 設定 翻譯 寫"},
    {"現在", "幾點 天氣 溫度 時間 新聞"},
    {"怎麼", "辦 做 處理 解決 樣"},
    {"什麼", "意思 時候 原因 推薦"},
    {"謝謝", "你 幫忙 啦"},
    {"台北", "天氣 交通 美食"},
    {"新北", "天氣 土城 板橋"},
    {"天氣", "預報 怎麼樣 會下雨嗎 溫度"},
    {"提醒", "我 事項 時間"},
    {"整理", "重點 一下 表格 摘要"},
    {"翻譯", "成中文 成英文 一下"},
    {"新聞", "摘要 重點 今天"},
    {"設定", "鬧鐘 提醒 時間"},
    {"時間", "是幾點 到了 安排"},
};

/* Built-in 2-consonant Zhuyin initialism table (雙字聲母簡拼: e.g. ㄊㄐ = wr -> 推薦 統計 條件) */
static constexpr AssocEntry kInitialism2Table[] = {
    {"12", "表達 不斷 不對 不等"},
    {"15", "幫助 保證 標準 部長"},
    {"1a", "幫忙 表面 部門 報名"},
    {"1c", "保護 不會 變化 不好"},
    {"1e", "報告 表格 保管 包括"},
    {"1f", "抱歉 並且 不錯 補齊"},
    {"1g", "不是 表示 比賽 幫助"},
    {"1n", "比賽 鼻塞 博士"},
    {"1r", "比較 筆記 背景 編輯"},
    {"1v", "表現 必須 不行 冰雪"},
    {"1w", "不同 問題 白天 拜託"},
    {"1x", "保留 比例 不了 辦理"},
    {"1y", "不錯 步驟 不在 不早"},
    {"1z", "辦法 不妨 部分 步伐"},
    {"21", "對比 代表 打包 地板"},
    {"25", "地址 動作 對照 當中"},
    {"2a", "代碼 動漫 店面"},
    {"2c", "對話 電話 等候 導航"},
    {"2e", "大概 德國 動工 蛋糕"},
    {"2f", "當前 地區 短期 道歉"},
    {"2g", "但是 電視 都市 讀書"},
    {"2r", "大家 電腦 東西 決定"},
    {"2s", "大腦 當年 電腦"},
    {"2v", "大學 對象 擔心 底下"},
    {"2w", "地鐵 地圖 動態 電梯"},
    {"2x", "道理 動力 帶領 獨立"},
    {"2y", "都在 動作 打造"},
    {"51", "準備 直播 支部 指標"},
    {"52", "知道 真的 找到 制度"},
    {"55", "政治 製造 支持 組織"},
    {"5a", "證明 著名 這麼 招募"},
    {"5c", "正好 轉換 綜合 狀況"},
    {"5e", "中國 照顧 這個 政府 正常"},
    {"5f", "正確 之前 政治 爭取"},
    {"5g", "只是 知識 指示 正式"},
    {"5r", "直接 自己 之間 解決"},
    {"5s", "智能 指南 只能"},
    {"5v", "中心 重點 注意 執行"},
    {"5w", "主題 狀態 問題 整體"},
    {"5x", "整理 資料 質量 治療"},
    {"5y", "正在 製作 組織 政策"},
    {"a1", "沒有 明白 買賣 目標"},
    {"a5", "名字 滿足 每週 民族"},
    {"ac", "美好 麻煩 買回 模糊"},
    {"ae", "美國 每個 敏感 買過"},
    {"af", "目前 明確 默契"},
    {"ag", "馬上 沒事 模式 美食"},
    {"ar", "面試 面積 每天 美景"},
    {"av", "明顯 模型 夢想 描寫"},
    {"aw", "明天 每天 媒體 問題"},
    {"ax", "美麗 忙碌 魅力 目錄"},
    {"b1", "日本 讓步"},
    {"be", "如果 人工 軟體 認可"},
    {"br", "日記 軟體 人家 榮景"},
    {"bv", "人心 運行 認識 熱心"},
    {"c1", "還好 航班 夥伴 懷抱"},
    {"c2", "回答 活動 獲得 回到"},
    {"c5", "合作 或者 孩子 繪製"},
    {"ce", "韓國 合格 皇宮 回歸"},
    {"cf", "很棒 好奇 還錢 紅旗"},
    {"cg", "還是 划算 核實 或是"},
    {"cr", "環境 回家 匯集 合計"},
    {"cv", "核心 歡喜 懷疑 化學"},
    {"cw", "話題 合同 互通 後天"},
    {"cx", "合理 活力 忽略 聯絡"},
    {"d1", "空白 看板 開發 靠北"},
    {"d2", "肯定 看待 開燈 擴大"},
    {"d5", "開始 控制 科技 擴展"},
    {"df", "空氣 看見 開啟 客氣"},
    {"dg", "考試 可是 開始 科學"},
    {"dr", "空間 看見 快捷 科技"},
    {"dv", "開心 科學 可惜 咖啡"},
    {"dw", "開頭 客廳 系統 課題"},
    {"dx", "快樂 考慮 開朗 控制"},
    {"e1", "改變 公布 根本 隔壁"},
    {"e2", "高度 感動 固定 規定"},
    {"e5", "工作 關注 規則 價值"},
    {"ef", "過去 感情 歌曲 剛才"},
    {"eg", "公司 故事 告訴 股市"},
    {"er", "工作 國家 感覺 根據 關係 工程"},
    {"ev", "感謝 更新 共享 關心"},
    {"ew", "溝通 共同 系統 過頭"},
    {"ex", "管理 鼓勵 規律 過濾"},
    {"f1", "請問 全部 區別 情報"},
    {"f2", "確定 啟動 期待 取得"},
    {"f5", "其中 慶祝 清楚 網站"},
    {"fe", "情況 奇怪 價格 成果"},
    {"fg", "其實 趨勢 清楚 確實"},
    {"fr", "前景 請求 清潔 請教"},
    {"fv", "清晰 期限 情形 學習"},
    {"g1", "上班 手錶 失敗 設備"},
    {"g2", "設定 收到 商店 時代"},
    {"g5", "時間 事情 實踐 設置"},
    {"gc", "生活 適合 社會 說話"},
    {"ge", "手機 數據 思考 施工"},
    {"gf", "申請 社區 失去 詩詞"},
    {"gr", "時間 世界 數據 設計"},
    {"gv", "學習 實現 首席 視訊"},
    {"gw", "身體 實體 試圖 手頭"},
    {"gx", "勝利 梳理 實力 數量"},
    {"h1", "餐桌 差別 採購"},
    {"he", "參考 測試 採購 參觀"},
    {"hr", "參加 餐廳 策略 曾經"},
    {"hx", "材料 策略 測量 處理"},
    {"n1", "雖然 搜尋 隨便 鬆綁"},
    {"ne", "思考 速度 似乎 散步"},
    {"ng", "事實 損失 搜索 宿舍"},
    {"nr", "隨機 雖然 設計 算計"},
    {"nx", "思路 森林 算了 素食"},
    {"q1", "陪伴 跑步 普遍 排版"},
    {"q2", "判斷 排隊 配套 片段"},
    {"q5", "拍照 批准 配置 品質"},
    {"qe", "評估 蘋果 排骨 破關"},
    {"qr", "評價 破解 平均 普及"},
    {"r1", "基本 舉辦 進步 簡報"},
    {"r2", "簡單 決定 街道 角度"},
    {"r5", "記者 集中 價值 機制"},
    {"rc", "計畫 機會 結合 交換"},
    {"re", "結果 結構 經過 價格"},
    {"rg", "就是 計算 介紹 精神 技術 結束"},
    {"rr", "解決 經濟 家具 季節"},
    {"rv", "進行 繼續 舉行 建議"},
    {"rw", "今天 交通 具體 議題"},
    {"rx", "紀錄 距離 經理 交流"},
    {"s1", "你們 能力 內容 南部"},
    {"s5", "女子 內政 哪種"},
    {"se", "能夠 那個 難過 腦筋"},
    {"sf", "年前 年輕 內勤 拿去"},
    {"sg", "你是 那些 內心 能源"},
    {"sr", "那些 年紀 年輕 內建"},
    {"t1", "出版 差別 初步 城堡"},
    {"t2", "傳統 傳達 出發 程度"},
    {"tc", "查詢 重合 超過 窗戶"},
    {"te", "成功 超過 成果 採購"},
    {"tr", "成績 場景 出去 傳記"},
    {"tv", "出現 查詢 持續 程序"},
    {"tw", "餐廳 抽屜 傳統 衝突"},
    {"tx", "處理 潮流 出來 成立"},
    {"v1", "希望 習慣 宣布 相比"},
    {"v2", "行動 想到 兄弟 現代"},
    {"vc", "喜歡 消耗 學會 消息"},
    {"ve", "相關 修改 香港 效果"},
    {"vg", "現在 顯示 休息 學習 系統 先生"},
    {"vr", "新建 細節 心情 訊息"},
    {"vw", "系統 協調 話題 選擇"},
    {"vx", "下來 效率 下列 訓練"},
    {"w1", "台北 台灣 同步 特別"},
    {"w2", "問題 穩定 團隊 態度"},
    {"w5", "通知 投資 調整 體制"},
    {"wc", "體會 聽話 退回 調換"},
    {"we", "提供 通過 提高 透過"},
    {"wf", "天氣 聽取 提前 體貼"},
    {"wg", "同時 提示 探索 圖書"},
    {"wr", "推薦 統計 條件 提交 調節"},
    {"wv", "提醒 體現 通信 貼心"},
    {"ww", "天天 討論 團體 系統"},
    {"x1", "老闆 類別 禮拜 旅伴"},
    {"x5", "歷史 練習 聯繫 理解"},
    {"xe", "兩個 了解 樂觀 離線"},
    {"xr", "連結 理解 邏輯 零件"},
    {"xv", "聯絡 類型 路線 練習"},
    {"y1", "早安 在這 準備 資本"},
    {"y2", "自動 坐車 做到 昨晚"},
    {"ye", "最後 總結 增加 資源"},
    {"yg", "總是 仔細 組織 正式"},
    {"yr", "自己 最近 增加 總計"},
    {"z1", "方便 發布 豐富 反覆"},
    {"z5", "發展 負責 複製 防止"},
    {"ze", "方法 風格 分割 返國"},
    {"zf", "放棄 夫妻 風氣 服務"},
    {"zr", "附近 風景 分解 放假"},
    {"zv", "發現 分析 方向 風險"},
    {"zx", "分類 法律 福利 效率"},
};

/* Check if ASCII key is one of the 21 Zhuyin consonant initials in Daqian layout. */
inline bool isZhuyinInitialDaqian(char c)
{
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    switch (c) {
        case '1': case 'q': case 'a': case 'z':
        case '2': case 'w': case 's': case 'x':
        case 'e': case 'd': case 'c':
        case 'r': case 'f': case 'v':
        case '5': case 't': case 'g': case 'b':
        case 'y': case 'h': case 'n':
            return true;
        default:
            return false;
    }
}

/* Convert UTF-8 Bopomofo symbol at p to Daqian ASCII key, or 0 if not Bopomofo. */
inline char utf8BopomofoToDaqian(const char *p, size_t *consumed)
{
    if (!p || !p[0]) { if (consumed) *consumed = 0; return 0; }
    const uint8_t b0 = static_cast<uint8_t>(p[0]);
    if (b0 < 0x80u) {
        if (consumed) *consumed = 1u;
        return (b0 >= 'A' && b0 <= 'Z') ? static_cast<char>(b0 + 32) : static_cast<char>(b0);
    }
    if ((b0 & 0xE0u) == 0xC0u && p[1]) {
        uint32_t cp = ((b0 & 0x1Fu) << 6) | (static_cast<uint8_t>(p[1]) & 0x3Fu);
        if (consumed) *consumed = 2u;
        if (cp == 0x02C7u) return '3';
        if (cp == 0x02CBu) return '4';
        if (cp == 0x02CAu) return '6';
        if (cp == 0x02D9u) return '7';
        return 0;
    }
    if ((b0 & 0xF0u) == 0xE0u && p[1] && p[2]) {
        uint32_t cp = ((b0 & 0x0Fu) << 12) |
                      ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 6) |
                      (static_cast<uint8_t>(p[2]) & 0x3Fu);
        if (consumed) *consumed = 3u;
        switch (cp) {
            case 0x3105: return '1'; case 0x3106: return 'q'; case 0x3107: return 'a'; case 0x3108: return 'z';
            case 0x3109: return '2'; case 0x310A: return 'w'; case 0x310B: return 's'; case 0x310C: return 'x';
            case 0x310D: return 'e'; case 0x310E: return 'd'; case 0x310F: return 'c';
            case 0x3110: return 'r'; case 0x3111: return 'f'; case 0x3112: return 'v';
            case 0x3113: return '5'; case 0x3114: return 't'; case 0x3115: return 'g'; case 0x3116: return 'b';
            case 0x3117: return 'y'; case 0x3118: return 'h'; case 0x3119: return 'n';
            case 0x311A: return '8'; case 0x311B: return 'i'; case 0x311C: return 'k'; case 0x311D: return ',';
            case 0x311E: return '9'; case 0x311F: return 'o'; case 0x3120: return 'l'; case 0x3121: return '.';
            case 0x3122: return '0'; case 0x3123: return 'p'; case 0x3124: return ';'; case 0x3125: return '/';
            case 0x3126: return '-'; case 0x3127: return 'u'; case 0x3128: return 'j'; case 0x3129: return 'm';
            default: return 0;
        }
    }
    if (consumed) *consumed = 1u;
    return 0;
}

/* Normalize mixed Bopomofo/Daqian key string into Daqian ASCII if purely Bopomofo/ASCII. */
inline void normalizeDictKey(const char *src, char *dst, size_t dstCap)
{
    if (!src || !dst || dstCap < 2) { if (dst && dstCap > 0) dst[0] = '\0'; return; }
    size_t out = 0;
    const char *p = src;
    while (*p && out + 1 < dstCap) {
        size_t adv = 0;
        char dk = utf8BopomofoToDaqian(p, &adv);
        if (dk != 0) {
            dst[out++] = dk;
            p += adv;
        } else {
            /* Non-Bopomofo UTF-8 (e.g. CJK lead char): copy raw */
            size_t clen = 1;
            uint8_t c = static_cast<uint8_t>(*p);
            if ((c & 0xE0u) == 0xC0u) clen = 2;
            else if ((c & 0xF0u) == 0xE0u) clen = 3;
            else if ((c & 0xF8u) == 0xF0u) clen = 4;
            for (size_t k = 0; k < clen && p[k] && out + 1 < dstCap; ++k) {
                dst[out++] = p[k];
            }
            p += clen;
        }
    }
    dst[out] = '\0';
}

/* ===== SD Card Expanded Phrase & Initialism Dictionary (PSRAM Dynamic Load/Free) ===== */
class SdPhraseStore {
 public:
    static constexpr size_t kMaxFileBytes = 256u * 1024u;
    static constexpr size_t kMaxEntries = 4096u;

    struct Entry {
        uint32_t keyOff;
        uint32_t valOff;
    };

    ~SdPhraseStore() { unload(); }

    void unload()
    {
        if (textBuf_) {
            freePsram(textBuf_);
            textBuf_ = nullptr;
        }
        if (entries_) {
            freePsram(entries_);
            entries_ = nullptr;
        }
        textLen_ = 0;
        entryCount_ = 0;
        loaded_ = false;
    }

    bool isLoaded() const { return loaded_ && entryCount_ > 0; }
    size_t entryCount() const { return entryCount_; }

    bool loadFromSdCard()
    {
        unload();
        static const char *const kPaths[] = {
            "/sdcard/sticky/taurus_phrases.txt",
            "/sdcard/taurus_phrases.txt",
        };
        FILE *fp = nullptr;
        for (const char *path : kPaths) {
            fp = fopen(path, "rb");
            if (fp) break;
        }
        if (!fp) return false;

        fseek(fp, 0, SEEK_END);
        long fsz = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (fsz <= 0 || static_cast<size_t>(fsz) > kMaxFileBytes) {
            fclose(fp);
            return false;
        }

        const size_t rawSz = static_cast<size_t>(fsz);
        char *buf = allocPsram(rawSz + 2);
        Entry *ents = reinterpret_cast<Entry *>(allocPsram(sizeof(Entry) * kMaxEntries));
        if (!buf || !ents) {
            freePsram(buf);
            freePsram(ents);
            fclose(fp);
            return false;
        }
        size_t got = fread(buf, 1, rawSz, fp);
        fclose(fp);
        buf[got] = '\0';

        textBuf_ = buf;
        textLen_ = got;
        entries_ = ents;
        entryCount_ = 0;

        /* In-place parse: normalize keys and null-terminate key & value */
        char *p = textBuf_;
        char *end = textBuf_ + textLen_;
        while (p < end && entryCount_ < kMaxEntries) {
            while (p < end && (*p == '\r' || *p == '\n' || *p == ' ' || *p == '\t')) ++p;
            if (p >= end) break;
            if (*p == '#') {
                while (p < end && *p != '\n') ++p;
                continue;
            }
            char *lineEnd = p;
            while (lineEnd < end && *lineEnd != '\n' && *lineEnd != '\r') ++lineEnd;
            *lineEnd = '\0';

            char *sep = p;
            while (*sep && *sep != '\t' && *sep != ' ') ++sep;
            if (*sep) {
                *sep = '\0';
                char *val = sep + 1;
                while (*val == '\t' || *val == ' ') ++val;
                if (*p && *val) {
                    char norm[32] = {};
                    normalizeDictKey(p, norm, sizeof(norm));
                    if (norm[0] && strlen(norm) <= strlen(p)) {
                        memcpy(p, norm, strlen(norm) + 1);
                    }
                    entries_[entryCount_++] = Entry{
                        static_cast<uint32_t>(p - textBuf_),
                        static_cast<uint32_t>(val - textBuf_),
                    };
                }
            }
            p = lineEnd + 1;
        }

        if (entryCount_ == 0) {
            unload();
            return false;
        }
        loaded_ = true;
        return true;
    }

    size_t lookup(const char *key, const char **outWords, size_t maxOut) const
    {
        if (!loaded_ || !key || !key[0] || !outWords || maxOut == 0) return 0;
        static char s_sdRing[16][24];
        size_t cnt = 0;
        for (size_t i = 0; i < entryCount_ && cnt < maxOut; ++i) {
            const char *ek = textBuf_ + entries_[i].keyOff;
            if (strcmp(ek, key) != 0) continue;
            const char *vp = textBuf_ + entries_[i].valOff;
            while (*vp && cnt < maxOut && cnt < 16) {
                while (*vp == ' ' || *vp == '\t') ++vp;
                if (!*vp) break;
                size_t len = 0;
                while (vp[len] && vp[len] != ' ' && vp[len] != '\t') ++len;
                if (len > 0 && len < sizeof(s_sdRing[0])) {
                    memcpy(s_sdRing[cnt], vp, len);
                    s_sdRing[cnt][len] = '\0';
                    outWords[cnt] = s_sdRing[cnt];
                    ++cnt;
                }
                vp += len;
            }
            if (cnt > 0) break;
        }
        return cnt;
    }

 private:
    static char *allocPsram(size_t bytes)
    {
        char *p = nullptr;
#if defined(ESP_PLATFORM)
        p = static_cast<char *>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!p) p = static_cast<char *>(heap_caps_malloc(bytes, MALLOC_CAP_8BIT));
#else
        p = static_cast<char *>(malloc(bytes));
#endif
        return p;
    }

    static void freePsram(void *p)
    {
        if (!p) return;
#if defined(ESP_PLATFORM)
        heap_caps_free(p);
#else
        free(p);
#endif
    }

    char *textBuf_ = nullptr;
    size_t textLen_ = 0;
    Entry *entries_ = nullptr;
    size_t entryCount_ = 0;
    bool loaded_ = false;
};

/* ===== Conversational Context Learner (Learns phrases from Muse replies & clicks) ===== */
class ContextLearner {
 public:
    static constexpr size_t kMaxWords = 64u;
    struct LearnedWord {
        char word[16]{};
        char key[20]{};
        uint16_t score = 0;
    };

    void clear() { count_ = 0; }
    size_t count() const { return count_; }

    uint16_t wordScore(const char *w) const
    {
        if (!w || !w[0]) return 0u;
        for (size_t i = 0; i < count_; ++i) {
            if (strcmp(words_[i].word, w) == 0) return words_[i].score;
        }
        return 0u;
    }

    void boostWord(const char *w, uint16_t delta = 2u)
    {
        if (!w || !w[0]) return;
        const size_t len = strlen(w);
        bool isAscii = (static_cast<unsigned char>(w[0]) < 0x80u);
        if ((isAscii ? (len < 2u) : (len < 4u)) || len >= sizeof(LearnedWord::word)) return; /* >= 2 CJK chars */
        for (size_t i = 0; i < count_; ++i) {
            if (strcmp(words_[i].word, w) == 0) {
                if (words_[i].score + delta < 60000u) words_[i].score += delta;
                if (i > 0 && words_[i].score >= words_[i - 1].score) {
                    LearnedWord cur = words_[i];
                    size_t j = i;
                    while (j > 0 && cur.score >= words_[j - 1].score) {
                        words_[j] = words_[j - 1];
                        --j;
                    }
                    words_[j] = cur;
                }
                return;
            }
        }
        size_t pos = (count_ < kMaxWords) ? count_++ : (kMaxWords - 1u);
        snprintf(words_[pos].word, sizeof(words_[pos].word), "%s", w);
        words_[pos].score = delta;
        while (pos > 0 && words_[pos].score >= words_[pos - 1].score) {
            LearnedWord tmp = words_[pos];
            words_[pos] = words_[pos - 1];
            words_[pos - 1] = tmp;
            --pos;
        }
    }

    /* Extract recurring 2-char CJK phrases from Muse's reply text and boost them. */
    void learnFromReply(const char *reply)
    {
        if (!reply || !reply[0]) return;
        struct Cand { char w[8]; uint8_t hits; };
        Cand cands[32]{};
        size_t nCands = 0;

        const char *p = reply;
        const char *prevChar = nullptr;
        size_t prevLen = 0;
        while (*p) {
            uint8_t c = static_cast<uint8_t>(*p);
            size_t clen = 1;
            if ((c & 0xE0u) == 0xC0u) clen = 2;
            else if ((c & 0xF0u) == 0xE0u) clen = 3;
            else if ((c & 0xF8u) == 0xF0u) clen = 4;
            for (size_t k = 1; k < clen; ++k) { if (!p[k]) { clen = k; break; } }

            bool isCjk = false;
            if (clen == 3) {
                uint32_t cp = ((c & 0x0Fu) << 12) |
                              ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 6) |
                              (static_cast<uint8_t>(p[2]) & 0x3Fu);
                isCjk = (cp >= 0x4E00u && cp <= 0x9FFFu);
            }
            if (isCjk && prevChar && prevLen == 3) {
                char bg[8] = {};
                memcpy(bg, prevChar, 3);
                memcpy(bg + 3, p, 3);
                bg[6] = '\0';
                /* Skip common function-word bigrams */
                bool skip = (strstr("的是在了有和與及但而這那什怎麼為所以因為可以沒有", bg) != nullptr);
                if (!skip) {
                    bool found = false;
                    for (size_t i = 0; i < nCands; ++i) {
                        if (strcmp(cands[i].w, bg) == 0) {
                            if (cands[i].hits < 250) ++cands[i].hits;
                            found = true;
                            break;
                        }
                    }
                    if (!found && nCands < 32) {
                        memcpy(cands[nCands].w, bg, 7);
                        cands[nCands].hits = 1;
                        ++nCands;
                    }
                }
            }
            prevChar = isCjk ? p : nullptr;
            prevLen = isCjk ? clen : 0;
            p += clen;
        }
        for (size_t i = 0; i < nCands; ++i) {
            if (cands[i].hits >= 2) {
                boostWord(cands[i].w, static_cast<uint16_t>(cands[i].hits));
            }
        }
    }

    void learnSentMessage(const char *msg)
    {
        if (!msg || !msg[0]) return;
        const char *p = msg;
        const char *prevCjk = nullptr;
        size_t prevCjkLen = 0;
        while (*p) {
            uint8_t c = static_cast<uint8_t>(*p);
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
                char tok[16]{};
                size_t tl = 0;
                while (p[tl] && tl < 14) {
                    uint8_t ch = static_cast<uint8_t>(p[tl]);
                    if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                        (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
                        tok[tl] = p[tl]; ++tl;
                    } else break;
                }
                if (tl >= 2 && tl <= 12) {
                    tok[tl] = '\0';
                    boostWord(tok, 4u);
                }
                prevCjk = nullptr;
                prevCjkLen = 0;
                p += (tl > 0 ? tl : 1);
                continue;
            }
            size_t clen = 1;
            if ((c & 0xE0u) == 0xC0u) clen = 2;
            else if ((c & 0xF0u) == 0xE0u) clen = 3;
            else if ((c & 0xF8u) == 0xF0u) clen = 4;
            for (size_t k = 1; k < clen; ++k) { if (!p[k]) { clen = k; break; } }
            bool isCjk = false;
            if (clen == 3) {
                uint32_t cp = ((c & 0x0Fu) << 12) |
                              ((static_cast<uint8_t>(p[1]) & 0x3Fu) << 6) |
                              (static_cast<uint8_t>(p[2]) & 0x3Fu);
                isCjk = (cp >= 0x4E00u && cp <= 0x9FFFu);
            }
            if (isCjk && prevCjk && prevCjkLen == 3) {
                char bg[8]{};
                memcpy(bg, prevCjk, 3);
                memcpy(bg + 3, p, 3);
                bg[6] = '\0';
                if (strstr("的是在了有和與及但而這那什怎麼為所以因為可以沒有", bg) == nullptr) {
                    boostWord(bg, 2u);
                }
            }
            prevCjk = isCjk ? p : nullptr;
            prevCjkLen = isCjk ? clen : 0;
            p += clen;
        }
    }

    size_t matchAsciiPrefix(const char *prefix, const char **outWords, size_t maxOut) const
    {
        if (!prefix || !prefix[0] || !outWords || maxOut == 0) return 0;
        const size_t pLen = strlen(prefix);
        size_t cnt = 0;
        for (size_t i = 0; i < count_ && cnt < maxOut; ++i) {
            const char *w = words_[i].word;
            if (static_cast<unsigned char>(w[0]) >= 0x80u) continue;
            if (strlen(w) <= pLen) continue;
            bool match = true;
            for (size_t k = 0; k < pLen; ++k) {
                char a = prefix[k], b = w[k];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + 32);
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + 32);
                if (a != b) { match = false; break; }
            }
            if (match) outWords[cnt++] = w;
        }
        return cnt;
    }

    size_t matchLead(const char *leadChar, const char **outWords, size_t maxOut) const
    {
        if (!leadChar || !leadChar[0] || !outWords || maxOut == 0) return 0;
        const size_t lLen = strlen(leadChar);
        size_t cnt = 0;
        for (size_t i = 0; i < count_ && cnt < maxOut; ++i) {
            if (strncmp(words_[i].word, leadChar, lLen) == 0 && words_[i].word[lLen] != '\0') {
                outWords[cnt++] = words_[i].word + lLen;
            }
        }
        return cnt;
    }

    bool containsWord(const char *w) const
    {
        if (!w || !w[0]) return false;
        for (size_t i = 0; i < count_; ++i) {
            if (strcmp(words_[i].word, w) == 0) return true;
        }
        return false;
    }

    const LearnedWord *wordAt(size_t i) const { return (i < count_) ? &words_[i] : nullptr; }

    size_t exportCsv(char *out, size_t maxLen) const
    {
        if (!out || maxLen == 0) return 0;
        size_t pos = 0;
        for (size_t i = 0; i < count_; ++i) {
            int n = words_[i].key[0]
                ? snprintf(out + pos, maxLen - pos, "%s\t%u\t%s\n",
                           words_[i].word, static_cast<unsigned>(words_[i].score), words_[i].key)
                : snprintf(out + pos, maxLen - pos, "%s\t%u\n",
                           words_[i].word, static_cast<unsigned>(words_[i].score));
            if (n <= 0 || pos + static_cast<size_t>(n) >= maxLen) break;
            pos += static_cast<size_t>(n);
        }
        out[pos] = '\0';
        return pos;
    }

    size_t lookupCustomByKey(const char *preedit, const char **outWords, size_t maxOut, bool prefixMatch = false) const
    {
        if (!preedit || !preedit[0] || !outWords || maxOut == 0u) return 0u;
        const size_t plen = strlen(preedit);
        size_t outCnt = 0u;
        for (size_t i = 0; i < count_ && outCnt < maxOut; ++i) {
            if (!words_[i].key[0]) continue;
            bool match = prefixMatch ? (strncmp(words_[i].key, preedit, plen) == 0)
                                     : (strcmp(words_[i].key, preedit) == 0);
            if (match) outWords[outCnt++] = words_[i].word;
        }
        return outCnt;
    }

    void importCsv(const char *data)
    {
        count_ = 0;
        if (!data) return;
        const char *p = data;
        while (*p && count_ < kMaxWords) {
            const char *sep = strpbrk(p, "\n;");
            size_t len = sep ? static_cast<size_t>(sep - p) : strlen(p);
            if (len > 0) {
                char line[56] = {};
                size_t cp = (len < sizeof(line) - 1) ? len : (sizeof(line) - 1);
                memcpy(line, p, cp);
                char *f1 = strpbrk(line, "\t,");
                if (f1) {
                    *f1 = '\0';
                    size_t wlen = strlen(line);
                    while (wlen > 0 && (line[wlen - 1] == '\r' || line[wlen - 1] == ' ')) {
                        line[--wlen] = '\0';
                    }
                    char *scStr = f1 + 1;
                    char *f2 = strpbrk(scStr, "\t,");
                    if (f2) *f2 = '\0';
                    char *endp = nullptr;
                    long rawSc = strtol(scStr, &endp, 10);
                    if (wlen > 0 && wlen < sizeof(LearnedWord::word) && endp != scStr && rawSc > 0) {
                        memcpy(words_[count_].word, line, wlen + 1);
                        words_[count_].score = static_cast<uint16_t>(rawSc > 60000L ? 60000L : rawSc);
                        words_[count_].key[0] = '\0';
                        if (f2) {
                            const char *ksrc = f2 + 1;
                            while (*ksrc == ' ') ++ksrc;
                            size_t klen = strlen(ksrc);
                            while (klen > 0 && (ksrc[klen - 1] == '\r' || ksrc[klen - 1] == ' ')) --klen;
                            if (klen > 0 && klen < sizeof(LearnedWord::key)) {
                                memcpy(words_[count_].key, ksrc, klen);
                                words_[count_].key[klen] = '\0';
                            }
                        }
                        ++count_;
                    }
                }
            }
            if (!sep) break;
            p = sep + 1;
        }
    }

 private:
    LearnedWord words_[kMaxWords]{};
    size_t count_ = 0;
};

static constexpr AssocEntry kInitialism34Table[] = {
    {"vvs", "謝謝你"},
    {"ajw", "沒問題"},
    {"2uv", "等一下"},
    {"1cun", "不好意思"},
    {"aev", "沒關係"},
    {"jga", "為什麼"},
    {"ya1", "怎麼辦"},
    {"gagc", "什麼時候"},
    {"rwwf", "今天天氣"},
    {"vgx", "行事曆"},
    {"gbz", "輸入法"},
    {"tvf2", "重新啟動"},
    {"wfm1", "天氣預報"},
    {"5nga", "這是什麼"},
    {"212", "對不對"},
    {"g1g", "是不是"},
    {"5152", "知不知道"},
    {"v1v", "行不行"},
    {"s1s", "能不能"},
    {"u1u", "要不要"},
    {"c1c", "好不好"},
    {"1jt", "幫我查"},
    {"1jr", "幫我記"},
    {"1jn", "幫我算"},
    {"1jzu", "幫我翻譯"},
    {"1j5x", "幫我整理"},
    {"1jyr", "幫我總結"},
    {"jvr2", "我覺得"},
    {"duma", "可以嗎"},
};

/* Lookup 2-consonant initialism phrases (SD card first, then built-in table). */
inline size_t lookupInitialism2(const char *daqian2, const char **outWords, size_t maxOut,
                                const SdPhraseStore *sd = nullptr)
{
    if (!daqian2 || strlen(daqian2) != 2 || !outWords || maxOut == 0) return 0;
    if (!isZhuyinInitialDaqian(daqian2[0]) || !isZhuyinInitialDaqian(daqian2[1])) return 0;
    char norm[3] = {
        (daqian2[0] >= 'A' && daqian2[0] <= 'Z') ? static_cast<char>(daqian2[0] + 32) : daqian2[0],
        (daqian2[1] >= 'A' && daqian2[1] <= 'Z') ? static_cast<char>(daqian2[1] + 32) : daqian2[1],
        '\0',
    };
    size_t cnt = 0;
    if (sd && sd->isLoaded()) {
        cnt = sd->lookup(norm, outWords, maxOut);
    }
    static char s_initRing[12][24];
    for (size_t i = 0; i < sizeof(kInitialism2Table) / sizeof(kInitialism2Table[0]) && cnt < maxOut; ++i) {
        if (strcmp(kInitialism2Table[i].lead, norm) == 0) {
            const char *p = kInitialism2Table[i].followers;
            size_t ringIdx = 0;
            while (*p && cnt < maxOut && ringIdx < 12) {
                while (*p == ' ') ++p;
                if (!*p) break;
                size_t len = 0;
                while (p[len] && p[len] != ' ') ++len;
                if (len > 0 && len < sizeof(s_initRing[0])) {
                    memcpy(s_initRing[ringIdx], p, len);
                    s_initRing[ringIdx][len] = '\0';
                    bool dup = false;
                    for (size_t j = 0; j < cnt; ++j) {
                        if (strcmp(outWords[j], s_initRing[ringIdx]) == 0) { dup = true; break; }
                    }
                    if (!dup) {
                        outWords[cnt++] = s_initRing[ringIdx];
                        ++ringIdx;
                    }
                }
                p += len;
            }
            break;
        }
    }
    return cnt;
}

/* Extract last UTF-8 character from text; returns byte length (0 if empty). */
inline size_t lastUtf8Char(const char *text, char out[8])
{
    if (!text || !text[0]) { out[0] = '\0'; return 0; }
    size_t len = strlen(text);
    size_t i = len;
    while (i > 0) {
        --i;
        if ((static_cast<uint8_t>(text[i]) & 0xC0u) != 0x80u) break;
    }
    size_t clen = len - i;
    if (clen >= 8) clen = 7;
    memcpy(out, text + i, clen);
    out[clen] = '\0';
    return clen;
}

/* Lookup associative follow-up completions for a single lead UTF-8 char. */
inline size_t lookupAssoc(const char *lead_char, char out_items[][16], size_t max_items)
{
    if (!lead_char || !lead_char[0] || max_items == 0) return 0;
    for (const auto &e : kAssocTable) {
        if (strcmp(e.lead, lead_char) == 0) {
            size_t cnt = 0;
            const char *p = e.followers;
            while (*p && cnt < max_items) {
                while (*p == ' ') ++p;
                if (!*p) break;
                size_t l = 0;
                while (*p && *p != ' ') {
                    if (l + 1 < 16) out_items[cnt][l++] = *p;
                    ++p;
                }
                out_items[cnt][l] = '\0';
                if (l > 0) ++cnt;
            }
            return cnt;
        }
    }
    return 0;
}

inline size_t lastNUtf8Chars(const char *s, size_t nChars, char *out, size_t outCap) {
    if (!s || !*s || !out || outCap < 2 || nChars == 0) return 0;
    const char *starts[8] = {};
    size_t count = 0;
    const char *p = s;
    while (*p) {
        unsigned char c = (unsigned char)*p;
        size_t clen = 1;
        if ((c & 0xE0) == 0xC0) clen = 2;
        else if ((c & 0xF0) == 0xE0) clen = 3;
        else if ((c & 0xF8) == 0xF0) clen = 4;
        for (size_t k = 1; k < clen; ++k) {
            if (!p[k]) { clen = k; break; }
        }
        if (count < 8) {
            starts[count++] = p;
        } else {
            memmove(&starts[0], &starts[1], 7 * sizeof(starts[0]));
            starts[7] = p;
        }
        p += clen;
    }
    if (count < nChars) return 0;
    const char *begin = starts[count - nChars];
    size_t bytes = (size_t)(p - begin);
    if (bytes >= outCap) return 0;
    memcpy(out, begin, bytes);
    out[bytes] = '\0';
    return bytes;
}

inline size_t lookupInitialismN(const char *daqian, const char **outWords, size_t maxOut,
                                const SdPhraseStore *sd = nullptr)
{
    if (!daqian || !outWords || maxOut == 0) return 0;
    const size_t len = strlen(daqian);
    if (len < 2 || len > 4) return 0;
    if (len == 2) return lookupInitialism2(daqian, outWords, maxOut, sd);
    char norm[5]{};
    for (size_t i = 0; i < len; ++i) {
        if (!isZhuyinInitialDaqian(daqian[i])) return 0;
        norm[i] = (daqian[i] >= 'A' && daqian[i] <= 'Z') ? static_cast<char>(daqian[i] + 32) : daqian[i];
    }
    norm[len] = '\0';
    size_t cnt = 0;
    if (sd && sd->isLoaded()) {
        cnt = sd->lookup(norm, outWords, maxOut);
    }
    for (size_t i = 0; i < sizeof(kInitialism34Table) / sizeof(kInitialism34Table[0]) && cnt < maxOut; ++i) {
        if (strcmp(kInitialism34Table[i].lead, norm) == 0) {
            outWords[cnt++] = kInitialism34Table[i].followers;
        }
    }
    return cnt;
}


inline size_t lookupAssocContext(const char *fullText, const char **outWords, size_t maxOut,
                                 const SdPhraseStore *sd = nullptr,
                                 const ContextLearner *ctx = nullptr) {
    if (!fullText || !*fullText || !outWords || maxOut == 0) return 0;
    static char s_buf[8][24];
    size_t cnt = 0;

    /* 1. Learned context from Muse replies & user clicks */
    if (ctx) {
        char last1[8] = {};
        if (lastUtf8Char(fullText, last1) >= 3) {
            cnt += ctx->matchLead(last1, outWords + cnt, maxOut - cnt);
        }
    }

    /* 2. SD card contextual phrase completions (keyed by ">詞" or 2-char tail) */
    char tail2[16] = {};
    if (sd && sd->isLoaded() && lastNUtf8Chars(fullText, 2, tail2, sizeof(tail2)) >= 4) {
        const char *sdOut[8] = {};
        size_t sdn = sd->lookup(tail2, sdOut, 8);
        for (size_t i = 0; i < sdn && cnt < maxOut; ++i) {
            bool dup = false;
            for (size_t j = 0; j < cnt; ++j) if (strcmp(outWords[j], sdOut[i]) == 0) { dup = true; break; }
            if (!dup) outWords[cnt++] = sdOut[i];
        }
    }

    /* 3. Built-in 2-char contextual table */
    if (cnt < maxOut && lastNUtf8Chars(fullText, 2, tail2, sizeof(tail2)) >= 4) {
        for (size_t i = 0; i < sizeof(kAssoc2Table) / sizeof(kAssoc2Table[0]); ++i) {
            if (strcmp(kAssoc2Table[i].lead, tail2) == 0) {
                const char *p = kAssoc2Table[i].followers;
                size_t ringIdx = 0;
                while (*p && cnt < maxOut && ringIdx < 8) {
                    while (*p == ' ') ++p;
                    if (!*p) break;
                    size_t len = 0;
                    while (p[len] && p[len] != ' ') ++len;
                    if (len > 0 && len < sizeof(s_buf[0])) {
                        memcpy(s_buf[ringIdx], p, len);
                        s_buf[ringIdx][len] = '\0';
                        bool dup = false;
                        for (size_t j = 0; j < cnt; ++j) if (strcmp(outWords[j], s_buf[ringIdx]) == 0) { dup = true; break; }
                        if (!dup) {
                            outWords[cnt++] = s_buf[ringIdx];
                            ++ringIdx;
                        }
                    }
                    p += len;
                }
                break;
            }
        }
    }
    return cnt;
}

}  // namespace taurus_phrase
