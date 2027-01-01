# gui/: the GUI (plan §12): render (DrawList, damage, the offline glyph atlas, the software rasteriser), theme (generated
# from resources/design/tokens.json, the pinned spec, and resources/design/app-tokens.json, the app's own palettes, by
# tools/gen/gen_theme.py). Includes base, viewmodel, params and hal.
find_package(Python3 3.8 REQUIRED COMPONENTS Interpreter)
set(APP_GUI_GENERATED ${CMAKE_BINARY_DIR}/generated)
set(APP_THEME_HEADER ${APP_GUI_GENERATED}/gui/ThemeTokens.h)
set(APP_SPEC_TOKENS ${PROJECT_SOURCE_DIR}/resources/design/tokens.json)
set(APP_OWN_TOKENS ${PROJECT_SOURCE_DIR}/resources/design/app-tokens.json)
add_custom_command(
    OUTPUT ${APP_THEME_HEADER}
    COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/gen_theme.py ${APP_SPEC_TOKENS} ${APP_THEME_HEADER}
            ${APP_OWN_TOKENS}
    DEPENDS ${APP_SPEC_TOKENS} ${APP_OWN_TOKENS} ${PROJECT_SOURCE_DIR}/tools/gen/gen_theme.py
    COMMENT "Generating the theme from tokens.json and app-tokens.json"
    VERBATIM)
# What the program carries is packed (gui/render/Packed.h): every start reads the whole program from the stick.
function(app_pack source packed)
    add_custom_command(
        OUTPUT ${packed}
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/pack_asset.py ${source} ${packed} ${ARGN}
        DEPENDS ${source} ${PROJECT_SOURCE_DIR}/tools/gen/pack_asset.py
        COMMENT "Packing ${packed}"
        VERBATIM)
endfunction()
# Embed the theme artwork as 0xAARRGGBB words (gui/theme/ThemeArt.cpp).
function(app_theme_image name width height output)
    set(png ${PROJECT_SOURCE_DIR}/resources/theme/${name}.png)
    set(argb ${APP_GUI_GENERATED}/gui/${name}.argb)
    add_custom_command(
        OUTPUT ${argb}
        COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tools/gen/gen_image.py ${png} ${argb} --size ${width} ${height}
        DEPENDS ${png} ${PROJECT_SOURCE_DIR}/tools/gen/gen_image.py ${PROJECT_SOURCE_DIR}/tools/gen/gen_app_info.py
        COMMENT "Converting the ${name} artwork"
        VERBATIM)
    set(${output} ${argb} PARENT_SCOPE)
endfunction()
app_theme_image(driftos-flare 800 480 APP_FLARE_ARGB)
app_theme_image(cloud-pop 800 480 APP_CLOUD_ARGB)
app_theme_image(cloud-pop-beats 60 320 APP_BEATS_ARGB)
set(APP_FLARE_PACK ${APP_GUI_GENERATED}/gui/driftos-flare.pack)
set(APP_CLOUD_PACK ${APP_GUI_GENERATED}/gui/cloud-pop.pack)
app_pack(${APP_FLARE_ARGB} ${APP_FLARE_PACK} --picture)
app_pack(${APP_CLOUD_ARGB} ${APP_CLOUD_PACK} --picture)

# Screens: one directory per screen (gui/screens/<screen>/), registered by gui/screens/Screens.cpp.
file(GLOB_RECURSE APP_GUI_SCREENS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/screens/*.cpp)
# Widgets (gui/widgets/) and the feature popups (gui/popups/, registered by gui/screens/Screens.cpp registerPopups):
# globbed so the screen lanes add files without touching this list.
file(GLOB APP_GUI_WIDGETS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/widgets/*.cpp)
file(GLOB_RECURSE APP_GUI_POPUPS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/popups/*.cpp)

app_module(gui
    SOURCES
        ${APP_THEME_HEADER}
        ${APP_FLARE_PACK}
        ${APP_CLOUD_PACK}
        ${APP_BEATS_ARGB}
        render/Damage.cpp
        render/GlesRenderer.cpp
        render/GlyphAtlas.cpp
        render/EmbeddedAtlas.cpp
        render/OffscreenRenderer.cpp
        render/Packed.cpp
        render/SoftRasterizer.cpp
        core/Columns.cpp
        core/Feeds.cpp
        core/Navigator.cpp
        core/Shell.cpp
        film/Film.cpp
        film/Mixer.cpp
        film/Player.cpp
        film/VideoDecoder.cpp
        theme/Draw.cpp
        theme/Glyphs.cpp
        theme/ThemeArt.cpp
        ${APP_GUI_WIDGETS}
        ${APP_GUI_POPUPS}
        ${APP_GUI_SCREENS}
    DEPS app::base app::hal app::params
    LIBS app::zlib)
target_include_directories(app_gui PUBLIC ${APP_GUI_GENERATED})
set_source_files_properties(theme/ThemeArt.cpp PROPERTIES
    COMPILE_DEFINITIONS "APP_DRIFTOS_FLARE=\"${APP_FLARE_PACK}\";APP_CLOUD_POP=\"${APP_CLOUD_PACK}\";APP_CLOUD_BEATS=\"${APP_BEATS_ARGB}\""
    OBJECT_DEPENDS "${APP_FLARE_PACK};${APP_CLOUD_PACK};${APP_BEATS_ARGB}")
# The unit's build carries its 0.625 atlas inside the program (GlyphAtlas::embedded): a boot menu starts it from a RAM
# disk, where no resources/ folder sits beside it.
if(APP_PLATFORM STREQUAL "imx6")
    set(APP_EMBEDDED_ATLAS ${APP_GUI_GENERATED}/gui/atlas-0.625.pack)
    app_pack(${PROJECT_SOURCE_DIR}/resources/atlas/atlas-inter-4.1-0.625.bin ${APP_EMBEDDED_ATLAS})
    target_sources(app_gui PRIVATE ${APP_EMBEDDED_ATLAS})
    set_source_files_properties(render/EmbeddedAtlas.cpp PROPERTIES
        COMPILE_DEFINITIONS "APP_EMBED_ATLAS_0625=\"${APP_EMBEDDED_ATLAS}\""
        OBJECT_DEPENDS ${APP_EMBEDDED_ATLAS})
endif()
