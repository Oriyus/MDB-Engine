# The editor app (MDBEditor.exe): the engine plus its editing UI
add_executable(MDBEditor src/main.cpp src/DemoLevels.cpp src/DemoLevels.h src/EditorHistory.cpp src/EditorHistory.h
    src/AssetBrowser.cpp src/AssetBrowser.h src/AssetReferences.cpp src/AssetReferences.h src/Platform.cpp src/PlatformPosix.cpp src/Platform.h src/DialogueEditor.cpp src/DialogueEditor.h
    src/Projects.cpp src/Projects.h src/GameBuilder.cpp src/GameBuilder.h src/TerrainEditor.cpp src/TerrainEditor.h src/AnimGraphEditor.cpp src/AnimGraphEditor.h src/BehaviorTreeEditor.cpp src/BehaviorTreeEditor.h src/DatabaseEditor.cpp src/DatabaseEditor.h src/QuestEditor.cpp src/QuestEditor.h src/StringTableEditor.cpp src/StringTableEditor.h src/ProfilerWindow.cpp src/ProfilerWindow.h src/ScriptDebuggerWindow.cpp src/ScriptDebuggerWindow.h src/CodeEditor.cpp src/CodeEditor.h src/LuaApi.cpp src/LuaApi.h src/UIEditor.cpp src/UIEditor.h src/SequenceEditor.cpp src/SequenceEditor.h src/ModelPreview.cpp src/ModelPreview.h src/AssetThumbnails.cpp src/AssetThumbnails.h src/MaterialEditor.cpp src/MaterialEditor.h src/ShaderGraphEditor.cpp src/ShaderGraphEditor.h src/VisualScriptEditor.cpp src/VisualScriptEditor.h src/ReplayWindow.cpp src/ReplayWindow.h src/NetworkWindow.cpp src/NetworkWindow.h)
if(WIN32)
    target_sources(MDBEditor PRIVATE resources/editor.rc)          # the icon
endif()
target_link_libraries(MDBEditor PRIVATE Engine)

if(MSVC)
    # Release: no console window (the editor has its own Console panel); Debug keeps it for logs before the window opens.
    # The log still goes to stdout, so redirecting it (Start-Process -RedirectStandardOutput) captures it
    target_link_options(MDBEditor PRIVATE $<$<CONFIG:Release>:/SUBSYSTEM:WINDOWS /ENTRY:mainCRTStartup>)
endif()
target_compile_definitions(MDBEditor PRIVATE
    ENGINE_ASSET_DIR="${CMAKE_SOURCE_DIR}/EngineAssets/"    # shaders, Scripts/Lib, the sample model
    EXAMPLES_DIR="${CMAKE_SOURCE_DIR}/Examples/"            # the project opened when there is no other
    MDB_SOURCE_DIR="${CMAKE_SOURCE_DIR}/"
    MDB_BUILD_DIR="${CMAKE_BINARY_DIR}/"                    # Build Game compiles Game.exe (Release) here
    MDB_CMAKE_COMMAND="${CMAKE_COMMAND}"
)

# Stop GLFW from including its own GL header, so glad stays in charge
target_compile_definitions(Engine PUBLIC GLFW_INCLUDE_NONE)

if(MSVC)
    target_compile_options(Engine PUBLIC /utf-8)
endif()
