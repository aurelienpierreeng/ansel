add_subdirectory(external)

# LensSerious: lens-correction math as data (git submodule). It IS the lens correction --
# nothing here links liblensfun any more. Its importer still reads the upstream XML, but
# only at build time, to produce data/lenses.db.
#
# Its own tests stay off here: EXCLUDE_FROM_ALL never builds their executables, yet their
# add_test() calls still landed in Ansel's ctest, as six tests reported "Not Run" on every
# run. The submodule's own CI is where they run. The importer lives outside its test block,
# so lenses.db is unaffected.
set(LENSSERIOUS_TESTS OFF)
add_subdirectory(external/LensSerious EXCLUDE_FROM_ALL)
# Its include directory is global, like ${CMAKE_CURRENT_SOURCE_DIR} below, because
# common/image.h embeds ls_vendor_data_t by value and image.h reaches nearly every target
# here -- widgets, the imageio backends, the IOPs. Placed BEFORE any add_subdirectory so
# all of them inherit it. Headers only; the symbols come through lib_ansel's link.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/external/LensSerious/include)

add_library(ansel_deps INTERFACE)

include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)
include(CheckCSourceCompiles)
include(CheckCXXSymbolExists)

add_custom_command(
  OUTPUT ${ANSEL_AUTHORS_FILE}
  COMMAND ${CMAKE_COMMAND}
    -DANSEL_SOURCE_DIR=${CMAKE_SOURCE_DIR}
    -DANSEL_AUTHORS_FILE=${ANSEL_AUTHORS_FILE}
    -DANSEL_SH_EXECUTABLE=${ANSEL_SH_EXECUTABLE}
    -DANSEL_BASE=release-3.9.0
    -DANSEL_HEAD=HEAD
    -P ${CMAKE_SOURCE_DIR}/tools/generate-authors.cmake
  DEPENDS ${CMAKE_SOURCE_DIR}/tools/release/generate-authors.sh
          ${CMAKE_SOURCE_DIR}/tools/generate-authors.cmake
  COMMENT "Generating AUTHORS file for releases."
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
)

add_custom_target(
  generate_authors_file ALL
  DEPENDS ${ANSEL_AUTHORS_FILE}
)

add_custom_command(
  DEPENDS ${CMAKE_SOURCE_DIR}/tools/authors_h.sh ${ANSEL_AUTHORS_FILE}
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/tools/darktable_authors.h
  COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/tools/
  COMMAND bash ${CMAKE_SOURCE_DIR}/tools/authors_h.sh ${ANSEL_AUTHORS_FILE} ${CMAKE_CURRENT_BINARY_DIR}/tools/darktable_authors.h
  COMMENT "Generating authors.h for about dialog."
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
)

add_custom_target(
  generate_authors_h ALL
  DEPENDS ${CMAKE_SOURCE_DIR}/tools/authors_h.sh ${ANSEL_AUTHORS_FILE} ${CMAKE_CURRENT_BINARY_DIR}/tools/darktable_authors.h
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
)
add_dependencies(generate_authors_h generate_authors_file)

#
# Add files for libansel
#
add_subdirectory(widgets)

FILE(GLOB SOURCE_FILES
  "gui/bauhaus_conf.c"
  "common/act_on.c"
  "system/atomic.c"
  "system/display_profile.c"
  "gui/screen_metrics.c"
  "pixel/bilateral.c"
  "pixel/bilateralcl.c"
  "pixel/box_filters.c"
  "caches/cache.c"
  "math/calculator.c"
  "common/collection.c"
  "common/color_picker.c"
  "common/color_vocabulary.c"
  "pixel/colorequal_shared.c"
  "colorprofiles/colorspaces.c"
  "colorprofiles/conversion.c"
  "imageio/imageio_profile.c"
  "common/curve_tools.c"
  "math/splines.cpp"
  "common/curl_tools.c"
  "darktable.c"
  "database/database.c"
  "common/datetime.c"
  "common/dbus.c"
  "common/dtpthread.c"
  "pixel/eaw.c"
  "system/memory_arena.c"
  "system/memory_pressure.c"
  "common/xmp_sidecar.cc"
  "common/film.c"
  "common/file_location.c"
  "common/folder_survey.c"
  "common/fp_mode.c"
  "pixel/gaussian.c"
  "common/grouping.c"
  "pixel/guided_filter.c"
  "history/history.c"
  "history/notify.c"
  "common/history_actions.c"
  "develop/history_merge.c"
  "gui/common/collection_gui.c"
  "gui/common/database_gui.c"
  "gui/common/film_gui.c"
  "gui/common/folder_survey_gui.c"
  "gui/common/history_actions_gui.c"
  "gui/develop/history_merge_gui.c"
  "gui/common/styles_gui.c"
  "history/history_snapshot.c"
  "math/topological_sort.c"
  "common/image.c"
  "caches/image_cache.c"
  "database/collection_query.c"
  "database/colorlabel_repository.c"
  "database/selection_repository.c"
  "database/history_snapshot_repository.c"
  "database/removed_image_repository.c"
  "database/metadata_repository.c"
  "database/film_repository.c"
  "database/history_repository.c"
  "database/style_repository.c"
  "database/tag_repository.c"
  "database/location_repository.c"
  "database/preset_repository.c"
  "database/image_repository.c"
  "common/image_extensions.c"
  "common/image_notify.c"
  "common/imagebuf.c"
  "imageio/imageio_core.c"
  "imageio/imageio_dng.c"
  "imageio/imageio_jpeg.c"
  "imageio/imageio_png.c"
  "imageio/imageio_module.c"
  "imageio/imageio_pfm.c"
  "imageio/imageio_pnm.c"
  "imageio/imageio_rgbe.c"
  "imageio/imageio_tiff.c"
  "imageio/imageio_trichrome.c"
  "gui/import.c"
  "pixel/interpolation.c"
  "pixel/locallaplacian.c"
  "pixel/locallaplaciancl.c"
  "common/l10n.c"
  "database/legacy_presets.c"
  "pixel/lut3d.c"
  "gui/lut_viewer.c"
  "common/metadata_export.c"
  "caches/mipmap_cache.c"
  "common/module.c"
  "common/noiseprofiles.c"
  "common/nn_model.c"
  "pixel/nlmeans_core.c"
  "common/pdf.c"
  "history/presets.c"
  "common/styles.c"
  "common/selection.c"
  "gui/privacy_consent.c"
  "common/sentry.c"
  "common/telemetry.c"
  "common/updates.c"
  "common/system_signal_handling.c"
  "common/startup_progress.c"
  "common/thumbnail_notify.c"
  "common/utility.c"
  "common/variables.c"
  "metadata/colorlabels.c"
  "metadata/exif.cc"
  # The per-vendor decoders that used to live in metadata/embedded_lens are LensSerious's
  # now (lensserious_vendor, GPL target): the conversion is correction knowledge, not
  # metadata knowledge. exif.cc still owns the extraction -- it fills ls_vendor_data_t
  # with the values exiv2 decoded, and hands the one byte-blob format (DNG OpcodeList3)
  # to the library's own parser.
  "metadata/gpx.c"
  "metadata/map_locations.c"
  "metadata/metadata.c"
  "metadata/notify.c"
  "metadata/ratings.c"
  "metadata/tags.c"
  "common/opencl.c"
  "system/dynload.c"
  "common/dlopencl.c"
  "system/resource_limits.c"
  "common/histogram.c"
  "common/undo.c"
  "common/usermanual_url.c"
  "develop/iop_order.c"
  "develop/iop_profile.c"
  "colorprofiles/iop_profile.c"
  "common/dng_opcode.c"
  "common/conf.c"
  "control/control.c"
  "control/crawler.c"
  "control/jobs.c"
  "control/jobs/control_jobs.c"
  "control/jobs/film_jobs.c"
  "control/jobs/image_jobs.c"
  "control/jobs/import_jobs.c"
  "control/jobs/import_sequence.c"
  "control/progress.c"
  "control/signal.c"
  "develop/develop.c"
  "develop/dev_geometry.c"
  "develop/geometry/geometry.c"
  "develop/dev_viewport.c"
  "develop/dev_roi_request.c"
  "develop/gui_throttle.c"
  "develop/dev_history.c"
  "develop/dev_history_gui.c"
  "develop/dev_pixelpipe.c"
  "develop/dev_snapshot.c"
  "develop/imageop.c"
  "develop/imageop_math.c"
  "develop/imageop_gui.c"
  "develop/lightroom.c"
  "develop/pixelpipe.c"
  "caches/pixelpipe_cache.c"
  "caches/pixelpipe_cache_pressure.c"
  "caches/pixelpipe_cache_wait.c"
  "develop/pixelpipe_cpu.c"
  "develop/pipeline_notify.c"
  "develop/pixelpipe_gpu.c"
  "develop/supervisor.c"
  "develop/blend.c"
  "develop/blend_gui.c"
  "develop/blends/blendif_lab.c"
  "develop/blends/blendif_raw.c"
  "develop/blends/blendif_rgb_hsl.c"
  "develop/blends/blendif_rgb_jzczhz.c"
  "develop/tiling.c"
  "common/colorchecker.c"
  "pixel/dwt.c"
  "pixel/heal.c"
  "common/iop-autoset.c"
  "develop/masks/brush.c"
  "develop/masks/circle.c"
  "develop/masks/group.c"
  "develop/masks/ellipse.c"
  "develop/masks/gradient.c"
  "develop/masks/masks.c"
  "develop/masks/masks_debug.c"
  "develop/masks/masks_gui.c"
  "develop/masks/masks_history.c"
  "develop/masks/masks_outline.c"
  "develop/masks/masks_solid.c"
  "develop/masks/polygon.c"
  "develop/format.c"
  "pixel/format.c"
  "gui/dtgtk/preview_window.c"
  "gui/dtgtk/thumbnail.c"
  "gui/dtgtk/thumbtable_info.c"
  "gui/dtgtk/thumbtable.c"
  "gui/dtgtk/filemanager.c"
  "gui/dtgtk/filmstrip.c"
  "gui/guides.c"
  "gui/alert.c"
  "gui/merge.c"
  "gui/trichrome.c"
  "gui/application.c"
  "gui/closing.c"
  "gui/splash.c"
  "gui/hist_dialog.c"
  "gui/preferences.c"
  "gui/presets.c"
  "gui/styles_dialog.c"
  "gui/color_picker_proxy.c"
  "gui/window_manager.c"
  "gui/actions/*.c"
  "libs/lib.c"
  "views/view.c"
  "views/dev_toolbox.c"
  "views/dev_backbuf.c"
  )
FILE(GLOB HEADER_FILES "*.h" "common/*.h" "common/solvers/*.h" "external/OpenCL/CL/*.h" "control/*.h" "iop/*.h" "iop/highlights/*.h" "libs/*.h" "views/*.h")


if(APPLE)
  list(APPEND SOURCE_FILES "osx/osx.mm")
  list(APPEND HEADER_FILES "osx/osx.h")
  include(CheckLanguage)
  check_language(OBJCXX)
  if(CMAKE_OBJCXX_COMPILER)
    enable_language(OBJCXX)
  else()
    set_source_files_properties(osx/osx.mm PROPERTIES LANGUAGE CXX)
  endif()
endif(APPLE)

if(WIN32)
  list(APPEND SOURCE_FILES "win/strptime.c")
  list(APPEND HEADER_FILES "win/strptime.h")
  list(APPEND SOURCE_FILES "win/statvfs.c")
  list(APPEND HEADER_FILES "win/statvfs.h")

  list(APPEND SOURCE_FILES "win/getrusage.c")
  list(APPEND HEADER_FILES "win/getrusage.h")

  list(APPEND SOURCE_FILES "win/getdelim.c")
  list(APPEND HEADER_FILES "win/getdelim.h")

  list(APPEND SOURCE_FILES "win/dtwin.c")
  list(APPEND HEADER_FILES "win/dtwin.h")

  list(APPEND SOURCE_FILES "win/filepath.c")
  list(APPEND HEADER_FILES "win/filepath.h")

  # Use mingw's sprintf instead of windows's
  ADD_DEFINITIONS(-D__USE_MINGW_ANSI_STDIO=1)

  # add it to have proper time.h functions available
  ADD_DEFINITIONS(-D_POSIX_THREAD_SAFE_FUNCTIONS)

  # avoid calling legacy ANSI win api functions
  add_definitions("-DUNICODE -D_UNICODE")

  # add icon, version, ... resources for Windows executable
  configure_file("${CMAKE_SOURCE_DIR}/data/pixmaps/dt_logo_128x128.ico" "${CMAKE_BINARY_DIR}/data/pixmaps/dt_logo_128x128.ico" COPYONLY)
  SET(CMAKE_RC_COMPILE_OBJECT "<CMAKE_RC_COMPILER> -O coff <DEFINES> -i <SOURCE> -o <OBJECT>")
  set(RESOURCE_OBJECT "${CMAKE_CURRENT_BINARY_DIR}/win/ansel.rc")
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/win/ansel.rc.in" "${CMAKE_CURRENT_BINARY_DIR}/win/ansel.rc")
  # The .rc references the manifest by bare name, so it has to sit beside the generated
  # .rc rather than beside its own source.
  configure_file("${CMAKE_CURRENT_SOURCE_DIR}/win/ansel.manifest" "${CMAKE_CURRENT_BINARY_DIR}/win/ansel.manifest" COPYONLY)
endif(WIN32)

set(SOURCES ${SOURCE_FILES} ${HEADER_FILES})

if(CMAKE_SYSTEM_PROCESSOR STREQUAL "ppc64le")
  include_directories(${CMAKE_CURRENT_SOURCE_DIR}/system/ppc64le)
endif()

include_directories(${CMAKE_CURRENT_SOURCE_DIR})
include_directories(${CMAKE_CURRENT_BINARY_DIR})
include_directories(SYSTEM ${CMAKE_CURRENT_SOURCE_DIR}/external)
include_directories(SYSTEM ${CMAKE_CURRENT_SOURCE_DIR}/external/OpenCL)

# initial compiler flags
add_definitions(-DHAVE_CONFIG_H=1)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(USE_DARKTABLE_PROFILING)
	add_definitions(-DUSE_DARKTABLE_PROFILING)
	set(SOURCES ${SOURCES} "common/profiling.c")
endif()

##
# Find all other required libraries for building
##

# For GTK3, we grab the PkgConfig definition directly.
# Don't reinvent a worse wheel.
find_package(PkgConfig)
pkg_check_modules(GTK3 REQUIRED IMPORTED_TARGET gtk+-3.0>=3.24)
pkg_check_modules(GMODULE REQUIRED IMPORTED_TARGET gmodule-2.0)
pkg_check_modules(RSVG2 REQUIRED IMPORTED_TARGET librsvg-2.0)
pkg_check_modules(JSONGLIB REQUIRED IMPORTED_TARGET json-glib-1.0)
pkg_check_modules(LIBXML2 REQUIRED IMPORTED_TARGET libxml-2.0)

# TODO: the following find_package() need to be replaced by pkg_check_modules()
# like above as soon as they will get supported by PkgConfig,
# and their cmake/modules/FindXXX.cmake modules deleted.
# We shouldn't have to maintain our own modules, it's brittle and needs to be updated sometimes.
find_package(LCMS2 REQUIRED)
find_package(JPEG REQUIRED)
find_package(PNG REQUIRED)
find_package(TIFF REQUIRED)
find_package(Sqlite3 3.24 REQUIRED)
# Exiv2 is normally the bundled submodule, already configured by external/CMakeLists.txt
# above, which defines the Exiv2::Exiv2 target itself. -DUSE_BUNDLED_EXIV2=OFF is the
# packager's switch back to whatever the distribution ships; see doc/exiv2.md for what
# that changes.
if(NOT USE_BUNDLED_EXIV2)
  find_package(Exiv2 0.27.4 REQUIRED)
endif()
find_package(Pugixml 1.2 REQUIRED)

# CMake provides a `FindCURL.cmake` module, which will set `CURL_LIBRARIES`, 
# however if cURL is built with CMake, it will generate a `CURLConfig.cmake` 
# config, which will not set `CURL_LIBRARIES`. 
# 
# MSYS2 currently build cURL with CMake, and if we do `find_package(CURL)` 
# directly, config will be used, so we need to keep compatibility。 
# 
# See <https://cmake.org/cmake/help/latest/module/FindCURL.html#curl-cmake>. 
# See <https://github.com/msys2/MINGW-packages/issues/21028>.
find_package(CURL REQUIRED)

target_include_directories(ansel_deps INTERFACE
  LCMS2::LCMS2
  PNG::PNG
  JPEG::JPEG
  TIFF::TIFF
  Sqlite3::Sqlite3
  Exiv2::Exiv2
  Pugixml::Pugixml
  CURL::libcurl
)
target_link_libraries(ansel_deps INTERFACE
  PkgConfig::GTK3
  PkgConfig::GMODULE
  PkgConfig::RSVG2
  PkgConfig::JSONGLIB
  PkgConfig::LIBXML2
  LCMS2::LCMS2
  PNG::PNG
  JPEG::JPEG
  TIFF::TIFF
  Sqlite3::Sqlite3
  Exiv2::Exiv2
  Pugixml::Pugixml
  CURL::libcurl
)

add_definitions("-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_64")
add_definitions("-DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_MIN_REQUIRED")
add_definitions("-DGDK_VERSION_MIN_REQUIRED=GDK_VERSION_3_24")
#add_definitions("-DGDK_VERSION_MAX_ALLOWED=GDK_VERSION_MIN_REQUIRED")

## Optional deps go here

option(WITH_LIBSOUP2 "Use libsoup2 instead of libsoup3" OFF)
option(WITH_LIBSOUP3 "Force libsoup3 (ignore libsoup2)" OFF)

if(WITH_LIBSOUP2)
  set(LIBSOUP_FORCE_VERSION 2 CACHE INTERNAL "")
elseif(WITH_LIBSOUP3)
  set(LIBSOUP_FORCE_VERSION 3 CACHE INTERNAL "")
endif()

# used to launch a tiny http server, which could be used by OAuth services (libsoup2/3)
find_package(LibSoup)
if(LibSoup_FOUND)
  target_link_libraries(ansel_deps INTERFACE LibSoup::LibSoup)
  add_definitions(-DHAVE_HTTP_SERVER=1 -DLIBSOUP_VERSION_MAJOR=${LIBSOUP_VERSION_MAJOR})
  list(APPEND SOURCES "common/http_server.c")
  message(STATUS "HTTP server enabled with LibSoup ${LibSoup_VERSION}")
else()
  message(STATUS "HTTP server DISABLED (no libsoup)")
endif()

if(USE_OPENEXR)
  find_package(OpenEXR CONFIG)
  if(TARGET OpenEXR::OpenEXR)
    set(OpenEXR_LIBRARIES OpenEXR::OpenEXR)
  else()
    find_package(OpenEXR)
  endif()
  if(OpenEXR_FOUND)
    target_link_libraries(ansel_deps INTERFACE OpenEXR::OpenEXR)
    add_definitions(${OpenEXR_DEFINITIONS})
    add_definitions(-DHAVE_OPENEXR=1)
    list(APPEND SOURCES "imageio/imageio_exr.cc")
    set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} exr CACHE INTERNAL "")
  endif(OpenEXR_FOUND)
endif(USE_OPENEXR)

if(USE_WEBP)
  find_package(WebP 0.3.0)
  if(WebP_FOUND)
    target_link_libraries(ansel_deps INTERFACE WebP::WebP)
    add_definitions(${WebP_DEFINITIONS})
    add_definitions(-DHAVE_WEBP=1)
    list(APPEND SOURCES "imageio/imageio_webp.c")
    set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} webp CACHE INTERNAL "")
  endif(WebP_FOUND)
endif(USE_WEBP)

if(USE_AVIF)
  find_package(libavif CONFIG)
  if(libavif_FOUND AND libavif_VERSION VERSION_GREATER_EQUAL 0.8.2 AND TARGET avif)
    target_link_libraries(ansel_deps INTERFACE avif)
    add_definitions(-DHAVE_LIBAVIF=1)
    list(APPEND SOURCES imageio/imageio_avif.c)
    set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} avif CACHE INTERNAL "")
  else()
    # Fallback path (MSYS2 / older distros)
    pkg_check_modules(AVIF REQUIRED IMPORTED_TARGET libavif)
    if(TARGET PkgConfig::AVIF)
      target_link_libraries(ansel_deps INTERFACE PkgConfig::AVIF)
      target_compile_definitions(ansel_deps INTERFACE HAVE_LIBAVIF=1)
      list(APPEND SOURCES imageio/imageio_avif.c )
      set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} avif CACHE INTERNAL "")
    endif()
  endif()
endif()

if(USE_HEIF)
  # Try modern CMake package first
  find_package(libheif CONFIG)
  if(NOT libheif_FOUND)
    find_package(libheif 1.13.0 MODULE)
  endif()
  if(libheif_FOUND AND libheif_VERSION VERSION_GREATER_EQUAL 1.13.0 AND TARGET heif)
    target_link_libraries(ansel_deps INTERFACE heif)
    add_definitions(-DHAVE_LIBHEIF=1)
    list(APPEND SOURCES imageio/imageio_heif.c )
    set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} heif heic hif CACHE INTERNAL "")
    # libheif may also support AVIF
    if(NOT libavif_FOUND)
      list(APPEND DT_SUPPORTED_EXTENSIONS avif)
      set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} CACHE INTERNAL "")
    endif()
  else()
    set(libheif_FOUND NOTFOUND)
  endif()
endif()

# ISOBMFF support in Exiv2 is REQUIRED, not optional.
#
# It is what lets Exiv2 read CR3, AVIF and HEIF, and Canon CR3 alone is among the most
# common file types in Ansel's telemetry. Some distributions -- Fedora among them -- still
# build Exiv2 with EXIV2_ENABLE_BMFF=OFF out of long-settled patent worries. An Ansel
# linked against such a build starts fine and then simply cannot open the user's raws, and
# nobody reading that screen concludes their distribution disabled a flag in a metadata
# library: they file a bug against Ansel. So this is a configure-time error rather than a
# silently degraded build.
#
# Exiv2 records the answer as the EXV_ENABLE_BMFF symbol in its generated exv_conf.h.
if(USE_BUNDLED_EXIV2)
  set(_exv_conf_h "${Exiv2_EXV_CONF_H}")
else()
  set(_exv_conf_h "${Exiv2_INCLUDE_DIRS}/exiv2/exv_conf.h")
endif()

# check_symbol_exists() caches its answer, and the header it answers about changes when
# USE_BUNDLED_EXIV2 is flipped in an existing build directory. A cached "yes" from the
# bundled build would then vouch for a system Exiv2 that has no BMFF at all -- exactly the
# silent-wrongness this check exists to prevent. One tiny compile per configure is cheaper
# than that.
unset(HAVE_EXV_ENABLE_BMFF CACHE)
check_symbol_exists(EXV_ENABLE_BMFF "${_exv_conf_h}" HAVE_EXV_ENABLE_BMFF)

if(NOT HAVE_EXV_ENABLE_BMFF)
  if(USE_BUNDLED_EXIV2)
    # We asked for EXIV2_ENABLE_BMFF ourselves a few directories up, so a miss here means
    # the bundled build itself is wrong, not that somebody chose badly.
    message(FATAL_ERROR
      "Bundled Exiv2 was configured with EXIV2_ENABLE_BMFF=ON but ${_exv_conf_h} does not define EXV_ENABLE_BMFF. The bundled build is misconfigured.")
  else()
    message(FATAL_ERROR
      "The system Exiv2 (${Exiv2_VERSION}) was built without ISOBMFF support, so it cannot read CR3, AVIF or HEIF.\n"
      "Ansel requires it. Either rebuild Exiv2 with -DEXIV2_ENABLE_BMFF=ON, or -- far easier -- configure Ansel with -DUSE_BUNDLED_EXIV2=ON (the default) and let it build its own.\n"
      "See doc/exiv2.md.")
  endif()
endif()

set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} cr3 CACHE INTERNAL "")
message(STATUS "Found Exiv2 ${Exiv2_VERSION} with ISOBMFF support (CR3, AVIF, HEIF)")

unset(_exv_conf_h)

if(USE_OPENJPEG)
  find_package(OpenJPEG)
  if(OpenJPEG_FOUND)
    target_link_libraries(ansel_deps INTERFACE OpenJPEG::OpenJPEG)
    add_definitions(-DHAVE_OPENJPEG=1)
    list(APPEND SOURCES "imageio/imageio_j2k.c")
    set(DT_SUPPORTED_EXTENSIONS ${DT_SUPPORTED_EXTENSIONS} j2c j2k jp2 jpc CACHE INTERNAL "")
  endif(OpenJPEG_FOUND)
endif(USE_OPENJPEG)

find_package(IsoCodes 3.66)
if(IsoCodes_FOUND)
  add_definitions(-DHAVE_ISO_CODES=1)
else(IsoCodes_FOUND)
  message(STATUS "no suitable iso-codes, there will be no language names in the preferences")
endif(IsoCodes_FOUND)

if(USE_MAC_INTEGRATION)
  find_package(MacIntegration)
  if(TARGET MacIntegration::MacIntegration)
    target_link_libraries(ansel_deps INTERFACE MacIntegration::MacIntegration)
    add_definitions("-DMAC_INTEGRATION")
  elseif(MacIntegration_FOUND)
    # Fallback for legacy FindMacIntegration.cmake
    target_include_directories(ansel_deps INTERFACE ${MacIntegration_INCLUDE_DIRS})
    target_link_libraries(ansel_deps INTERFACE ${MacIntegration_LIBRARIES})
    add_definitions("-DMAC_INTEGRATION")
  endif()
endif()


if(USE_ICU)
  find_package(ICU REQUIRED COMPONENTS uc i18n data)

  if(TARGET ICU::uc)
    target_link_libraries(ansel_deps INTERFACE ICU::uc ICU::i18n ICU::data)
    add_definitions(-DHAVE_ICU=1 -DSQLITE_CORE -DSQLITE_ENABLE_ICU)
    list(APPEND SOURCES database/sqliteicu.c)
  endif()
endif()

if(USE_CMARK)
  find_package(CMark)
  if(CMark_FOUND)
    if(TARGET CMark::CMark)
      target_include_directories(ansel_deps INTERFACE CMark::CMark)
      target_link_libraries(ansel_deps INTERFACE CMark::CMark)
    elseif(TARGET cmark::cmark)
      target_include_directories(ansel_deps INTERFACE cmark::cmark)
      target_link_libraries(ansel_deps INTERFACE cmark::cmark)
    else()
      target_include_directories(ansel_deps INTERFACE ${CMark_INCLUDE_DIRS})
      target_link_libraries(ansel_deps INTERFACE ${CMark_LIBRARIES})
    endif()
    add_definitions(-DHAVE_CMARK=1)
  else()
    message(WARNING "cmark not found. Disabling USE_CMARK.")
    set(USE_CMARK OFF CACHE BOOL "" FORCE)
  endif()
endif()

if(USE_OPENCL)
  add_definitions(-DHAVE_OPENCL=1)
endif(USE_OPENCL)

if(WIN32)
  # Linker flags (apply to final executable/shared targets, not globally)
  target_link_options(ansel_deps INTERFACE
    -Wl,--enable-runtime-pseudo-reloc
    -Wl,--no-undefined
    -Wl,-O1
    -Wl,--as-needed
    -Wl,--sort-common
    -municode
  )

  # Libraries (proper modern form)
  target_link_libraries(ansel_deps INTERFACE
    psapi      # GetProcessMemoryInfo()
    exchndl    # exception handling / backtrace
    dbghelp    # Sym*: locally symbolicated crash backtrace for Sentry
  )
endif()

#
# Generate config.h
#
string(REPLACE ";" "\", \"" DT_SUPPORTED_EXTENSIONS_STRING "${DT_SUPPORTED_EXTENSIONS}")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/config.cmake.h" "${CMAKE_CURRENT_BINARY_DIR}/config.h" @ONLY)

#
# Build external deps
#

# Actual defination of the target is in `external/CMakeLists.txt`.
target_include_directories(whereami PUBLIC external/whereami)

add_library(lib_ansel_imageio_rawspeed STATIC imageio/imageio_rawspeed.cc)
target_link_libraries(lib_ansel_imageio_rawspeed PRIVATE rawspeed)
target_link_libraries(lib_ansel_imageio_rawspeed PUBLIC ansel_deps)

# Don't do too much, if `USE_BUNDLED_LIBRAW=OFF` but `libraw_FOUND=NOTFOUND`,
# it's considered as packager's mistake. Instead of using bundled LibRaw as
# fallback, just build without LibRaw support in that case so the mistake could
# be easily found.
if(USE_LIBRAW)
  add_library(ansel_libraw INTERFACE)
  if(USE_BUNDLED_LIBRAW)
    target_link_libraries(ansel_libraw INTERFACE libraw::libraw)
    set(LIBRAW_PATH "${CMAKE_CURRENT_SOURCE_DIR}/external/LibRaw" CACHE STRING "Relative path to libraw directory (default=CMAKE_CURRENT_SOURCE_DIR)")
    if(NOT USE_OPENMP)
      set(ENABLE_OPENMP OFF CACHE BOOL "")
    endif()
    add_subdirectory(external/LibRaw-cmake)

    set(libraw_FOUND TRUE)
  else()
    find_package(libraw)

    if(libraw_FOUND)
      if(TARGET libraw::libraw)
        target_link_libraries(ansel_libraw INTERFACE libraw::libraw)
      elseif(TARGET LibRaw::LibRaw)
        target_link_libraries(ansel_libraw INTERFACE LibRaw::LibRaw)
      else()
        # fallback to raw variables (FindLibRaw legacy)
        target_link_libraries(ansel_libraw INTERFACE ${libraw_LIBRARIES})
        target_include_directories(ansel_libraw INTERFACE ${libraw_INCLUDE_DIRS})
      endif()
    endif()
  endif()

  if(libraw_FOUND)
    add_library(lib_ansel_imageio_libraw STATIC imageio/imageio_libraw.c)
    target_link_libraries(lib_ansel_imageio_libraw PRIVATE ansel_libraw)
    target_link_libraries(lib_ansel_imageio_libraw PUBLIC ansel_deps)
    add_definitions(-DHAVE_LIBRAW=1)
  else()
    message(STATUS "No LibRaw library was found. Canon CR3 support will be disabled.")
  endif()
else()
  message(STATUS "LibRaw support is disabled. Canon CR3 will not be supported.")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang" OR CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  # do not error out on "loop not vectorized" clang OpenMP warnings
  add_definitions("-Wno-error=pass-failed")
endif()

# osm gps map library
if(USE_MAP)
  find_package(OSMGpsMap)
  if(OSMGpsMap_FOUND)
    target_link_libraries(ansel_deps INTERFACE OSMGpsMap::OSMGpsMap)
    message(STATUS "Map mode: enabled")
    add_definitions(-DHAVE_MAP=1)
    if(NOT OSMGpsMap_VERSION VERSION_LESS 1.1.0)
      add_definitions(-DHAVE_OSMGPSMAP_110_OR_NEWER=1)
    endif()
    if(OSMGpsMap_VERSION VERSION_GREATER 1.1.0)
      add_definitions(-DHAVE_OSMGPSMAP_NEWER_THAN_110=1)
    endif()
    add_definitions(${OSMGpsMap_DEFINITIONS})
  else(OSMGpsMap_FOUND)
    set(USE_MAP OFF)
    message(STATUS "Map mode: disabled, please install libosmgpsmap")
  endif(OSMGpsMap_FOUND)
else(USE_MAP)
  message(STATUS "Map mode: disabled")
endif(USE_MAP)

# libcolord-gtk:
if(USE_COLORD)
  find_package(Colord)
  if(Colord_FOUND)
    find_package(ColordGTK)
    if(ColordGTK_FOUND)
      target_link_libraries(ansel_deps INTERFACE Colord::Colord ColordGTK::ColordGTK)

      # We might make use of colord directly so link against it explicitly. just in case. move up if it is used without colord-gtk, too.
      add_definitions(${ColordGTK_DEFINITIONS})
      add_definitions("-DUSE_COLORDGTK")
    else(ColordGTK_FOUND)
      message(STATUS "No libcolord-gtk found, this build will lack the ability to get the screen profile from colord")
      set(USE_COLORD OFF)
    endif(ColordGTK_FOUND)
  else(Colord_FOUND)
    message(STATUS "No libcolord found, this build will lack the ability to get the screen profile from colord")
    set(USE_COLORD OFF)
  endif(Colord_FOUND)
endif(USE_COLORD)

# Colour management with a Wayland compositor (wp_color_management_v1): gui/wayland_color.c.
#
# The protocol description is vendored, so nothing here depends on which wayland-protocols the
# system has. What is needed from it: libwayland-client, wayland-scanner to turn the description
# into C, and a GTK built with its Wayland backend. Whether a compositor that speaks the
# protocol is there is found out at run time.
if(WIN32 OR APPLE)
  # no Wayland there, and nothing to report about its absence
  set(USE_WAYLAND_COLOR OFF)
endif()

if(USE_WAYLAND_COLOR)
  pkg_check_modules(WaylandClient IMPORTED_TARGET wayland-client)
  pkg_check_modules(GdkWayland gdk-wayland-3.0)
  find_program(WAYLAND_SCANNER wayland-scanner)
  if(WaylandClient_FOUND AND GdkWayland_FOUND AND WAYLAND_SCANNER)
    set(WAYLAND_COLOR_XML ${CMAKE_CURRENT_SOURCE_DIR}/external/wayland-protocols/color-management-v1.xml)
    set(WAYLAND_COLOR_HEADER ${CMAKE_CURRENT_BINARY_DIR}/color-management-v1-client-protocol.h)
    set(WAYLAND_COLOR_CODE ${CMAKE_CURRENT_BINARY_DIR}/color-management-v1-protocol.c)

    add_custom_command(
      OUTPUT ${WAYLAND_COLOR_HEADER}
      COMMAND ${WAYLAND_SCANNER} client-header ${WAYLAND_COLOR_XML} ${WAYLAND_COLOR_HEADER}
      DEPENDS ${WAYLAND_COLOR_XML}
      COMMENT "Generating the Wayland colour management protocol header"
      VERBATIM
    )
    # private-code: the interface tables stay out of libansel's exported symbols
    add_custom_command(
      OUTPUT ${WAYLAND_COLOR_CODE}
      COMMAND ${WAYLAND_SCANNER} private-code ${WAYLAND_COLOR_XML} ${WAYLAND_COLOR_CODE}
      DEPENDS ${WAYLAND_COLOR_XML}
      COMMENT "Generating the Wayland colour management protocol code"
      VERBATIM
    )

    # Listing the header among the sources is what makes it exist before anything is compiled.
    list(APPEND SOURCES "gui/wayland_color.c" ${WAYLAND_COLOR_CODE} ${WAYLAND_COLOR_HEADER})

    # A target in another directory cannot name these two files as its own sources' rule: it
    # hangs on this target instead, as with generate_version (ansel-cmstest does).
    add_custom_target(generate_wayland_color_protocol DEPENDS ${WAYLAND_COLOR_HEADER} ${WAYLAND_COLOR_CODE})

    # libgdk-3 links libwayland-client too, but a library that calls wl_* itself has to say so.
    target_link_libraries(ansel_deps INTERFACE PkgConfig::WaylandClient)
    add_definitions("-DHAVE_WAYLAND_COLOR")
    message(STATUS "Wayland colour management: enabled")
  else()
    message(STATUS "No wayland-client, wayland-scanner or GTK Wayland backend found, this build will lack colour management with Wayland compositors")
    set(USE_WAYLAND_COLOR OFF)
  endif()
elseif(NOT WIN32 AND NOT APPLE)
  message(STATUS "Wayland colour management: disabled")
endif()

if(BUILD_PRINT)
  find_package(Cups)
  if(CUPS_FOUND)
    target_link_libraries(ansel_deps INTERFACE Cups::Cups)
    FILE(GLOB SOURCE_FILES_PRINT
      "common/cups_print.h"
      "common/cups_print.c"
      "colorprofiles/printprof.c"
      "common/printing.h"
      "common/printing.c"
      )
    set(SOURCES ${SOURCES} ${SOURCE_FILES_PRINT})
    add_definitions(-DHAVE_PRINT=1)
    message(STATUS "Print mode: enabled")
  else(CUPS_FOUND)
    set(BUILD_PRINT OFF)
    message(STATUS "Print mode: disabled, please install CUPS dev package")
  endif(CUPS_FOUND)
else(BUILD_PRINT)
  message(STATUS "Print mode: disabled")
endif(BUILD_PRINT)

if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  if(HAVE_EXECINFO_H)
    add_definitions("-DDT_HAVE_SIGNAL_TRACE")
    message(STATUS "Signal debug: print-trace possible")
  endif(HAVE_EXECINFO_H)
endif(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")

#
# set development flags for our code
#
if(DT_CMAKE_INCLUDE_WHAT_YOU_USE)
  set(CMAKE_C_INCLUDE_WHAT_YOU_USE ${DT_CMAKE_INCLUDE_WHAT_YOU_USE})
  set(CMAKE_CXX_INCLUDE_WHAT_YOU_USE ${DT_CMAKE_INCLUDE_WHAT_YOU_USE})
endif()

#
# Setup generation of preference dialog files..
#
if(NOT ${Xsltproc_BIN} STREQUAL "Xsltproc_BIN-NOTFOUND")
  add_custom_command(
    DEPENDS ${CMAKE_SOURCE_DIR}/tools/generate_prefs.xsl ${CMAKE_SOURCE_DIR}/data/anselconfig.dtd ${CMAKE_BINARY_DIR}/data/anselconfig.xml
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/preferences_gen.h
    COMMAND ${Xsltproc_BIN} --nonet --stringparam HAVE_OPENCL ${HAVE_OPENCL} ${CMAKE_SOURCE_DIR}/tools/generate_prefs.xsl ${CMAKE_BINARY_DIR}/data/anselconfig.xml > ${CMAKE_CURRENT_BINARY_DIR}/preferences_gen.h
    COMMENT "Generating preferences"
  )
  add_custom_command(
    DEPENDS ${CMAKE_SOURCE_DIR}/tools/generate_anselrc_conf.xsl ${CMAKE_SOURCE_DIR}/data/anselconfig.dtd ${CMAKE_BINARY_DIR}/data/anselconfig.xml
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/conf_gen.h
    COMMAND ${Xsltproc_BIN} --nonet --stringparam HAVE_OPENCL ${HAVE_OPENCL} ${CMAKE_SOURCE_DIR}/tools/generate_anselrc_conf.xsl ${CMAKE_BINARY_DIR}/data/anselconfig.xml > ${CMAKE_CURRENT_BINARY_DIR}/conf_gen.h
    COMMENT "Generating configuration min/max/default/type"
  )
else(NOT ${Xsltproc_BIN} STREQUAL "Xsltproc_BIN-NOTFOUND")
  if(NOT ${Saxon_BIN} STREQUAL "Saxon_BIN-NOTFOUND")
    add_custom_command(
      DEPENDS ${CMAKE_SOURCE_DIR}/tools/generate_prefs.xsl ${CMAKE_SOURCE_DIR}/data/anselconfig.dtd ${CMAKE_BINARY_DIR}/data/anselconfig.xml
      OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/preferences_gen.h
      COMMAND ${Saxon_BIN} ${CMAKE_BINARY_DIR}/data/anselconfig.xml ${CMAKE_SOURCE_DIR}/tools/generate_prefs.xsl HAVE_OPENCL=${HAVE_OPENCL} > ${CMAKE_CURRENT_BINARY_DIR}/preferences_gen.h
      COMMENT "Generating preferences"
    )
    add_custom_command(
      DEPENDS ${CMAKE_SOURCE_DIR}/tools/generate_anselrc_conf.xsl ${CMAKE_SOURCE_DIR}/data/anselconfig.dtd ${CMAKE_BINARY_DIR}/data/anselconfig.xml
      OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/conf_gen.h
      COMMAND ${Saxon_BIN} ${CMAKE_BINARY_DIR}/data/anselconfig.xml ${CMAKE_SOURCE_DIR}/tools/generate_anselrc_conf.xsl HAVE_OPENCL=${HAVE_OPENCL} > ${CMAKE_CURRENT_BINARY_DIR}/conf_gen.h
      COMMENT "Generating configuration min/max/default/type"
    )
  else(NOT ${Saxon_BIN} STREQUAL "Saxon_BIN-NOTFOUND")
    message(FATAL_ERROR "Don't know how to generate preferences")
  endif(NOT ${Saxon_BIN} STREQUAL "Saxon_BIN-NOTFOUND")
endif(NOT ${Xsltproc_BIN} STREQUAL "Xsltproc_BIN-NOTFOUND")

add_custom_target(
  generate_preferences ALL
  DEPENDS ${CMAKE_SOURCE_DIR}/tools/generate_prefs.xsl ${CMAKE_SOURCE_DIR}/data/anselconfig.dtd ${CMAKE_BINARY_DIR}/data/anselconfig.xml ${CMAKE_CURRENT_BINARY_DIR}/preferences_gen.h
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
)
add_custom_target(
  generate_conf ALL
  DEPENDS ${CMAKE_SOURCE_DIR}/tools/generate_anselrc_conf.xsl ${CMAKE_SOURCE_DIR}/data/anselconfig.dtd ${CMAKE_BINARY_DIR}/data/anselconfig.xml ${CMAKE_CURRENT_BINARY_DIR}/conf_gen.h
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
)
if(USE_XMLLINT)
  add_dependencies(generate_preferences validate_anselconfig_xml generate_conf)
endif(USE_XMLLINT)

#
# build libansel
#
add_library(lib_ansel SHARED ${CMAKE_CURRENT_BINARY_DIR}/preferences_gen.h ${CMAKE_CURRENT_BINARY_DIR}/version_gen.c ${SOURCES})

# cmake implicitly sets GENERATED on the source file in the directory of the custom command
# since this isn't the same directory we do have to manually set it
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/version_gen.c PROPERTIES GENERATED TRUE)

add_dependencies(lib_ansel generate_conf)
add_dependencies(lib_ansel generate_version)
add_dependencies(lib_ansel generate_preferences)
add_dependencies(lib_ansel generate_authors_h)
if(USE_WAYLAND_COLOR)
  add_dependencies(lib_ansel generate_wayland_color_protocol)
endif()

if(APPLE)
  set_target_properties(lib_ansel PROPERTIES MACOSX_RPATH TRUE)
endif()

set_target_properties(lib_ansel PROPERTIES OUTPUT_NAME ansel)
set_target_properties(lib_ansel PROPERTIES LINKER_LANGUAGE C)
# The line above means the C driver links this target even though several IOP modules
# and rawspeed compile as C++: they reach lib_ansel only via $<TARGET_OBJECTS:...> from
# other targets, which are anonymous .obj files CMake never inspects for language, so
# its usual "this target also needs the C++ runtime" auto-detection (the thing that
# would normally add it despite LINKER_LANGUAGE C) never triggers here. This is
# normally harmless: the C++ template instantiations these object files need already
# exist as weak/COMDAT symbols compiled directly into rawspeed's and lib_ansel's own
# objects, satisfying the link without ever touching the real C++ runtime lib -- until
# ASan is involved (checked: a plain Clang build of this exact tree links fine without
# any of the below; enabling it there instead produces DUPLICATE symbol errors against
# libstdc++.dll.a, because the weak instantiations really were already enough).
#
# ANSEL_WIN32_CLANG (not a bare CXX_COMPILER_ID check): this is specifically about a
# Windows DLL link enforcing every symbol at link time where ELF/Mach-O's lenient
# shared-library resolution has never needed it (see the comment above), and
# "MATCHES Clang" alone would also catch AppleClang on macOS, where forcing
# -stdlib=libstdc++ below would break the build outright -- libstdc++ isn't shipped
# there at all, only libc++.
if(ANSEL_WIN32_CLANG AND CMAKE_CXX_FLAGS MATCHES "fsanitize=address")
  # The library name alone is not enough: the C driver doing this link has no reason
  # to search wherever the CXX compiler's own runtime lib actually lives (that search
  # path is normally supplied by the CXX driver itself), so the directory has to come
  # along with it explicitly too, or -lstdc++ resolves to nothing found.
  target_link_libraries(lib_ansel PRIVATE ${CMAKE_CXX_IMPLICIT_LINK_LIBRARIES})
  target_link_directories(lib_ansel PRIVATE ${CMAKE_CXX_IMPLICIT_LINK_DIRECTORIES})
  # Even with the library and its directory both present, the plain C driver still
  # fails to resolve any libstdc++ symbol from an otherwise perfectly valid link line
  # (checked: undefined-symbol errors for basic std::ostream/std::string members that
  # do exist in libstdc++.dll.a at the given path) -- until it is also told
  # -stdlib=libstdc++ itself. Clang's C driver still consults -stdlib= for how it sets
  # up the C++ exception/unwind personality it links against, independent of the
  # language it thinks *this* invocation's own sources are in.
  target_link_options(lib_ansel PRIVATE -stdlib=libstdc++)
endif()

#
# Link external libs
#
target_link_libraries(lib_ansel PUBLIC ansel_deps)
# The widget toolkit is its own target (src/widgets/CMakeLists.txt). Linked whole, because GTK
# widget types register themselves through GObject and the linker would otherwise drop objects
# nothing references by name.
#
# The spelling is NOT portable: --whole-archive is GNU ld, and Apple's ld64 rejects it
# outright ("clang: error: linker command failed"), which is why this broke macOS alone while
# Linux and Windows linked fine. ld64 spells it -force_load and takes the archive path.
if(APPLE)
  target_link_libraries(lib_ansel PRIVATE -Wl,-force_load,$<TARGET_FILE:ansel_widgets> ansel_widgets)
else()
  target_link_libraries(lib_ansel PRIVATE -Wl,--whole-archive ansel_widgets -Wl,--no-whole-archive)
endif()
target_link_libraries(lib_ansel PRIVATE lib_ansel_imageio_rawspeed)
target_link_libraries(lib_ansel PRIVATE lib_ansel_imageio_libraw)
target_link_libraries(lib_ansel PRIVATE whereami)
# PUBLIC, because common/image.h embeds ls_vendor_data_t by value: every consumer of
# lib_ansel's headers needs LensSerious's include directory too, and the interface says
# so instead of each target rediscovering it.
target_link_libraries(lib_ansel PUBLIC lensserious)
# The vendor decoders (GPL, separate target -- see LensSerious's CMakeLists). image.h
# only needs the header, which the include dir above supplies; the symbols are used by
# metadata/exif.cc and iop/lens.c, both of which land in lib_ansel or link it.
target_link_libraries(lib_ansel PUBLIC lensserious_vendor)
# ... and the calibration reader. iop/lens.c resolves a lens through it, so the symbols
# have to be in lib_ansel: the plugin links the headers only (src/iop/CMakeLists.txt).
if(TARGET lensserious_db)
  target_link_libraries(lib_ansel PRIVATE lensserious_db)
endif()

if(USE_SENTRY)
  target_link_libraries(lib_ansel PRIVATE sentry)
  target_compile_definitions(lib_ansel PRIVATE HAVE_SENTRY=1 SENTRY_DSN="${SENTRY_DSN}")
endif()

if(USE_TELEMETRY)
  # json-glib and libcurl are already part of ansel_deps (linked above).
  target_compile_definitions(lib_ansel PRIVATE
    HAVE_TELEMETRY=1 POSTHOG_HOST="${POSTHOG_HOST}")
endif()

if(WIN32 AND CMAKE_C_COMPILER_ID STREQUAL "Clang")
  # Work around a Windows loader failure (0xC000007B) seen with clang debug PE images.
  # Stripping debug sections from libansel.dll keeps runtime behavior intact.
  add_custom_command(
    TARGET lib_ansel POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} --only-keep-debug $<TARGET_FILE:lib_ansel> $<TARGET_FILE:lib_ansel>.dbg
    COMMAND ${CMAKE_OBJCOPY} --strip-debug $<TARGET_FILE:lib_ansel>
    COMMAND ${CMAKE_OBJCOPY} --add-gnu-debuglink=$<TARGET_FILE_NAME:lib_ansel>.dbg $<TARGET_FILE:lib_ansel>
    VERBATIM
  )
endif()

if(OpenMP_C_FOUND)
  target_link_libraries(lib_ansel PUBLIC OpenMP::OpenMP_C)
endif()

if(OpenMP_CXX_FOUND)
  target_link_libraries(lib_ansel PUBLIC OpenMP::OpenMP_CXX)
endif()

if(LIBS)
  message(FATAL_ERROR "LIBS is deprecated and must not be used: ${LIBS}")
endif()
if(STATIC_LIBS)
  message(FATAL_ERROR "STATIC_LIBS is deprecated and must not be used: ${STATIC_LIBS}")
endif()

#get_target_property(_ansel_deps_libs ansel_deps INTERFACE_LINK_LIBRARIES)
#if(_ansel_deps_libs)
#  list(REMOVE_DUPLICATES _ansel_deps_libs)
#  set_property(TARGET ansel_deps PROPERTY INTERFACE_LINK_LIBRARIES "${_ansel_deps_libs}")
#endif()

message(STATUS "Ansel deps:" ${_ansel_deps_libs})

#
# Install libansel
#
if(WIN32)
  # Windows needs its DLLs in the same directory as the executable to find them.
  install(TARGETS lib_ansel RUNTIME DESTINATION bin COMPONENT DTApplication)
  if(CMAKE_C_COMPILER_ID STREQUAL "Clang")
    install(FILES $<TARGET_FILE:lib_ansel>.dbg DESTINATION bin COMPONENT DTDebugSymbols)
  endif()
else()
  install(TARGETS lib_ansel DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()

# Compile views modules
add_subdirectory(views)

# Compile lighttable modules
add_subdirectory(libs)

# Compile darkroom modules
add_subdirectory(iop)

# Compile export modules
add_subdirectory(imageio)

if(HAVE_OPENCL)
  # have a small test program, to be run as root on some systems to enable the driver to run cl stuff
  add_subdirectory(apps/ansel-cltest)
  # three-way parity of the .anselnn executor: torch fixture vs CPU vs OpenCL. The GPU half
  # needs a compiled program number, so unlike tests/nn_model_test.c it cannot be built
  # standalone and has to link lib_ansel.
  add_subdirectory(apps/ansel-nn-parity)
endif(HAVE_OPENCL)

# have a command line interface
add_subdirectory(apps/ansel-cli)

# have a command line utility to generate all the thumbnails
add_subdirectory(apps/ansel-generate-cache)

# have a command line utility to rebuild lenses.db from THIS machine's lensfun profiles --
# the ones a package build could not have seen, because they only exist on the user's own
# machine. Needs liblensfun, so it exists only where LensSerious found it.
if(TARGET lensserious_import)
  add_subdirectory(apps/ansel-lens-db-update)
endif()

# have a small test program that verifies your color management setup
if(BUILD_CMSTEST)
  add_subdirectory(apps/ansel-cmstest)
endif(BUILD_CMSTEST)

add_library(help_menu "gui/actions/help.c")
add_dependencies(help_menu generate_authors_h)
target_include_directories(help_menu PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(help_menu PRIVATE ansel_deps)

#
# build ansel executable
#
add_executable(ansel ${SUBSYSTEM_MACOSX} ${SUBSYSTEM_WIN32} apps/ansel/main.c ${RESOURCE_OBJECT})
set_target_properties(ansel PROPERTIES LINKER_LANGUAGE C)
target_link_libraries(ansel PRIVATE lib_ansel)

if(APPLE)
  set_target_properties(lib_ansel PROPERTIES LINK_FLAGS "-framework Carbon -framework AppKit")
endif(APPLE)

if(WIN32)
  # GUI subsystem, so Windows never gives ansel.exe a console.
  #
  # It used to be linked as a console binary, which meant launching it from the Start menu
  # popped a console window that main.c then destroyed with FreeConsole() a few lines into
  # startup. That is a visible flash for every user, and "allocate a console, hide it
  # immediately, redirect output to a file under %LOCALAPPDATA%" is also a textbook
  # heuristic signature -- Defender has started acting on it.
  #
  # The output still reaches the caller when there is a caller: a GUI-subsystem process
  # launched from cmd or PowerShell inherits their console and their standard handles, so
  # `ansel.exe -d common' from a terminal still prints, and `ansel.exe > log.txt' still
  # redirects (main.c checks GetFileType and leaves those alone). Started from Explorer,
  # there are no handles to inherit and main.c writes to its log file, as before.
  #
  # -municode still selects the wide CRT startup here, and mingw-w64's crt2u.o calls
  # wmain() for the GUI subsystem exactly as it does for the console one -- verified on the
  # linked binary, whose startup calls wmain directly. So win/main_wrapper.h's UTF-8 argv
  # wrapper stays the entry point; this is NOT the MSVC world, where GUI means wWinMain.
  #
  # ansel-cli and the other tools are untouched and stay console binaries: this property is
  # set on the `ansel' target alone.
  set_target_properties(ansel PROPERTIES LINK_FLAGS "-mwindows")
  # _detach_debuginfo(ansel bin)
  # _detach_debuginfo(lib_ansel bin)
else()
  set_target_properties(ansel
                        PROPERTIES
                        INSTALL_RPATH "${RPATH_ORIGIN}/${REL_BIN_TO_LIBDIR}")
endif()

install(TARGETS ansel DESTINATION ${CMAKE_INSTALL_BINDIR} COMPONENT DTApplication)

InstallDependencyFiles()

# Tell CPack about the components and group the data components together (CPACK_COMPONENT_${COMPONENT_NAME_ALL_CAPS}_GROUP).
set(CPACK_COMPONENTS_ALL DTApplication DTDebugSymbols DTDocuments)
