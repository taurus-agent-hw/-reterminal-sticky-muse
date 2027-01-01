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
    {"改", "成 善 變 寫"},
    {"刪", "除 掉"},
    {"貼", "上 紙 條"},
    {"複", "製 習 雜"},
    {"傳", "送 給 檔 訊息"},
    {"寄", "信 給 出 達"},
    {"訂", "位 餐 購 閱"},
    {"預", "報 計 約 設"},
    {"裝", "置 修 滿"},
    {"修", "改 正 復 理"},
    {"轉", "換 帳 寄 接"},
    {"充", "電 滿 足"},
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
    {"早上", "好 開會 幾點 天氣"},
    {"晚上", "好 吃什麼 見面 回家"},
    {"下午", "開會 幾點 有空 行程"},
    {"需要", "幫忙 確認 調整 注意"},
    {"麻煩", "你 幫我 確認 一下"},
    {"會議", "記錄 摘要 時間 重點"},
    {"確認", "一下 時間 內容 進度"},
    {"安排", "行程 時間 會議 提醒"},
    {"問題", "排查 解決 確認 回報"},
    {"這個", "問題 方案 功能 週末"},
    {"板橋", "天氣 美食 交通 火車站"},
    {"週末", "行程 推薦 天氣 聚餐"},
    {"午餐", "吃什麼 推薦 便當"},
    {"晚餐", "吃什麼 推薦 聚餐"},
    {"系統", "更新 設定 狀態 異常"},
    {"專案", "進度 報告 追蹤 文件"},
    {"電池", "電量 充電 續航"},
    {"網路", "連線 異常 設定 速度"},
    {"更新", "版本 內容 紀錄 一下"},
    {"準備", "好了 開始 會議 資料"},
    {"摘要", "重點 內容 結論 一下"},
    {"改寫", "成更簡短 更專業 一下 語氣"},
    {"分析", "一下 原因 優缺點 風險"},
    {"檢查", "一下 錯誤 程式碼 邏輯"},
    {"比較", "一下 差異 優缺點 方案"},
    {"條列", "重點 步驟 優缺點 注意事項"},
    {"解釋", "一下 原理 意思 這個"},
    {"總結", "重點 一下 結論 大綱"},
    {"繼續", "執行 下一步 說明 補充"},
    {"步驟", "說明 清單 教學 確認"},
    {"範例", "程式碼 說明 給我 一個"},
    {"優化", "建議 一下 效能 寫法"},
    {"語氣", "更專業 更口語 更簡潔 更親切"},
    {"重點", "摘要 條列 整理 說明"},
    {"結論", "是什麼 摘要 整理 給我"},
    {"清單", "整理 檢查 條列 給我"},
    {"建議", "方案 做法 怎麼改 一下"},
    {"原因", "是什麼 分析 排查 說明"},
    {"差異", "比較 說明 在哪裡 表格"},
    {"大綱", "擬定 整理 擴寫 檢查"},
    {"草稿", "改寫 潤飾 檢查 幫我"},
    {"潤飾", "一下 語氣 更自然 更專業"},
    {"簡短", "一點 摘要 版本 改寫"},
    {"詳細", "說明 步驟 分析 比較"},
    {"修正", "錯誤 一下 這個問題 格式"},
    {"重構", "程式碼 一下 函式 結構"},
    {"擴寫", "內容 一段 說明 範例"},
    {"簡化", "一下 說明 程式碼 步驟"},
    {"補齊", "說明 細節 範例 註解"},
    {"註解", "加上 說明 繁體中文 補齊"},
    {"測試", "案例 腳本 一下 驗證"},
    {"驗證", "結果 一下 邏輯 格式"},
    {"輸出", "格式 表格 清單 摘要"},
    {"格式", "調整 檢查 表格 統一"},
    {"表格", "整理 比較 輸出 給我"},
    {"結構", "說明 調整 清楚 簡化"},
    {"排查", "原因 錯誤 一下 步驟"},
    {"評估", "方案 風險 優缺點 一下"},
    {"拆解", "步驟 任務 問題 說明"},
    {"補充", "說明 細節 範例 資料"},
    {"對照", "表格 差異 一下 比較"},
    {"推導", "過程 步驟 一下 結果"},
    {"風險", "評估 說明 怎麼避 注意"},
    {"方案", "比較 建議 評估 選擇"},
    {"需求", "整理 確認 分析 拆解"},
    {"思路", "整理 說明 清晰 步驟"},
    {"邏輯", "檢查 清楚 修正 驗證"},
    {"細節", "補充 說明 檢查 確認"},
    {"規劃", "步驟 時程 方案 一下"},
    {"彙整", "重點 資料 清單 摘要"},
    {"歸納", "重點 結論 一下 原因"},
    {"舉例", "說明 一下 給我看 補充"},
    {"模擬", "一下 對話 情境 結果"},
    {"對比", "差異 表格 一下 優缺點"},
    {"精簡", "一下 內容 說明 重點"},
    {"轉換", "格式 一下 表格 語言"},
    {"撰寫", "草稿 內容 說明 報告"},
    {"校對", "一下 錯字 語氣 格式"},
    {"診斷", "問題 原因 一下 錯誤"},
    {"審視", "一下 邏輯 內容 方案"},
    {"搜尋", "一下 資料 最新 相關"},
    {"查詢", "一下 資料 狀態 紀錄"},
    {"同步", "一下 更新 檔案 進度"},
    {"執行", "一下 測試 檢查 步驟"},
    {"匯出", "檔案 表格 報表 紀錄"},
    {"打包", "一下 檔案 版本 壓縮"},
    {"預測", "趨勢 結果 風險 一下"},
    {"計算", "一下 成本 比例 差異"},
    {"整合", "資料 意見 方案 內容"},
    {"推薦", "幾個 一下 方案 工具"},
    {"說明", "一下 原因 步驟 差異"},
    {"提示", "詞彙 一下 重點 範例"},
    {"生成", "一下 內容 草稿 圖片"},
    {"編譯", "一下 測試 通過 錯誤"},
    {"部署", "一下 步驟 流程 設定"},
    {"除錯", "一下 原因 日誌 步驟"},
    {"回顧", "一下 重點 進度 紀錄"},
    {"統計", "一下 數據 數量 結果"},
    {"追蹤", "進度 問題 狀態 紀錄"},
    {"分類", "一下 整理 清單 項目"},
    {"篩選", "一下 條件 資料 項目"},
    {"排序", "一下 順序 優先 結果"},
    {"記錄", "一下 重點 進度 結果"},
    {"回覆", "一下 內容 草稿 語氣"},
    {"下載", "檔案 連結 一下 版本"},
    {"上傳", "檔案 同步 一下 備份"},
    {"備份", "一下 檔案 資料 版本"},
    {"還原", "一下 版本 設定 備份"},
    {"安裝", "步驟 一下 套件 指令"},
    {"移除", "一下 多餘 項目 檔案"},
    {"合併", "一下 資料 檔案 內容"},
    {"拆分", "一下 步驟 模組 內容"},
    {"縮短", "一下 內容 長度 時間"},
    {"調整", "一下 語氣 格式 順序"},
    {"校驗", "一下 格式 數據 結果"},
    {"核對", "一下 清單 數據 內容"},
    {"複製", "一下 內容 程式碼 連結"},
    {"貼上", "內容 一下 程式碼 文字"},
    {"刪除", "一下 檔案 項目 紀錄"},
    {"新增", "一下 項目 功能 欄位"},
    {"修改", "一下 內容 參數 設定"},
    {"替換", "一下 文字 內容 變數"},
    {"套用", "一下 設定 補丁 格式"},
    {"取消", "一下 排程 設定 操作"},
    {"暫停", "一下 排程 執行 任務"},
    {"重啟", "一下 服務 系統 裝置"},
    {"重新", "整理 計算 執行 產生"},
    {"自動", "整理 同步 備份 執行"},
    {"忽略", "這個 一下 錯誤 警告"},
    {"略過", "一下 這步 錯誤 檢查"},
    {"保留", "一下 原本 格式 內容"},
    {"恢復", "一下 預設 原本 備份"},
    {"重置", "一下 設定 參數 系統"},
    {"清空", "一下 內容 快取 紀錄"},
    {"開啟", "一下 功能 設定 檔案"},
    {"關閉", "一下 功能 通知 視窗"},
    {"切換", "一下 模式 語言 帳號"},
    {"連接", "一下 裝置 網路 系統"},
    {"斷開", "一下 連線 裝置 網路"},
    {"匯入", "一下 檔案 資料 設定"},
    {"儲存", "一下 檔案 設定 結果"},
    {"讀取", "一下 檔案 內容 資料"},
    {"寫入", "一下 檔案 資料 紀錄"},
    {"載入", "一下 資料 設定 詞庫"},
    {"刷新", "一下 頁面 狀態 畫面"},
    {"清理", "一下 快取 空間 資料"},
    {"壓縮", "一下 檔案 內容 圖片"},
    {"解壓", "一下 檔案 縮檔 內容"},
    {"加密", "一下 檔案 內容 資料"},
    {"解密", "一下 檔案 內容 資料"},
    {"授權", "一下 存取 帳號 權限"},
    {"登出", "一下 帳號 系統 裝置"},
    {"登入", "一下 帳號 系統 網站"},
    {"註冊", "一下 帳號 服務 功能"},
    {"綁定", "一下 帳號 裝置 信箱"},
    {"解除", "一下 綁定 安裝 限制"},
    {"訂閱", "一下 通知 服務 電子報"},
    {"退訂", "一下 通知 信件 電子報"},
    {"封存", "一下 信件 對話 專案"},
    {"置頂", "一下 訊息 筆記 項目"},
    {"分享", "一下 連結 檔案 內容"},
    {"轉發", "一下 信件 訊息 連結"},
    {"標記", "一下 重點 已讀 完成"},
    {"完成", "了嗎 一下 設定 任務"},
    {"開始", "一下 執行 專案 分析"},
    {"結束", "一下 對話 任務 會議"},
    {"停止", "一下 執行 輸出 通知"},
    {"重試", "一下 連線 執行 上傳"},
    {"發送", "一下 訊息 信件 通知"},
    {"接收", "一下 訊息 信件 資料"},
    {"轉譯", "一下 內容 文字 語音"},
    {"識別", "一下 內容 文字 語音"},
    {"偵測", "一下 錯誤 異常 狀態"},
    {"監控", "一下 狀態 效能 系統"},
    {"通知", "一下 我 大家 系統"},
    {"匯總", "一下 重點 結果 資料"},
    {"列點", "整理 說明 摘要 輸出"},
    {"萃取", "重點 資訊 關鍵 資料"},
    {"提取", "重點 資訊 關鍵 文字"},
    {"示範", "一下 步驟 範例 用法"},
    {"引導", "一下 步驟 思考 教學"},
    {"推論", "一下 原因 結果 邏輯"},
    {"排版", "一下 格式 整理 優化"},
    {"附註", "說明 來源 資料 提醒"},
    {"策略", "建議 分析 規劃 調整"},
    {"選項", "比較 清單 建議 說明"},
    {"限制", "條件 範圍 長度 格式"},
    {"情境", "模擬 分析 說明 假設"},
    {"撤銷", "動作 變更 操作 指令"},
    {"復原", "狀態 資料 變更 版本"},
    {"縮寫", "一下 內容 標題 說明"},
    {"風格", "調整 建議 轉換 統一"},
    {"長度", "限制 調整 精簡 檢查"},
    {"回饋", "整理 意見 摘要 建議"},
    {"評分", "標準 建議 比較 結果"},
    {"架構", "設計 分析 說明 規劃"},
    {"標題", "建議 優化 產生 修改"},
    {"指令", "範例 說明 產生 檢查"},
    {"參數", "說明 調整 檢查 設定"},
    {"紀錄", "整理 查詢 匯總 備份"},
    {"備註", "說明 補充 資料 事項"},
    {"主題", "建議 分析 規劃 整理"},
    {"欄位", "說明 格式 新增 檢查"},
    {"函式", "說明 實作 優化 測試"},
    {"模組", "設計 拆分 說明 測試"},
    {"套件", "安裝 更新 版本 相依"},
    {"版本", "更新 比較 紀錄 升級"},
    {"日誌", "查詢 分析 整理 備份"},
    {"補丁", "套用 驗證 產生 打包"},
    {"效能", "分析 優化 測試 比較"},
    {"延遲", "分析 降低 優化 測試"},
    {"快取", "清除 更新 策略 命中"},
    {"權限", "設定 檢查 申請 控管"},
    {"憑證", "更新 驗證 設定 備份"},
    {"金鑰", "產生 更換 備份 保管"},
    {"環境", "設定 變數 檢查 部署"},
    {"流程", "優化 設計 說明 簡化"},
    {"階段", "規劃 目標 成果 檢查"},
    {"進度", "追蹤 匯總 更新 回報"},
    {"時程", "規劃 調整 確認 追蹤"},
    {"預算", "估算 規劃 控制 比較"},
    {"成本", "分析 估算 降低 比較"},
    {"檢核", "清單 項目 結果 標準"},
    {"審核", "通過 意見 流程 結果"},
    {"規格", "說明 確認 設計 比較"},
    {"驗收", "標準 條件 清單 通過"},
    {"假設", "驗證 條件 情境 說明"},
    {"依據", "說明 整理 補充 檢查"},
    {"來源", "引用 查證 標註 清單"},
    {"引用", "來源 格式 確認 整理"},
    {"指標", "追蹤 比較 定義 分析"},
    {"成效", "評估 比較 數據 報告"},
    {"趨勢", "分析 觀察 比較 預測"},
    {"異常", "排查 處理 通知 紀錄"},
    {"告警", "設定 通知 排查 確認"},
    {"備援", "方案 機制 測試 切換"},
    {"交付", "日期 成果 清單 確認"},
    {"協作", "流程 分工 平台 效率"},
    {"複查", "結果 細節 清單 問題"},
    {"對齊", "目標 需求 認知 規格"},
    {"收斂", "方向 結論 範圍 意見"},
    {"盤點", "清單 資源 現況 缺口"},
    {"缺口", "分析 盤點 補強 追蹤"},
    {"分工", "明細 責任 表單 協作"},
    {"優先", "順序 處理 評估 級別"},
    {"精煉", "文字 內容 摘要 語句"},
    {"定稿", "確認 版本 發布 歸檔"},
    {"過濾", "條件 雜訊 規則 結果"},
    {"釐清", "問題 需求 邊界 責任"},
    {"權衡", "利弊 風險 成本 效能"},
    {"決策", "依據 建議 樹 紀錄"},
    {"檢索", "關鍵字 資料 範圍 結果"},
    {"歸檔", "紀錄 資料夾 備份 版本"},
    {"標註", "重點 來源 欄位 顏色"},
    {"推演", "步驟 情境 邏輯 結果"},
    {"估算", "成本 時程 資源 誤差"},
    {"檢討", "成效 原因 改善 流程"},
    {"調校", "參數 效能 權重 門檻"},
    {"實作", "細節 步驟 方案 驗證"},
    {"發布", "版本 紀錄 說明 排程"},
    {"解析", "結構 語法 欄位 日誌"},
    {"文件", "內容 摘要 範本 版本"},
    {"報告", "架構 結論 數據 摘要"},
    {"簡報", "大綱 頁數 重點 圖表"},
    {"範本", "格式 欄位 內容 範例"},
    {"腳本", "指令 參數 邏輯 測試"},
    {"語法", "錯誤 規範 檢查 修正"},
    {"條件", "判斷 篩選 邊界 觸發"},
    {"邊界", "條件 測試 案例 數值"},
    {"例外", "處理 錯誤 捕捉 狀況"},
    {"相容", "版本 系統 介面 格式"},
    {"遷移", "資料 計畫 步驟 驗證"},
    {"降級", "版本 方案 風險 回復"},
    {"回滾", "版本 狀態 變更 紀錄"},
    {"容錯", "機制 處理 測試 設計"},
    {"超時", "設定 處理 錯誤 重試"},
    {"限流", "策略 門檻 流量 保護"},
    {"降載", "策略 流量 服務 恢復"},
    {"分片", "策略 索引 資料 效能"},
    {"索引", "欄位 查詢 效能 重建"},
    {"排錯", "步驟 原因 日誌 驗證"},
    {"驗算", "數據 公式 結果 誤差"},
    {"審閱", "內容 意見 修改 確認"},
    {"潤稿", "語氣 用詞 結構 流暢"},
    {"校稿", "錯字 標點 格式 一致"},
    {"提問", "方向 重點 條件 釐清"},
    {"追問", "細節 原因 依據 舉例"},
    {"答覆", "重點 內容 依據 建議"},
    {"舉證", "數據 案例 來源 說明"},
    {"檢視", "內容 細節 紀錄 差異"},
    {"覆核", "數據 結果 條件 版本"},
    {"匯報", "進度 結論 重點 風險"},
    {"梳理", "脈絡 問題 需求 流程"},
    {"聚焦", "問題 重點 目標 範圍"},
    {"比對", "差異 版本 內容 欄位"},
    {"預約", "時間 地點 對象 事項"},
    {"延後", "時間 排程 期限 交付"},
    {"提前", "準備 完成 通知 交付"},
    {"查核", "紀錄 來源 數據 項目"},
    {"預估", "時間 成本 風險 數量"},
    {"估時", "範圍 資源 風險 緩衝"},
    {"排期", "時程 順序 里程 資源"},
    {"指派", "任務 對象 期限 權限"},
    {"交接", "事項 文件 權限 時程"},
    {"發散", "想法 方案 角度 選項"},
    {"分群", "條件 標籤 對象 結果"},
    {"彙總", "數據 欄位 報表 結果"},
    {"抽樣", "比例 樣本 範圍 檢驗"},
    {"演繹", "推論 邏輯 條件 結果"},
    {"收尾", "步驟 檢查 紀錄 通知"},
    {"覆寫", "檔案 內容 設定 版本"},
    {"停用", "功能 排程 權限 服務"},
    {"重設", "設定 密碼 狀態 連線"},
    {"簽核", "流程 權限 文件 紀錄"},
    {"掛載", "目錄 磁碟 裝置 映像"},
    {"卸載", "目錄 磁碟 模組 裝置"},
    {"輪詢", "狀態 佇列 裝置 間隔"},
    {"推播", "通知 訊息 更新 警報"},
    {"核准", "申請 權限 預算 流程"},
    {"駁回", "申請 請求 變更 提案"},
    {"校準", "參數 觸控 螢幕 數據"},
    {"捕獲", "例外 錯誤 訊號 封包"},
    {"回溯", "原因 版本 紀錄 問題"},
    {"隔離", "環境 風險 問題 專案"},
    {"複核", "結果 數據 欄位 內容"},
    {"抽檢", "樣本 品質 流程 結果"},
    {"編碼", "格式 字元 內容 規則"},
    {"解碼", "格式 字元 封包 結果"},
    {"反查", "索引 來源 紀錄 關聯"},
    {"跳轉", "頁面 章節 連結 位置"},
    {"摺疊", "區塊 清單 選單 內容"},
    {"展開", "區塊 清單 細節 選單"},
    {"佇列", "任務 訊息 長度 順序"},
    {"排隊", "任務 等候 順序 時間"},
    {"熔斷", "機制 保護 閾值 恢復"},
    {"重連", "機制 間隔 次數 狀態"},
    {"逾時", "處理 重試 設定 警告"},
    {"斷線", "重連 原因 狀態 通知"},
    {"熱更", "韌體 設定 模組 狀態"},
    {"冷啟", "時間 流程 狀態 測試"},
    {"壓測", "報告 結果 指標 負載"},
    {"燒錄", "韌體 影像 裝置 驗證"},
    {"量測", "數據 誤差 功耗 延遲"},
    {"取樣", "頻率 數據 間隔 結果"},
    {"濾波", "參數 訊號 雜訊 處理"},
    {"校時", "來源 誤差 週期 狀態"},
    {"排氣", "風扇 溫度 散熱 異常"},
    {"休眠", "模式 喚醒 功耗 時間"},
    {"喚醒", "來源 條件 延遲 模式"},
    {"省電", "模式 策略 設定 效益"},
    {"超頻", "風險 散熱 設定 穩定"},
    {"降頻", "保護 溫度 策略 效能"},
    {"防抖", "參數 延遲 觸控 按鍵"},
    {"消隱", "區域 刷新 邊界 時間"},
    {"反白", "顯示 選取 狀態 樣式"},
    {"置中", "對齊 排版 顯示 位置"},
    {"跳過", "步驟 檢查 項目 繼續"},
    {"鎖定", "版本 格式 範圍 狀態"},
    {"解鎖", "權限 限制 功能 狀態"},
    {"啟用", "功能 模式 選項 排程"},
    {"掛起", "任務 流程 等待 狀態"},
    {"續跑", "任務 排程 流程 進度"},
    {"封裝", "模組 壓縮 檔案 介面"},
    {"稽核", "紀錄 規則 安全 結果"},
    {"回報", "進度 結果 異常 狀態"},
    {"擴充", "詞庫 功能 容量 模組"},
    {"增補", "詞條 說明 測試 內容"},
    {"重建", "索引 環境 專案 快取"},
    {"截圖", "存檔 分享 畫面 標註"},
    {"語音", "輸入 辨識 訊息 播放"},
    {"字型", "大小 清晰 替換 設定"},
    {"亮度", "調整 偏暗 偏亮 設定"},
    {"背光", "開啟 關閉 亮度 省電"},
    {"待機", "時間 模式 省電 耗電"},
    {"充電", "完成 速度 線材 狀態"},
    {"電量", "剩餘 偏低 顯示 警告"},
    {"續航", "表現 時間 評估 省電"},
    {"韌體", "更新 版本 燒錄 回滾"},
    {"觸控", "靈敏 偏移 去抖 校正"},
    {"快照", "建立 還原 備份 比對"},
    {"連線", "成功 失敗 逾時 穩定"},
    {"配對", "成功 失敗 解除 裝置"},
    {"藍牙", "開啟 關閉 連線 配對"},
    {"訊號", "微弱 穩定 中斷 強度"},
    {"帳號", "登入 登出 綁定 密碼"},
    {"鬧鐘", "設定 響起 關閉 延後"},
    {"計時", "開始 暫停 結束 重置"},
    {"待辦", "清單 事項 完成 新增"},
    {"筆記", "新增 編輯 搜尋 同步"},
    {"書籤", "新增 移除 分類 同步"},
    {"收藏", "清單 取消 加入 檢視"},
    {"歷史", "紀錄 查詢 清除 瀏覽"},
    {"音量", "調高 調低 靜音 設定"},
    {"靜音", "開啟 關閉 模式 狀態"},
    {"播放", "暫停 停止 繼續 列表"},
    {"閱讀", "模式 進度 書籤 紀錄"},
    {"書架", "新增 移除 排序 同步"},
    {"章節", "切換 目錄 上一 下一"},
    {"燈光", "開啟 關閉 調亮 調暗"},
    {"開關", "切換 狀態 控制 排程"},
    {"溫度", "設定 偏高 偏低 偵測"},
    {"濕度", "偏高 偏低 除濕 偵測"},
    {"空調", "開啟 關閉 溫度 除濕"},
    {"門鎖", "上鎖 解鎖 狀態 警報"},
    {"窗簾", "開啟 關閉 半開 排程"},
    {"插座", "開啟 關閉 功率 排程"},
    {"攝影", "鏡頭 錄影 畫面 回放"},
    {"錄影", "開始 停止 回放 存檔"},
    {"感測", "數據 數值 狀態 異常"},
    {"警報", "觸發 解除 聲音 通知"},
    {"巡檢", "任務 排程 紀錄 狀態"},
    {"定位", "開啟 關閉 誤差 更新"},
    {"導航", "路線 時間 規劃 結束"},
    {"交通", "路況 資訊 轉乘 時間"},
    {"停車", "位置 費用 空位 紀錄"},
    {"發票", "載具 統編 明細 對獎"},
};

/* Built-in 2-consonant Zhuyin initialism table (雙字聲母簡拼: e.g. ㄊㄐ = wr -> 推薦 統計 條件) */
static constexpr AssocEntry kInitialism2Table[] = {
    {"12", "表達 不斷 不對 不等"},
    {"15", "幫助 保證 標準 部長"},
    {"1a", "幫忙 表面 部門 報名"},
    {"1c", "保護 不會 變化 不好"},
    {"1e", "報告 表格 保管 包括"},
    {"1f", "抱歉 並且 板橋 補齊"},
    {"1g", "不是 表示 博士 比賽 幫助"},
    {"1n", "比賽 鼻塞"},
    {"1r", "比較 筆記 背景 編輯"},
    {"1v", "表現 必須 不行 冰雪"},
    {"1w", "不同 白天 拜託 擺脫"},
    {"1x", "保留 比例 不了 辦理"},
    {"1y", "步驟 不在 不早"},
    {"1z", "辦法 不妨 部分 步伐"},
    {"21", "對比 代表 打包 地板"},
    {"25", "地址 對照 當中"},
    {"2a", "代碼 動漫 店面"},
    {"2c", "對話 電話 等候 導航"},
    {"2e", "大概 德國 動工 蛋糕"},
    {"2f", "當前 地區 短期 道歉"},
    {"2g", "但是 電視 都市 讀書"},
    {"2r", "大家 登記 道具 典故"},
    {"2s", "大腦 當年 電腦"},
    {"2v", "大學 對象 擔心 底下"},
    {"2w", "地鐵 地圖 動態 電梯"},
    {"2x", "道理 動力 帶領 獨立"},
    {"2y", "都在 動作 打造"},
    {"51", "準備 直播 支部 指標"},
    {"52", "知道 真的 找到 制度"},
    {"55", "政治"},
    {"5a", "證明 著名 這麼 招募"},
    {"5c", "正好 轉換"},
    {"5e", "中國 照顧 這個"},
    {"5f", "正確 之前 爭取"},
    {"5g", "只是 知識 指示 正式"},
    {"5r", "直接 之間"},
    {"5s", "智能 指南 只能"},
    {"5v", "中心 執行"},
    {"5w", "主題 狀態 整體"},
    {"5x", "整理 質量 治療"},
    {"5y", "正在 製作"},
    {"a1", "明白 目標"},
    {"a2", "密度 馬達 目的"},
    {"a5", "每週"},
    {"ac", "美好 買回 模糊"},
    {"ae", "美國 每個 敏感 買過"},
    {"af", "目前 明確 默契"},
    {"ag", "馬上 沒事 模式 美食"},
    {"ar", "面積 美景"},
    {"av", "明顯 模型 夢想 描寫"},
    {"aw", "明天 每天 媒體"},
    {"ax", "美麗 忙碌 魅力 目錄"},
    {"b1", "日本 讓步"},
    {"b2", "熱點 熱度 認定"},
    {"be", "如果 人工 軟體 認可"},
    {"br", "日記 軟體 人家 榮景"},
    {"bv", "人心 運行 認識 熱心"},
    {"c1", "航班 夥伴 懷抱"},
    {"c2", "回答 活動 獲得 回到"},
    {"c5", "或者 繪製"},
    {"ce", "韓國 合格 皇宮 回歸"},
    {"cf", "好奇 還錢 紅旗"},
    {"cg", "還是 核實 或是"},
    {"cr", "環境 回家 匯集 合計"},
    {"cv", "核心 歡喜 化學"},
    {"cw", "話題 合同 互通 後天"},
    {"cx", "合理 活力 忽略"},
    {"d1", "空白 看板 靠北"},
    {"d2", "肯定 看待 開燈 擴大"},
    {"d5", "控制 擴展"},
    {"df", "空氣 開啟 客氣"},
    {"dg", "考試 可是 開始"},
    {"dr", "空間 看見 快捷 科技"},
    {"dv", "開心 科學 可惜"},
    {"dw", "開頭 客廳 課題"},
    {"dx", "快樂 考慮 開朗"},
    {"e1", "改變 公布 根本 隔壁"},
    {"e2", "高度 感動 固定 規定"},
    {"e5", "關注"},
    {"ef", "過去 感情 歌曲"},
    {"eg", "故事 股市"},
    {"er", "國家 感覺 根據"},
    {"ev", "感謝 更新 共享 關心"},
    {"ew", "溝通 共同 過頭"},
    {"ex", "管理 鼓勵 規律 過濾"},
    {"f1", "全部 區別 情報"},
    {"f2", "確定 啟動 期待 取得"},
    {"f5", "其中 慶祝"},
    {"fe", "奇怪"},
    {"fg", "其實 趨勢 確實"},
    {"fr", "前景 清潔 請教"},
    {"fv", "清晰 期限 情形"},
    {"g1", "上班 手錶 失敗 設備"},
    {"g2", "設定 收到 商店 時代"},
    {"g5", "設置"},
    {"gc", "生活 適合 社會 說話"},
    {"ge", "施工"},
    {"gf", "申請 社區 失去"},
    {"gr", "時間 世界 數據 設計"},
    {"gv", "實現 首席 視訊"},
    {"gw", "身體 實體 試圖 手頭"},
    {"gx", "勝利 梳理 實力 數量"},
    {"h1", "財報 慘敗 參拜"},
    {"h2", "菜單 詞典"},
    {"he", "採購 參觀 菜根"},
    {"hg", "測試"},
    {"hr", "參加 曾經"},
    {"hx", "材料 策略 測量"},
    {"n1", "雖然 搜尋 隨便 鬆綁"},
    {"n2", "速度 鎖定 隧道"},
    {"ne", "思考 速度 似乎 散步"},
    {"ng", "事實 損失 搜索 宿舍"},
    {"nr", "隨機 雖然 設計 算計"},
    {"nx", "思路 森林 算了 素食"},
    {"q1", "陪伴 跑步 普遍 排版"},
    {"q2", "判斷 排隊 片段"},
    {"q5", "拍照 批准 配置 品質"},
    {"qe", "評估 蘋果 排骨 破關"},
    {"qr", "評價 破解 平均 普及"},
    {"r1", "基本 舉辦 進步 簡報"},
    {"r2", "簡單 決定 街道 角度"},
    {"r5", "記者 集中 價值 機制"},
    {"rc", "計畫 機會 結合 交換"},
    {"re", "結果 結構 經過 價格"},
    {"rg", "就是 介紹 精神 技術 結束"},
    {"rr", "解決 經濟 家具 季節"},
    {"rv", "進行 繼續 舉行"},
    {"rw", "今天 交通 具體"},
    {"rx", "紀錄 距離 經理 交流"},
    {"s1", "南部"},
    {"s2", "濃度 難度 內定"},
    {"s5", "內政 哪種"},
    {"sc", "你好 腦海"},
    {"se", "能夠 那個 難過"},
    {"sf", "年前 年輕 內勤 拿去"},
    {"sg", "你是"},
    {"sr", "年紀 內建"},
    {"t1", "出版 差別 初步 城堡"},
    {"t2", "傳達 程度"},
    {"t5", "重置 充值 重整"},
    {"tc", "重合 窗戶"},
    {"te", "成功 超過 成果"},
    {"tr", "成績 場景 傳記"},
    {"tv", "出現 查詢 持續 程序"},
    {"tw", "抽屜 傳統 衝突"},
    {"tx", "處理 潮流 出來 成立"},
    {"v1", "宣布 相比"},
    {"v2", "行動 想到 兄弟 現代"},
    {"vc", "喜歡 消耗 學會"},
    {"ve", "相關 修改 香港 效果"},
    {"vg", "顯示 先生"},
    {"vr", "新建 細節"},
    {"vv", "謝謝 學習 訊息 休息 信心"},
    {"vw", "系統 協調"},
    {"vx", "下來 效率 下列 訓練"},
    {"w1", "台北 同步 特別"},
    {"w2", "團隊 態度"},
    {"w5", "通知 調整 體制"},
    {"wc", "體會 聽話 退回 調換"},
    {"we", "提供 通過 提高 透過"},
    {"wf", "天氣 聽取 提前"},
    {"wg", "同時 提示 圖書"},
    {"wr", "推薦 統計 條件 提交 調節"},
    {"wv", "提醒 體現 通信 貼心"},
    {"ww", "天天 團體"},
    {"x1", "老闆 類別 禮拜 旅伴"},
    {"x2", "亮度 兩點 領隊"},
    {"x5", "錄製 勵志 良知"},
    {"xe", "兩個 樂觀"},
    {"xr", "連結 理解 邏輯 零件"},
    {"xv", "類型 路線 練習"},
    {"y1", "資本 總部 嘴巴"},
    {"y2", "自動 做到"},
    {"ye", "最高 總共 資格 足夠"},
    {"yg", "總是 早上 暫時 姿勢"},
    {"yr", "自己 最近 增加 總計"},
    {"z1", "方便 發布"},
    {"z2", "負擔 沸點 放大"},
    {"z5", "發展 複製 防止"},
    {"ze", "風格 分割 返國"},
    {"zf", "放棄 夫妻 風氣"},
    {"zr", "附近 風景 分解 放假"},
    {"zv", "發現 分析 方向 風險"},
    {"zx", "分類 法律 福利"},
};

/* Check if ASCII key is one of the 21 Zhuyin consonant initials in Daqian layout. */
inline bool isZhuyinInitialDaqian(char c)
{
    const uint8_t u = static_cast<uint8_t>(c);
    if (u >= 128u) return false;
    constexpr uint64_t kLo = 0x0026000000000000ULL;
    constexpr uint64_t kHi = 0x07de41fe07de41feULL;
    return (u < 64u) ? (((kLo >> u) & 1ULL) != 0ULL) : (((kHi >> (u - 64u)) & 1ULL) != 0ULL);
}

/* True if Daqian key is a Zhuyin initial consonant OR medial (u=ㄧ, j=ㄨ, m=ㄩ) for zero-initial syllables. */
inline bool isZhuyinLeadDaqian(char c)
{
    const uint8_t u = static_cast<uint8_t>(c);
    if (u >= 128u) return false;
    constexpr uint64_t kLo = 0x0026000000000000ULL;
    constexpr uint64_t kHi = 0x07fe65fe07fe65feULL;
    return (u < 64u) ? (((kLo >> u) & 1ULL) != 0ULL) : (((kHi >> (u - 64u)) & 1ULL) != 0ULL);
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
            /* Non-Bopomofo UTF-8 (e.g. CJK lead char): copy raw without advancing past NUL */
            size_t clen = 1;
            uint8_t c = static_cast<uint8_t>(*p);
            if ((c & 0xE0u) == 0xC0u) clen = 2;
            else if ((c & 0xF0u) == 0xE0u) clen = 3;
            else if ((c & 0xF8u) == 0xF0u) clen = 4;
            size_t avail = 0;
            while (avail < clen && p[avail] != '\0') ++avail;
            if (avail < clen) {
                /* Truncated UTF-8 sequence at end of input: stop cleanly without OOB read */
                break;
            }
            if (out + avail >= dstCap) break;
            for (size_t k = 0; k < avail; ++k) {
                dst[out++] = p[k];
            }
            p += avail;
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
        const bool io_err = (ferror(fp) != 0) || (got != rawSz);
        fclose(fp);
        if (io_err) {
            freePsram(buf);
            freePsram(ents);
            return false;
        }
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
                if (len > 0 && len < sizeof(lookupRing_[0])) {
                    memcpy(lookupRing_[cnt], vp, len);
                    lookupRing_[cnt][len] = '\0';
                    outWords[cnt] = lookupRing_[cnt];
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
    mutable char lookupRing_[16][24]{};
};

/* ===== Conversational Context Learner (Learns phrases from Muse replies & clicks) ===== */
class ContextLearner {
 public:
    static constexpr size_t kMaxWords = 48u;
    struct LearnedWord {
        char word[16]{};
        uint16_t score = 0;
    };

    void clear() { count_ = 0; }
    size_t count() const { return count_; }

    static bool isValidUtf8(const char *s, size_t len)
    {
        size_t i = 0;
        while (i < len) {
            uint8_t b = static_cast<uint8_t>(s[i]);
            size_t cl = 1u;
            if (b < 0x80u) {
                if (b < 0x20u || b == 0x7Fu) return false;
            } else if ((b & 0xE0u) == 0xC0u) {
                cl = 2u;
                if (i + 1u >= len || (static_cast<uint8_t>(s[i + 1u]) & 0xC0u) != 0x80u) return false;
                uint32_t cp = ((b & 0x1Fu) << 6) | (static_cast<uint8_t>(s[i + 1u]) & 0x3Fu);
                if (cp < 0x80u) return false;
            } else if ((b & 0xF0u) == 0xE0u) {
                cl = 3u;
                if (i + 2u >= len || (static_cast<uint8_t>(s[i + 1u]) & 0xC0u) != 0x80u ||
                    (static_cast<uint8_t>(s[i + 2u]) & 0xC0u) != 0x80u) return false;
                uint32_t cp = ((b & 0x0Fu) << 12) | ((static_cast<uint8_t>(s[i + 1u]) & 0x3Fu) << 6) |
                              (static_cast<uint8_t>(s[i + 2u]) & 0x3Fu);
                if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) return false;
            } else if ((b & 0xF8u) == 0xF0u) {
                cl = 4u;
                if (i + 3u >= len || (static_cast<uint8_t>(s[i + 1u]) & 0xC0u) != 0x80u ||
                    (static_cast<uint8_t>(s[i + 2u]) & 0xC0u) != 0x80u ||
                    (static_cast<uint8_t>(s[i + 3u]) & 0xC0u) != 0x80u) return false;
                uint32_t cp = ((b & 0x07u) << 18) | ((static_cast<uint8_t>(s[i + 1u]) & 0x3Fu) << 12) |
                              ((static_cast<uint8_t>(s[i + 2u]) & 0x3Fu) << 6) |
                              (static_cast<uint8_t>(s[i + 3u]) & 0x3Fu);
                if (cp < 0x10000u || cp > 0x10FFFFu) return false;
            } else {
                return false;
            }
            i += cl;
        }
        return i == len;
    }

    void boostWord(const char *w, uint16_t delta = 2u)
    {
        if (!w || !w[0] || delta == 0u) return;
        const size_t len = strlen(w);
        const char c0 = w[0];
        bool isAscii = (static_cast<unsigned char>(c0) < 0x80u);
        if ((isAscii ? (len < 2u) : (len < 4u)) || len >= sizeof(LearnedWord::word)) return; /* >= 2 CJK chars */
        if (!isValidUtf8(w, len)) return;
        for (size_t i = 0; i < count_; ++i) {
            if (strcmp(words_[i].word, w) == 0) {
                uint32_t nextSc = static_cast<uint32_t>(words_[i].score) + delta;
                words_[i].score = static_cast<uint16_t>(nextSc > 60000u ? 60000u : nextSc);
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
        if (count_ == kMaxWords && delta < words_[pos].score) return;
        memcpy(words_[pos].word, w, len + 1u);
        words_[pos].score = delta > 60000u ? 60000u : delta;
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

        static constexpr char kStopSeq[] = "的是在了有和與及但而這那什怎麼為所以因為可以沒有";
        static constexpr size_t kStopPairs = (sizeof(kStopSeq) - 1u) / 3u - 1u;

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
                /* Skip common function-word bigrams (3-byte aligned, avoids strstr) */
                uint32_t bgLead = 0;
                memcpy(&bgLead, bg, 4);
                bool skip = false;
                for (size_t si = 0; si < kStopPairs; ++si) {
                    const char *sp = kStopSeq + si * 3u;
                    uint32_t sLead = 0;
                    memcpy(&sLead, sp, 4);
                    if (sLead == bgLead && sp[4] == bg[4] && sp[5] == bg[5]) {
                        skip = true;
                        break;
                    }
                }
                if (!skip) {
                    bool found = false;
                    for (size_t i = 0; i < nCands; ++i) {
                        uint32_t cwLead = 0;
                        memcpy(&cwLead, cands[i].w, 4);
                        if (cwLead == bgLead && cands[i].w[4] == bg[4] && cands[i].w[5] == bg[5]) {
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
                while (tl < 14 && p[tl]) {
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
                char bg[8];
                memcpy(bg, prevCjk, 3);
                memcpy(bg + 3, p, 3);
                bg[6] = '\0';
                static constexpr char kStopSeq[] = "的是在了有和與及但而這那什怎麼為所以因為可以沒有";
                static constexpr size_t kStopPairs = (sizeof(kStopSeq) - 1u) / 3u - 1u;
                uint32_t bgLead = 0;
                memcpy(&bgLead, bg, 4);
                bool isStop = false;
                for (size_t si = 0; si < kStopPairs; ++si) {
                    const char *sp = kStopSeq + si * 3u;
                    uint32_t sLead = 0;
                    memcpy(&sLead, sp, 4);
                    if (sLead == bgLead && sp[4] == bg[4] && sp[5] == bg[5]) {
                        isStop = true;
                        break;
                    }
                }
                if (!isStop) {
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
        char low[24];
        size_t pLen = 0;
        while (pLen + 1 < sizeof(low) && prefix[pLen]) {
            const char a = prefix[pLen];
            low[pLen] = (a >= 'A' && a <= 'Z') ? static_cast<char>(a + 32) : a;
            ++pLen;
        }
        if (prefix[pLen] != '\0') return 0;
        const uint8_t l0 = static_cast<uint8_t>(low[0]);
        const uint8_t l0Mask = (l0 >= 'a' && l0 <= 'z') ? 0x20u : 0x00u;
        size_t cnt = 0;
        for (size_t i = 0; i < count_ && cnt < maxOut; ++i) {
            const char *w = words_[i].word;
            if ((static_cast<uint8_t>(w[0]) | l0Mask) != l0) continue;
            bool match = true;
            for (size_t k = 1; k < pLen; ++k) {
                char b = w[k];
                if (!b) { match = false; break; }
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + 32);
                if (low[k] != b) { match = false; break; }
            }
            if (match && w[pLen] != '\0') outWords[cnt++] = w;
        }
        return cnt;
    }

    size_t matchLead(const char *leadChar, const char **outWords, size_t maxOut) const
    {
        if (!leadChar || !leadChar[0] || !outWords || maxOut == 0) return 0;
        const char c0 = leadChar[0];
        const char c1 = leadChar[1];
        const char c2 = c1 ? leadChar[2] : '\0';
        size_t cnt = 0;
        if (c1 && c2 && leadChar[3] == '\0') {
            const uint32_t lead3 = static_cast<uint32_t>(static_cast<uint8_t>(c0)) |
                                   (static_cast<uint32_t>(static_cast<uint8_t>(c1)) << 8) |
                                   (static_cast<uint32_t>(static_cast<uint8_t>(c2)) << 16);
            for (size_t i = 0; i < count_ && cnt < maxOut; ++i) {
                const char *w = words_[i].word;
                uint32_t w4 = 0u;
                memcpy(&w4, w, 4u);
                if ((w4 & 0x00FFFFFFu) == lead3 && (w4 >> 24) != 0u) {
                    outWords[cnt++] = w + 3u;
                }
            }
            return cnt;
        }
        const size_t lLen = strlen(leadChar);
        if (lLen == 0u || lLen >= sizeof(LearnedWord::word)) return 0;
        for (size_t i = 0; i < count_ && cnt < maxOut; ++i) {
            const char *w = words_[i].word;
            if (w[0] == c0 && (lLen == 1u || memcmp(w + 1u, leadChar + 1u, lLen - 1u) == 0) && w[lLen] != '\0') {
                outWords[cnt++] = w + lLen;
            }
        }
        return cnt;
    }

    bool containsWord(const char *w) const
    {
        if (!w || !w[0]) return false;
        const char c0 = w[0];
        const char c1 = w[1];
        if (c1 == '\0') {
            for (size_t i = 0; i < count_; ++i) {
                if (words_[i].word[0] == c0 && words_[i].word[1] == '\0') return true;
            }
            return false;
        }
        const char c2 = w[2];
        if (c2 == '\0') {
            for (size_t i = 0; i < count_; ++i) {
                const char *cw = words_[i].word;
                if (cw[0] == c0 && cw[1] == c1 && cw[2] == '\0') return true;
            }
            return false;
        }
        const uint32_t lead3 = static_cast<uint32_t>(static_cast<uint8_t>(c0)) |
                               (static_cast<uint32_t>(static_cast<uint8_t>(c1)) << 8) |
                               (static_cast<uint32_t>(static_cast<uint8_t>(c2)) << 16);
        for (size_t i = 0; i < count_; ++i) {
            const char *cw = words_[i].word;
            uint32_t cw4 = 0u;
            memcpy(&cw4, cw, 4u);
            if ((cw4 & 0x00FFFFFFu) == lead3 && strcmp(cw + 3u, w + 3u) == 0) {
                return true;
            }
        }
        return false;
    }

    const LearnedWord *wordAt(size_t i) const { return (i < count_) ? &words_[i] : nullptr; }

    size_t exportCsv(char *out, size_t maxLen) const
    {
        if (!out || maxLen == 0) return 0;
        size_t pos = 0;
        for (size_t i = 0; i < count_; ++i) {
            int n = snprintf(out + pos, maxLen - pos, "%s\t%u\n",
                             words_[i].word, static_cast<unsigned>(words_[i].score));
            if (n <= 0 || pos + static_cast<size_t>(n) >= maxLen) break;
            pos += static_cast<size_t>(n);
        }
        out[pos] = '\0';
        return pos;
    }

    void importCsv(const char *data)
    {
        count_ = 0;
        if (!data) return;
        const char *p = data;
        while (*p && count_ < kMaxWords) {
            /* Accept both canonical newline-separated "word\tscore\n" and legacy ";"-separated "word,score" */
            const char *sep = p;
            while (*sep && *sep != '\n' && *sep != ';') ++sep;
            size_t len = static_cast<size_t>(sep - p);
            if (len > 0) {
                char line[64] = {};
                size_t cp = (len < sizeof(line) - 1) ? len : (sizeof(line) - 1);
                memcpy(line, p, cp);
                char *delim = strchr(line, '\t');
                if (!delim) delim = strchr(line, ',');
                if (delim) {
                    *delim = '\0';
                    size_t wlen = strlen(line);
                    while (wlen > 0 && (line[wlen - 1] == '\r' || line[wlen - 1] == ' ')) {
                        line[--wlen] = '\0';
                    }
                    char *endp = nullptr;
                    long rawSc = strtol(delim + 1, &endp, 10);
                    bool scOk = (endp != (delim + 1)) && (*endp == '\0' || *endp == '\r') && rawSc > 0;
                    if (wlen > 0 && wlen < sizeof(LearnedWord::word) && scOk && isValidUtf8(line, wlen)) {
                        boostWord(line, static_cast<uint16_t>(rawSc > 60000L ? 60000L : rawSc));
                    }
                }
            }
            if (!*sep) break;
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
    {"5gga", "這是什麼"},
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
    {"jr2", "我覺得"},
    {"dua", "可以嗎"},
    {"yau", "怎麼樣"},
    {"52x", "知道了"},
    {"a1z", "沒辦法"},
    {"dux", "可以了"},
    {"1jv", "幫我寫"},
    {"1jwv", "幫我提醒"},
    {"azs", "麻煩你"},
    {"21f", "對不起"},
    {"fjuv", "請問一下"},
    {"c1h", "還不錯"},
    {"1df", "不客氣"},
    {"wcx", "太好了"},
    {"vdx", "辛苦了"},
    {"ag1", "沒事吧"},
    {"1mdf", "不用客氣"},
    {"1jd", "幫我看"},
    {"1j5", "幫我找"},
    {"1je", "幫我改"},
    {"1jg", "幫我刪"},
    {"g52", "是真的"},
    {"j2s", "我等你"},
    {"suw", "那一天"},
    {"agx", "沒事了"},
    {"jrw", "我今天"},
    {"jaw", "我明天"},
    {"5ue", "這一個"},
    {"sue", "那一個"},
    {"e1e", "該不該"},
    {"z1z", "煩不煩"},
    {"n1n", "算不算"},
    {"1jx", "幫我錄"},
    {"1jz", "幫我發"},
    {"1jq", "幫我排"},
    {"d1d", "快不快"},
};

/* Lookup 2-consonant initialism phrases (SD card first, then built-in table). */
inline size_t lookupInitialism2(const char *daqian2, const char **outWords, size_t maxOut,
                                const SdPhraseStore *sd = nullptr)
{
    if (!daqian2 || !daqian2[0] || !daqian2[1] || daqian2[2] != '\0' || !outWords || maxOut == 0) return 0;
    const char c0 = (daqian2[0] >= 'A' && daqian2[0] <= 'Z') ? static_cast<char>(daqian2[0] + 32) : daqian2[0];
    const char c1 = (daqian2[1] >= 'A' && daqian2[1] <= 'Z') ? static_cast<char>(daqian2[1] + 32) : daqian2[1];
    if (!isZhuyinInitialDaqian(c0) || !isZhuyinInitialDaqian(c1)) return 0;
    char norm[3] = {c0, c1, '\0'};
    size_t cnt = 0;
    if (sd && sd->isLoaded()) {
        cnt = sd->lookup(norm, outWords, maxOut);
    }
    static char s_initRing[12][24];
    constexpr size_t kInit2N = sizeof(kInitialism2Table) / sizeof(kInitialism2Table[0]);
    const uint16_t targetKey = static_cast<uint16_t>((static_cast<uint16_t>(static_cast<uint8_t>(c0)) << 8) |
                                                      static_cast<uint8_t>(c1));
    size_t lo = 0, hi = kInit2N;
    size_t found = kInit2N;
    while (lo < hi) {
        const size_t mid = lo + ((hi - lo) >> 1);
        const char *ml = kInitialism2Table[mid].lead;
        const uint16_t midKey = static_cast<uint16_t>((static_cast<uint16_t>(static_cast<uint8_t>(ml[0])) << 8) |
                                                       static_cast<uint8_t>(ml[1]));
        if (midKey < targetKey) lo = mid + 1u;
        else if (midKey > targetKey) hi = mid;
        else { found = mid; break; }
    }
    if (found < kInit2N && cnt < maxOut) {
        lo = found;
        {
            const char *p = kInitialism2Table[lo].followers;
            const size_t baseCnt = cnt; /* kInitialism2Table followers are curated unique; dedup only vs sd */
            size_t ringIdx = 0;
            while (*p && cnt < maxOut && ringIdx < 12) {
                while (*p == ' ') ++p;
                if (!*p) break;
                char *dst = s_initRing[ringIdx];
                size_t len = 0;
                while (*p && *p != ' ' && len + 1 < sizeof(s_initRing[0])) {
                    dst[len++] = *p++;
                }
                while (*p && *p != ' ') ++p;
                if (len > 0) {
                    dst[len] = '\0';
                    bool dup = false;
                    for (size_t j = 0; j < baseCnt; ++j) {
                        if (strcmp(outWords[j], dst) == 0) { dup = true; break; }
                    }
                    if (!dup) {
                        outWords[cnt++] = dst;
                        ++ringIdx;
                    }
                }
            }
        }
    }
    return cnt;
}

/* Extract last UTF-8 character from text; returns byte length (0 if empty). */
inline size_t lastUtf8Char(const char *text, char out[8])
{
    if (!text || !text[0]) { out[0] = '\0'; return 0; }
    const size_t len = strlen(text);
    if (len >= 3u) {
        const uint8_t b0 = static_cast<uint8_t>(text[len - 3u]);
        const uint8_t b1 = static_cast<uint8_t>(text[len - 2u]);
        const uint8_t b2 = static_cast<uint8_t>(text[len - 1u]);
        if ((b0 & 0xF0u) == 0xE0u && (b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
            out[0] = static_cast<char>(b0);
            out[1] = static_cast<char>(b1);
            out[2] = static_cast<char>(b2);
            out[3] = '\0';
            return 3u;
        }
    }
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
struct Assoc1KeyIdx { uint32_t key; uint8_t idx; };
static constexpr Assoc1KeyIdx kAssoc1Sorted[] = {
    {0xe4b88au, 77u}, {0xe4b88bu, 76u}, {0xe4b88du, 26u}, {0xe4b8adu, 80u},
    {0xe4bb80u, 29u}, {0xe4bb8au, 0u}, {0xe4bb96u, 115u}, {0xe4bc91u, 99u},
    {0xe4bd86u, 34u}, {0xe4bda0u, 114u}, {0xe4bdbfu, 64u}, {0xe4be8bu, 71u},
    {0xe4bfaeu, 125u}, {0xe582b3u, 120u}, {0xe58585u, 127u}, {0xe585acu, 88u},
    {0xe587bau, 101u}, {0xe588aau, 117u}, {0xe58fafu, 12u}, {0xe58fb0u, 3u},
    {0xe59083u, 97u}, {0xe5908cu, 87u}, {0xe5958fu, 18u}, {0xe5969du, 98u},
    {0xe59b9eu, 19u}, {0xe59ba0u, 33u}, {0xe5a0b1u, 90u}, {0xe5a4a7u, 108u},
    {0xe5a4a9u, 10u}, {0xe5a4aau, 42u}, {0xe5a5bdu, 110u}, {0xe5a682u, 35u},
    {0xe5ae8cu, 48u}, {0xe5aeb6u, 84u}, {0xe5af84u, 121u}, {0xe5b088u, 91u},
    {0xe5b08du, 59u}, {0xe5b08fu, 109u}, {0xe5b7a5u, 15u}, {0xe5b7b2u, 37u},
    {0xe5b88cu, 44u}, {0xe5b9abu, 8u}, {0xe5bbbau, 45u}, {0xe5be88u, 41u},
    {0xe6808eu, 30u}, {0xe683b3u, 112u}, {0xe6849fu, 102u}, {0xe68789u, 24u},
    {0xe68891u, 113u}, {0xe68980u, 32u}, {0xe6898bu, 57u}, {0xe68b9cu, 105u},
    {0xe68f90u, 93u}, {0xe694b9u, 116u}, {0xe695b4u, 9u}, {0xe696b0u, 5u},
    {0xe696b9u, 65u}, {0xe697a5u, 82u}, {0xe697a9u, 79u}, {0xe6988eu, 1u},
    {0xe698a8u, 2u}, {0xe69982u, 14u}, {0xe6999au, 78u}, {0xe69bb4u, 53u},
    {0xe69c80u, 73u}, {0xe69c83u, 89u}, {0xe69c8bu, 85u}, {0xe69fa5u, 95u},
    {0xe6a29du, 106u}, {0xe6ada3u, 38u}, {0xe6adb7u, 60u}, {0xe6af8fu, 75u},
    {0xe6af94u, 72u}, {0xe6b292u, 25u}, {0xe6b885u, 61u}, {0xe6b8acu, 54u},
    {0xe6ba96u, 47u}, {0xe782bau, 31u}, {0xe79c8bu, 111u}, {0xe79c9fu, 40u},
    {0xe79da1u, 100u}, {0xe79fa5u, 22u}, {0xe7a2bau, 62u}, {0xe7acacu, 74u},
    {0xe7b0a1u, 68u}, {0xe7b3bbu, 16u}, {0xe7b590u, 66u}, {0xe7b8bdu, 70u},
    {0xe7b981u, 83u}, {0xe7b9bcu, 107u}, {0xe7bfbbu, 20u}, {0xe88081u, 86u},
    {0xe887bau, 4u}, {0xe88bb1u, 81u}, {0xe8a18cu, 92u}, {0xe8a39du, 124u},
    {0xe8a487u, 119u}, {0xe8a6bau, 23u}, {0xe8a882u, 122u}, {0xe8a888u, 46u},
    {0xe8a898u, 94u}, {0xe8a8adu, 52u}, {0xe8a9b3u, 69u}, {0xe8aa9eu, 58u},
    {0xe8aaaau, 21u}, {0xe8ab8bu, 7u}, {0xe8ac9du, 13u}, {0xe8b2b7u, 96u},
    {0xe8b2bcu, 118u}, {0xe8b387u, 17u}, {0xe8bcb8u, 56u}, {0xe8bd89u, 126u},
    {0xe8be9bu, 103u}, {0xe98099u, 27u}, {0xe980a3u, 51u}, {0xe981b8u, 63u},
    {0xe98284u, 36u}, {0xe982a3u, 28u}, {0xe9878du, 67u}, {0xe9968bu, 49u},
    {0xe9979cu, 50u}, {0xe99bbbu, 11u}, {0xe99c80u, 43u}, {0xe99d9eu, 39u},
    {0xe9a090u, 123u}, {0xe9a1afu, 55u}, {0xe9ab98u, 6u}, {0xe9babbu, 104u},
};

inline size_t lookupAssoc(const char *lead_char, char out_items[][16], size_t max_items)
{
    if (!lead_char || !lead_char[0] || !lead_char[1] || !lead_char[2] || lead_char[3] != '\0' || max_items == 0) return 0;
    const uint32_t key =
        (static_cast<uint32_t>(static_cast<uint8_t>(lead_char[0])) << 16) |
        (static_cast<uint32_t>(static_cast<uint8_t>(lead_char[1])) << 8)  |
        static_cast<uint32_t>(static_cast<uint8_t>(lead_char[2]));
    size_t lo = 0u, hi = sizeof(kAssoc1Sorted) / sizeof(kAssoc1Sorted[0]);
    while (lo < hi) {
        const size_t mid = lo + ((hi - lo) >> 1);
        const uint32_t mk = kAssoc1Sorted[mid].key;
        if (mk < key) lo = mid + 1u;
        else if (mk > key) hi = mid;
        else {
            size_t cnt = 0;
            const char *p = kAssocTable[kAssoc1Sorted[mid].idx].followers;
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
    if (!s || !*s || !out || outCap < 2 || nChars == 0 || nChars > 8u) return 0;
    if (nChars == 2u && outCap >= 7u) {
        const size_t slen = strlen(s);
        if (slen >= 6u) {
            const unsigned char *t = reinterpret_cast<const unsigned char *>(s + slen - 6u);
            if ((t[0] & 0xF0u) == 0xE0u && (t[1] & 0xC0u) == 0x80u && (t[2] & 0xC0u) == 0x80u &&
                (t[3] & 0xF0u) == 0xE0u && (t[4] & 0xC0u) == 0x80u && (t[5] & 0xC0u) == 0x80u) {
                memcpy(out, t, 6u);
                out[6] = '\0';
                return 6u;
            }
        }
    }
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
        starts[count & 7u] = p;
        ++count;
        p += clen;
    }
    if (count < nChars) return 0;
    const char *begin = starts[(count - nChars) & 7u];
    size_t bytes = (size_t)(p - begin);
    if (bytes >= outCap) return 0;
    memcpy(out, begin, bytes);
    out[bytes] = '\0';
    return bytes;
}

struct Init34KeyIdx { uint32_t key; uint8_t idx; };
static constexpr Init34KeyIdx kInit34Sorted[] = {
    {0x3163756eu, 3u}, {0x31646600u, 39u}, {0x316a3500u, 45u}, {0x316a3578u, 25u},
    {0x316a6400u, 44u}, {0x316a6500u, 46u}, {0x316a6700u, 47u}, {0x316a6e00u, 23u},
    {0x316a7100u, 61u}, {0x316a7200u, 22u}, {0x316a7400u, 21u}, {0x316a7600u, 33u},
    {0x316a7776u, 34u}, {0x316a7800u, 59u}, {0x316a7972u, 26u}, {0x316a7a00u, 60u},
    {0x316a7a75u, 24u}, {0x316d6466u, 43u}, {0x32313200u, 14u}, {0x32316600u, 36u},
    {0x32757600u, 2u}, {0x35313532u, 16u}, {0x35327800u, 30u}, {0x35676761u, 13u},
    {0x35756500u, 54u}, {0x61317a00u, 31u}, {0x61657600u, 4u}, {0x61673100u, 42u},
    {0x61677800u, 51u}, {0x616a7700u, 1u}, {0x617a7300u, 35u}, {0x63316300u, 20u},
    {0x63316800u, 38u}, {0x64316400u, 62u}, {0x64756100u, 28u}, {0x64757800u, 32u},
    {0x65316500u, 56u}, {0x666a7576u, 37u}, {0x67316700u, 15u}, {0x67353200u, 48u},
    {0x67616763u, 7u}, {0x67627a00u, 10u}, {0x6a327300u, 49u}, {0x6a617700u, 53u},
    {0x6a676100u, 5u}, {0x6a723200u, 27u}, {0x6a727700u, 52u}, {0x6e316e00u, 58u},
    {0x72777766u, 8u}, {0x73317300u, 18u}, {0x73756500u, 55u}, {0x73757700u, 50u},
    {0x74766632u, 11u}, {0x75317500u, 19u}, {0x76317600u, 17u}, {0x76647800u, 41u},
    {0x76677800u, 9u}, {0x76767300u, 0u}, {0x77637800u, 40u}, {0x77666d31u, 12u},
    {0x79613100u, 6u}, {0x79617500u, 29u}, {0x7a317a00u, 57u},
};

inline size_t lookupInitialismN(const char *daqian, const char **outWords, size_t maxOut,
                                const SdPhraseStore *sd = nullptr)
{
    if (!daqian || !outWords || maxOut == 0) return 0;
    if (!daqian[0] || !daqian[1]) return 0;
    if (!daqian[2]) return lookupInitialism2(daqian, outWords, maxOut, sd);
    const size_t len = (!daqian[3]) ? 3u : (!daqian[4] ? 4u : 5u);
    if (len > 4u) return 0;
    char norm[5]{};
    for (size_t i = 0; i < len; ++i) {
        if (!isZhuyinLeadDaqian(daqian[i])) return 0;
        const char ch = daqian[i];
        norm[i] = (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch + 32) : ch;
    }
    norm[len] = '\0';
    size_t cnt = 0;
    if (sd && sd->isLoaded()) {
        cnt = sd->lookup(norm, outWords, maxOut);
    }
    if (cnt < maxOut) {
        const uint32_t key = (static_cast<uint32_t>(static_cast<uint8_t>(norm[0])) << 24)
                           | (static_cast<uint32_t>(static_cast<uint8_t>(norm[1])) << 16)
                           | (static_cast<uint32_t>(static_cast<uint8_t>(norm[2])) << 8)
                           | static_cast<uint32_t>(static_cast<uint8_t>(norm[3]));
        size_t lo = 0u, hi = sizeof(kInit34Sorted) / sizeof(kInit34Sorted[0]);
        while (lo < hi) {
            const size_t mid = lo + ((hi - lo) >> 1);
            const uint32_t mk = kInit34Sorted[mid].key;
            if (mk < key) lo = mid + 1u;
            else if (mk > key) hi = mid;
            else {
                outWords[cnt++] = kInitialism34Table[kInit34Sorted[mid].idx].followers;
                break;
            }
        }
    }
    return cnt;
}


struct Assoc2KeyIdx { uint64_t key; uint16_t idx; };
static constexpr Assoc2KeyIdx kAssoc2Sorted[] = {
    {0xe4b88ae582b3ULL, 125u}, {0xe4b88be58d88ULL, 22u}, {0xe4b88be8bc89ULL, 124u},
    {0xe4b8bbe9a18cULL, 221u}, {0xe4baa4e4bb98ULL, 256u}, {0xe4baa4e68ea5ULL, 323u},
    {0xe4baa4e9809aULL, 433u}, {0xe4baaee5baa6ULL, 391u}, {0xe4bb80e9babcULL, 9u},
    {0xe4bb8ae5a4a9ULL, 1u}, {0xe4bc91e79ca0ULL, 367u}, {0xe4bcb0e69982ULL, 320u},
    {0xe4bcb0e7ae97ULL, 275u}, {0xe4bd87e58897ULL, 352u}, {0xe4be86e6ba90ULL, 248u},
    {0xe4be8be5a496ULL, 289u}, {0xe4be9de6939aULL, 247u}, {0xe4bf9de79599ULL, 150u},
    {0xe4bfaee694b9ULL, 140u}, {0xe4bfaee6ada3ULL, 64u}, {0xe58187e8a8adULL, 246u},
    {0xe5819ce6ada2ULL, 186u}, {0xe5819ce794a8ULL, 331u}, {0xe5819ce8bb8aULL, 434u},
    {0xe581b5e6b8acULL, 192u}, {0xe58299e4bbbdULL, 126u}, {0xe58299e68fb4ULL, 255u},
    {0xe58299e8a8bbULL, 220u}, {0xe584aae58588ULL, 264u}, {0xe584aae58c96ULL, 51u},
    {0xe584b2e5ad98ULL, 160u}, {0xe58585e99bbbULL, 394u}, {0xe586b7e5959fULL, 359u},
    {0xe587bde5bc8fULL, 223u}, {0xe58886e4baabULL, 180u}, {0xe58886e5b7a5ULL, 263u},
    {0xe58886e69e90ULL, 42u}, {0xe58886e78987ULL, 298u}, {0xe58886e7bea4ULL, 325u},
    {0xe58886e9a19eULL, 119u}, {0xe58887e68f9bULL, 156u}, {0xe58897e9bb9eULL, 196u},
    {0xe588aae999a4ULL, 138u}, {0xe588b7e696b0ULL, 164u}, {0xe58aa0e5af86ULL, 168u},
    {0xe58cafe585a5ULL, 159u}, {0xe58cafe587baULL, 104u}, {0xe58cafe5a0b1ULL, 311u},
    {0xe58cafe7b8bdULL, 195u}, {0xe58d88e9a490ULL, 32u}, {0xe58d94e4bd9cULL, 257u},
    {0xe58db8e8bc89ULL, 335u}, {0xe58e9fe59ba0ULL, 57u}, {0xe58f83e695b8ULL, 218u},
    {0xe58f8de69fa5ULL, 348u}, {0xe58f8de799bdULL, 374u}, {0xe58f96e6a8a3ULL, 363u},
    {0xe58f96e6b688ULL, 143u}, {0xe58fafe4bba5ULL, 5u}, {0xe58fb0e58c97ULL, 11u},
    {0xe59088e4bdb5ULL, 130u}, {0xe5908ce6ada5ULL, 102u}, {0xe5918ae8ada6ULL, 254u},
    {0xe5958fe9a18cULL, 28u}, {0xe5959fe794a8ULL, 379u}, {0xe5969ae98692ULL, 368u},
    {0xe59b9ee5a0b1ULL, 384u}, {0xe59b9ee6baafULL, 342u}, {0xe59b9ee6bbbeULL, 293u},
    {0xe59b9ee8a686ULL, 123u}, {0xe59b9ee9a1a7ULL, 116u}, {0xe59b9ee9a58bULL, 213u},
    {0xe59fb7e8a18cULL, 103u}, {0xe5a0b1e5918aULL, 282u}, {0xe5a29ee8a39cULL, 386u},
    {0xe5a393e6b8acULL, 360u}, {0xe5a393e7b8aeULL, 166u}, {0xe5a4a7e7b6b1ULL, 59u},
    {0xe5a4a9e6b0a3ULL, 13u}, {0xe5a597e4bbb6ULL, 225u}, {0xe5a597e794a8ULL, 142u},
    {0xe5ad97e59e8bULL, 390u}, {0xe5ae89e68e92ULL, 27u}, {0xe5ae89e8a39dULL, 128u},
    {0xe5ae8ce68890ULL, 183u}, {0xe5ae9ae4bd8dULL, 431u}, {0xe5ae9ae7a8bfULL, 266u},
    {0xe5aeb9e98cafULL, 294u}, {0xe5afa6e4bd9cULL, 278u}, {0xe5afa9e6a0b8ULL, 243u},
    {0xe5afa9e8a696ULL, 99u}, {0xe5afa9e996b1ULL, 302u}, {0xe5afabe585a5ULL, 162u},
    {0xe5b081e5ad98ULL, 178u}, {0xe5b081e8a39dULL, 382u}, {0xe5b088e6a188ULL, 35u},
    {0xe5b08de6af94ULL, 93u}, {0xe5b08de785a7ULL, 80u}, {0xe5b08de9bd8aULL, 259u},
    {0xe5b08ee888aaULL, 432u}, {0xe5b195e9968bULL, 351u}, {0xe5b7a1e6aaa2ULL, 430u},
    {0xe5b7aee795b0ULL, 58u}, {0xe5b8b3e8999fULL, 404u}, {0xe5b9abe68891ULL, 3u},
    {0xe5bbb6e5be8cULL, 316u}, {0xe5bbb6e981b2ULL, 230u}, {0xe5bbbae8adb0ULL, 56u},
    {0xe5bc95e5b08eULL, 200u}, {0xe5bc95e794a8ULL, 249u}, {0xe5bd99e695b4ULL, 89u},
    {0xe5bd99e7b8bdULL, 326u}, {0xe5be85e6a99fULL, 393u}, {0xe5be85e8bea6ULL, 407u},
    {0xe5bea9e58e9fULL, 209u}, {0xe5bfabe58f96ULL, 231u}, {0xe5bfabe785a7ULL, 399u},
    {0xe5bfbde795a5ULL, 148u}, {0xe6808ee9babcULL, 8u}, {0xe6809de8b7afULL, 85u},
    {0xe681a2e5bea9ULL, 151u}, {0xe68385e5a283ULL, 207u}, {0xe6849fe6b8acULL, 428u},
    {0xe68691e8ad89ULL, 233u}, {0xe68890e69588ULL, 251u}, {0xe68890e69cacULL, 241u},
    {0xe68891e8a681ULL, 6u}, {0xe688aae59c96ULL, 388u}, {0xe68993e58c85ULL, 105u},
    {0xe68abde6a8a3ULL, 327u}, {0xe68abde6aaa2ULL, 345u}, {0xe68b86e58886ULL, 131u},
    {0xe68b86e8a7a3ULL, 78u}, {0xe68c87e4bba4ULL, 217u}, {0xe68c87e6a899ULL, 250u},
    {0xe68c87e6b4beULL, 322u}, {0xe68d95e78db2ULL, 341u}, {0xe68e88e6ac8aULL, 170u},
    {0xe68e92e5ba8fULL, 121u}, {0xe68e92e69c9fULL, 321u}, {0xe68e92e69fa5ULL, 76u},
    {0xe68e92e6b0a3ULL, 366u}, {0xe68e92e78988ULL, 202u}, {0xe68e92e98cafULL, 300u},
    {0xe68e92e99a8aULL, 353u}, {0xe68e9be8b5b7ULL, 380u}, {0xe68e9be8bc89ULL, 334u},
    {0xe68ea5e694b6ULL, 189u}, {0xe68ea8e5b08eULL, 81u}, {0xe68ea8e692adULL, 337u},
    {0xe68ea8e6bc94ULL, 274u}, {0xe68ea8e896a6ULL, 109u}, {0xe68ea8e8ab96ULL, 201u},
    {0xe68f90e5898dULL, 317u}, {0xe68f90e58f96ULL, 198u}, {0xe68f90e5958fULL, 305u},
    {0xe68f90e7a4baULL, 111u}, {0xe68f90e98692ULL, 14u}, {0xe68f92e5baa7ULL, 425u},
    {0xe6909ce5b08bULL, 100u}, {0xe69198e8a681ULL, 40u}, {0xe691bae7968aULL, 350u},
    {0xe692a4e98ab7ULL, 208u}, {0xe692ade694beULL, 414u}, {0xe692b0e5afabULL, 96u},
    {0xe693b4e58585ULL, 385u}, {0xe693b4e5afabULL, 66u}, {0xe6949de5bdb1ULL, 426u},
    {0xe694b6e5b0beULL, 329u}, {0xe694b6e69682ULL, 260u}, {0xe694b6e8978fULL, 410u},
    {0xe694b9e5afabULL, 41u}, {0xe69588e883bdULL, 229u}, {0xe695b4e59088ULL, 108u},
    {0xe695b4e79086ULL, 15u}, {0xe69687e4bbb6ULL, 281u}, {0xe696b0e58c97ULL, 12u},
    {0xe696b0e5a29eULL, 139u}, {0xe696b0e8819eULL, 17u}, {0xe696b7e7b79aULL, 357u},
    {0xe696b7e9968bULL, 158u}, {0xe696b9e6a188ULL, 83u}, {0xe697a5e8aa8cULL, 227u},
    {0xe697a9e4b88aULL, 20u}, {0xe6988ee5a4a9ULL, 0u}, {0xe698a8e5a4a9ULL, 2u},
    {0xe69982e7a88bULL, 239u}, {0xe69982e99693ULL, 19u}, {0xe6999ae4b88aULL, 21u},
    {0xe6999ae9a490ULL, 33u}, {0xe69aabe5819cULL, 144u}, {0xe69bb4e696b0ULL, 38u},
    {0xe69bb8e69eb6ULL, 416u}, {0xe69bb8e7b1a4ULL, 409u}, {0xe69bbfe68f9bULL, 141u},
    {0xe69c83e8adb0ULL, 25u}, {0xe69dbfe6a98bULL, 30u}, {0xe69eb6e6a78bULL, 215u},
    {0xe69fa5e6a0b8ULL, 318u}, {0xe69fa5e8a9a2ULL, 101u}, {0xe6a0a1e5b08dULL, 97u},
    {0xe6a0a1e69982ULL, 365u}, {0xe6a0a1e6ba96ULL, 340u}, {0xe6a0a1e7a8bfULL, 304u},
    {0xe6a0a1e9a997ULL, 134u}, {0xe6a0b8e58786ULL, 338u}, {0xe6a0b8e5b08dULL, 135u},
    {0xe6a0bce5bc8fULL, 73u}, {0xe6a29de4bbb6ULL, 287u}, {0xe6a29de58897ULL, 45u},
    {0xe6a2b3e79086ULL, 312u}, {0xe6a899e8a898ULL, 182u}, {0xe6a899e8a8bbULL, 273u},
    {0xe6a899e9a18cULL, 216u}, {0xe6a8a1e693acULL, 92u}, {0xe6a8a1e7b584ULL, 224u},
    {0xe6aaa2e69fa5ULL, 43u}, {0xe6aaa2e6a0b8ULL, 242u}, {0xe6aaa2e7b4a2ULL, 271u},
    {0xe6aaa2e8a696ULL, 309u}, {0xe6aaa2e8a88eULL, 276u}, {0xe6ac84e4bd8dULL, 222u},
    {0xe6ac8ae8a1a1ULL, 269u}, {0xe6ac8ae99990ULL, 232u}, {0xe6ada5e9a99fULL, 49u},
    {0xe6adb7e58fb2ULL, 411u}, {0xe6adb8e6aa94ULL, 272u}, {0xe6adb8e7b48dULL, 90u},
    {0xe6af94e5b08dULL, 314u}, {0xe6af94e8bc83ULL, 44u}, {0xe6b1bae7ad96ULL, 270u},
    {0xe6b581e7a88bULL, 236u}, {0xe6b688e99ab1ULL, 373u}, {0xe6b885e596aeULL, 55u},
    {0xe6b885e79086ULL, 165u}, {0xe6b885e7a9baULL, 153u}, {0xe6b8ace8a9a6ULL, 70u},
    {0xe6ba96e58299ULL, 39u}, {0xe6baabe5baa6ULL, 420u}, {0xe6bc94e7b9b9ULL, 328u},
    {0xe6bda4e7a8bfULL, 303u}, {0xe6bda4e9a3beULL, 61u}, {0xe6bf95e5baa6ULL, 421u},
    {0xe6bfbee6b3a2ULL, 364u}, {0xe78694e696b7ULL, 354u}, {0xe786b1e69bb4ULL, 358u},
    {0xe78788e58589ULL, 418u}, {0xe78792e98c84ULL, 361u}, {0xe78988e69cacULL, 226u},
    {0xe78fbee59ca8ULL, 7u}, {0xe792b0e5a283ULL, 235u}, {0xe7949fe68890ULL, 112u},
    {0xe795a5e9818eULL, 149u}, {0xe795b0e5b8b8ULL, 253u}, {0xe799bbe585a5ULL, 172u},
    {0xe799bbe587baULL, 171u}, {0xe799bce5b883ULL, 279u}, {0xe799bce695a3ULL, 324u},
    {0xe799bce7a5a8ULL, 435u}, {0xe799bce98081ULL, 188u}, {0xe79ba3e68ea7ULL, 193u},
    {0xe79ba4e9bb9eULL, 261u}, {0xe79bb8e5aeb9ULL, 290u}, {0xe79c81e99bbbULL, 369u},
    {0xe7a2bae8aa8dULL, 26u}, {0xe7a4bae7af84ULL, 199u}, {0xe7a7bbe999a4ULL, 129u},
    {0xe7a8bde6a0b8ULL, 383u}, {0xe7a9bae8aabfULL, 422u}, {0xe7aa97e7b0beULL, 424u},
    {0xe7aba0e7af80ULL, 417u}, {0xe7ad86e8a898ULL, 408u}, {0xe7ad94e8a686ULL, 307u},
    {0xe7ad96e795a5ULL, 204u}, {0xe7af84e4be8bULL, 50u}, {0xe7af84e69cacULL, 284u},
    {0xe7afa9e981b8ULL, 120u}, {0xe7b0a1e58c96ULL, 67u}, {0xe7b0a1e5a0b1ULL, 283u},
    {0xe7b0a1e79fadULL, 62u}, {0xe7b0bde6a0b8ULL, 333u}, {0xe7b2bee78589ULL, 265u},
    {0xe7b2bee7b0a1ULL, 94u}, {0xe7b3bbe7b5b1ULL, 34u}, {0xe7b480e98c84ULL, 219u},
    {0xe7b4a2e5bc95ULL, 299u}, {0xe7b4b0e7af80ULL, 87u}, {0xe7b590e69d9fULL, 185u},
    {0xe7b590e6a78bULL, 75u}, {0xe7b590e8ab96ULL, 54u}, {0xe7b5b1e8a888ULL, 117u},
    {0xe7b681e5ae9aULL, 174u}, {0xe7b6b2e8b7afULL, 37u}, {0xe7b7a8e7a2bcULL, 346u},
    {0xe7b7a8e8adafULL, 113u}, {0xe7b8aee5afabULL, 210u}, {0xe7b8aee79fadULL, 132u},
    {0xe7b8bde7b590ULL, 47u}, {0xe7b9bce7ba8cULL, 48u}, {0xe7ba8ce888aaULL, 396u},
    {0xe7ba8ce8b791ULL, 381u}, {0xe7bcbae58fa3ULL, 262u}, {0xe7bdaee4b8adULL, 375u},
    {0xe7bdaee9a082ULL, 179u}, {0xe7bfbbe8adafULL, 16u}, {0xe8819ae784a6ULL, 313u},
    {0xe8838ce58589ULL, 392u}, {0xe885b3e69cacULL, 285u}, {0xe887aae58b95ULL, 147u},
    {0xe88889e4be8bULL, 91u}, {0xe88889e8ad89ULL, 308u}, {0xe88d89e7a8bfULL, 60u},
    {0xe89083e58f96ULL, 197u}, {0xe8978de78999ULL, 402u}, {0xe8a1a8e6a0bcULL, 74u},
    {0xe8a39ce4b881ULL, 228u}, {0xe8a39ce58585ULL, 79u}, {0xe8a39ce9bd8aULL, 68u},
    {0xe8a487e69fa5ULL, 258u}, {0xe8a487e6a0b8ULL, 344u}, {0xe8a487e8a3bdULL, 136u},
    {0xe8a686e5afabULL, 330u}, {0xe8a686e6a0b8ULL, 310u}, {0xe8a68fe58a83ULL, 88u},
    {0xe8a68fe6a0bcULL, 244u}, {0xe8a7a3e5a393ULL, 167u}, {0xe8a7a3e5af86ULL, 169u},
    {0xe8a7a3e69e90ULL, 280u}, {0xe8a7a3e7a2bcULL, 347u}, {0xe8a7a3e9878bULL, 46u},
    {0xe8a7a3e98e96ULL, 378u}, {0xe8a7a3e999a4ULL, 175u}, {0xe8a7b8e68ea7ULL, 398u},
    {0xe8a882e996b1ULL, 176u}, {0xe8a888e69982ULL, 406u}, {0xe8a888e7ae97ULL, 107u},
    {0xe8a88ae8999fULL, 403u}, {0xe8a898e98c84ULL, 122u}, {0xe8a8ade5ae9aULL, 18u},
    {0xe8a8bae696b7ULL, 98u}, {0xe8a8bbe5868aULL, 173u}, {0xe8a8bbe8a7a3ULL, 69u},
    {0xe8a995e4bcb0ULL, 77u}, {0xe8a995e58886ULL, 214u}, {0xe8a9b3e7b4b0ULL, 63u},
    {0xe8aa9ee6b0a3ULL, 52u}, {0xe8aa9ee6b395ULL, 286u}, {0xe8aa9ee99fb3ULL, 389u},
    {0xe8aaaae6988eULL, 110u}, {0xe8aabfe695b4ULL, 133u}, {0xe8aabfe6a0a1ULL, 277u},
    {0xe8ab8be5958fULL, 4u}, {0xe8ac9de8ac9dULL, 10u}, {0xe8ad98e588a5ULL, 191u},
    {0xe8ada6e5a0b1ULL, 429u}, {0xe8ae80e58f96ULL, 161u}, {0xe8b2bce4b88aULL, 137u},
    {0xe8b685e69982ULL, 295u}, {0xe8b685e9a0bbULL, 370u}, {0xe8b6a8e58ba2ULL, 252u},
    {0xe8b7b3e8bd89ULL, 349u}, {0xe8b7b3e9818eULL, 376u}, {0xe8bc89e585a5ULL, 163u},
    {0xe8bcaae8a9a2ULL, 336u}, {0xe8bcb8e587baULL, 72u}, {0xe8bd89e68f9bULL, 95u},
    {0xe8bd89e799bcULL, 181u}, {0xe8bd89e8adafULL, 190u}, {0xe8bfbde5958fULL, 306u},
    {0xe8bfbde8b9a4ULL, 118u}, {0xe98080e8a882ULL, 177u}, {0xe98099e5808bULL, 29u},
    {0xe9809ae79fa5ULL, 194u}, {0xe980a3e68ea5ULL, 157u}, {0xe980a3e7b79aULL, 400u},
    {0xe980b1e69cabULL, 31u}, {0xe980b2e5baa6ULL, 238u}, {0xe980bee69982ULL, 356u},
    {0xe9818ee6bfbeULL, 267u}, {0xe981b7e7a7bbULL, 291u}, {0xe981b8e9a085ULL, 205u},
    {0xe98284e58e9fULL, 127u}, {0xe9828ae7958cULL, 288u}, {0xe9828fe8bcafULL, 86u},
    {0xe983a8e7bdb2ULL, 114u}, {0xe9858de5b08dULL, 401u}, {0xe9878de5959fULL, 145u},
    {0xe9878de5bbbaULL, 387u}, {0xe9878de696b0ULL, 146u}, {0xe9878de6a78bULL, 65u},
    {0xe9878de7bdaeULL, 152u}, {0xe9878de8a8adULL, 332u}, {0xe9878de8a9a6ULL, 187u},
    {0xe9878de980a3ULL, 355u}, {0xe9878de9bb9eULL, 53u}, {0xe9878fe6b8acULL, 362u},
    {0xe98790e6b885ULL, 268u}, {0xe98791e991b0ULL, 234u}, {0xe98c84e5bdb1ULL, 427u},
    {0xe98e96e5ae9aULL, 377u}, {0xe995b7e5baa6ULL, 212u}, {0xe99680e98e96ULL, 423u},
    {0xe9968be5959fULL, 154u}, {0xe9968be5a78bULL, 184u}, {0xe9968be9979cULL, 419u},
    {0xe996b1e8ae80ULL, 415u}, {0xe9979ce99689ULL, 155u}, {0xe998b2e68a96ULL, 372u},
    {0xe99984e8a8bbULL, 203u}, {0xe9998de7b49aULL, 292u}, {0xe9998de8bc89ULL, 297u},
    {0xe9998de9a0bbULL, 371u}, {0xe99990e588b6ULL, 206u}, {0xe99990e6b581ULL, 296u},
    {0xe999a4e98cafULL, 115u}, {0xe99a8ee6aeb5ULL, 237u}, {0xe99a94e99ba2ULL, 343u},
    {0xe99bbbe6b1a0ULL, 36u}, {0xe99bbbe9878fULL, 395u}, {0xe99c80e6b182ULL, 84u},
    {0xe99c80e8a681ULL, 23u}, {0xe99d9ce99fb3ULL, 413u}, {0xe99f8ce9ab94ULL, 397u},
    {0xe99fb3e9878fULL, 412u}, {0xe9a090e4bcb0ULL, 319u}, {0xe9a090e6b8acULL, 106u},
    {0xe9a090e7ae97ULL, 240u}, {0xe9a090e7b484ULL, 315u}, {0xe9a2a8e6a0bcULL, 211u},
    {0xe9a2a8e99aaaULL, 82u}, {0xe9a781e59b9eULL, 339u}, {0xe9a997e694b6ULL, 245u},
    {0xe9a997e7ae97ULL, 301u}, {0xe9a997e8ad89ULL, 71u}, {0xe9aca7e99098ULL, 405u},
    {0xe9babbe785a9ULL, 24u},
};

inline size_t lookupAssocContext(const char *fullText, const char **outWords, size_t maxOut,
                                 const SdPhraseStore *sd = nullptr,
                                 const ContextLearner *ctx = nullptr,
                                 char (*scratch)[24] = nullptr,
                                 size_t scratchCap = 0) {
    if (!fullText || !*fullText || !outWords || maxOut == 0) return 0;
    static char s_buf[8][24];
    char (*ring)[24] = (scratch && scratchCap > 0) ? scratch : s_buf;
    const size_t ringCap = (scratch && scratchCap > 0) ? scratchCap : 8u;
    size_t cnt = 0;

    char tail2[16] = {};
    const size_t tail2Len = lastNUtf8Chars(fullText, 2, tail2, sizeof(tail2));

    /* 1. Learned context from Muse replies & user clicks (reuse tail2 to avoid duplicate strlen/scan) */
    if (ctx) {
        char last1[8] = {};
        if (tail2Len == 6u) {
            last1[0] = tail2[3]; last1[1] = tail2[4]; last1[2] = tail2[5]; last1[3] = '\0';
            cnt += ctx->matchLead(last1, outWords + cnt, maxOut - cnt);
        } else if (lastUtf8Char(fullText, last1) >= 3) {
            cnt += ctx->matchLead(last1, outWords + cnt, maxOut - cnt);
        }
    }

    /* 2. SD card contextual phrase completions (keyed by ">詞" or 2-char tail) */
    if (sd && sd->isLoaded() && tail2Len >= 4u) {
        const char *sdOut[8] = {};
        size_t sdn = sd->lookup(tail2, sdOut, 8);
        for (size_t i = 0; i < sdn && cnt < maxOut; ++i) {
            bool dup = false;
            for (size_t j = 0; j < cnt; ++j) if (strcmp(outWords[j], sdOut[i]) == 0) { dup = true; break; }
            if (!dup) outWords[cnt++] = sdOut[i];
        }
    }

    /* 3. Built-in 2-char contextual table (O(log N) uint64_t binary search) */
    if (cnt < maxOut && tail2Len == 6u) {
        const uint64_t key =
            (static_cast<uint64_t>(static_cast<uint8_t>(tail2[0])) << 40) |
            (static_cast<uint64_t>(static_cast<uint8_t>(tail2[1])) << 32) |
            (static_cast<uint64_t>(static_cast<uint8_t>(tail2[2])) << 24) |
            (static_cast<uint64_t>(static_cast<uint8_t>(tail2[3])) << 16) |
            (static_cast<uint64_t>(static_cast<uint8_t>(tail2[4])) << 8)  |
            static_cast<uint64_t>(static_cast<uint8_t>(tail2[5]));
        size_t lo = 0u, hi = sizeof(kAssoc2Sorted) / sizeof(kAssoc2Sorted[0]);
        while (lo < hi) {
            const size_t mid = lo + ((hi - lo) >> 1);
            const uint64_t mk = kAssoc2Sorted[mid].key;
            if (mk < key) lo = mid + 1u;
            else if (mk > key) hi = mid;
            else {
                const char *p = kAssoc2Table[kAssoc2Sorted[mid].idx].followers;
                const size_t baseCnt = cnt; /* kAssoc2Table followers are curated unique; dedup only vs ctx/sd */
                size_t ringIdx = 0;
                while (*p && cnt < maxOut && ringIdx < ringCap) {
                    while (*p == ' ') ++p;
                    if (!*p) break;
                    char *dst = ring[ringIdx];
                    size_t len = 0;
                    while (*p && *p != ' ' && len + 1 < 24u) {
                        dst[len++] = *p++;
                    }
                    while (*p && *p != ' ') ++p;
                    if (len > 0) {
                        dst[len] = '\0';
                        bool dup = false;
                        for (size_t j = 0; j < baseCnt; ++j) if (strcmp(outWords[j], dst) == 0) { dup = true; break; }
                        if (!dup) {
                            outWords[cnt++] = dst;
                            ++ringIdx;
                        }
                    }
                }
                break;
            }
        }
    }
    return cnt;
}

}  // namespace taurus_phrase
