#!/usr/bin/env python3
"""Exercise production camera.c with deterministic USB/RTOS schedule shims.
These are source-level invariants, not hardware timing or UVC certification.
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADERS = ['sdkconfig.h', 'esp_err.h', 'cJSON.h', 'esp_http_server.h', 'freertos/FreeRTOS.h',
           'freertos/task.h', 'freertos/semphr.h', 'freertos/queue.h',
           'esp_heap_caps.h', 'esp_intr_alloc.h', 'esp_log.h', 'esp_timer.h',
           'driver/gpio.h', 'usb/usb_host.h', 'usb/uvc_host.h']
CASES = ['h264_ordered_preview','h264_ring_eviction','h264_parameter_cache','large_video_first_frame','small_video_wait_bound','large_video_wait_bound','video_overflow_diagnostic','late_video_overflow','usb_recovery_healthy','usb_recovery_late_timeout','usb_recovery_fault','usb_recovery_absent','usb_recovery_drain_retry','usb_recovery_enable_failure','usb_recovery_stop_failure','usb_recovery_busy','manual_motion', 'invalid_motion', 'tracking_move', 'stale_tracking',
         'stale_move', 'stop_failure', 'stop_priority', 'stop_between_axes',
         'motion_deadline', 'timeout_ownership','usb_timeout_diagnostic','usb_disconnect_diagnostic','usb_stall_diagnostic','probe_waits_first_frame','probe_waits_uvc_open','probe_after_first_frame','probe_disabled_recovery', 'frame_ownership', 'frame_freshness',
         'parameter_roundtrip','parameter_readback_mismatch','parameter_unsupported',
         'video_stop_gate','video_modes_and_deadline','video_switch','video_rollback_open',
         'video_rollback_timeout','video_disconnect_pending','video_old_completion','video_rollback_failure',
         'settings_enqueue_race','parameter_enqueue_race','settings_stop_failure','parameter_unknown_readback',
         'late_frame_fence','frame_commit_race','video_fps_mismatch','stream_event_commit_race','initial_attach_epoch','parameter_uint32','parameter_bool','parameter_ae_modes','parameter_auto_dependency',
         'parameter_confirmed','parameter_confirmation_overtaken','parameter_confirmation_epoch',
         'maintenance_success','maintenance_stop_failure','maintenance_video_timeout','maintenance_video_failure','maintenance_no_camera','video_preference_restore','maintenance_tracking','maintenance_tracking_readback','maintenance_frame_fence','parameter_hue','parameter_power_line','video_confirmed_save','video_confirmed_save_failure','video_confirmed_failure','video_persist_reservation','video_persist_maintenance','video_persist_disconnect','video_persist_stale_skip']
with tempfile.TemporaryDirectory(prefix='kandao-camera-test-') as directory:
    temp = Path(directory)
    for header in HEADERS:
        path = temp / header
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('#include "test_camera_shim.h"\n')
    binary = temp / 'test_camera'
    subprocess.run([os.environ.get('CC', 'cc'), '-std=gnu11', '-Wall', '-Wextra',
                    '-Werror', '-Wno-unused-parameter', '-fsanitize=address,undefined',
                    '-g', '-I', str(temp), '-I', str(ROOT/'tools'),
                    str(ROOT/'tools/test_camera_lifecycle.c'), str(ROOT/'main/rtp.c'), '-o', str(binary)], check=True)
    failures = []
    for case in CASES:
        result = subprocess.run([str(binary), case], capture_output=True, text=True)
        print(result.stdout, end='')
        if result.returncode:
            print(result.stderr, end='')
            failures.append(case)
    if failures:
        raise SystemExit('FAILED: ' + ', '.join(failures))
