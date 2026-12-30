add_executable(Plinth)

target_sources(Plinth PRIVATE
    main.cpp
    game/Engine.cpp
    game/Player.cpp
    game/Plinth.cpp
    world/CellWalk.cpp
    world/Decals.cpp
    world/Level.cpp
    world/LevelObject.cpp
    world/Lighting.cpp
    world/Map.cpp
    world/Particles.cpp
    world/Sky.cpp
    world/Voxel.cpp
    world/Walls.cpp
    render/Bloom.cpp
    render/Camera.cpp
    render/EffectRenderer.cpp
    render/MapRenderer.cpp
    render/ObjectRenderer.cpp
    render/Raycaster.cpp
    render/SceneRenderer.cpp
    render/ScreenEffect.cpp
    render/ScreenOverlay.cpp
    render/TextureCache.cpp
    render/ViewTransform.cpp
)

set_target_properties(Plinth PROPERTIES
    CXX_STANDARD 23
    CXX_STANDARD_REQUIRED TRUE
)

target_compile_options(Plinth PRIVATE
    $<$<CXX_COMPILER_ID:MSVC>: /W4>
    $<$<CXX_COMPILER_ID:Clang>: -Wall -Wextra -Wconversion -Wpedantic -Wshadow-all -Wcast-align
    -Wno-sign-conversion
    >
    $<$<CXX_COMPILER_ID:GNU>: -Wall -Wextra -pedantic
    -Wno-missing-field-initializers
    >
)

add_custom_target(PlinthScripts ALL
    COMMAND ${CMAKE_COMMAND} -E tar "cf" ${CMAKE_BINARY_DIR}/../../x64/plinth-scripts.zip --format=zip -- "."
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/_scripts
    COMMENT "Creating plinth-scripts.zip..."
)
add_dependencies(Plinth PlinthScripts)

if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/_assets)
    add_custom_target(PlinthAssets ALL
        COMMAND ${CMAKE_COMMAND} -E tar "cf" ${CMAKE_BINARY_DIR}/../../x64/plinth-assets.zip --format=zip -- "."
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/_assets
        COMMENT "Creating plinth-assets.zip..."
    )
    add_dependencies(Plinth PlinthAssets)
endif()

if(NOT TCOB_BUILD_SHARED)
    target_link_libraries(Plinth PRIVATE tcob_static)
else()
    target_link_libraries(Plinth PRIVATE tcob_shared)
endif()

target_include_directories(Plinth PRIVATE . game world render ../../../tcob/include)

if(TCOB_BUILD_SHARED AND NOT TCOB_IS_CI)
    add_custom_command(TARGET Plinth POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_RUNTIME_DLLS:Plinth> ${CMAKE_BINARY_DIR}/../../x64/
        COMMAND_EXPAND_LISTS
    )
endif()
