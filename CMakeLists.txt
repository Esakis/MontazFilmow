cmake_minimum_required(VERSION 3.24)

project(MontazFilmow VERSION 1.0.0 LANGUAGES CXX)
set(MONTAZ_RELEASE_VERSION "${PROJECT_VERSION}-rc.1")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreadedDLL)
set(FFMPEG_ROOT "" CACHE PATH "Katalog lokalnego zestawu FFmpeg")

if(MSVC)
    add_compile_options(/utf-8)
    add_compile_definitions(NOMINMAX)
endif()

add_library(MontazCore STATIC
    src/core/Time.cpp
    src/core/Time.h
    src/core/Project.cpp
    src/core/Project.h
    src/core/Lut3D.cpp
    src/core/Lut3D.h
    src/core/TransformAnimation.cpp
    src/core/TransformAnimation.h
    src/core/Stabilization.cpp
    src/core/Stabilization.h
    src/core/Cue.cpp
    src/core/Cue.h
    src/core/CueAnchor.cpp
    src/core/CueAnchor.h
    src/core/Validate.cpp
    src/core/Validate.h
    src/core/Evaluate.cpp
    src/core/Evaluate.h
    src/core/Append.cpp
    src/core/AudioEdits.cpp
    src/core/AudioEdits.h
    src/core/ChangeRate.cpp
    src/core/ChangeRate.h
    src/core/Link.cpp
    src/core/Link.h
    src/core/Move.cpp
    src/core/ClipClipboard.cpp
    src/core/ClipEdit.h
    src/core/Remove.cpp
    src/core/Remove.h
    src/core/SilenceCuts.cpp
    src/core/SilenceCuts.h
    src/core/Append.h
    src/core/FrameRange.cpp
    src/core/FrameRange.h
    src/core/Split.cpp
    src/core/Split.h
    src/core/FreezeFrame.cpp
    src/core/FreezeFrame.h
    src/core/Trim.cpp
    src/core/Trim.h
    src/core/History.cpp
    src/core/History.h
)
target_include_directories(MontazCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(MontazCore PUBLIC cxx_std_20)
target_link_libraries(MontazCore PRIVATE ole32)

include(cmake/FFmpeg.cmake)

cmake_host_system_information(RESULT windows_sdk_root QUERY WINDOWS_REGISTRY
    "HKLM/SOFTWARE/Microsoft/Windows Kits/Installed Roots"
    VALUE KitsRoot10 VIEW BOTH
)
set(windows_sdk_bin_dirs)
if(IS_DIRECTORY "$ENV{WindowsSdkVerBinPath}")
    list(APPEND windows_sdk_bin_dirs "$ENV{WindowsSdkVerBinPath}/x64")
endif()
foreach(sdk_root IN ITEMS "$ENV{WindowsSdkDir}" ${windows_sdk_root}
        "$ENV{ProgramFiles\(x86\)}/Windows Kits/10")
    if(IS_DIRECTORY "${sdk_root}/bin")
        file(GLOB sdk_versions LIST_DIRECTORIES true "${sdk_root}/bin/10.*")
        list(SORT sdk_versions COMPARE NATURAL ORDER DESCENDING)
        foreach(sdk_version IN LISTS sdk_versions)
            list(APPEND windows_sdk_bin_dirs "${sdk_version}/x64")
        endforeach()
    endif()
endforeach()
find_program(MONTAZ_FXC NAMES fxc.exe HINTS ${windows_sdk_bin_dirs} REQUIRED)

set(shader_header_dir "${CMAKE_CURRENT_BINARY_DIR}/shader_bytecode")
function(montaz_compile_shader entry profile source)
    set(header "${shader_header_dir}/${entry}.h")
    set(inputs "${source}" ${ARGN})
    list(TRANSFORM inputs PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/shaders/")
    add_custom_command(
        OUTPUT "${header}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${shader_header_dir}"
        COMMAND "${MONTAZ_FXC}" /nologo /Ges /O1 /T "${profile}" /E "${entry}"
                /Fh "${header}" /Vn "${entry}Bytecode" "${source}"
        DEPENDS "${MONTAZ_FXC}" ${inputs}
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/shaders"
        COMMENT "Kompilacja DXBC: ${entry}"
        VERBATIM
    )
endfunction()

montaz_compile_shader(videoVertex vs_4_0 video.hlsl)
montaz_compile_shader(videoPixel ps_4_0 video.hlsl)
montaz_compile_shader(videoOutputs ps_4_0 video_outputs.hlsl video.hlsl)
montaz_compile_shader(compositeVertex vs_4_0 composite.hlsl color.hlsl overlay.hlsl)
montaz_compile_shader(compositePixel ps_4_0 composite.hlsl color.hlsl overlay.hlsl)

add_library(MontazMedia STATIC
    "${shader_header_dir}/videoVertex.h"
    "${shader_header_dir}/videoPixel.h"
    "${shader_header_dir}/videoOutputs.h"
    "${shader_header_dir}/compositeVertex.h"
    "${shader_header_dir}/compositePixel.h"
    src/cache/CacheStore.cpp
    src/cache/CacheStore.h
    src/cache/ProxyJob.cpp
    src/cache/ProxyJob.h
    src/cache/ProxyMap.cpp
    src/cache/ProxyMap.h
    src/media/SourceFile.cpp
    src/media/SourceFile.h
    src/diagnostics/Metrics.cpp
    src/diagnostics/Metrics.h
    src/audio/AudioMixer.cpp
    src/audio/AudioMixer.h
    src/audio/AudioReader.cpp
    src/audio/AudioReader.h
    src/audio/NoiseReduction.cpp
    src/audio/NoiseReduction.h
    src/audio/TempoFilter.cpp
    src/audio/TempoFilter.h
    src/audio/Transcription.cpp
    src/audio/Transcription.h
    src/audio/SilenceAnalysis.cpp
    src/audio/SilenceAnalysis.h
    src/export/AudioEncoder.cpp
    src/export/AudioEncoder.h
    src/export/EncoderFactory.cpp
    src/export/EncoderFactory.h
    src/export/ExportPlanner.cpp
    src/export/ExportPlanner.h
    src/export/Mp4Muxer.cpp
    src/export/Mp4Muxer.h
    src/export/PacketCopier.cpp
    src/export/PacketCopier.h
    src/export/PacketCopyValidation.h
    src/export/OutputTransaction.cpp
    src/export/OutputTransaction.h
    src/storage/Srt.cpp
    src/storage/Srt.h
    src/export/RenderJob.cpp
    src/export/RenderJob.h
    src/export/VerifyOutput.cpp
    src/export/VerifyOutput.h
    src/export/VideoCodec.h
    src/export/VideoEncoder.cpp
    src/export/VideoEncoder.h
    src/media/AvSupport.cpp
    src/media/AvSupport.h
    src/media/AvcPacket.h
    src/media/FrameIndex.cpp
    src/media/FrameIndex.h
    src/media/Probe.cpp
    src/media/StillImage.cpp
    src/media/Probe.h
    src/media/HdrColor.h
    src/media/ProbeInput.h
    src/media/SeekIndex.cpp
    src/media/SeekIndex.h
    src/gpu/D3D11Reader.cpp
    src/gpu/D3D11Reader.h
    src/gpu/EncoderSurface.cpp
    src/gpu/EncoderSurface.h
    src/gpu/VideoSurface.cpp
    src/gpu/VideoSurface.h
    src/gpu/VideoPass.cpp
    src/gpu/VideoPass.h
    src/gpu/CompositePass.cpp
    src/gpu/CompositePass.h
    src/media/VideoReader.cpp
    src/media/VideoReader.h
    src/media/StabilizationAnalysis.cpp
    src/media/StabilizationAnalysis.h
    src/media/ObjectTracking.cpp
    src/media/ObjectTracking.h
    src/media/ProjectAnalysisFrames.cpp
    src/media/ProjectAnalysisFrames.h
    src/media/VerticalReframe.cpp
    src/media/VerticalReframe.h
    src/media/SceneAnalysis.cpp
    src/media/SceneAnalysis.h
    src/preview/AudioOutput.cpp
    src/preview/AudioOutput.h
    src/preview/PlaybackClock.cpp
    src/preview/PlaybackClock.h
    src/preview/Peaks.cpp
    src/preview/Peaks.h
    src/preview/Thumbnails.cpp
    src/preview/Thumbnails.h
    src/render/CaptionRaster.cpp
    src/render/CaptionRaster.h
    src/render/ColorOps.cpp
    src/render/ColorOps.h
    src/render/CpuFrame.cpp
    src/render/CpuFrame.h
    src/render/BackgroundRemoval.cpp
    src/render/BackgroundRemoval.h
    src/render/Geometry.cpp
    src/render/Geometry.h
    src/render/HdrFrame.cpp
    src/render/HdrFrame.h
    src/render/TrackingTransform.cpp
    src/render/TrackingTransform.h
)
target_include_directories(MontazMedia PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_include_directories(MontazMedia PRIVATE "${shader_header_dir}")
set(segmentation_dir "${CMAKE_CURRENT_SOURCE_DIR}/deps/segmentation")
file(GLOB segmentation_header CONFIGURE_DEPENDS "${segmentation_dir}/include/onnxruntime_c_api.h")
if(segmentation_header)
    target_include_directories(MontazMedia PRIVATE "${segmentation_dir}/include")
    target_compile_definitions(MontazMedia PRIVATE MONTAZ_HAS_ONNXRUNTIME_C_API=1)
endif()
target_link_libraries(MontazMedia PRIVATE d3d11 dxgi)
target_link_libraries(MontazMedia PUBLIC
    MontazCore
    FFmpeg::avformat
    FFmpeg::avcodec
    FFmpeg::avutil
    FFmpeg::avfilter
    FFmpeg::swscale
    FFmpeg::swresample
)

# Zachowaj nazwę celu dla dotychczasowych odbiorców renderu CPU.
add_library(MontazRender INTERFACE)
target_link_libraries(MontazRender INTERFACE MontazMedia)

include(CTest)
find_package(Qt6 6.8 REQUIRED COMPONENTS Quick QuickControls2 QuickDialogs2 Multimedia Concurrent)
target_link_libraries(MontazMedia PUBLIC Qt6::Multimedia Qt6::Gui PRIVATE Qt6::Quick ntdll ole32)
if(BUILD_TESTING)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Test)
endif()
qt_standard_project_setup(REQUIRES 6.8)

add_library(MontazStorage STATIC
    src/storage/CubeLut.cpp
    src/storage/CubeLut.h
    src/storage/ProjectJson.cpp
    src/storage/ProjectJson.h
    src/storage/Recovery.cpp
    src/storage/Recovery.h
    src/storage/Relink.cpp
    src/storage/Relink.h
)
target_link_libraries(MontazStorage PUBLIC MontazCore Qt6::Core PRIVATE MontazMedia)

qt_add_library(MontazUi STATIC)
target_include_directories(MontazUi PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src/app"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/preview"
)
target_link_libraries(MontazUi
    PUBLIC Qt6::Quick MontazCore MontazMedia MontazStorage
    PRIVATE Qt6::QuickControls2 Qt6::QuickDialogs2 Qt6::Concurrent MontazRender d3d11 dxgi
)

# Bez wtyczki rejestrator QML ma wyłącznie statyczny inicjalizator.
# Zachowaj go także w programach, które wczytują Main.qml bez startupu aplikacji.
if(MSVC)
    target_link_options(MontazUi INTERFACE "/WHOLEARCHIVE:$<TARGET_FILE:MontazUi>")
endif()

set_source_files_properties(qml/Settings.qml PROPERTIES QT_RESOURCE_ALIAS Settings.qml)
set_source_files_properties(qml/Main.qml PROPERTIES QT_RESOURCE_ALIAS Main.qml)
set_source_files_properties(qml/ShortcutsHelp.qml PROPERTIES QT_RESOURCE_ALIAS ShortcutsHelp.qml)
set_source_files_properties(qml/Library.qml PROPERTIES QT_RESOURCE_ALIAS Library.qml)
set_source_files_properties(qml/Timeline.qml PROPERTIES QT_RESOURCE_ALIAS Timeline.qml)
set_source_files_properties(qml/SilenceDialog.qml PROPERTIES QT_RESOURCE_ALIAS SilenceDialog.qml)
set_source_files_properties(qml/SceneDialog.qml PROPERTIES QT_RESOURCE_ALIAS SceneDialog.qml)
set_source_files_properties(qml/TrackingDialog.qml PROPERTIES QT_RESOURCE_ALIAS TrackingDialog.qml)
set_source_files_properties(qml/VerticalDialog.qml PROPERTIES QT_RESOURCE_ALIAS VerticalDialog.qml)
set_source_files_properties(qml/Captions.qml PROPERTIES QT_RESOURCE_ALIAS Captions.qml)
set_source_files_properties(qml/CaptionInspector.qml PROPERTIES QT_RESOURCE_ALIAS CaptionInspector.qml)
set_source_files_properties(qml/ProjectSettings.qml PROPERTIES QT_RESOURCE_ALIAS ProjectSettings.qml)
set_source_files_properties(qml/AudioTrack.qml PROPERTIES QT_RESOURCE_ALIAS AudioTrack.qml)
set_source_files_properties(qml/AudioInspector.qml PROPERTIES QT_RESOURCE_ALIAS AudioInspector.qml)
set_source_files_properties(qml/VideoInspector.qml PROPERTIES QT_RESOURCE_ALIAS VideoInspector.qml)
set_source_files_properties(qml/BackgroundRemovalDialog.qml PROPERTIES QT_RESOURCE_ALIAS BackgroundRemovalDialog.qml)
set_source_files_properties(qml/TransformKeyframesDialog.qml PROPERTIES QT_RESOURCE_ALIAS TransformKeyframesDialog.qml)
set_source_files_properties(qml/ClipDelegate.qml PROPERTIES QT_RESOURCE_ALIAS ClipDelegate.qml)
set_source_files_properties(qml/TrimPanel.qml PROPERTIES QT_RESOURCE_ALIAS TrimPanel.qml)
set_source_files_properties(qml/Player.qml PROPERTIES QT_RESOURCE_ALIAS Player.qml)
set_source_files_properties(qml/PanelSplitter.qml PROPERTIES QT_RESOURCE_ALIAS PanelSplitter.qml)
set_source_files_properties(qml/SourceRange.qml PROPERTIES QT_RESOURCE_ALIAS SourceRange.qml)
set_source_files_properties(qml/ExportDialog.qml PROPERTIES QT_RESOURCE_ALIAS ExportDialog.qml)
set_source_files_properties(qml/ExportQueueDialog.qml PROPERTIES QT_RESOURCE_ALIAS ExportQueueDialog.qml)
set_source_files_properties(qml/ExportDetails.qml PROPERTIES QT_RESOURCE_ALIAS ExportDetails.qml)
set_source_files_properties(qml/RelinkDialog.qml PROPERTIES QT_RESOURCE_ALIAS RelinkDialog.qml)
set_source_files_properties(qml/RecoveryDialog.qml PROPERTIES QT_RESOURCE_ALIAS RecoveryDialog.qml)
qt_add_qml_module(MontazUi
    URI Montaz
    RESOURCE_PREFIX /qt/qml
    OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Montaz"
    NO_PLUGIN
    SOURCES
        src/app/EditorController.cpp
        src/app/EditorController.h
        src/app/PanelLayoutStore.cpp
        src/app/PanelLayoutStore.h
        src/app/DocumentController.cpp
        src/app/DocumentController.h
        src/app/ExportController.cpp
        src/app/ExportController.h
        src/app/SourceModel.cpp
        src/app/SourceModel.h
        src/app/ClipModel.cpp
        src/app/ClipModel.h
        src/app/TimelineScale.cpp
        src/app/TimelineScale.h
        src/preview/FrameWorker.cpp
        src/preview/SourceResolver.cpp
        src/preview/SourceResolver.h
        src/preview/FrameWorker.h
        src/preview/PreviewQuality.cpp
        src/preview/PreviewQuality.h
        src/preview/FrameStepper.cpp
        src/preview/FrameStepper.h
        src/preview/PreviewItem.cpp
        src/preview/PreviewItem.h
        src/gpu/DeviceInfo.cpp
        src/gpu/DeviceInfo.h
        src/preview/TimelineMedia.cpp
        src/preview/TimelineMedia.h
    QML_FILES qml/Main.qml qml/Library.qml qml/Timeline.qml qml/Player.qml qml/SourceRange.qml
              qml/PanelSplitter.qml qml/ShortcutsHelp.qml
              qml/SilenceDialog.qml
              qml/SceneDialog.qml
              qml/TrackingDialog.qml
              qml/VerticalDialog.qml
              qml/ExportDialog.qml qml/ExportQueueDialog.qml qml/ExportDetails.qml qml/ClipDelegate.qml
              qml/TrimPanel.qml qml/RelinkDialog.qml
              qml/RecoveryDialog.qml qml/AudioTrack.qml qml/AudioInspector.qml qml/VideoInspector.qml
              qml/BackgroundRemovalDialog.qml
              qml/TransformKeyframesDialog.qml
              qml/Captions.qml qml/CaptionInspector.qml qml/ProjectSettings.qml qml/Settings.qml
)

qt_add_executable(MontazFilmow WIN32 src/app/main.cpp)
qt_add_resources(MontazFilmow app_icon
    PREFIX "/"
    FILES assets/MontazFilmow.ico
)
target_compile_definitions(MontazFilmow PRIVATE MONTAZ_RELEASE_VERSION="${MONTAZ_RELEASE_VERSION}")
if(WIN32)
    enable_language(RC)
    configure_file(src/app/version.rc.in version.rc @ONLY)
    set_source_files_properties("${CMAKE_CURRENT_BINARY_DIR}/version.rc" PROPERTIES
        OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/assets/MontazFilmow.ico")
    target_sources(MontazFilmow PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/version.rc")
endif()
target_link_libraries(MontazFilmow PRIVATE MontazUi MontazCore MontazRender)
if(MSVC)
    target_link_options(MontazFilmow PRIVATE "$<$<CONFIG:Release>:/DEBUG:NONE>")
endif()

# Pliki dostarczane lokalnie. Brak zestawu nie blokuje budowania edytora.
file(GLOB whisper_runtime_files CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/deps/whisper/whisper-cli.exe"
    "${CMAKE_CURRENT_SOURCE_DIR}/deps/whisper/whisper-cli-avx2.exe"
    "${CMAKE_CURRENT_SOURCE_DIR}/deps/whisper/ggml-small-q5_1.bin"
    "${CMAKE_CURRENT_SOURCE_DIR}/deps/whisper/LICENSE-*.txt"
)
if(whisper_runtime_files)
    add_custom_target(MontazWhisperRuntime
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:MontazFilmow>/whisper"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${whisper_runtime_files} "$<TARGET_FILE_DIR:MontazFilmow>/whisper"
        VERBATIM
    )
    add_dependencies(MontazFilmow MontazWhisperRuntime)
endif()

file(GLOB segmentation_runtime_files CONFIGURE_DEPENDS
    "${segmentation_dir}/onnxruntime.dll"
    "${segmentation_dir}/human_segmentation_pphumanseg_2023mar.onnx"
    "${segmentation_dir}/LICENSE-*.txt"
    "${segmentation_dir}/ThirdPartyNotices-*.txt"
)
if(segmentation_runtime_files)
    add_custom_target(MontazSegmentationRuntime
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:MontazFilmow>/segmentation"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            ${segmentation_runtime_files} "$<TARGET_FILE_DIR:MontazFilmow>/segmentation"
        VERBATIM
    )
    add_dependencies(MontazFilmow MontazSegmentationRuntime)
endif()

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
