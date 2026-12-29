# ------------------------------------------------------------------ #
# Headless QtTest suites for the framework.
# ------------------------------------------------------------------ #

# Workspace core (dock layer retired 2026-11-20; this is the main suite).
add_executable(evision_ws_tests
    test_workspace.cpp
)
target_link_libraries(evision_ws_tests PRIVATE evision_gui Qt6::Test)
# -o: GUI-subsystem exe prints nowhere under ctest; always leave a report file.
add_test(NAME WorkspaceCore COMMAND evision_ws_tests
         -o ${CMAKE_CURRENT_BINARY_DIR}/ws_report.txt,txt)

# Desk persistence (DeskLayoutStore JSON round-trip).
add_executable(evision_deskstore_tests
    test_deskstore.cpp
)
target_link_libraries(evision_deskstore_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME DeskStore COMMAND evision_deskstore_tests)

# File inputs. The image half needs only QtGui; the video half covers the
# real playback (EVISION_TEST_VIDEO -> a sample path) when Qt Multimedia
# is in the build and the clear "not available" error when it is not.
add_executable(evision_filesources_tests
    test_filesources.cpp
)
target_link_libraries(evision_filesources_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME FileSources COMMAND evision_filesources_tests)

# WS-Discovery wire format (no hardware: parser + probe envelope only).
add_executable(evision_onvif_tests
    test_onvif.cpp
)
target_link_libraries(evision_onvif_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME OnvifDiscovery COMMAND evision_onvif_tests)

# IP camera source. No camera and no Qt Multimedia needed: the MJPEG
# multipart parser, the credential seams, and the HTTP path against a
# fake localhost camera (401 and a live JPEG stream).
add_executable(evision_network_source_tests
    test_network_source.cpp
)
target_link_libraries(evision_network_source_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME NetworkSource COMMAND evision_network_source_tests)

# TitleBar drag + move cursor: the main window must be movable by its
# title text and must show the move pointer. Covers the childAt() /
# WA_TransparentForMouseEvents hit-test bug.
add_executable(evision_titlebar_tests
    test_titlebar.cpp
)
target_link_libraries(evision_titlebar_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME TitleBarDrag COMMAND evision_titlebar_tests)

# Latency meter + percentile chart: candle aggregation, CSV, probe
# RAII, timeframes, wheel zoom / drag pan, fold and Clear.
add_executable(evision_percentile_tests
    test_percentile.cpp
)
target_link_libraries(evision_percentile_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME Percentile COMMAND evision_percentile_tests)

# Per-frame latency traces: tree aggregation (Sample / Union / Flow),
# queue-vs-process, non-mixing of frames, dropped attribution and the
# measurement-validation counters.
add_executable(evision_frame_trace_tests
    test_frame_trace.cpp
)
target_link_libraries(evision_frame_trace_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME FrameTrace COMMAND evision_frame_trace_tests)

# FrameBusBridge teardown: no double free or corruption when the main
# window closes with live capture. QtExecutor was both a QObject child
# and shared_ptr-owned by the bus Entry, causing a double destroy at
# shutdown.
add_executable(evision_busbridge_tests
    test_busbridge.cpp
)
target_link_libraries(evision_busbridge_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME BusBridgeTeardown COMMAND evision_busbridge_tests)

# Bayer RAW10 engine: the NEON unpack and
# demosaic rows must reproduce the scalar reference exactly, and the
# 16->8 display anchor must match Qt's RGB64->RGB32 rounding. Header-only,
# no camera needed.
add_executable(evision_bayer_tests
    test_bayer_convert.cpp
)
target_link_libraries(evision_bayer_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME BayerConvert COMMAND evision_bayer_tests)

# YUV 4:2:0 -> RGB32 engine: known BT.709/BT.601 vectors, the
# NEON path bit-identical to the scalar definition, I420 == NV12, padded
# strides, odd sizes, parallel == single, and the decode-preference key
# mapping. Header-only, no camera needed.
add_executable(evision_yuv_tests
    test_yuv_convert.cpp
)
target_link_libraries(evision_yuv_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME YuvConvert COMMAND evision_yuv_tests)

# GstYuvPlanes geometry: the tight I420/NV12 formulas used by the
# software decoders (no GstVideoMeta; otherwise the picture is sheared)
# and the Venus NV12 meta path. Needs the GStreamer headers the Linux
# build has; skipped elsewhere.
if(EVISION_HAS_GSTREAMER)
    add_executable(evision_gstplanes_tests
        test_gst_yuv_planes.cpp
    )
    target_link_libraries(evision_gstplanes_tests PRIVATE evision_gui Qt6::Test)
    target_include_directories(evision_gstplanes_tests PRIVATE ${GSTREAMER_INCLUDE_DIRS})
    target_compile_definitions(evision_gstplanes_tests PRIVATE
        EVISION_HAS_GSTREAMER EVISION_GST_HAVE_HEADERS=1)
    add_test(NAME GstYuvPlanes COMMAND evision_gstplanes_tests)
endif()

# System Status real-data agent (#99): the pure parsers of
# SystemMetrics (/proc/stat, /proc/meminfo, thermal zone types,
# cpu_capacity), the setRowLabel contract, and a live /proc//sys smoke
# pass (skipped off Linux).
add_executable(evision_system_metrics_tests
    test_system_metrics.cpp
)
target_link_libraries(evision_system_metrics_tests PRIVATE evision_gui Qt6::Test)
add_test(NAME SystemMetrics COMMAND evision_system_metrics_tests)

# Online -> Social (live web) unit suite: URL tools, the watch-page /
# player / master-playlist parsers against recorded fixtures, and the
# source's URL rejection. The live half (LIVEWEB_LIVE=1) needs network
# and is skipped otherwise.
if(EVISION_SOCIAL_BUILT)
    add_executable(evision_social_tests
        social/tst_social.cpp
    )
    target_link_libraries(evision_social_tests PRIVATE evision_gui Qt6::Test)
    target_compile_definitions(evision_social_tests PRIVATE
        SOCIAL_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/social/fixtures")
    add_test(NAME SocialLiveWeb COMMAND evision_social_tests)

    # Live-path decode benchmark: runs the
    # production LiveWebFrameSource headlessly and prints fps / convert /
    # gaps. NOT a ctest — needs internet and a live URL.
    add_executable(evision_probe_live
        probe_live.cpp
    )
    target_link_libraries(evision_probe_live PRIVATE evision_gui)
endif()

# GUI broadcast channel: RGB32 -> NV12
# converter (known vectors, NEON == scalar, padded strides, odd sizes) and
# the desk capture timer (offscreen widget, aspect fit, start/stop).
if(EVISION_BROADCAST_BUILT)
    add_executable(evision_broadcast_tests
        test_broadcast.cpp
    )
    target_link_libraries(evision_broadcast_tests PRIVATE evision_gui Qt6::Test)
    add_test(NAME BroadcastChannel COMMAND evision_broadcast_tests)
    set_tests_properties(BroadcastChannel PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endif()

# ByteTrack audit harness: record real NPU detections
# from a video file, then replay them through ByteTracker with different
# configurations. NOT a ctest — it takes arguments and writes CSV files.
add_executable(evision_track_bench
    track_bench.cpp
)
target_link_libraries(evision_track_bench PRIVATE evision_gui)
# EVISION_HAS_GSTREAMER is PRIVATE to evision_gui (framework-internal), so
# the harness re-declares it to include GstVideoFileSource directly.
if(EVISION_HAS_GSTREAMER)
    target_compile_definitions(evision_track_bench PRIVATE EVISION_HAS_GSTREAMER)
    target_include_directories(evision_track_bench PRIVATE ${GSTREAMER_INCLUDE_DIRS})
endif()

# Occlusion/identity audit harness: loop a short video through the real pipeline
# (source -> bridge -> YoloFrameConsumer with ByteTrack + ReID) headlessly
# and dump per-loop CSV. NOT a ctest — analysis only, needs offscreen QPA.
add_executable(evision_repeat_bench
    repeat_bench.cpp
)
target_link_libraries(evision_repeat_bench PRIVATE evision_gui)

# QNN/HTP reload: the manual NPU toggle must survive a second load
# (QNN_DEVICE_ERROR_INVALID_CONFIG). Needs the staged model
# and runtime: skipped (exit 77) when the host has no NPU toolchain.
if(TARGET evision_inference)
    add_executable(evision_qnn_reload_tests
        test_qnn_reload.cpp
    )
    target_link_libraries(evision_qnn_reload_tests PRIVATE evision_inference)
    # Overlap: a parked NPU consumer plus a cold start. This is the shape the
    # GUI produced "EP library is already registered" with.
    add_executable(evision_qnn_twosessions_tests
        test_qnn_twosessions.cpp
    )
    target_link_libraries(evision_qnn_twosessions_tests PRIVATE evision_inference)

    # ReID gallery semantics (match /
    # refusal / TTL / cap / id stability) and the OSNet BGRA->NCHW
    # preprocessing. The real HTP load runs only when EVISION_OSNET_MODEL
    # and EVISION_QNN_ROOT are set; otherwise it skips.
    add_executable(evision_reid_tests
        test_reid.cpp
    )
    target_link_libraries(evision_reid_tests PRIVATE evision_inference Qt6::Test)
    add_test(NAME ReId COMMAND evision_reid_tests)

    # v3 identity gallery: evidence before an ID, adoption in the
    # grey band, per-frame uniqueness, provisional promotion, admissions
    # and anti-flood, dirty crops never learned, the 32-view cap, source
    # isolation, TTL/bytes and the memory budget, orphan reclamation.
    add_executable(evision_reid_v3_tests
        test_reid_v3.cpp
    )
    target_link_libraries(evision_reid_v3_tests PRIVATE evision_inference Qt6::Test)
    add_test(NAME ReIdV3 COMMAND evision_reid_v3_tests)

    # Phase 9 (S2 lifecycle claims): replay a Phase 8A dump through the
    # PRODUCTION ReIdRegistry — S0 parity against the dump and S2 parity
    # against `audit/reid_sim.py --emit`. NOT a ctest: takes dump paths.
    add_executable(evision_reid_replay
        reid_replay.cpp
    )
    target_link_libraries(evision_reid_replay PRIVATE evision_inference)
endif()
