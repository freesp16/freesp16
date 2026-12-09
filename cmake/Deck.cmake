# deck: the hardware, board and OS layer freesp16 runs on (base, the OS boundary, hal, the SP-16 board, the platforms),
# a CMake package of its own. freesp16's options become deck's before it is added.
#
#   -DFETCHCONTENT_SOURCE_DIR_DECK=<checkout>   build against a local deck (default: ../deck next to this checkout)
#   DECK_GIT_TAG                                the deck release fetched otherwise
include(FetchContent)

if(APP_PLATFORM STREQUAL "imx6")
    message(DEPRECATION "APP_PLATFORM=imx6 is now APP_PLATFORM=sp16")
    set_property(CACHE APP_PLATFORM PROPERTY VALUE "sp16")
    set(APP_PLATFORM "sp16")
endif()
set(DECK_PLATFORM "${APP_PLATFORM}" CACHE STRING "" FORCE)
set(DECK_RT_CHECKS ${APP_RT_CHECKS} CACHE BOOL "" FORCE)
set(DECK_SANITIZERS ${APP_SANITIZERS} CACHE BOOL "" FORCE)
set(DECK_WERROR ${APP_WERROR} CACHE BOOL "" FORCE)
set(DECK_WITH_JACK ${APP_LINUX_JACK} CACHE BOOL "" FORCE)
if(DEFINED APP_DELIVERABLES_DIR)
    set(DECK_DELIVERABLES_DIR "${APP_DELIVERABLES_DIR}" CACHE PATH "" FORCE)
endif()

# The deck commit this version is built and tested with (release.yml checks out the same one).
set(DECK_GIT_TAG "8d3297f44b15708f442ed833814bceec390c03fd" CACHE STRING
    "The deck release (git tag or commit) fetched when no local checkout is given")
if(NOT FETCHCONTENT_SOURCE_DIR_DECK AND EXISTS "${PROJECT_SOURCE_DIR}/../deck/CMakeLists.txt")
    get_filename_component(sibling "${PROJECT_SOURCE_DIR}/../deck" ABSOLUTE)
    set(FETCHCONTENT_SOURCE_DIR_DECK "${sibling}" CACHE PATH "A local deck checkout" FORCE)
endif()
FetchContent_Declare(deck
    GIT_REPOSITORY https://github.com/freesp16/deck.git
    GIT_TAG ${DECK_GIT_TAG})
FetchContent_MakeAvailable(deck)
message(STATUS "freesp16: deck from ${deck_SOURCE_DIR}")
