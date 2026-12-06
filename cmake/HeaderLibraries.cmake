include_guard(GLOBAL)

include(FetchContent)

# Header-only dependencies. SOURCE_SUBDIR points at a folder that does not exist so CMake only
# downloads them, and each one gets a plain INTERFACE target instead of its own CMake project.

FetchContent_Declare(sxc_argparse
    URL "https://github.com/p-ranav/argparse/archive/refs/tags/v3.2.tar.gz"
    URL_HASH "SHA256=9dcb3d8ce0a41b2a48ac8baa54b51a9f1b6a2c52dd374e28cc713bab0568ec98"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR sxc-header-only
)
FetchContent_MakeAvailable(sxc_argparse)

add_library(sxc_argparse INTERFACE)
add_library(argparse::argparse ALIAS sxc_argparse)
target_include_directories(sxc_argparse SYSTEM INTERFACE "${sxc_argparse_SOURCE_DIR}/include")

FetchContent_Declare(sxc_magic_enum
    URL "https://github.com/Neargye/magic_enum/releases/download/v0.9.7/magic_enum-v0.9.7.tar.gz"
    URL_HASH "SHA256=c047bc7ca0b76752168140e7ae9a4a30d72bf6530c196fdfbf5105a39d40cc46"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR sxc-header-only
)
FetchContent_MakeAvailable(sxc_magic_enum)

add_library(sxc_magic_enum INTERFACE)
add_library(magic_enum::magic_enum ALIAS sxc_magic_enum)
target_include_directories(sxc_magic_enum SYSTEM INTERFACE "${sxc_magic_enum_SOURCE_DIR}/include")
