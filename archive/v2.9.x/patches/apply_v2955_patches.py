#!/usr/bin/env python3
"""Apply and verify all 79 Track A v2.9.55-v2.9.61 patches onto Muse_Sticky v2.9.54 esp32/."""

import argparse
import os
import re
import subprocess
import sys

PATCH_ORDER = [
    "A30_v2.9.55_token_limits_ssdp_dedup_backup_and_jpeg_err.patch",
    "B27_v2.9.55_usb_nosleep_and_battery_push_wake.patch",
    "A31_v2.9.55_history_import_body_flags_and_nickname_sync.patch",
    "B28_v2.9.55_ime_ctx_capacity_and_score_ranking.patch",
    "A32_v2.9.55_files_io_error_and_ftell_bounds.patch",
    "B29_v2.9.55_settings_ui_push_wake_toggle.patch",
    "A33_v2.9.55_weather_fetch_task_guard_and_bounds.patch",
    "B30_v2.9.55_stocks_realtime_twse_and_finnhub_api.patch",
    "A34_v2.9.55_dual_power_dfs_and_wifi_ps.patch",
    "A35_v2.9.55_link_register_command_consolidation.patch",
    "A36_v2.9.55_deep_command_consolidation_and_guide.patch",
    "A37_v2.9.55_usb_burst_pm_lock_and_ledc_xtal.patch",
    "B31_v2.9.55_power_telemetry_finnhub_cfg_and_ui_tier.patch",
    "A38_v2.9.55_sht40_usb_temp_offset.patch",
    "B32_v2.9.55_settings_ui_usb_temp_offset.patch",
    "A39_v2.9.55_console_finnhub_key.patch",
    "B33_v2.9.55_battery_care_ui_status.patch",
    "A40_v2.9.55_pre_release_stack_and_copy_guards.patch",
    "A41_v2.9.55_fix_power_tier_global_linkage.patch",
    "B34_v2.9.55_stocks_quote_source_badge.patch",
    "B35_v2.9.55_quick_reply_full_override.patch",
    "B36_v2.9.55_dict_import_zhuyin_key_support.patch",
    "A42_v2.9.55_align_sht40_realtime_and_history_temp.patch",
    "A43_v2.9.55_explicit_jpeg_format_error_codes.patch",
    "A44_v2.9.55_fix_stocks_stack_overflow_and_nvs_cache.patch",
    "B37_v2.9.55_ha_appliance_control_lan_rest.patch",
    "A45_v2.9.55_ha_worker_race_and_url_validation.patch",
    "B38_v2.9.55_ha_ui_onboarding_and_frame_feedback.patch",
    "A46_v2.9.55_ha_security_zeroize_and_http_guards.patch",
    "B39_v2.9.55_settings_ui_push_wake_60m.patch",
    "A47_v2.9.56_calendar_bounds_wday_and_nvs_hygiene.patch",
    "B40_v2.9.56_notes_title_width_and_stroke_limit_ux.patch",
    "A48_v2.9.57_i2c_battery_sleep_diag_and_sensor_preload.patch",
    "A49_v2.9.57_backup_bundle_images_and_sd_cap.patch",
    "B41_v2.9.57_custom_dict_zhuyin_candidates_priority.patch",
    "B42_v2.9.57_shared_ui_keys_and_settings_sleep_consolidation.patch",
    "A50_v2.9.57_http_buf_truncation_and_redirect_guards.patch",
    "B43_v2.9.57_deep_sleep_no_clock_and_ha_large_fonts.patch",
    "A51_v2.9.57_hw_http_redirect_and_netbios_bounds.patch",
    "B44_v2.9.57_desk_calendar_roman_hour_and_weather_env_layout.patch",
    "A52_v2.9.57_file_io_error_and_backup_bounds.patch",
    "B45_v2.9.57_preserve_pushed_image_in_deep_sleep.patch",
    "B46_v2.9.57_ha_ui_v2_water_bulb_color_and_subpages.patch",
    "B47_v2.9.58_ha_dynamic_discovery_and_muse.patch",
    "A53_v2.9.58_ha_op_timeout_mediaplayer_and_target_guards.patch",
    "B48_v2.9.59_ha_card_vector_icons_fan_speaker_switch.patch",
    "B49_v2.9.59_flagship_desk_calendar_and_home_screen_ux.patch",
    "A54_v2.9.59_rtc_mutex_utf8_and_hw_url_guards.patch",
    "B50_v2.9.59_pomodoro_ring_fit_and_running_ctrl_ux.patch",
    "A55_v2.9.59_notes_touch_divzero_and_utf8_guards.patch",
    "B51_v2.9.59_toolbox_kbd_cand_swipe_and_chip_ux.patch",
    "A56_v2.9.59_games_espnow_bounds_and_deck_guards.patch",
    "B52_v2.9.59_zhuyin_space_mru_and_utf8_ux.patch",
    "A57_v2.9.59_chat_hist_wipe_and_psram_free_guards.patch",
    "B53_v2.9.59_toolbox_kbd_landscape_and_bounds_ux.patch",
    "A58_v2.9.59_weather_json_coords_utf8_and_alloc_guards.patch",
    "B54_v2.9.59_pomodoro_landscape_responsive_ux.patch",
    "A59_v2.9.59_stocks_utf8_finite_and_alloc_guards.patch",
    "B55_v2.9.59_weather_landscape_responsive_ux.patch",
    "A60_v2.9.59_toolbox_album_bounds_g4_overflow_and_err_guards.patch",
    "B56_v2.9.59_stocks_landscape_detail_and_tab_ux.patch",
    "A61_v2.9.59_settings_secure_zero_wifi_and_bounds.patch",
    "B57_v2.9.59_calendar_landscape_responsive_and_utf8_ux.patch",
    "B58_v2.9.59_notes_landscape_responsive_and_bounds_ux.patch",
    "A62_v2.9.59_console_wifi_wipe_and_strict_int_bounds.patch",
    "A63_v2.9.59_sticky_cmd_cjson_null_and_bounds.patch",
    "B59_v2.9.59_settings_landscape_responsive_and_kbd_ux.patch",
    "A64_v2.9.59_wifi_known_null_cjson_and_wipe_guards.patch",
    "B60_v2.9.59_home_and_pull_menu_landscape_ux.patch",
    "A65_v2.9.59_chat_text_bounds_and_null_guards.patch",
    "B61_v2.9.59_toolbox_album_landscape_3x2_ux.patch",
    "A66_v2.9.59_options_json_bounds_and_null_guards.patch",
    "B62_v2.9.59_games_hub_landscape_responsive_ux.patch",
    "A67_v2.9.59_options_state_null_and_bounds_guards.patch",
    "B63_v2.9.59_taurus_chat_hitbox_and_assoc_utf8_ux.patch",
    "A68_v2.9.60_battery_wake_cache_and_ds_weather_nvs.patch",
    "B64_v2.9.60_dynamic_weather_precision_and_sun_arc_fix.patch",
    "A69_v2.9.61_voice_cancel_note_and_ha_csv_compact.patch",
    "B65_v2.9.61_listening_cancel_send_dock_ux.patch",
]

SECRET_RE = re.compile(
    r"(mgst_[A-Za-z0-9]{12,}|sk-[A-Za-z0-9]{16,}|AIza[0-9A-Za-z\-_]{20,}|ghp_[0-9A-Za-z]{20,})"
)


def main() -> int:
    parser = argparse.ArgumentParser(description="Apply v2.9.55-v2.9.61 patches to v2.9.54 esp32/")
    parser.add_argument("--esp32-dir", required=True, help="Path to muse-gadget-sdk/esp32")
    parser.add_argument("--patch-dir", required=True, help="Directory containing the .patch files")
    parser.add_argument("--dry-run", action="store_true", help="Only verify without modifying files")
    args = parser.parse_args()

    for name in PATCH_ORDER:
        p = os.path.join(args.patch_dir, name)
        if not os.path.isfile(p):
            print(f"[FAIL] Missing patch: {p}", file=sys.stderr)
            return 1

    if not args.dry_run:
        for name in PATCH_ORDER:
            p = os.path.join(args.patch_dir, name)
            with open(p, "rb") as fh:
                res = subprocess.run(["patch", "-p1"], cwd=args.esp32_dir, stdin=fh)
            if res.returncode != 0:
                print(f"[FAIL] Patch failed: {name}", file=sys.stderr)
                return 2
            print(f"[OK] Applied {name}")

        guide = os.path.join(args.esp32_dir, "main", "guide.md")
        gsz = os.path.getsize(guide)
        if gsz > 2048:
            print(f"[FAIL] guide.md exceeds 2048 bytes ({gsz})", file=sys.stderr)
            return 3
        print(f"[OK] guide.md size = {gsz} bytes (<= 2048)")

        ver_txt = os.path.join(args.esp32_dir, "version.txt")
        if os.path.isfile(ver_txt):
            with open(ver_txt, "w", encoding="utf-8") as vf:
                vf.write("2.9.61\n")
            print("[OK] Updated version.txt -> 2.9.61")

        for dp, _, fns in os.walk(args.esp32_dir):
            if "managed_components" in dp or "build" in dp:
                continue
            for fn in fns:
                if not fn.endswith((".c", ".cpp", ".h", ".md")):
                    continue
                fp = os.path.join(dp, fn)
                with open(fp, "r", encoding="utf-8", errors="ignore") as fh:
                    if SECRET_RE.search(fh.read()):
                        print(f"[FAIL] Secret pattern in {fp}", file=sys.stderr)
                        return 4
        print("[OK] Security scan clean (0 secrets)")
    else:
        print(f"[OK] Verified all {len(PATCH_ORDER)} patches present for dry-run")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
