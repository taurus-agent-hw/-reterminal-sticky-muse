Muse Sticky v3.0.53 Release Notes
Based on v3.0.52 (ESP-IDF v6.0.3, Seeed reTerminal Sticky ESP32-S3, 480x800 4-gray SSD1677).
Key Updates
1. Wall-clock aligned deep-sleep wakeups & nighttime Roman-hour-only policy (components/muse/boards/sticky_env_rtc.c, components/muse/eink/muse_eink_ui.cpp)
   * Nighttime (23:00–06:59) always wakes once per hour at HH:00:02 to update the Roman numeral clock only (zero Wi-Fi).
   * Daytime (07:00–22:59) with push-wake enabled aligns wakeups to wall-clock slots (:00, :15, :30, :45 for 15/30/60 min).
   * Order fix: sticky_deep_sleep_clock_boot() now refreshes the Roman numeral / digital clock before deciding to full-boot for daytime Wi-Fi push sync, eliminating missed hourly flips.
2. 7-Page Plain-Language Settings Reorganization (components/muse/eink/muse_eink_settings.cpp)
   * Top-level menu reorganized into 7 clear pages: 網路與帳號 (Wi-Fi/Muse/藍牙), 畫面與外觀 (休眠畫面樣式/頂端列), 睡眠與省電, 聲音與勿擾, 鍵盤與輸入, 環境與感測器, 電池與系統 (電池/時間/儲存/API/版本/關機).
   * Merged 定時聯網方式 + 電池定時喚醒 into a single 深眠定時收推播 selector (關閉(最省電) / 每 15 分(白天) / 每 30 分(白天) / 每 60 分(白天)).
   * When 深眠時機 is 僅淺睡(不斷線), deep-sleep-only items clearly show 僅深眠時生效.
   * Removed duplicate 清除歷史紀錄 from the settings home screen and moved buzzer/DND out of maintenance into 聲音與勿擾.
3. Version bump: version.txt and devices/guides/reterminal-sticky.md updated to 3.0.53.
Build Verification
* Toolchain: ESP-IDF v6.0.3 (IDF_TARGET=esp32s3, SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.sticky").
* BUILD_RC=0, esp_app_desc_t: 3.0.53+nogit.
* Signed muse-gadget.bin: 6,230,016 bytes (0x5f1000, 15% free in 0x700000).