include_guard(DIRECTORY)

if(FFMPEG_ROOT STREQUAL "")
    set(_ffmpeg_root "${PROJECT_SOURCE_DIR}/deps/ffmpeg")
else()
    get_filename_component(_ffmpeg_root "${FFMPEG_ROOT}" ABSOLUTE
        BASE_DIR "${PROJECT_SOURCE_DIR}")
endif()

function(_ffmpeg_require_file path)
    if(NOT EXISTS "${path}" OR IS_DIRECTORY "${path}")
        message(FATAL_ERROR
            "Brak wymaganego pliku FFmpeg: ${path}\n"
            "Podaj w FFMPEG_ROOT katalog kompletnego zestawu FFmpeg 9.1 full shared x64.")
    endif()
endfunction()

function(_ffmpeg_import library major)
    set(include_dir "${_ffmpeg_root}/include")
    set(import_library "${_ffmpeg_root}/lib/${library}.lib")
    set(runtime_library "${_ffmpeg_root}/bin/${library}-${major}.dll")

    _ffmpeg_require_file("${include_dir}/lib${library}/${library}.h")
    _ffmpeg_require_file("${include_dir}/lib${library}/version.h")
    _ffmpeg_require_file("${import_library}")
    _ffmpeg_require_file("${runtime_library}")

    add_library(FFmpeg::${library} SHARED IMPORTED)
    set_target_properties(FFmpeg::${library} PROPERTIES
        IMPORTED_IMPLIB "${import_library}"
        IMPORTED_LOCATION "${runtime_library}"
        INTERFACE_INCLUDE_DIRECTORIES "${include_dir}"
    )
endfunction()

# Numery ABI z przypiętego zestawu FFmpeg 9.1 full shared x64.
_ffmpeg_import(avformat 63)
_ffmpeg_import(avcodec 63)
_ffmpeg_import(avutil 61)
_ffmpeg_import(avfilter 12)
_ffmpeg_import(swscale 10)
_ffmpeg_import(swresample 7)
