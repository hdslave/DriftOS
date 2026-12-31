# plugin/: the CLAP host of PLUGIN tracks (plan §10.2). A leaf module: base, hal, engine (API: InstrumentSource,
# the bridge) and the plug-in ABI headers (third_party/clap, the SDK's sixteen/ extensions).
app_module(plugin
    SOURCES
        clap/DsoRegistry.cpp
        clap/Events.cpp
        clap/HostImpl.cpp
        clap/Instance.cpp
        clap/InstanceProcess.cpp
        clap/LibraryLoader.cpp
        clap/NamedFiles.cpp
        clap/OwnSequencer.cpp
        clap/ParamsState.cpp
        clap/PluginScreen.cpp
        clap/Presets.cpp
        clap/RemoteControls.cpp
        clap/SampleMenu.cpp
        clap/ScreenExt.cpp
        clap/StateFiles.cpp
        clap/Steps.cpp
        clap/UserPresets.cpp
        lv2/Metadata.cpp
        lv2/Adapter.cpp
        lv2/State.cpp
        scan/ElfCheck.cpp
        scan/Probe.cpp
        scan/ScanTool.cpp
        scan/Scanner.cpp
        adapters/PluginEffect.cpp
        adapters/PluginInstrument.cpp
        host/OfflinePlugins.cpp
        host/PluginFxSlots.cpp
        host/PluginRef.cpp
        host/PluginTracks.cpp
    DEPS app::engine app::presets app::base app::clap)
target_include_directories(app_plugin SYSTEM PUBLIC ${PROJECT_SOURCE_DIR}/sdk/sp16-clap/include)
target_include_directories(app_plugin SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/third_party/lv2/include)
target_link_libraries(app_plugin PRIVATE sp16_serd)
