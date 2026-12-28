qt_add_executable(tst_smoke tst_smoke.cpp)
target_link_libraries(tst_smoke PRIVATE MontazUi Qt6::Quick Qt6::Qml Qt6::Test)
add_test(NAME smoke COMMAND tst_smoke -o smoke-ctest.txt,txt)
set_target_properties(tst_smoke PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_av tst_av.cpp)
target_link_libraries(tst_av PRIVATE MontazMedia Qt6::Test
    FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil FFmpeg::avfilter
    FFmpeg::swscale FFmpeg::swresample)
add_test(NAME av COMMAND tst_av -o av-ctest.txt,txt)
set_tests_properties(av PROPERTIES TIMEOUT 30)
set_target_properties(tst_av PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_fixtures tst_fixtures.cpp)
target_link_libraries(tst_fixtures PRIVATE Qt6::Test)
target_compile_definitions(tst_fixtures PRIVATE
    FFPROBE_PATH="${FFMPEG_ROOT}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME fixtures COMMAND tst_fixtures -o fixtures-ctest.txt,txt)
set_tests_properties(fixtures PROPERTIES TIMEOUT 180)
set_target_properties(tst_fixtures PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_time tst_time.cpp)
target_link_libraries(tst_time PRIVATE MontazCore Qt6::Test)
add_test(NAME time COMMAND tst_time -o time-ctest.txt,txt)
set_tests_properties(time PROPERTIES TIMEOUT 30)
set_target_properties(tst_time PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_project tst_project.cpp)
target_link_libraries(tst_project PRIVATE MontazCore Qt6::Test)
add_test(NAME project COMMAND tst_project -o project-ctest.txt,txt)
set_tests_properties(project PROPERTIES TIMEOUT 30)
set_target_properties(tst_project PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_evaluate tst_evaluate.cpp)
target_link_libraries(tst_evaluate PRIVATE MontazCore Qt6::Test)
add_test(NAME evaluate COMMAND tst_evaluate -o evaluate-ctest.txt,txt)
set_tests_properties(evaluate PROPERTIES TIMEOUT 120)
set_target_properties(tst_evaluate PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_probe tst_probe.cpp)
target_link_libraries(tst_probe PRIVATE MontazMedia MontazCore Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_probe PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    PROBE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/probe")
add_test(NAME probe COMMAND tst_probe -o probe-ctest.txt,txt)
set_tests_properties(probe PROPERTIES TIMEOUT 180)
set_target_properties(tst_probe PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_video_reader tst_video_reader.cpp)
target_link_libraries(tst_video_reader PRIVATE MontazMedia MontazCore Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_video_reader PRIVATE
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    VIDEO_READER_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/video_reader")
add_test(NAME video_reader COMMAND tst_video_reader -o video_reader-ctest.txt,txt)
set_tests_properties(video_reader PROPERTIES TIMEOUT 180)
set_target_properties(tst_video_reader PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_seek tst_seek.cpp)
target_link_libraries(tst_seek PRIVATE MontazMedia Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_seek PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME seek COMMAND tst_seek -o seek-ctest.txt,txt)
set_tests_properties(seek PROPERTIES TIMEOUT 300)
set_target_properties(tst_seek PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_frame_index tst_frame_index.cpp)
target_link_libraries(tst_frame_index PRIVATE MontazMedia Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_frame_index PRIVATE
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME frame_index COMMAND tst_frame_index -o frame_index-ctest.txt,txt)
set_tests_properties(frame_index PROPERTIES TIMEOUT 300)
set_target_properties(tst_frame_index PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_frame tst_frame.cpp)
target_link_libraries(tst_frame PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_frame PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    FRAME_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/frame")
add_test(NAME frame COMMAND tst_frame -o frame-ctest.txt,txt)
set_tests_properties(frame PROPERTIES TIMEOUT 240)
set_target_properties(tst_frame PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_library tst_library.cpp)
target_link_libraries(tst_library PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_library PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    LIBRARY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/library")
add_test(NAME library COMMAND tst_library -o library-ctest.txt,txt)
set_tests_properties(library PROPERTIES TIMEOUT 120)
set_target_properties(tst_library PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_append tst_append.cpp)
target_link_libraries(tst_append PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_append PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    APPEND_EVIDENCE_PATH="${CMAKE_SOURCE_DIR}/build/test-output/append"
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
add_test(NAME append COMMAND tst_append -o append-ctest.txt,txt)
set_tests_properties(append PROPERTIES TIMEOUT 120)
set_target_properties(tst_append PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_preview tst_preview.cpp)
target_link_libraries(tst_preview PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_preview PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    PREVIEW_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/preview")
add_test(NAME preview_worker COMMAND tst_preview workerBoundary workerGap workerLatest workerRevisionAndRecovery workerDelayedVideo workerVfrFrames -o preview_worker-ctest.txt,txt)
add_test(NAME preview_gui COMMAND tst_preview windowAcceptance reopenAndClose -o preview_gui-ctest.txt,txt)
set_tests_properties(preview_worker PROPERTIES TIMEOUT 120)
set_tests_properties(preview_gui PROPERTIES TIMEOUT 180)
set_target_properties(tst_preview PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_playback tst_playback.cpp)
target_link_libraries(tst_playback PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_playback PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    PLAYBACK_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/playback")
add_test(NAME playback COMMAND tst_playback clockArithmetic controlledPlayback immediatePlayAfterManualSeek windowAcceptance windowMotionAndButtons -o playback-ctest.txt,txt)
set_tests_properties(playback PROPERTIES TIMEOUT 180)
set_target_properties(tst_playback PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_frame_duplicate tst_frame_duplicate.cpp)
target_link_libraries(tst_frame_duplicate PRIVATE MontazMedia Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_frame_duplicate PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FRAME_DUP_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/t17-duplicate")
add_test(NAME frame_duplicate COMMAND tst_frame_duplicate -o frame_duplicate-ctest.txt,txt)
set_tests_properties(frame_duplicate PROPERTIES TIMEOUT 90)
set_target_properties(tst_frame_duplicate PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_stepper tst_stepper.cpp)
target_link_libraries(tst_stepper PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_stepper PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    STEPPER_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/stepper")
add_test(NAME stepper COMMAND tst_stepper -o stepper-ctest.txt,txt)
set_tests_properties(stepper PROPERTIES TIMEOUT 600)
set_target_properties(tst_stepper PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_stepper_edges tst_stepper_edges.cpp)
target_link_libraries(tst_stepper_edges PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_stepper_edges PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    STEPPER_EDGES_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/stepper-edges")
add_test(NAME stepper_edges COMMAND tst_stepper_edges fullResolutionAndQueuedSteps duplicatePtsHaveDistinctImages sourceSwitchDuringPendingDecode largeImageWindowPan editableFocusDoesNotControlPlayback -o stepper_edges-ctest.txt,txt)
set_tests_properties(stepper_edges PROPERTIES TIMEOUT 300)
set_target_properties(tst_stepper_edges PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_frame_range tst_frame_range.cpp)
target_link_libraries(tst_frame_range PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_frame_range PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME frame_range COMMAND tst_frame_range -o frame_range-ctest.txt,txt)
set_tests_properties(frame_range PROPERTIES TIMEOUT 600)
set_target_properties(tst_frame_range PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_frame_range_ui tst_frame_range_ui.cpp)
target_link_libraries(tst_frame_range_ui PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_frame_range_ui PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    FRAME_RANGE_UI_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/frame_range")
add_test(NAME frame_range_ui COMMAND tst_frame_range_ui -o frame_range_ui-ctest.txt,txt)
set_tests_properties(frame_range_ui PROPERTIES TIMEOUT 180)
set_target_properties(tst_frame_range_ui PROPERTIES WIN32_EXECUTABLE FALSE)

# Tylko jeden test może jednocześnie przejmować fokus widocznego okna.
set_tests_properties(smoke library append preview_gui playback stepper stepper_edges frame_range_ui
    PROPERTIES RESOURCE_LOCK montaz_window)

qt_add_executable(tst_split tst_split.cpp)
target_link_libraries(tst_split PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_split PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    SPLIT_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/split")
add_test(NAME split_core COMMAND tst_split coreAcceptance coreErrors coreRates vfrSequence fractionalRangeSplit -o split_core-ctest.txt,txt)
add_test(NAME split_gui_100 COMMAND tst_split windowAcceptance rangeSequence physicalRulerClick -o split_gui_100-ctest.txt,txt)
add_test(NAME split_gui_125 COMMAND tst_split windowAcceptance rangeSequence physicalRulerClick -o split_gui_125-ctest.txt,txt)
set_tests_properties(split_core PROPERTIES TIMEOUT 600)
set_tests_properties(split_gui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(split_gui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_target_properties(tst_split PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_split_edges tst_split_edges.cpp)
target_link_libraries(tst_split_edges PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_split_edges PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME split_edges COMMAND tst_split_edges -o split_edges-ctest.txt,txt)
set_tests_properties(split_edges PROPERTIES TIMEOUT 600)
set_target_properties(tst_split_edges PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_audio_reader tst_audio_reader.cpp)
target_link_libraries(tst_audio_reader PRIVATE MontazMedia Qt6::Test)
target_compile_definitions(tst_audio_reader PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    AUDIO_READER_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/audio_reader")
add_test(NAME audio_reader COMMAND tst_audio_reader -o audio_reader-ctest.txt,txt)
set_tests_properties(audio_reader PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_audio_reader PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_audio_reader_edges tst_audio_reader_edges.cpp)
target_link_libraries(tst_audio_reader_edges PRIVATE MontazMedia Qt6::Test)
target_compile_definitions(tst_audio_reader_edges PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    AUDIO_READER_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/audio_reader")
add_test(NAME audio_reader_edges COMMAND tst_audio_reader_edges -o audio_reader_edges-ctest.txt,txt)
set_tests_properties(audio_reader_edges PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_audio_reader_edges PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_mixer tst_mixer.cpp)
target_link_libraries(tst_mixer PRIVATE MontazMedia MontazCore Qt6::Test)
target_compile_definitions(tst_mixer PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    MIXER_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/mixer")
add_test(NAME mixer COMMAND tst_mixer -o mixer-ctest.txt,txt)
set_tests_properties(mixer PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_mixer PROPERTIES WIN32_EXECUTABLE FALSE)

# T23: Qt Multimedia jest wymagane również przed dołączeniem testów.
find_package(Qt6 6.8 REQUIRED COMPONENTS Multimedia)
qt_add_executable(tst_clock tst_clock.cpp)
target_link_libraries(tst_clock PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Multimedia Qt6::Test FFmpeg::avutil FFmpeg::swresample)
target_compile_definitions(tst_clock PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    CLOCK_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/clock")
add_test(NAME clock COMMAND tst_clock clockBoundaries unavailablePlayback realBoundary realGap -o clock-ctest.txt,txt)
add_test(NAME clock_device_change_100 COMMAND tst_clock defaultDeviceChanged -o clock_device_change_100-ctest.txt,txt)
add_test(NAME clock_device_change_125 COMMAND tst_clock defaultDeviceChanged -o clock_device_change_125-ctest.txt,txt)
set_tests_properties(clock_device_change_100 PROPERTIES TIMEOUT 120 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1;MONTAZ_CTEST_ALLOW_NO_AUDIO=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(clock_device_change_125 PROPERTIES TIMEOUT 120 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25;MONTAZ_CTEST_ALLOW_NO_AUDIO=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(clock PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_target_properties(tst_clock PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_playback_stage tst_playback_stage.cpp)
target_link_libraries(tst_playback_stage PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Multimedia Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_playback_stage PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    PLAYBACK_STAGE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/playback_stage")
add_test(NAME playback_stage COMMAND tst_playback_stage -o playback_stage-ctest.txt,txt)
set_tests_properties(playback_stage PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_target_properties(tst_playback_stage PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_output tst_output.cpp)
target_link_libraries(tst_output PRIVATE MontazMedia MontazCore Qt6::Test FFmpeg::avutil Advapi32)
target_compile_definitions(tst_output PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/output")
add_test(NAME output COMMAND tst_output -o output-ctest.txt,txt)
set_tests_properties(output PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_output PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_encode_video tst_encode_video.cpp)
target_link_libraries(tst_encode_video PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avformat FFmpeg::avcodec FFmpeg::avutil FFmpeg::swscale)
target_compile_definitions(tst_encode_video PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    ENCODE_VIDEO_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/encode_video")
add_test(NAME encode_video COMMAND tst_encode_video -o encode_video-ctest.txt,txt)
set_tests_properties(encode_video PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_encode_video PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_export_av tst_export_av.cpp)
target_link_libraries(tst_export_av PRIVATE MontazMedia MontazCore Qt6::Gui Qt6::Test)
target_compile_definitions(tst_export_av PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    EXPORT_AV_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/export_av")
add_test(NAME export_av COMMAND tst_export_av -o export_av-ctest.txt,txt)
set_tests_properties(export_av PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_export_av PROPERTIES WIN32_EXECUTABLE FALSE)

file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/test-output/export_job")
qt_add_executable(tst_export_job tst_export_job.cpp)
target_link_libraries(tst_export_job PRIVATE MontazMedia MontazCore Qt6::Gui Qt6::Test)
target_compile_definitions(tst_export_job PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    EXPORT_JOB_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/export_job")
add_test(NAME export_job_k3 COMMAND tst_export_job k3 -o export_job_k3-ctest.txt,txt)
add_test(NAME export_job_corrupt COMMAND tst_export_job truncatedFileCannotCommit -o export_job_corrupt-ctest.txt,txt)
set_tests_properties(export_job_k3 export_job_corrupt PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_export_job PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_export_job_ui tst_export_job_ui.cpp)
target_link_libraries(tst_export_job_ui PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_export_job_ui PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    EXPORT_JOB_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/export_job")
add_test(NAME export_job_ui COMMAND tst_export_job_ui -o export_job_ui-ctest.txt,txt)
set_tests_properties(export_job_ui PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_export_job_ui PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_planner tst_planner.cpp)
target_link_libraries(tst_planner PRIVATE MontazMedia MontazCore Qt6::Gui Qt6::Test)
target_compile_definitions(tst_planner PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    PLANNER_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/planner"
    PLANNER_EVIDENCE_PATH="${CMAKE_SOURCE_DIR}/build/evidence/planner")
add_test(NAME planner COMMAND tst_planner -o planner-ctest.txt,txt)
set_tests_properties(planner PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_planner PROPERTIES WIN32_EXECUTABLE FALSE)

file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/test-output/remux")
file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/evidence/remux")
qt_add_executable(tst_remux tst_remux.cpp)
target_link_libraries(tst_remux PRIVATE MontazMedia MontazCore Qt6::Gui Qt6::Test)
target_compile_definitions(tst_remux PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    REMUX_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/remux"
    REMUX_EVIDENCE_PATH="${CMAKE_SOURCE_DIR}/build/evidence/remux")
add_test(NAME remux COMMAND tst_remux -o remux-ctest.txt,txt)
set_tests_properties(remux PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_remux PROPERTIES WIN32_EXECUTABLE FALSE)

file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/test-output/hybrid")
file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/evidence/hybrid")
qt_add_executable(tst_hybrid tst_hybrid.cpp)
target_link_libraries(tst_hybrid PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_hybrid PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    HYBRID_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/hybrid"
    HYBRID_EVIDENCE_PATH="${CMAKE_SOURCE_DIR}/build/evidence/hybrid")
add_test(NAME hybrid_engine COMMAND tst_hybrid engine diskFailure -o hybrid_engine-ctest.txt,txt)
add_test(NAME hybrid_ui_100 COMMAND tst_hybrid window -o hybrid_ui_100-ctest.txt,txt)
add_test(NAME hybrid_ui_125 COMMAND tst_hybrid window -o hybrid_ui_125-ctest.txt,txt)
set_tests_properties(hybrid_engine PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(hybrid_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(hybrid_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_target_properties(tst_hybrid PROPERTIES WIN32_EXECUTABLE FALSE)

file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/test-output/encoder_choice")
qt_add_executable(tst_encoder_choice tst_encoder_choice.cpp)
target_link_libraries(tst_encoder_choice PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_encoder_choice PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    ENCODER_CHOICE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/encoder_choice")
add_test(NAME encoder_choice_controlled COMMAND tst_encoder_choice controlled ioFailure copyDoesNotOpenEncoder -o encoder_choice_controlled-ctest.txt,txt)
add_test(NAME encoder_choice_rtx COMMAND tst_encoder_choice hardware -o encoder_choice_rtx-ctest.txt,txt)
add_test(NAME encoder_choice_ui_100 COMMAND tst_encoder_choice window -o encoder_choice_ui_100-ctest.txt,txt)
add_test(NAME encoder_choice_ui_125 COMMAND tst_encoder_choice window -o encoder_choice_ui_125-ctest.txt,txt)
set_tests_properties(encoder_choice_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(encoder_choice_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_tests_properties(encoder_choice_controlled encoder_choice_rtx PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(encoder_choice_rtx PROPERTIES SKIP_RETURN_CODE 77)
set_tests_properties(encoder_choice_ui_100 encoder_choice_ui_125 PROPERTIES SKIP_RETURN_CODE 77)
set_target_properties(tst_encoder_choice PROPERTIES WIN32_EXECUTABLE FALSE)

# Benchmarks are deliberately opt-in and receive run, size and trial directories.
foreach(bench_target IN ITEMS bench_export bench_preview)
    qt_add_executable(${bench_target} ${bench_target}.cpp)
    target_link_libraries(${bench_target} PRIVATE MontazUi MontazMedia MontazCore Qt6::Gui Qt6::Test Qt6::Qml Qt6::Quick)
    target_compile_definitions(${bench_target} PRIVATE
        FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
        FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
        FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
    set_target_properties(${bench_target} PROPERTIES WIN32_EXECUTABLE FALSE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endforeach()

file(MAKE_DIRECTORY "${CMAKE_SOURCE_DIR}/build/test-output/bench_metrics")
qt_add_executable(tst_bench_metrics tst_bench_metrics.cpp)
target_link_libraries(tst_bench_metrics PRIVATE MontazMedia MontazCore Qt6::Gui Qt6::Test)
target_compile_definitions(tst_bench_metrics PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    BENCH_TEST_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/bench_metrics")
add_test(NAME bench_metrics COMMAND tst_bench_metrics -o bench_metrics-ctest.txt,txt)
set_tests_properties(bench_metrics PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_bench_metrics PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_history tst_history.cpp)
target_link_libraries(tst_history PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_history PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    HISTORY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/history")
add_test(NAME history_core COMMAND tst_history coreSequence historyLimit importHistory -o history_core-ctest.txt,txt)
add_test(NAME history_ui_100 COMMAND tst_history windowHistory windowEmptyAndBranch -o history_ui_100-ctest.txt,txt)
add_test(NAME history_ui_125 COMMAND tst_history windowHistory windowEmptyAndBranch -o history_ui_125-ctest.txt,txt)
set_tests_properties(history_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(history_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1;MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_tests_properties(history_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25;MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_target_properties(tst_history PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_project_io tst_project_io.cpp)
target_link_libraries(tst_project_io PRIVATE MontazUi MontazMedia MontazCore Qt6::Test)
target_compile_definitions(tst_project_io PRIVATE
    LEGACY_STORY_PATH="${CMAKE_SOURCE_DIR}/tests/data/r30-story-t53-0.1.0.montaz"
    PROJECT_IO_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/project_io"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME project_io_core COMMAND tst_project_io roundTrip legacyT53Migration invalidInput identityAndProtection realMediaRoundTrip fullTwoFrameRoundTrip documentLifecycle -o project_io_core-ctest.txt,txt)
add_test(NAME project_io_ui_100 COMMAND tst_project_io windowWorkflow -o project_io_ui_100-ctest.txt,txt)
add_test(NAME project_io_ui_125 COMMAND tst_project_io windowWorkflow -o project_io_ui_125-ctest.txt,txt)
set_tests_properties(project_io_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(project_io_ui_100 PROPERTIES TIMEOUT 300 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(project_io_ui_125 PROPERTIES TIMEOUT 300 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_target_properties(tst_project_io PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_relink tst_relink.cpp)
target_link_libraries(tst_relink PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_relink PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    RELINK_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/relink")
add_test(NAME relink_core COMMAND tst_relink inspectAndReplace controllerComposition unusedMissingExport staleResponse replaceCachedPreview trimmedRange -o relink_core-ctest.txt,txt)
set_tests_properties(relink_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_relink PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_trim tst_trim.cpp)
target_link_libraries(tst_trim PRIVATE MontazCore Qt6::Test)
add_test(NAME trim_core COMMAND tst_trim -o trim_core-ctest.txt,txt)
set_tests_properties(trim_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_trim PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_trim_media tst_trim_media.cpp)
target_link_libraries(tst_trim_media PRIVATE MontazMedia MontazCore Qt6::Gui Qt6::Test)
target_compile_definitions(tst_trim_media PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME trim_media COMMAND tst_trim_media -o trim_media-ctest.txt,txt)
set_tests_properties(trim_media PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_trim_media PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_trim_ui tst_trim_ui.cpp)
target_link_libraries(tst_trim_ui PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_trim_ui PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    RECOVERY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/recovery"
    TRIM_UI_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/trim")
add_test(NAME trim_ui_100 COMMAND tst_trim_ui -o trim_ui_100-ctest.txt,txt)
add_test(NAME trim_ui_125 COMMAND tst_trim_ui -o trim_ui_125-ctest.txt,txt)
set_tests_properties(trim_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(trim_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_target_properties(tst_trim_ui PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_move tst_move.cpp)
target_link_libraries(tst_move PRIVATE MontazMedia MontazCore Qt6::Gui Qt6::Test)
target_compile_definitions(tst_move PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME move_core COMMAND tst_move -o move_core-ctest.txt,txt)
set_tests_properties(move_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_move PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_move_ui tst_move_ui.cpp)
target_link_libraries(tst_move_ui PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_move_ui PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    MOVE_UI_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/move")
add_test(NAME move_ui_100 COMMAND tst_move_ui -o move_ui_100-ctest.txt,txt)
add_test(NAME move_ui_125 COMMAND tst_move_ui -o move_ui_125-ctest.txt,txt)
set_tests_properties(move_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(move_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_target_properties(tst_move_ui PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_scale tst_scale.cpp)
target_link_libraries(tst_scale PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_scale PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    SCALE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/scale")
add_test(NAME scale_core COMMAND tst_scale geometry snap -o scale_core-ctest.txt,txt)
add_test(NAME scale_ui_100 COMMAND tst_scale window dragAfterZoom -o scale_ui_100-ctest.txt,txt)
add_test(NAME scale_ui_125 COMMAND tst_scale window dragAfterZoom -o scale_ui_125-ctest.txt,txt)
set_tests_properties(scale_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(scale_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1;MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_tests_properties(scale_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25;MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_target_properties(tst_scale PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_remove tst_remove.cpp)
target_link_libraries(tst_remove PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_remove PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    REMOVE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/remove")
add_test(NAME remove_core COMMAND tst_remove model independentAndCollision fractionalAndEarlierGap trimmedShiftAndUndo mediaBoundaries -o remove_core-ctest.txt,txt)
add_test(NAME remove_ui_100 COMMAND tst_remove windowShortcut -o remove_ui_100-ctest.txt,txt)
add_test(NAME remove_ui_125 COMMAND tst_remove windowShortcut -o remove_ui_125-ctest.txt,txt)
set_tests_properties(remove_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(remove_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1;MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_tests_properties(remove_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25;MONTAZ_CTEST_ALLOW_NO_AUDIO=1")
set_target_properties(tst_remove PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME relink_ui_100 COMMAND tst_relink windowWorkflow -o relink_ui_100-ctest.txt,txt)
add_test(NAME relink_ui_125 COMMAND tst_relink windowWorkflow -o relink_ui_125-ctest.txt,txt)
set_tests_properties(relink_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(relink_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_recovery tst_recovery.cpp)
target_link_libraries(tst_recovery PRIVATE MontazUi MontazMedia MontazCore Qt6::Test)
target_compile_definitions(tst_recovery PRIVATE
    RECOVERY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/recovery"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME recovery_core COMMAND tst_recovery independentCopiesAndVersionProtection unsavedAndCorrupt clockAndRestart manualSaveSupersedesCopy unsavedRestart -o recovery_core-ctest.txt,txt)
set_tests_properties(recovery_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME recovery_ui_100 COMMAND tst_recovery windowWorkflow -o recovery_ui_100-ctest.txt,txt)
add_test(NAME recovery_ui_125 COMMAND tst_recovery windowWorkflow -o recovery_ui_125-ctest.txt,txt)
set_tests_properties(recovery_ui_100 PROPERTIES TIMEOUT 300 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(recovery_ui_125 PROPERTIES TIMEOUT 300 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_target_properties(tst_recovery PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_audio_edits tst_audio_edits.cpp)
target_link_libraries(tst_audio_edits PRIVATE MontazUi MontazMedia MontazCore Qt6::Test)
target_compile_definitions(tst_audio_edits PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    AUDIO_EDITS_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/audio_edits")
add_test(NAME audio_edits_core COMMAND tst_audio_edits addTrimSaveAndHistory videoAudioAndCollisions legacyProject -o audio_edits_core-ctest.txt,txt)
set_tests_properties(audio_edits_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME audio_edits_media COMMAND tst_audio_edits exportAndReopen -o audio_edits_media-ctest.txt,txt)
set_tests_properties(audio_edits_media PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME audio_edits_ui_100 COMMAND tst_audio_edits windowWorkflow -o audio_edits_ui_100-ctest.txt,txt)
add_test(NAME audio_edits_ui_125 COMMAND tst_audio_edits windowWorkflow -o audio_edits_ui_125-ctest.txt,txt)
set_tests_properties(audio_edits_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(audio_edits_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")
set_target_properties(tst_audio_edits PROPERTIES WIN32_EXECUTABLE FALSE)

qt_add_executable(tst_link tst_link.cpp)
target_link_libraries(tst_link PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_link PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    LINK_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/link")
add_test(NAME link_core COMMAND tst_link lifecycle rejected indexedTrimSplit persistence mediaUnchanged -o link_core-ctest.txt,txt)
set_tests_properties(link_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_link PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME link_ui_100 COMMAND tst_link windowWorkflow -o link_ui_100-ctest.txt,txt)
add_test(NAME link_ui_125 COMMAND tst_link windowWorkflow -o link_ui_125-ctest.txt,txt)
set_tests_properties(link_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(link_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_envelope tst_envelope.cpp)
target_link_libraries(tst_envelope PRIVATE MontazUi MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_envelope PRIVATE
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe"
    ENVELOPE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/envelope"
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME envelope_core COMMAND tst_envelope gain invalidBounds rampsAndBlocks muteTracks clipping persistenceAndHistory -o envelope_core-ctest.txt,txt)
set_tests_properties(envelope_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_envelope PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME envelope_media COMMAND tst_envelope exportComparison -o envelope_media-ctest.txt,txt)
set_tests_properties(envelope_media PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME envelope_ui_100 COMMAND tst_envelope windowWorkflow -o envelope_ui_100-ctest.txt,txt)
add_test(NAME envelope_ui_125 COMMAND tst_envelope windowWorkflow -o envelope_ui_125-ctest.txt,txt)
set_tests_properties(envelope_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(envelope_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_rate tst_rate.cpp)
target_link_libraries(tst_rate PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_rate PRIVATE RATE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/rate" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME rate_core COMMAND tst_rate rates invalidAndCollision repeatedAndSplit historyAndReopen linkRoundTrip -o rate_core-ctest.txt,txt)
set_tests_properties(rate_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_rate PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME rate_media COMMAND tst_rate mediaAndTrim -o rate_media-ctest.txt,txt)
set_tests_properties(rate_media PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME rate_ui_100 COMMAND tst_rate windowWorkflow -o rate_ui_100-ctest.txt,txt)
add_test(NAME rate_ui_125 COMMAND tst_rate windowWorkflow -o rate_ui_125-ctest.txt,txt)
set_tests_properties(rate_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(rate_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_tempo tst_tempo.cpp)
target_link_libraries(tst_tempo PRIVATE MontazUi MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_tempo PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" TEMPO_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/tempo")
add_test(NAME tempo_tones COMMAND tst_tempo tones transientTiming -o tempo_tones-ctest.txt,txt)
set_tests_properties(tempo_tones PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_tempo PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME tempo_media COMMAND tst_tempo exportAndHistory -o tempo_media-ctest.txt,txt)
set_tests_properties(tempo_media PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME tempo_ui_100 COMMAND tst_tempo windowWorkflow -o tempo_ui_100-ctest.txt,txt)
add_test(NAME tempo_ui_125 COMMAND tst_tempo windowWorkflow -o tempo_ui_125-ctest.txt,txt)
set_tests_properties(tempo_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(tempo_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_peaks tst_peaks.cpp)
target_link_libraries(tst_peaks PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_peaks PRIVATE PEAKS_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/peaks" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
add_test(NAME peaks_core COMMAND tst_peaks trimmedRateMapping stereoExtremaAndImpulse thumbnailMapping -o peaks_core-ctest.txt,txt)
set_tests_properties(peaks_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_peaks PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME peaks_stage COMMAND tst_peaks stageAcceptance -o peaks_stage-ctest.txt,txt)
set_tests_properties(peaks_stage PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME peaks_ui_100 COMMAND tst_peaks windowWorkflow -o peaks_ui_100-ctest.txt,txt)
add_test(NAME peaks_ui_125 COMMAND tst_peaks windowWorkflow -o peaks_ui_125-ctest.txt,txt)
set_tests_properties(peaks_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(peaks_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

add_test(NAME peaks_thumbnail_ui_100 COMMAND tst_peaks thumbnailWindowMapping -o peaks_thumbnail_ui_100-ctest.txt,txt)
add_test(NAME peaks_thumbnail_ui_125 COMMAND tst_peaks thumbnailWindowMapping -o peaks_thumbnail_ui_125-ctest.txt,txt)
set_tests_properties(peaks_thumbnail_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(peaks_thumbnail_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_cue tst_cue.cpp)
target_link_libraries(tst_cue PRIVATE MontazUi MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_cue PRIVATE CUE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/cue" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME cue_core COMMAND tst_cue lifecycle boundariesAndPersistence invalidEdits -o cue_core-ctest.txt,txt)
set_tests_properties(cue_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_cue PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME cue_ui_100 COMMAND tst_cue windowWorkflow -o cue_ui_100-ctest.txt,txt)
add_test(NAME cue_ui_125 COMMAND tst_cue windowWorkflow -o cue_ui_125-ctest.txt,txt)
set_tests_properties(cue_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(cue_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_anchor tst_anchor.cpp)
target_link_libraries(tst_anchor PRIVATE MontazUi MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_anchor PRIVATE ANCHOR_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/anchor" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME anchor_core COMMAND tst_anchor rateMoveReorder splitAndRemove fractionalAndPersistence invalidAnchor trimHideRestore -o anchor_core-ctest.txt,txt)
set_tests_properties(anchor_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_anchor PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME anchor_ui_100 COMMAND tst_anchor windowWorkflow -o anchor_ui_100-ctest.txt,txt)
add_test(NAME anchor_ui_125 COMMAND tst_anchor windowWorkflow -o anchor_ui_125-ctest.txt,txt)
set_tests_properties(anchor_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(anchor_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_srt tst_srt.cpp)
target_link_libraries(tst_srt PRIVATE MontazUi MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_srt PRIVATE SRT_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/srt" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME srt_core COMMAND tst_srt encodingAndRoundTrip invalidBlocks anchoredTimeline atomicImport saveProtection separateExportAndRollback -o srt_core-ctest.txt,txt)
set_tests_properties(srt_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_srt PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME srt_ui_100 COMMAND tst_srt windowWorkflow -o srt_ui_100-ctest.txt,txt)
add_test(NAME srt_ui_125 COMMAND tst_srt windowWorkflow -o srt_ui_125-ctest.txt,txt)
set_tests_properties(srt_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(srt_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_caption_image tst_caption_image.cpp)
target_link_libraries(tst_caption_image PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_caption_image PRIVATE CAPTION_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/caption_image" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
add_test(NAME caption_image_core COMMAND tst_caption_image frameBoundariesAndGap rasterStyleAndPersistence realMediaAndExports -o caption_image_core-ctest.txt,txt)
set_tests_properties(caption_image_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_target_properties(tst_caption_image PROPERTIES WIN32_EXECUTABLE FALSE)

add_test(NAME caption_image_ui_100 COMMAND tst_caption_image windowWorkflow -o caption_image_ui_100-ctest.txt,txt)
add_test(NAME caption_image_ui_125 COMMAND tst_caption_image windowWorkflow -o caption_image_ui_125-ctest.txt,txt)
set_tests_properties(caption_image_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(caption_image_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_color tst_color.cpp)
target_link_libraries(tst_color PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_color PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" COLOR_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/color")
set_target_properties(tst_color PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME color_core COMMAND tst_color formulaAndBounds validation -o color_core-ctest.txt,txt)
set_tests_properties(color_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME color_media COMMAND tst_color mediaPersistenceAndPreview decodedExportAndBars -o color_media-ctest.txt,txt)
set_tests_properties(color_media PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME color_ui_100 COMMAND tst_color windowWorkflow -o color_ui_100-ctest.txt,txt)
add_test(NAME color_ui_125 COMMAND tst_color windowWorkflow -o color_ui_125-ctest.txt,txt)
set_tests_properties(color_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(color_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_profiles tst_profiles.cpp)
target_link_libraries(tst_profiles PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_profiles PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" PROFILES_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/profiles")
set_target_properties(tst_profiles PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME profiles_preview COMMAND tst_profiles profilePersistenceAndPreview -o profiles_preview-ctest.txt,txt)
set_tests_properties(profiles_preview PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME profiles_media COMMAND tst_profiles rotatedExports -o profiles_media-ctest.txt,txt)
set_tests_properties(profiles_media PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME profiles_cover_sharpness COMMAND tst_profiles coverSharpness -o profiles_cover_sharpness-ctest.txt,txt)
set_tests_properties(profiles_cover_sharpness PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME profiles_ui_100 COMMAND tst_profiles windowWorkflow -o profiles_ui_100-ctest.txt,txt)
add_test(NAME profiles_ui_125 COMMAND tst_profiles windowWorkflow -o profiles_ui_125-ctest.txt,txt)
set_tests_properties(profiles_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(profiles_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_story tst_story.cpp)
target_link_libraries(tst_story PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_story PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" STORY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/story" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_story PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME story_media COMMAND tst_story film -o story_media-ctest.txt,txt)
set_tests_properties(story_media PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_story_window tst_story_window.cpp)
target_link_libraries(tst_story_window PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_story_window PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" STORY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/story-window" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_story_window PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME story_window COMMAND tst_story_window windowStory -o story_window-ctest.txt,txt)
set_tests_properties(story_window PROPERTIES TIMEOUT 1800 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")

qt_add_executable(tst_cache tst_cache.cpp)
target_include_directories(tst_cache PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(tst_cache PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_cache PRIVATE CACHE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/cache" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
set_target_properties(tst_cache PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME cache_core COMMAND tst_cache keys evictionAndReopen corruptAndForeign limitsAndDiskFull independentInstancesAndReplacements junctionAndHardlinks failedEvictionPreservesLru -o cache_core-ctest.txt,txt)
set_tests_properties(cache_core PROPERTIES TIMEOUT 300 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME cache_media COMMAND tst_cache decodedCacheHits -o cache_media-ctest.txt,txt)
set_tests_properties(cache_media PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME cache_ui_100 COMMAND tst_cache windowWorkflow -o cache_ui_100-ctest.txt,txt)
add_test(NAME cache_ui_125 COMMAND tst_cache windowWorkflow -o cache_ui_125-ctest.txt,txt)
set_tests_properties(cache_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(cache_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_quality tst_quality.cpp)
target_include_directories(tst_quality PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(tst_quality PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_quality PRIVATE QUALITY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/quality" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_quality PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME quality_core COMMAND tst_quality divisors thresholdAndBounds recoveryAndLoss discontinuities -o quality_core-ctest.txt,txt)
set_tests_properties(quality_core PROPERTIES TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME quality_ui_100 COMMAND tst_quality windowWorkflow -o quality_ui_100-ctest.txt,txt)
add_test(NAME quality_ui_125 COMMAND tst_quality windowWorkflow -o quality_ui_125-ctest.txt,txt)
add_test(NAME quality_forced_100 COMMAND tst_quality forcedAuto -o quality_forced_100-ctest.txt,txt)
add_test(NAME quality_forced_125 COMMAND tst_quality forcedAuto -o quality_forced_125-ctest.txt,txt)
set_tests_properties(quality_forced_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(quality_forced_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(quality_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(quality_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_proxy_build tst_proxy_build.cpp)
target_link_libraries(tst_proxy_build PRIVATE MontazMedia Qt6::Test)
target_compile_definitions(tst_proxy_build PRIVATE
    FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures"
    PROXY_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/proxy_build"
    FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe"
    FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_proxy_build PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME proxy_build COMMAND tst_proxy_build vfrAndReopen cancellation sourceChange rotatedAndCodec geometry cacheSafety mapDuplicates cancellationAtPublication -o proxy_build-ctest.txt,txt)
set_tests_properties(proxy_build PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_proxy_switch tst_proxy_switch.cpp)
target_include_directories(tst_proxy_switch PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(tst_proxy_switch PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_proxy_switch PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" PROXY_SWITCH_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/proxy_switch")
set_target_properties(tst_proxy_switch PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME proxy_switch_media COMMAND tst_proxy_switch editingAndExport activeProxyK2 obsoleteWork -o proxy_switch_media-ctest.txt,txt)
set_tests_properties(proxy_switch_media PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME proxy_switch_ui_100 COMMAND tst_proxy_switch windowWorkflow -o proxy_switch_ui_100-ctest.txt,txt)
add_test(NAME proxy_switch_ui_125 COMMAND tst_proxy_switch windowWorkflow -o proxy_switch_ui_125-ctest.txt,txt)
set_tests_properties(proxy_switch_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(proxy_switch_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_gpu_select tst_gpu_select.cpp)
target_include_directories(tst_gpu_select PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(tst_gpu_select PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_gpu_select PRIVATE GPU_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/gpu_select" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_gpu_select PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME gpu_select_core COMMAND tst_gpu_select decisions -o gpu_select_core-ctest.txt,txt)
set_tests_properties(gpu_select_core PROPERTIES TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME gpu_select_ui_100 COMMAND tst_gpu_select windowWorkflow -o gpu_select_ui_100-ctest.txt,txt)
add_test(NAME gpu_select_ui_125 COMMAND tst_gpu_select windowWorkflow -o gpu_select_ui_125-ctest.txt,txt)
set_tests_properties(gpu_select_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(gpu_select_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_hw_decode tst_hw_decode.cpp)
target_link_libraries(tst_hw_decode PRIVATE MontazMedia MontazRender Qt6::Test d3d11 dxgi)
target_compile_definitions(tst_hw_decode PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" HW_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/hw_decode" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_hw_decode PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME hw_decode_cpu COMMAND tst_hw_decode cpuVfr -o hw_decode_cpu-ctest.txt,txt)
set_tests_properties(hw_decode_cpu PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME hw_decode_rtx COMMAND tst_hw_decode hardware -o hw_decode_rtx-ctest.txt,txt)
set_tests_properties(hw_decode_rtx PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME hw_decode_r23_gop COMMAND tst_hw_decode longOpenGopSeekAndNext -o hw_decode_r23_gop-ctest.txt,txt)
set_tests_properties(hw_decode_r23_gop PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_surface tst_surface.cpp)
target_include_directories(tst_surface PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(tst_surface PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil d3d11 dxgi)
target_compile_definitions(tst_surface PRIVATE SURFACE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/surface" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_surface PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME surface_conversion COMMAND tst_surface conversion -o surface_conversion-ctest.txt,txt)
set_tests_properties(surface_conversion PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME surface_readback_r23 COMMAND tst_surface readbackResizeAndDevice -o surface_readback_r23-ctest.txt,txt)
set_tests_properties(surface_readback_r23 PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME surface_ui_100 COMMAND tst_surface windowPlayback -o surface_ui_100-ctest.txt,txt)
add_test(NAME surface_ui_125 COMMAND tst_surface windowPlayback -o surface_ui_125-ctest.txt,txt)
set_tests_properties(surface_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(surface_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

add_test(NAME surface_unsupported_100 COMMAND tst_surface unsupportedSurface -o surface_unsupported_100-ctest.txt,txt)
add_test(NAME surface_unsupported_125 COMMAND tst_surface unsupportedSurface -o surface_unsupported_125-ctest.txt,txt)
set_tests_properties(surface_unsupported_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(surface_unsupported_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_gpu_image tst_gpu_image.cpp)
target_include_directories(tst_gpu_image PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_link_libraries(tst_gpu_image PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil d3d11 dxgi)
target_compile_definitions(tst_gpu_image PRIVATE GPU_IMAGE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/gpu_image" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_gpu_image PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME gpu_image_core COMMAND tst_gpu_image rgbAndCaptions geometryAndCache -o gpu_image_core-ctest.txt,txt)
set_tests_properties(gpu_image_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME gpu_image_ui_100 COMMAND tst_gpu_image windowComposite -o gpu_image_ui_100-ctest.txt,txt)
add_test(NAME gpu_image_ui_125 COMMAND tst_gpu_image windowComposite -o gpu_image_ui_125-ctest.txt,txt)
set_tests_properties(gpu_image_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(gpu_image_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(bench_gpu_image bench_gpu_image.cpp)
target_link_libraries(bench_gpu_image PRIVATE MontazUi MontazMedia MontazCore Qt6::Gui Qt6::Test Qt6::Qml Qt6::Quick)
set_target_properties(bench_gpu_image PROPERTIES WIN32_EXECUTABLE FALSE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

qt_add_executable(tst_gpu_stage tst_gpu_stage.cpp)
target_link_libraries(tst_gpu_stage PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_gpu_stage PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" GPU_STAGE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/gpu_stage" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_gpu_stage PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME gpu_stage_100 COMMAND tst_gpu_stage -o gpu_stage_100-ctest.txt,txt)
add_test(NAME gpu_stage_125 COMMAND tst_gpu_stage -o gpu_stage_125-ctest.txt,txt)
set_tests_properties(gpu_stage_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(gpu_stage_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_gpu_export tst_gpu_export.cpp)
target_link_libraries(tst_gpu_export PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avutil dxgi)
target_compile_definitions(tst_gpu_export PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" GPU_EXPORT_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/gpu_export" GPU_EXPORT_BENCH_1080="${CMAKE_SOURCE_DIR}/build/test-output/bench/0551d991-174e-47b8-9a70-95e71ad64cee" GPU_EXPORT_BENCH_4K="${CMAKE_SOURCE_DIR}/build/test-output/bench/527ace64-c7ba-48bf-a10c-d6a78cadffde" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_gpu_export PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME gpu_export_short COMMAND tst_gpu_export shortRoutes cancelGpu autoDecisions -o gpu_export_short-ctest.txt,txt)
set_tests_properties(gpu_export_short PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
qt_add_executable(bench_gpu_export bench_gpu_export.cpp)
target_link_libraries(bench_gpu_export PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avutil dxgi)
target_compile_definitions(bench_gpu_export PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(bench_gpu_export PROPERTIES WIN32_EXECUTABLE FALSE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

qt_add_executable(tst_gpu_export_ui tst_gpu_export_ui.cpp)
target_link_libraries(tst_gpu_export_ui PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_gpu_export_ui PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" GPU_EXPORT_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/gpu_export_ui" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_gpu_export_ui PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME gpu_export_ui_100 COMMAND tst_gpu_export_ui -o gpu_export_ui_100-ctest.txt,txt)
add_test(NAME gpu_export_ui_125 COMMAND tst_gpu_export_ui -o gpu_export_ui_125-ctest.txt,txt)
set_tests_properties(gpu_export_ui_100 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1")
set_tests_properties(gpu_export_ui_125 PROPERTIES TIMEOUT 1200 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests" ENVIRONMENT "QT_SCALE_FACTOR=1.25")

qt_add_executable(tst_failure tst_failure.cpp)
target_link_libraries(tst_failure PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil psapi)
target_compile_definitions(tst_failure PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FAILURE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/failure")
set_target_properties(tst_failure PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME failure_core COMMAND tst_failure badInputsAndReopen diskFullDuringExport -o failure_core-ctest.txt,txt)
set_tests_properties(failure_core PROPERTIES TIMEOUT 120 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
foreach(scale IN ITEMS 100 125)
    add_test(NAME failure_ui_${scale} COMMAND tst_failure stressCycles -o failure_ui_${scale}-ctest.txt,txt)
    if(scale EQUAL 100)
        set(failure_factor 1)
    else()
        set(failure_factor 1.25)
    endif()
    set_tests_properties(failure_ui_${scale} PROPERTIES TIMEOUT 180 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=${failure_factor};MONTAZ_STRESS_CYCLES=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
endforeach()

# T64: dlugie pomiary uruchamiane wylacznie osobnym poleceniem.
qt_add_executable(bench_long_export bench_long_export.cpp)
target_link_libraries(bench_long_export PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avutil dxgi)
target_compile_definitions(bench_long_export PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(bench_long_export PROPERTIES WIN32_EXECUTABLE FALSE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

qt_add_executable(bench_long_sync bench_long_sync.cpp)
target_link_libraries(bench_long_sync PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avutil)
target_compile_definitions(bench_long_sync PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(bench_long_sync PROPERTIES WIN32_EXECUTABLE FALSE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

qt_add_executable(bench_long_preview bench_long_preview.cpp)
target_link_libraries(bench_long_preview PRIVATE MontazUi MontazMedia MontazCore Qt6::Gui Qt6::Test Qt6::Qml Qt6::Quick)
set_target_properties(bench_long_preview PROPERTIES WIN32_EXECUTABLE FALSE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

qt_add_executable(tst_color_fast tst_color_fast.cpp)
target_link_libraries(tst_color_fast PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avutil)
set_target_properties(tst_color_fast PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME color_fast COMMAND tst_color_fast -o color_fast-ctest.txt,txt)
set_tests_properties(color_fast PROPERTIES WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(bench_color_stages bench_color_stages.cpp)
target_link_libraries(bench_color_stages PRIVATE MontazRender MontazMedia MontazCore Qt6::Gui Qt6::Test FFmpeg::avutil FFmpeg::swscale)
target_compile_definitions(bench_color_stages PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(bench_color_stages PROPERTIES WIN32_EXECUTABLE FALSE RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

qt_add_executable(tst_ripple_trim tst_ripple_trim.cpp)
target_link_libraries(tst_ripple_trim PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_ripple_trim PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" RIPPLE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/ripple_trim")
set_target_properties(tst_ripple_trim PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME ripple_trim_core COMMAND tst_ripple_trim equivalence invalidRequests -o ripple_trim_core-ctest.txt,txt)
add_test(NAME ripple_trim_ui_100 COMMAND tst_ripple_trim windowWorkflow -o ripple_trim_ui_100-ctest.txt,txt)
add_test(NAME ripple_trim_ui_125 COMMAND tst_ripple_trim windowWorkflow -o ripple_trim_ui_125-ctest.txt,txt)
set_tests_properties(ripple_trim_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(ripple_trim_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(ripple_trim_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_clipboard tst_clipboard.cpp)
target_link_libraries(tst_clipboard PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_clipboard PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" CLIPBOARD_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/clipboard")
set_target_properties(tst_clipboard PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME clipboard_core COMMAND tst_clipboard invalidSnapshot preciseInsertion insertionSnapshot gapAndDuplicate gapOverlap standaloneCollision documentIsolation -o clipboard_core-ctest.txt,txt)
add_test(NAME clipboard_size_limit COMMAND tst_clipboard sizeLimitAtomic -o clipboard_size_limit-ctest.txt,txt)
set_tests_properties(clipboard_size_limit PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME clipboard_ui_100 COMMAND tst_clipboard windowWorkflow -o clipboard_ui_100-ctest.txt,txt)
add_test(NAME clipboard_ui_125 COMMAND tst_clipboard windowWorkflow -o clipboard_ui_125-ctest.txt,txt)
set_tests_properties(clipboard_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(clipboard_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(clipboard_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_multiselect tst_multiselect.cpp)
target_link_libraries(tst_multiselect PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_multiselect PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" MULTI_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/multiselect")
set_target_properties(tst_multiselect PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME multiselect_core COMMAND tst_multiselect selection moveGroup removeCollision removeGroup -o multiselect_core-ctest.txt,txt)
add_test(NAME multiselect_ui_100 COMMAND tst_multiselect windowWorkflow windowDelete -o multiselect_ui_100-ctest.txt,txt)
add_test(NAME multiselect_ui_125 COMMAND tst_multiselect windowWorkflow windowDelete -o multiselect_ui_125-ctest.txt,txt)
set_tests_properties(multiselect_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(multiselect_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(multiselect_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_edit_toolbar tst_edit_toolbar.cpp)
target_link_libraries(tst_edit_toolbar PRIVATE MontazUi MontazRender MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_edit_toolbar PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" EDIT_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/edit_toolbar")
set_target_properties(tst_edit_toolbar PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME edit_toolbar_ui_100 COMMAND tst_edit_toolbar -o edit_toolbar_ui_100-ctest.txt,txt)
add_test(NAME edit_toolbar_ui_125 COMMAND tst_edit_toolbar -o edit_toolbar_ui_125-ctest.txt,txt)
set_tests_properties(edit_toolbar_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(edit_toolbar_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_still_image tst_still_image.cpp)
target_link_libraries(tst_still_image PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil FFmpeg::swscale)
target_compile_definitions(tst_still_image PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" STILL_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/still_image")
set_target_properties(tst_still_image PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME still_image_reader COMMAND tst_still_image readerContract -o still_image_reader-ctest.txt,txt)
set_tests_properties(still_image_reader PROPERTIES TIMEOUT 20 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME still_image_core COMMAND tst_still_image pngLifecycle jpegOrientation corrupt legacyProject photoOnlyExport mixedExport -o still_image_core-ctest.txt,txt)
add_test(NAME still_image_ui_100 COMMAND tst_still_image windowWorkflow -o still_image_ui_100-ctest.txt,txt)
add_test(NAME still_image_ui_125 COMMAND tst_still_image windowWorkflow -o still_image_ui_125-ctest.txt,txt)
set_tests_properties(still_image_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(still_image_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(still_image_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_video_layers tst_video_layers.cpp)
target_link_libraries(tst_video_layers PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_video_layers PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" LAYER_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/video_layers")
set_target_properties(tst_video_layers PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME video_layers_core COMMAND tst_video_layers compositionAndExport editing moveCollision -o video_layers_core-ctest.txt,txt)
add_test(NAME video_layers_ui_100 COMMAND tst_video_layers windowWorkflow -o video_layers_ui_100-ctest.txt,txt)
add_test(NAME video_layers_ui_125 COMMAND tst_video_layers windowWorkflow -o video_layers_ui_125-ctest.txt,txt)
set_tests_properties(video_layers_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(video_layers_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(video_layers_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_transform tst_transform.cpp)
target_link_libraries(tst_transform PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_transform PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" TRANSFORM_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/transform")
set_target_properties(tst_transform PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME transform_gpu COMMAND tst_transform explicitGpuExport -o transform_gpu-ctest.txt,txt)
set_tests_properties(transform_gpu PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME transform_core COMMAND tst_transform layeredAndExport mainVideoAndExport editsAndPersistence -o transform_core-ctest.txt,txt)
add_test(NAME transform_ui_100 COMMAND tst_transform windowWorkflow -o transform_ui_100-ctest.txt,txt)
add_test(NAME transform_ui_125 COMMAND tst_transform windowWorkflow -o transform_ui_125-ctest.txt,txt)
set_tests_properties(transform_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transform_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transform_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_transition tst_transition.cpp)
target_link_libraries(tst_transition PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_transition PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" TRANSITION_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/transition")
set_target_properties(tst_transition PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME transition_core COMMAND tst_transition renderAndExport audioEnvelope validationAndEdits holdFrame blurEdge vfrTrimHold overlayAndCaption -o transition_core-ctest.txt,txt)
add_test(NAME transition_4k COMMAND tst_transition full4kBlurWithCaption -o transition_4k-ctest.txt,txt)
add_test(NAME transition_ui_100 COMMAND tst_transition windowWorkflow -o transition_ui_100-ctest.txt,txt)
add_test(NAME transition_ui_125 COMMAND tst_transition windowWorkflow -o transition_ui_125-ctest.txt,txt)
set_tests_properties(transition_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transition_4k PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transition_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transition_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_transform_keyframes tst_transform_keyframes.cpp)
target_link_libraries(tst_transform_keyframes PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_transform_keyframes PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" KEYFRAME_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/transform_keyframes")
set_target_properties(tst_transform_keyframes PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME transform_keyframes_core COMMAND tst_transform_keyframes renderAndExport editingAndPersistence splitCopyTrim retime transitionInteraction -o transform_keyframes_core-ctest.txt,txt)
add_test(NAME transform_keyframes_ui_100 COMMAND tst_transform_keyframes windowWorkflow -o transform_keyframes_ui_100-ctest.txt,txt)
add_test(NAME transform_keyframes_ui_125 COMMAND tst_transform_keyframes windowWorkflow -o transform_keyframes_ui_125-ctest.txt,txt)
set_tests_properties(transform_keyframes_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transform_keyframes_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transform_keyframes_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
qt_add_executable(tst_reverse tst_reverse.cpp)
target_link_libraries(tst_reverse PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_reverse PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" REVERSE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/reverse" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_reverse PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME reverse_core COMMAND tst_reverse video markedRange audio editing proxyPlayback -o reverse_core-ctest.txt,txt)
add_test(NAME reverse_ui_100 COMMAND tst_reverse windowWorkflow -o reverse_ui_100-ctest.txt,txt)
add_test(NAME reverse_ui_125 COMMAND tst_reverse windowWorkflow -o reverse_ui_125-ctest.txt,txt)
set_tests_properties(reverse_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(reverse_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(reverse_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME reverse_gpu COMMAND tst_reverse gpuPlayback -o reverse_gpu-ctest.txt,txt)
set_tests_properties(reverse_gpu PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
qt_add_executable(tst_freeze tst_freeze.cpp)
target_link_libraries(tst_freeze PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_freeze PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FREEZE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/freeze" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_freeze PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME freeze_core COMMAND tst_freeze frame markedRange audio overlayCaptionTransform laterTracksFractional -o freeze_core-ctest.txt,txt)
add_test(NAME freeze_ui_100 COMMAND tst_freeze windowWorkflow -o freeze_ui_100-ctest.txt,txt)
add_test(NAME freeze_ui_125 COMMAND tst_freeze windowWorkflow -o freeze_ui_125-ctest.txt,txt)
set_tests_properties(freeze_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(freeze_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(freeze_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME freeze_gpu COMMAND tst_freeze gpuLongFreeze -o freeze_gpu-ctest.txt,txt)
set_tests_properties(freeze_gpu PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
qt_add_executable(tst_color_correction tst_color_correction.cpp)
target_link_libraries(tst_color_correction PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil d3d11 dxgi)
target_compile_definitions(tst_color_correction PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" CORRECTION_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/correction" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_color_correction PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME color_correction_core COMMAND tst_color_correction formula legacyProject editorAndExport -o color_correction_core-ctest.txt,txt)
add_test(NAME color_correction_gpu COMMAND tst_color_correction gpuAgreement -o color_correction_gpu-ctest.txt,txt)
add_test(NAME color_correction_ui_100 COMMAND tst_color_correction windowWorkflow -o color_correction_ui_100-ctest.txt,txt)
add_test(NAME color_correction_ui_125 COMMAND tst_color_correction windowWorkflow -o color_correction_ui_125-ctest.txt,txt)
set_tests_properties(color_correction_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(color_correction_gpu PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(color_correction_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(color_correction_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
qt_add_executable(tst_lut tst_lut.cpp)
target_link_libraries(tst_lut PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil d3d11 dxgi)
target_compile_definitions(tst_lut PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" LUT_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/lut" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_lut PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME lut_core COMMAND tst_lut parserBounds trilinear validation invalidNames dedupAndProjectValidation projectSizeLimit comparisonLayer renderAndExport -o lut_core-ctest.txt,txt)
add_test(NAME lut_ui_100 COMMAND tst_lut windowWorkflow -o lut_ui_100-ctest.txt,txt)
add_test(NAME lut_ui_125 COMMAND tst_lut windowWorkflow -o lut_ui_125-ctest.txt,txt)
set_tests_properties(lut_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(lut_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(lut_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME lut_gpu COMMAND tst_lut gpuAgreement gpuFallbackExport -o lut_gpu-ctest.txt,txt)
set_tests_properties(lut_gpu PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
qt_add_executable(tst_stabilization tst_stabilization.cpp)
target_link_libraries(tst_stabilization PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_stabilization PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" STABILIZE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/stabilization" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_stabilization PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME stabilization_core COMMAND tst_stabilization stabilizationAndExport irregularMotion cancellation editsAndLayers -o stabilization_core-ctest.txt,txt)
add_test(NAME stabilization_ui_100 COMMAND tst_stabilization windowWorkflow -o stabilization_ui_100-ctest.txt,txt)
add_test(NAME stabilization_ui_125 COMMAND tst_stabilization windowWorkflow -o stabilization_ui_125-ctest.txt,txt)
set_tests_properties(stabilization_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(stabilization_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(stabilization_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME stabilization_limit COMMAND tst_stabilization frameLimit -o stabilization_limit-ctest.txt,txt)
set_tests_properties(stabilization_limit PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME stabilization_storage COMMAND tst_stabilization storageDedup -o stabilization_storage-ctest.txt,txt)
set_tests_properties(stabilization_storage PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

add_test(NAME stabilization_gpu COMMAND tst_stabilization gpuFallback -o stabilization_gpu-ctest.txt,txt)
set_tests_properties(stabilization_gpu PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_transcription tst_transcription.cpp)
target_link_libraries(tst_transcription PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_transcription PRIVATE TRANSCRIPTION_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/transcription" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_transcription PROPERTIES WIN32_EXECUTABLE FALSE)
add_custom_command(TARGET tst_transcription POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:tst_transcription>/whisper"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/deps/whisper/whisper-cli.exe" "${CMAKE_SOURCE_DIR}/deps/whisper/whisper-cli-avx2.exe" "${CMAKE_SOURCE_DIR}/deps/whisper/ggml-small-q5_1.bin" "$<TARGET_FILE_DIR:tst_transcription>/whisper")
add_test(NAME transcription_core COMMAND tst_transcription narrationAndUndo cancellation missingAudio missingDependencies conflictAndDiscard pairedVideoRateAndTrim isolatedSilentTrack newDocumentDuringAnalysis -o transcription_core-ctest.txt,txt)
set_tests_properties(transcription_core PROPERTIES TIMEOUT 900 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME transcription_ui_100 COMMAND tst_transcription windowWorkflow -o transcription_ui_100-ctest.txt,txt)
add_test(NAME transcription_ui_125 COMMAND tst_transcription windowWorkflow -o transcription_ui_125-ctest.txt,txt)
set_tests_properties(transcription_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(transcription_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_silence tst_silence.cpp)
target_link_libraries(tst_silence PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_silence PRIVATE SILENCE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/silence" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_silence PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME silence_core COMMAND tst_silence thresholdPaddingAndPhase edgeSilence applyAndHistory validationAndCancel pairedVideoExport trimmedAtSpeed protectedLayersAndCaptions newDocumentDuringAnalysis -o silence_core-ctest.txt,txt)
set_tests_properties(silence_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME silence_ui_100 COMMAND tst_silence windowWorkflow -o silence_ui_100-ctest.txt,txt)
add_test(NAME silence_ui_125 COMMAND tst_silence windowWorkflow -o silence_ui_125-ctest.txt,txt)
set_tests_properties(silence_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(silence_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_scenes tst_scenes.cpp)
target_link_libraries(tst_scenes PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_scenes PRIVATE SCENES_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/scenes" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_scenes PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME scenes_core COMMAND tst_scenes detection vfrDetection splitHistoryAndExport cancellationAndNewDocument trimmedRateAndReverse multiCutAnchoredCaption -o scenes_core-ctest.txt,txt)
set_tests_properties(scenes_core PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME scenes_ui_100 COMMAND tst_scenes windowWorkflow -o scenes_ui_100-ctest.txt,txt)
add_test(NAME scenes_ui_125 COMMAND tst_scenes windowWorkflow -o scenes_ui_125-ctest.txt,txt)
set_tests_properties(scenes_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(scenes_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME scenes_limit COMMAND tst_scenes longIndexedTail -o scenes_limit-ctest.txt,txt)
set_tests_properties(scenes_limit PROPERTIES TIMEOUT 900 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_background tst_background.cpp)
target_link_libraries(tst_background PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil dxgi)
target_compile_definitions(tst_background PRIVATE FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" BACKGROUND_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/background" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_background PROPERTIES WIN32_EXECUTABLE FALSE)
add_custom_command(TARGET tst_background POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:tst_background>/segmentation"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/deps/segmentation/onnxruntime.dll"
        "${CMAKE_SOURCE_DIR}/deps/segmentation/human_segmentation_pphumanseg_2023mar.onnx"
        "${CMAKE_SOURCE_DIR}/deps/segmentation/LICENSE-onnxruntime.txt"
        "${CMAKE_SOURCE_DIR}/deps/segmentation/LICENSE-pphumanseg.txt"
        "${CMAKE_SOURCE_DIR}/deps/segmentation/LICENSE-ThirdPartyNotices-onnxruntime.txt"
        "$<TARGET_FILE_DIR:tst_background>/segmentation")
add_test(NAME background_core COMMAND tst_background colorAlpha personStatic personEditorStill personSyntheticExport missingDependency editing mainTrackExport layeredExport -o background_core-ctest.txt,txt)
add_test(NAME background_gpu COMMAND tst_background nvencExport -o background_gpu-ctest.txt,txt)
set_tests_properties(background_core background_gpu PROPERTIES TIMEOUT 600 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME background_ui_100 COMMAND tst_background windowWorkflow -o background_ui_100-ctest.txt,txt)
add_test(NAME background_ui_125 COMMAND tst_background windowWorkflow -o background_ui_125-ctest.txt,txt)
set_tests_properties(background_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(background_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_tracking tst_tracking.cpp)
target_link_libraries(tst_tracking PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_tracking PRIVATE TRACKING_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/tracking" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_tracking PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME tracking_core COMMAND tst_tracking trackingAccuracy applyOverlayAndExport cancellationAndNewDocument occlusion existingAnimation holdSelf vfrTrimRateReverse ambiguous v3Overlay -o tracking_core-ctest.txt,txt)
set_tests_properties(tracking_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME tracking_ui_100 COMMAND tst_tracking windowWorkflow -o tracking_ui_100-ctest.txt,txt)
add_test(NAME tracking_ui_125 COMMAND tst_tracking windowWorkflow -o tracking_ui_125-ctest.txt,txt)
set_tests_properties(tracking_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(tracking_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_vertical tst_vertical.cpp)
target_link_libraries(tst_vertical PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_vertical PRIVATE VERTICAL_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/vertical" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_vertical PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME vertical_core COMMAND tst_vertical fixedCenterAndSizes automaticAndExport validationAndCancellation vfrTrimRateReverse trackingAfterVerticalCover stationaryStability -o vertical_core-ctest.txt,txt)
set_tests_properties(vertical_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME vertical_ui_100 COMMAND tst_vertical windowWorkflow -o vertical_ui_100-ctest.txt,txt)
add_test(NAME vertical_ui_125 COMMAND tst_vertical windowWorkflow -o vertical_ui_125-ctest.txt,txt)
set_tests_properties(vertical_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(vertical_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_noise_reduction tst_noise_reduction.cpp)
target_link_libraries(tst_noise_reduction PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil FFmpeg::swresample)
target_compile_definitions(tst_noise_reduction PRIVATE NOISE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/noise-reduction" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_noise_reduction PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME noise_reduction_core COMMAND tst_noise_reduction reductionMetrics blockSeekAndEdges editingAndPersistence exportAndDecode speechPaulina -o noise_reduction_core-ctest.txt,txt)
add_test(NAME noise_reduction_ui_100 COMMAND tst_noise_reduction windowWorkflow -o noise_reduction_ui_100-ctest.txt,txt)
add_test(NAME noise_reduction_ui_125 COMMAND tst_noise_reduction windowWorkflow -o noise_reduction_ui_125-ctest.txt,txt)
add_test(NAME noise_reduction_preview COMMAND tst_noise_reduction previewPlayback -o noise_reduction_preview-ctest.txt,txt)
set_tests_properties(noise_reduction_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(noise_reduction_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(noise_reduction_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(noise_reduction_preview PROPERTIES TIMEOUT 120 RESOURCE_LOCK montaz_window ENVIRONMENT "MONTAZ_CTEST_ALLOW_NO_AUDIO=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_ducking tst_ducking.cpp)
target_link_libraries(tst_ducking PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil FFmpeg::swresample)
target_compile_definitions(tst_ducking PRIVATE DUCKING_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/ducking" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_ducking PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME ducking_core COMMAND tst_ducking dynamicsAndIsolation blocksAndSeeks editingAndPersistence exportAndDecode -o ducking_core-ctest.txt,txt)
add_test(NAME ducking_preview COMMAND tst_ducking previewPlayback -o ducking_preview-ctest.txt,txt)
add_test(NAME ducking_ui_100 COMMAND tst_ducking windowWorkflow -o ducking_ui_100-ctest.txt,txt)
add_test(NAME ducking_ui_125 COMMAND tst_ducking windowWorkflow -o ducking_ui_125-ctest.txt,txt)
set_tests_properties(ducking_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(ducking_preview PROPERTIES TIMEOUT 120 RESOURCE_LOCK montaz_window ENVIRONMENT "MONTAZ_CTEST_ALLOW_NO_AUDIO=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(ducking_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(ducking_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_hevc_export tst_hevc_export.cpp)
target_link_libraries(tst_hevc_export PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil dxgi)
target_compile_definitions(tst_hevc_export PRIVATE HEVC_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/hevc-export" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_hevc_export PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME hevc_cpu COMMAND tst_hevc_export cpuAndFallback cancelAndReject fourK shortEndings -o hevc_cpu-ctest.txt,txt)
add_test(NAME hevc_rtx COMMAND tst_hevc_export rtxRoutes -o hevc_rtx-ctest.txt,txt)
add_test(NAME hevc_ui_100 COMMAND tst_hevc_export windowWorkflow -o hevc_ui_100-ctest.txt,txt)
add_test(NAME hevc_ui_125 COMMAND tst_hevc_export windowWorkflow -o hevc_ui_125-ctest.txt,txt)
set_tests_properties(hevc_cpu hevc_rtx PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(hevc_ui_100 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(hevc_ui_125 PROPERTIES TIMEOUT 600 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_av1_export tst_av1_export.cpp)
target_link_libraries(tst_av1_export PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil dxgi)
target_compile_definitions(tst_av1_export PRIVATE AV1_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/av1-export" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_av1_export PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME av1_cpu COMMAND tst_av1_export cpuAndFallback cancelAndReject fourK shortEndings -o av1_cpu-ctest.txt,txt)
add_test(NAME av1_rtx COMMAND tst_av1_export rtxIndependent -o av1_rtx-ctest.txt,txt)
add_test(NAME av1_rtx_comparison COMMAND tst_av1_export rtxRoutes -o av1_rtx_comparison-ctest.txt,txt)
add_test(NAME av1_ui_100 COMMAND tst_av1_export windowWorkflow -o av1_ui_100-ctest.txt,txt)
add_test(NAME av1_ui_125 COMMAND tst_av1_export windowWorkflow -o av1_ui_125-ctest.txt,txt)
set_tests_properties(av1_cpu av1_rtx av1_rtx_comparison PROPERTIES TIMEOUT 1800 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(av1_ui_100 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(av1_ui_125 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_export_queue tst_export_queue.cpp)
target_link_libraries(tst_export_queue PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_export_queue PRIVATE QUEUE_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/export-queue" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_export_queue PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME export_queue_core COMMAND tst_export_queue snapshotsAndOrder pauseAndResume cancelCurrentAndAll errorsAndCollisions -o export_queue_core-ctest.txt,txt)
add_test(NAME export_queue_ui_100 COMMAND tst_export_queue windowWorkflow closeWithQueue -o export_queue_ui_100-ctest.txt,txt)
add_test(NAME export_queue_ui_125 COMMAND tst_export_queue windowWorkflow closeWithQueue -o export_queue_ui_125-ctest.txt,txt)
set_tests_properties(export_queue_core PROPERTIES TIMEOUT 1800 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(export_queue_ui_100 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(export_queue_ui_125 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_preview_r23 tst_preview_r23.cpp)
target_link_libraries(tst_preview_r23 PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_preview_r23 PRIVATE PREVIEW_R23_OUTPUT="${CMAKE_SOURCE_DIR}/build/test-output/preview-r23" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe")
set_target_properties(tst_preview_r23 PROPERTIES WIN32_EXECUTABLE FALSE)
foreach(scale IN ITEMS 100 125)
    if(scale EQUAL 100)
        set(r23_scale 1)
    else()
        set(r23_scale 1.25)
    endif()
    foreach(route IN ITEMS cpu gpu)
        set(r23_test "preview_r23_${route}_${scale}")
        add_test(NAME ${r23_test} COMMAND tst_preview_r23 "silentEnd:${route}" -o "${r23_test}-ctest.txt,txt")
        set_tests_properties(${r23_test} PROPERTIES TIMEOUT 180 RESOURCE_LOCK montaz_window
            ENVIRONMENT "QT_SCALE_FACTOR=${r23_scale}" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
    endforeach()
endforeach()

qt_add_executable(tst_hdr_export tst_hdr_export.cpp)
target_link_libraries(tst_hdr_export PRIVATE MontazUi MontazRender MontazStorage MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test FFmpeg::avutil)
target_compile_definitions(tst_hdr_export PRIVATE HDR_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/hdr-export" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures" FFMPEG_PATH="${_ffmpeg_root}/bin/ffmpeg.exe" FFPROBE_PATH="${_ffmpeg_root}/bin/ffprobe.exe")
set_target_properties(tst_hdr_export PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME hdr_export_core COMMAND tst_hdr_export preservePqAndHlg rejectMixed rejectInvalidHdr hdrCaptions sdrPreviewAndExport -o hdr_export_core-ctest.txt,txt)
set_tests_properties(hdr_export_core PROPERTIES TIMEOUT 1200 WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
add_test(NAME hdr_export_ui_100 COMMAND tst_hdr_export windowWorkflow -o hdr_export_ui_100-ctest.txt,txt)
add_test(NAME hdr_export_ui_125 COMMAND tst_hdr_export windowWorkflow -o hdr_export_ui_125-ctest.txt,txt)
set_tests_properties(hdr_export_ui_100 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(hdr_export_ui_125 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_layout tst_layout.cpp)
target_link_libraries(tst_layout PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_layout PRIVATE LAYOUT_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/layout" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
set_target_properties(tst_layout PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME layout_ui_100 COMMAND tst_layout -o layout_ui_100-ctest.txt,txt)
add_test(NAME layout_ui_125 COMMAND tst_layout -o layout_ui_125-ctest.txt,txt)
set_tests_properties(layout_ui_100 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(layout_ui_125 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

qt_add_executable(tst_shortcuts_help tst_shortcuts_help.cpp)
target_link_libraries(tst_shortcuts_help PRIVATE MontazUi MontazMedia MontazCore Qt6::Quick Qt6::Qml Qt6::Test)
target_compile_definitions(tst_shortcuts_help PRIVATE HELP_OUTPUT_PATH="${CMAKE_SOURCE_DIR}/build/test-output/shortcuts-help" FIXTURES_PATH="${CMAKE_SOURCE_DIR}/build/fixtures")
set_target_properties(tst_shortcuts_help PROPERTIES WIN32_EXECUTABLE FALSE)
add_test(NAME shortcuts_help_ui_100 COMMAND tst_shortcuts_help -o shortcuts_help_ui_100-ctest.txt,txt)
add_test(NAME shortcuts_help_ui_125 COMMAND tst_shortcuts_help -o shortcuts_help_ui_125-ctest.txt,txt)
add_test(NAME shortcuts_help_ui_150 COMMAND tst_shortcuts_help -o shortcuts_help_ui_150-ctest.txt,txt)
set_tests_properties(shortcuts_help_ui_100 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(shortcuts_help_ui_125 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.25" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
set_tests_properties(shortcuts_help_ui_150 PROPERTIES TIMEOUT 900 RESOURCE_LOCK montaz_window ENVIRONMENT "QT_SCALE_FACTOR=1.5" WORKING_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
