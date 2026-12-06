include_guard(GLOBAL)

include(FetchContent)

set(SXC_SLANG_VERSION "2026.23.1")
set(SXC_SLANG_RELEASE_URL "https://github.com/shader-slang/slang/releases/download/v${SXC_SLANG_VERSION}")

if(WIN32)
    set(SXC_SLANG_ARCHIVE "slang-${SXC_SLANG_VERSION}-windows-x86_64.zip")
    set(SXC_SLANG_SHA256 "88957ecbd51e0c45f6eab1c884138dc8a8f77a7f6b8963c9f01931a12e2eca43")
elseif(APPLE AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    set(SXC_SLANG_ARCHIVE "slang-${SXC_SLANG_VERSION}-macos-aarch64.tar.gz")
    set(SXC_SLANG_SHA256 "34b09a55e2c3b1417e11846a259638f178b725c74613b04e863c095016fb21c6")
elseif(APPLE)
    set(SXC_SLANG_ARCHIVE "slang-${SXC_SLANG_VERSION}-macos-x86_64.tar.gz")
    set(SXC_SLANG_SHA256 "7133f615559b3ce894fbb38602c73754ab56dd219afad394d3196ff9f82115b5")
elseif(UNIX AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    set(SXC_SLANG_ARCHIVE "slang-${SXC_SLANG_VERSION}-linux-aarch64-glibc-2.28.tar.gz")
    set(SXC_SLANG_SHA256 "49fe1da81ff0b18050644c0cf353150ed5cdd7403c047a22b59f3f54b950a547")
elseif(UNIX)
    set(SXC_SLANG_ARCHIVE "slang-${SXC_SLANG_VERSION}-linux-x86_64-glibc-2.28.tar.gz")
    set(SXC_SLANG_SHA256 "1027518f8cb6930142f5dd6323bb22151c6cf0faa24dd0cd83c80f3ee8522f42")
else()
    message(FATAL_ERROR "No prebuilt Slang package is configured for this platform")
endif()

FetchContent_Declare(sxc_slang
    URL "${SXC_SLANG_RELEASE_URL}/${SXC_SLANG_ARCHIVE}"
    URL_HASH "SHA256=${SXC_SLANG_SHA256}"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR sxc-prebuilt-package
)
FetchContent_MakeAvailable(sxc_slang)

find_file(SXC_SLANG_CONFIG slangConfig.cmake
    PATHS "${sxc_slang_SOURCE_DIR}"
    PATH_SUFFIXES cmake lib/cmake/slang lib64/cmake/slang
    NO_DEFAULT_PATH
    NO_CACHE
)
cmake_path(GET SXC_SLANG_CONFIG PARENT_PATH slang_DIR)
find_package(slang CONFIG REQUIRED)

if(WIN32)
    FetchContent_Declare(sxc_dxc
        URL "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.10.2611/dxc_2026_11_26.zip"
        URL_HASH "SHA256=c3a3a2ae487b80907671eb2b141749a875fe316f50de228d1bf20eb96374f113"
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR sxc-prebuilt-package
    )
    FetchContent_MakeAvailable(sxc_dxc)

    set(SXC_SLANG_RUNTIME_FILES
        "${sxc_slang_SOURCE_DIR}/bin/slang-glslang.dll"
        "${sxc_dxc_SOURCE_DIR}/bin/x64/dxcompiler.dll"
        "${sxc_dxc_SOURCE_DIR}/bin/x64/dxil.dll"
    )
elseif(APPLE)
    set(SXC_SLANG_RUNTIME_FILES "${sxc_slang_SOURCE_DIR}/lib/libslang-glslang-${SXC_SLANG_VERSION}.dylib")
else()
    set(SXC_SLANG_RUNTIME_FILES "${sxc_slang_SOURCE_DIR}/lib/libslang-glslang-${SXC_SLANG_VERSION}.so")
endif()
