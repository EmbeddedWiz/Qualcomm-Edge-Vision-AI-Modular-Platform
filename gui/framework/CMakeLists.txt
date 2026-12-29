# ------------------------------------------------------------------ #
# evision_gui : the dockable-workspace vision-console framework
# (reusable static lib; the legacy dock layer was retired 2026-11-20)
# ------------------------------------------------------------------ #
add_library(evision_gui STATIC
    src/core/FrameSource.h
    src/core/QtExecutor.h

    src/theme/Theme.h
    src/theme/Theme.cpp

    src/shell/FramelessWindow.h
    src/shell/FramelessWindow.cpp
    src/shell/TitleBar.h
    src/shell/TitleBar.cpp
    src/shell/AppIcon.h
    src/shell/AppIcon.cpp

    src/workspace/WindowRegistry.h
    src/workspace/WindowRegistry.cpp
    src/workspace/SnapEngine.h
    src/workspace/SnapEngine.cpp
    src/workspace/Workspace.h
    src/workspace/Workspace.cpp
    src/workspace/WorkspaceWindow.h
    src/workspace/WorkspaceWindow.cpp
    src/workspace/DeskLayoutStore.h
    src/workspace/DeskLayoutStore.cpp
    src/workspace/CollapsibleContent.h

    src/video/VideoView.h
    src/video/VideoView.cpp
    src/video/FrameBusBridge.h
    src/video/FrameBusBridge.cpp
    src/video/VideoMetrics.h
    src/video/VideoMetrics.cpp
    src/video/V4l2FrameSource.h
    src/video/V4l2FrameSource.cpp
    src/video/ImageFileFrameSource.h
    src/video/ImageFileFrameSource.cpp
    src/video/VideoFileFrameSource.h
    src/video/VideoFileFrameSource.cpp
    src/video/NetworkStreamFrameSource.h
    src/video/NetworkStreamFrameSource.cpp
    src/video/VideoToolbar.h
    src/video/VideoToolbar.cpp
    # YUV 4:2:0 -> RGB32 (NEON + scalar) and the decoder preference shared
    # by every GStreamer source; header-only by design.
    src/video/YuvConvert.h
    src/video/DecodePref.h
    src/video/GstDecodePref.h
    src/video/GstYuvPlanes.h

    src/log/LogView.h
    src/log/LogView.cpp

    src/monitor/SystemStatusView.h
    src/monitor/SystemStatusView.cpp
    src/monitor/SystemMetrics.h
    src/monitor/SystemMetrics.cpp

    src/metrics/LatencyMonitor.h
    src/metrics/LatencyMonitor.cpp
    src/metrics/PercentileChartView.h
    src/metrics/PercentileChartView.cpp
    # Per-frame trace model keyed by the FrameBus sequence and the
    # tree-table window that paints its snapshot.
    src/metrics/FrameTraceMonitor.h
    src/metrics/FrameTraceMonitor.cpp
    src/metrics/PipelineTraceView.h
    src/metrics/PipelineTraceView.cpp

    src/input/SourceControlView.h
    src/input/SourceControlView.cpp
    src/input/HostProbe.h
    src/input/HostProbe.cpp
    src/input/OnvifDiscovery.h
    src/input/OnvifDiscovery.cpp
    src/input/OnvifStreamUri.h
    src/input/OnvifStreamUri.cpp

    src/models/ModelsView.h
    src/models/ModelsView.cpp
    src/models/DetectionsView.h
    src/models/DetectionsView.cpp
    src/models/ReIdObjectsView.h
    src/models/ReIdObjectsView.cpp
)

target_include_directories(evision_gui PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(evision_gui PUBLIC Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network
                      evision_core)

# YOLO as a FrameBus consumer. Only compiled when the inference layer
# found a staged ONNX Runtime; the macro tells the demo whether to offer the
# --yolo-model wiring at all. The consumer header includes the inference
# headers, so its sources move with the layer (a host without the staged
# runtime builds the rest of the framework unchanged).
if(TARGET evision_inference)
    target_sources(evision_gui PRIVATE
        src/inference/YoloFrameConsumer.h
        src/inference/YoloFrameConsumer.cpp)
    target_link_libraries(evision_gui PUBLIC evision_inference)
    target_compile_definitions(evision_gui PUBLIC EVISION_HAS_INFERENCE)
endif()

# M4: ByteTrack (Qt-free, CPU) rides the YOLO consumer path. Optional like
# inference so the framework still builds standalone.
if(TARGET evision_tracking)
    target_link_libraries(evision_gui PUBLIC evision_tracking)
    target_compile_definitions(evision_gui PUBLIC EVISION_HAS_TRACKING)
endif()

# Optional video-file decoder. Link HERE, not in the parent CMakeLists:
# linking Qt6::Multimedia from a parent directory to a target defined in a
# subdirectory breaks generate on Ubuntu 24 / Qt 6.4.2 (the plugin
# auto-import evaluates $<TARGET_LINKER_FILE:Qt6::Multimedia> and reports
# "No target Qt6::Multimedia"). The flag is decided in gui/CMakeLists.txt.
if(EVISION_HAS_MULTIMEDIA)
    target_link_libraries(evision_gui PUBLIC Qt6::Multimedia)
    target_compile_definitions(evision_gui PUBLIC EVISION_HAS_MULTIMEDIA)
endif()

# Native RTSP backend (Linux, GStreamer). Compiled only when the parent
# found the gst dev files; otherwise RTSP keeps the Qt Multimedia path.
if(EVISION_HAS_GSTREAMER)
    target_sources(evision_gui PRIVATE
        src/video/GstRtspFrameSource.h
        src/video/GstRtspFrameSource.cpp
        src/video/GstVideoFileSource.h
        src/video/GstVideoFileSource.cpp)
    target_include_directories(evision_gui PRIVATE ${GSTREAMER_INCLUDE_DIRS})
    target_link_directories(evision_gui PRIVATE ${GSTREAMER_LIBRARY_DIRS})
    target_link_libraries(evision_gui PRIVATE ${GSTREAMER_LIBRARIES})
    # PRIVATE: the macro guards only framework-internal code; consumers
    # (demo/tests) keep the generic FrameSource contract.
    target_compile_definitions(evision_gui PRIVATE EVISION_HAS_GSTREAMER)
endif()

# Online -> Social: a public live web stream (YouTube LIVE) as a regular
# FrameSource. Self-contained module (QtNetwork resolver + in-process
# GStreamer HLS player); the application only wires it into the tree. Full
# rollback = EVISION_BUILD_SOCIAL=OFF, or delete the block + the
# src/video/social directory.
if(EVISION_BUILD_SOCIAL AND UNIX AND NOT APPLE)
    set(EVISION_SOCIAL_SOURCES
        src/video/social/UrlTools.h
        src/video/social/UrlTools.cpp
        src/video/social/LiveWebResolver.h
        src/video/social/LiveWebResolver.cpp
        src/video/social/HlsPlayer.h
        src/video/social/HlsPlayer.cpp
        src/video/social/HlsSeekProbe.h
        src/video/social/HlsSeekProbe.cpp
        src/video/social/LiveDelayProxy.h
        src/video/social/LiveDelayProxy.cpp
        src/video/social/GstMini.h
        src/video/social/LiveWebFrameSource.h
        src/video/social/LiveWebFrameSource.cpp)
    # Prefer the gst -dev pkg-config result (Radxa); otherwise link the
    # GstMini.h ABI shim against the versioned runtime objects (VM has the
    # runtime but no -dev headers, and nothing gets installed).
    set(EVISION_SOCIAL_GST_OK OFF)
    if(EVISION_HAS_GSTREAMER)
        set(EVISION_SOCIAL_GST_OK ON)
    else()
        find_library(EVISION_GST_CORE NAMES libgstreamer-1.0.so.0 gstreamer-1.0
                     PATHS /usr/lib/aarch64-linux-gnu /usr/lib/x86_64-linux-gnu
                           /usr/lib /usr/local/lib)
        find_library(EVISION_GST_APP NAMES libgstapp-1.0.so.0 gstapp-1.0
                     PATHS /usr/lib/aarch64-linux-gnu /usr/lib/x86_64-linux-gnu
                           /usr/lib /usr/local/lib)
        find_library(EVISION_GST_GLIB NAMES libgobject-2.0.so.0 gobject-2.0
                     PATHS /usr/lib/aarch64-linux-gnu /usr/lib/x86_64-linux-gnu
                           /usr/lib /usr/local/lib)
        # libgobject itself needs libglib at link time (linkers default to
        # --no-copy-dt-needed-entries); name it explicitly.
        find_library(EVISION_GST_GLIB2 NAMES libglib-2.0.so.0 glib-2.0
                     PATHS /usr/lib/aarch64-linux-gnu /usr/lib/x86_64-linux-gnu
                           /usr/lib /usr/local/lib)
        if(EVISION_GST_CORE AND EVISION_GST_APP AND EVISION_GST_GLIB
           AND EVISION_GST_GLIB2)
            set(EVISION_SOCIAL_GST_OK ON)
        endif()
    endif()
    if(EVISION_SOCIAL_GST_OK)
        target_sources(evision_gui PRIVATE ${EVISION_SOCIAL_SOURCES})
        target_include_directories(evision_gui PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/src/video/social)
        target_compile_definitions(evision_gui PUBLIC EVISION_HAS_SOCIAL)
        if(EVISION_HAS_GSTREAMER)
            target_compile_definitions(evision_gui PRIVATE EVISION_GST_HAVE_HEADERS=1)
        else()
            target_link_libraries(evision_gui PRIVATE
                ${EVISION_GST_CORE} ${EVISION_GST_APP} ${EVISION_GST_GLIB}
                ${EVISION_GST_GLIB2})
        endif()
        set(EVISION_SOCIAL_BUILT ON CACHE INTERNAL "Online->Social compiled")
        message(STATUS "Social source (YouTube live): enabled")
    else()
        message(STATUS "Social source (YouTube live): disabled (no GStreamer runtime)")
    endif()
endif()

# GUI broadcast channel: desk capture +
# NEON RGB32->NV12 + Venus H.265 + RTP/UDP. Needs the gst dev headers
# (appsrc/rtph265pay/udpsink) and the Venus encoder node at runtime; the
# module stays out of the build unless EVISION_BUILD_BROADCAST=ON.
if(EVISION_BUILD_BROADCAST AND EVISION_HAS_GSTREAMER AND UNIX AND NOT APPLE)
    target_sources(evision_gui PRIVATE
        src/broadcast/BroadcastConfig.h
        src/broadcast/DeskCapture.h
        src/broadcast/DeskCapture.cpp
        src/broadcast/RgbToNv12.h
        src/broadcast/RgbToNv12.cpp
        src/broadcast/VenusH265Encoder.h
        src/broadcast/VenusH265Encoder.cpp
        src/broadcast/GuiBroadcaster.h
        src/broadcast/GuiBroadcaster.cpp)
    target_compile_definitions(evision_gui PUBLIC EVISION_HAS_BROADCAST)
    set(EVISION_BROADCAST_BUILT ON CACHE INTERNAL "GUI broadcast compiled")
    message(STATUS "GUI broadcast channel (H.265/RTP): enabled")
elseif(EVISION_BUILD_BROADCAST)
    message(STATUS "GUI broadcast channel: disabled (needs Linux + GStreamer dev)")
endif()

# Windows-only DWM shadow hook.
if(WIN32)
    target_link_libraries(evision_gui PUBLIC dwmapi)
endif()
