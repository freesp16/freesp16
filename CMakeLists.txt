# freesp16 v2 (docs/v2/integration-plan.md), on deck: the hardware, board and OS layer (cmake/Deck.cmake).
#
# One target platform per build tree, chosen at configure time (plan §13, §15) and passed to deck:
#   APP_PLATFORM = sp16      the TORAIZ SP-16 (armel, glibc 2.13; deck's toolchains/sp16/sp16-armel.cmake); imx6 = old
#                            name
#                  linux     the Linux desktop host (x86-64, aarch64, armv7hf)
#                  headless  tests and CI: virtual clock, offline audio, offscreen display
#   planned in deck: pi5, macos, windows, android
cmake_minimum_required(VERSION 3.25)

project(freesp16 VERSION 0.5.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF) # plain ISO C++ (plan rule 10); also keeps the GNU `linux` macro undefined
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(APP_PLATFORM "linux" CACHE STRING "Target platform: sp16 | linux | headless (reserved: macos | windows | android)")
set_property(CACHE APP_PLATFORM PROPERTY STRINGS sp16 linux headless)
option(APP_BUILD_TESTS "Build the tests" ON)
option(APP_RT_CHECKS "Abort on allocation from a real-time thread (debug allocator hook)" OFF)
option(APP_SANITIZERS "Build with ASan + UBSan (host only)" OFF)
option(APP_TSAN "Build with ThreadSanitizer (host only; mutually exclusive with APP_SANITIZERS and APP_RT_CHECKS)" OFF)
option(APP_WERROR "Treat warnings as errors" ON)
option(APP_LINUX_JACK "Linux desktop: JACK audio/MIDI backend (libjack is loaded at run time)" ON)

if(APP_TSAN)
    if(APP_SANITIZERS)
        message(FATAL_ERROR "APP_TSAN and APP_SANITIZERS cannot both be ON")
    endif()
    if(APP_RT_CHECKS)
        message(FATAL_ERROR "APP_TSAN and APP_RT_CHECKS cannot both be ON (TSan intercepts malloc/free)")
    endif()
    # Applied before Deck.cmake so deck's RT primitives (SpscQueue, MpscQueue, RetireQueue, SeqLock, WaitWord)
    # are instrumented alongside freesp16.
    add_compile_options(-fsanitize=thread -fno-omit-frame-pointer $<$<CXX_COMPILER_ID:GNU>:-Wno-tsan>)
    add_link_options(-fsanitize=thread)
endif()

include(cmake/Deck.cmake)  # deck (FetchContent): deck::base, deck::hal, deck::board, deck::platform, deck_deliverable()
include(cmake/Flags.cmake) # app_target_defaults(), app_module()

add_subdirectory(third_party/zlib) # stock project import/export
add_subdirectory(third_party/clap) # PLUGIN tracks (header-only)
add_subdirectory(src)
add_subdirectory(tools)

if(APP_BUILD_TESTS)
    enable_testing()
    add_subdirectory(third_party/catch2)
    add_subdirectory(tests)
endif()
