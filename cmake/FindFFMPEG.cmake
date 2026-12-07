# Finds FFmpeg when the toolchain does not provide FFMPEGConfig.cmake
# (Homebrew/macOS and most Linux system packages). vcpkg's config package is
# preferred by find_package(CONFIG); this module is the fallback.
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
  pkg_check_modules(PC_FFMPEG QUIET libavcodec libavutil libswscale)
endif()

find_path(FFMPEG_INCLUDE_DIR
  NAMES libavcodec/avcodec.h
  HINTS ${PC_FFMPEG_INCLUDE_DIRS}
  PATH_SUFFIXES include)
find_library(FFMPEG_AVCODEC_LIBRARY NAMES avcodec HINTS ${PC_FFMPEG_LIBRARY_DIRS})
find_library(FFMPEG_AVUTIL_LIBRARY NAMES avutil HINTS ${PC_FFMPEG_LIBRARY_DIRS})
find_library(FFMPEG_SWSCALE_LIBRARY NAMES swscale HINTS ${PC_FFMPEG_LIBRARY_DIRS})

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(FFMPEG REQUIRED_VARS
  FFMPEG_INCLUDE_DIR FFMPEG_AVCODEC_LIBRARY FFMPEG_AVUTIL_LIBRARY FFMPEG_SWSCALE_LIBRARY)

if(FFMPEG_FOUND)
  set(FFMPEG_INCLUDE_DIRS "${FFMPEG_INCLUDE_DIR}")
  get_filename_component(_ffmpeg_avcodec_dir "${FFMPEG_AVCODEC_LIBRARY}" DIRECTORY)
  get_filename_component(_ffmpeg_avutil_dir "${FFMPEG_AVUTIL_LIBRARY}" DIRECTORY)
  get_filename_component(_ffmpeg_swscale_dir "${FFMPEG_SWSCALE_LIBRARY}" DIRECTORY)
  set(FFMPEG_LIBRARY_DIRS ${_ffmpeg_avcodec_dir} ${_ffmpeg_avutil_dir} ${_ffmpeg_swscale_dir})
  list(REMOVE_DUPLICATES FFMPEG_LIBRARY_DIRS)
  set(FFMPEG_LIBRARIES
    "${FFMPEG_AVCODEC_LIBRARY}"
    "${FFMPEG_SWSCALE_LIBRARY}"
    "${FFMPEG_AVUTIL_LIBRARY}")
endif()
