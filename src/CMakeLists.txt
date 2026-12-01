# The platform file is chosen the same way as the GUI library: one backend per operating system,
# and the native MIDI API that system already ships. Nothing else is linked.
if(WIN32)
    set(MIDI_PLATFORM Windows)
    set(MIDI_PLATFORM_EXTENSION .cpp)
    set(MIDI_PLATFORM_LIBRARIES winmm)
elseif(APPLE)
    set(MIDI_PLATFORM Mac)
    set(MIDI_PLATFORM_EXTENSION .cpp)
    find_library(COREMIDI_FRAMEWORK CoreMIDI REQUIRED)
    find_library(COREFOUNDATION_FRAMEWORK CoreFoundation REQUIRED)
    set(MIDI_PLATFORM_LIBRARIES ${COREMIDI_FRAMEWORK} ${COREFOUNDATION_FRAMEWORK})
elseif(UNIX)
    set(MIDI_PLATFORM Linux)
    set(MIDI_PLATFORM_EXTENSION .cpp)
    find_package(ALSA QUIET)
    if(NOT TARGET ALSA::ALSA)
        message(FATAL_ERROR
            "ALSA (libasound) is required to build the MIDI library on ${CMAKE_SYSTEM_NAME}. "
            "Install libasound2-dev (Debian/Ubuntu) or alsa-lib-devel (Fedora).")
    endif()
    set(MIDI_PLATFORM_LIBRARIES ALSA::ALSA)
else()
    message(FATAL_ERROR "The MIDI library has no backend for ${CMAKE_SYSTEM_NAME}")
endif()

luwow_add_library(Luwow.Midi
    NAME midi
    MODES SERIAL
    SOURCES
        Messages.h
        Messages.cpp
        Platform.h
        Input.h
        Input.cpp
        Output.h
        Output.cpp
        Library.h
        Library.cpp
        ${MIDI_PLATFORM}/Platform${MIDI_PLATFORM_EXTENSION}
)
target_include_directories(Luwow.Midi PRIVATE ${MIDI_ROOT}/src)
# PUBLIC so an executable that links this static library also links the system MIDI libraries.
target_link_libraries(Luwow.Midi PUBLIC ${MIDI_PLATFORM_LIBRARIES})
target_link_libraries(Luwow.Midi PRIVATE Luwow.SignalCore)

find_package(Threads REQUIRED)
target_link_libraries(Luwow.Midi PUBLIC Threads::Threads)
