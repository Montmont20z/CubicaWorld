cmake_minimum_required(VERSION 3.16)
project(CubicaWorld LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Use pre-built Windows GLFW when cross-compiling, otherwise use system package
if(CMAKE_TOOLCHAIN_FILE MATCHES "mingw")
    set(GLFW_WINDOWS_DIR "${CMAKE_SOURCE_DIR}/external/glfw-windows")
    add_library(glfw STATIC IMPORTED GLOBAL)
    set_target_properties(glfw PROPERTIES
        IMPORTED_LOCATION "${GLFW_WINDOWS_DIR}/lib/libglfw3.a"
        INTERFACE_INCLUDE_DIRECTORIES "${GLFW_WINDOWS_DIR}/include"
        INTERFACE_COMPILE_DEFINITIONS "GLFW_INCLUDE_NONE"
    )
else()
    find_package(glfw3 CONFIG REQUIRED)
endif()

find_package(glm CONFIG REQUIRED)

# Windows needs explicit OpenGL32 linking and bundled glm
if(CMAKE_TOOLCHAIN_FILE MATCHES "mingw")
    find_package(OpenGL REQUIRED)
    # Use bundled glm headers for cross-compilation
    set(GLM_BUNDLED_DIR "${CMAKE_SOURCE_DIR}/external/glm")
endif()

# GLAD
add_library(glad STATIC src/third_party/glad.c)
target_include_directories(glad PUBLIC ${CMAKE_SOURCE_DIR}/include)

# STB
add_library(stb INTERFACE)
target_include_directories(stb INTERFACE ${CMAKE_SOURCE_DIR}/include)

# Dear ImGui must be present at external/imgui.
set(IMGUI_DIR "${CMAKE_SOURCE_DIR}/external/imgui")

add_executable(cubica
    src/third_party/stb.cpp
    src/main.cpp
    src/Shader.cpp
    src/VAO.cpp
    src/EBO.cpp
    src/Texture.cpp
    src/Camera.cpp
    # src/Mesh.cpp
    src/Chunk.cpp
    src/ChunkManager.cpp
    src/ChunkMesh.cpp
    src/TerrainGenerator.cpp
    src/Logger.cpp
    src/Meshing/BlockSampler.cpp
    src/Meshing/GreedyMesher.cpp
    src/Meshing/NaiveMesher.cpp
    src/Player.cpp
    src/CharacterController.cpp
    src/BlockRaycaster.cpp

    # Performance overlay
    src/PerformanceMetrics.cpp
    src/DebugOverlay.cpp

    # Dear ImGui core + GLFW/OpenGL3 backends
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
    src/BlockHighlight.cpp
)

target_include_directories(cubica PRIVATE
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(cubica
    PRIVATE
    glad
    glfw
    OpenGL::GL
    stb
)

# Windows-specific libraries for MinGW cross-compilation
if(WIN32)
    target_link_libraries(cubica PRIVATE opengl32 gdi32 shell32 user32 advapi32)
endif()

# Use bundled glm headers for cross-compilation (glm is header-only)
if(CMAKE_TOOLCHAIN_FILE MATCHES "mingw")
    target_include_directories(cubica PRIVATE ${GLM_BUNDLED_DIR})
else()
    target_link_libraries(cubica PRIVATE glm)
endif()

# Enable debug features only in Debug configuration
target_compile_definitions(cubica PRIVATE
    $<$<CONFIG:Debug>:DEBUG_MODE>
)

# Copy shaders & assets directory to the runtime (binary) folder
add_custom_command(TARGET cubica POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:cubica>/shaders
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          ${CMAKE_SOURCE_DIR}/shaders
          $<TARGET_FILE_DIR:cubica>/shaders
  COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:cubica>/assets
  COMMAND ${CMAKE_COMMAND} -E copy_directory
          ${CMAKE_SOURCE_DIR}/assets
          $<TARGET_FILE_DIR:cubica>/assets
)

# AddressSanitizer for Debug builds (GCC / Clang)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cubica PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address>
        $<$<CONFIG:Debug>:-fno-omit-frame-pointer>
    )
    target_link_options(cubica PRIVATE
        $<$<CONFIG:Debug>:-fsanitize=address>
    )
endif()