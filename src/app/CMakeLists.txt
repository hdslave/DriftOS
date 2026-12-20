# app: start-up wiring, the UI loop and the executable.
app_module(app SOURCES AnalogFilterCv.cpp Settings.cpp Bootstrap.cpp Document.cpp Loop.cpp DevConsole.cpp EngineHost.cpp DriftNet.cpp DriftNetRoute.cpp FrameStats.cpp GuiHost.cpp
                      ModelParamSource.cpp SampleHost.cpp SettingsValues.cpp SurfaceHost.cpp UiRouter.cpp UiSync.cpp
                      MidiHost.cpp LinkSync.cpp LinkStatus.cpp AudioBeatSync.cpp ExtAudioHost.cpp UtilitySync.cpp PluginHost.cpp PluginPresets.cpp FxPresetSource.cpp
                      ControllerHost.cpp ControllerProfiles.cpp MidiMap.cpp
                      PowerHost.cpp TemperatureReadout.cpp WallClock.cpp TouchCalibrate.cpp SampleVolumes.cpp FirstFrameReceipt.cpp
                      StandbyHandoff.cpp WaveTables.cpp WebDisplay.cpp WebDisplayFrame.cpp
                      units/djs1000/DeckTempo.cpp units/djs1000/DjsSection.cpp
                      views/FrameArea.cpp views/SystemArea.cpp views/TrackArea.cpp views/system/Controllers.cpp
                      views/system/Files.cpp views/system/Chop.cpp views/system/ChopStretch.cpp views/system/ChopWaveform.cpp views/FolderCounts.cpp
                      views/frame/ProjectViews.cpp views/frame/RenderViews.cpp views/frame/XyFxViews.cpp views/frame/XfaderViews.cpp views/frame/MasterMeterViews.cpp
                      views/frame/ScopeViews.cpp
                      views/track/Shared.cpp views/track/Sequence.cpp views/track/Chords.cpp views/track/Effects.cpp views/track/FxKeys.cpp
                      views/track/Browse.cpp views/track/Motion.cpp views/track/PluginClips.cpp views/track/Slices.cpp views/track/Lfo.cpp views/track/Routing.cpp
                      views/track/TrackMisc.cpp views/track/MidiGuides.cpp views/track/SynthPresets.cpp views/track/Sampling.cpp views/track/SampleRender.cpp views/track/Plugins.cpp
                      views/track/PluginFreeze.cpp views/track/PluginPage.cpp views/track/PluginFx.cpp views/track/PluginXy.cpp views/track/MidiFx.cpp views/track/SendHint.cpp views/track/TrackLive.cpp
           DEPS app::platform app::services app::edit app::params app::domain app::surface app::gui app::engine
                app::midi app::sync app::audio app::plugin)
target_link_libraries(app_app PRIVATE Ableton::Link app::zlib)
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # GCC 13 diagnoses the inlined comparison of Asio's erased executors as a possible null dereference.
    set_source_files_properties(LinkSync.cpp PROPERTIES COMPILE_OPTIONS "-Wno-error=null-dereference")
endif()
# The release version appears in UTILITY › INFORMATION › Version No. and the start-up log.
target_compile_definitions(app_app PRIVATE APP_VERSION="${APP_VERSION}")
add_executable(${PROJECT_NAME} Main.cpp)
target_link_libraries(${PROJECT_NAME} PRIVATE app::app app::plugin)

# The app-info ELF note (.note.appinfo): the name (APP_DISPLAY_NAME), version and 128 x 128 icon
# (resources/icons/app-icon.png) the boot menu shows without running the program (github.com/freesp16/bootmenu,
# docs/apps.md). Format: tools/gen/gen_app_info.py.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(APP_INFO_SOURCE ${CMAKE_BINARY_DIR}/generated/app/AppInfoNote.cpp)
add_custom_command(
    OUTPUT ${APP_INFO_SOURCE}
    COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/gen_app_info.py ${PROJECT_SOURCE_DIR}/resources/icons/app-icon.png
            ${APP_INFO_SOURCE} ${APP_DISPLAY_NAME} ${APP_VERSION} ${APP_INFO_ID}
    DEPENDS ${PROJECT_SOURCE_DIR}/tools/gen/gen_app_info.py ${PROJECT_SOURCE_DIR}/resources/icons/app-icon.png
    COMMENT "Generating the app-info note"
    VERBATIM)
target_sources(${PROJECT_NAME} PRIVATE ${APP_INFO_SOURCE})
app_target_defaults(${PROJECT_NAME})
app_deliverable(${PROJECT_NAME})
