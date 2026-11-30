# Image decode for chapter pages and the PNG viewer: ImageDimsProbe, ImageDecoderFactory and
# the PNG/JPEG/GIF framebuffer converters (scaling, dithering, DirectPixelWriter, PixelCache) on
# PngDecoder (lib/PngToBmpConverter, over miniz's tinfl) and the JPEG/GIF decoder libraries at the
# firmware's pins, with scripts/{jpegdec,animatedgif}_patches applied (declared in
# test/CMakeLists.txt).
include(FetchContent)
FetchContent_MakeAvailable(jpegdec animatedgif)

lector_add_fuzzer(image
  fuzz_image.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/GifToFramebufferConverter.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageDecoderFactory.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageDimsProbe.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/ImageToFramebufferDecoder.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/JpegToFramebufferConverter.cpp
  ${REPO_ROOT}/lib/Epub/Epub/converters/PngToFramebufferConverter.cpp
  ${REPO_ROOT}/lib/FsHelpers/FsHelpers.cpp
  ${REPO_ROOT}/lib/Utf8/Utf8.cpp
  ${REPO_ROOT}/lib/PngToBmpConverter/PngDecoder.cpp
  ${REPO_ROOT}/lib/miniz/src/InflateStream.cpp
  ${REPO_ROOT}/lib/miniz/src/miniz_impl.c
  ${REPO_ROOT}/lib/Memory/BuildScratch.cpp
  ${jpegdec_SOURCE_DIR}/src/JPEGDEC.cpp
  ${animatedgif_SOURCE_DIR}/src/AnimatedGIF.cpp
)

target_include_directories(fuzz_image BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/stubs
  ${CMAKE_CURRENT_SOURCE_DIR}/../common
  ${REPO_ROOT}/lib/Epub
  ${REPO_ROOT}/lib/Epub/Epub
  ${REPO_ROOT}/lib/FsHelpers
  ${REPO_ROOT}/lib/GifSupport
  ${REPO_ROOT}/lib/Utf8
  ${REPO_ROOT}/lib/GfxRenderer
  ${REPO_ROOT}/lib/PngToBmpConverter
  ${REPO_ROOT}/lib/miniz/src
  ${jpegdec_SOURCE_DIR}/src
  ${animatedgif_SOURCE_DIR}/src
)

# The device's decoder build: JPEGDEC's plain C paths (the C3 has no SIMD), the 32-bit register
# width of both JPEGDEC and AnimatedGIF (the latter with ALLOWS_UNALIGNED, as esp32-hal.h sets on
# the device) and the firmware's MAX_WIDTH.
target_compile_definitions(fuzz_image PRIVATE __LINUX__ NO_SIMD
  LECTOR_DEVICE_REGISTER_WIDTH ALLOWS_UNALIGNED MAX_WIDTH=3072)
target_compile_options(fuzz_image PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)

# JPEGDEC's IDCT and DC scaling multiply coefficients by quantizers in int; a hostile
# file overflows them, which wraps on the device to wrong pixels and touches no memory.
set_source_files_properties(${jpegdec_SOURCE_DIR}/src/JPEGDEC.cpp
  TARGET_DIRECTORY fuzz_image PROPERTIES COMPILE_OPTIONS "-fno-sanitize=alignment;-fno-sanitize=signed-integer-overflow")
# AnimatedGIF copies and reads words at byte offsets on purpose (ALLOWS_UNALIGNED), as above.
set_source_files_properties(${animatedgif_SOURCE_DIR}/src/AnimatedGIF.cpp
  TARGET_DIRECTORY fuzz_image PROPERTIES COMPILE_OPTIONS -fno-sanitize=alignment)
