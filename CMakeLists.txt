cmake_minimum_required(VERSION 3.16)
project(CubicaWorld LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Use system packages for native builds
if(CMAKE_TOOLCHAIN_FILE MATCHES "mingw")
    # Cross-compilation: Use FetchContent for GLM (system headers would conflict)
    set(GLM_USE_FETCHCONTENT ON)
else()
    find_path(GLM_INCLUDE_DIR glm/glm.hpp)
    if(NOT GLM_INCLUDE_DIR)
        message(FATAL_ERROR "GLM headers not found. Install libglm-dev or enable FetchContent.")
    endif()
    set(GLM_USE_SYSTEM ON)
endif()
find_package(OpenGL REQUIRED)

# Create interface library for GLM (header-only)
add_library(glm INTERFACE)
if(DEFINED GLM_USE_SYSTEM)
    target_include_directories(glm INTERFACE ${GLM_INCLUDE_DIR})
endif()
target_compile_definitions(glm INTERFACE GLM_ENABLE_EXPERIMENTAL)

# Cross-compilation: Build GLFW and GLM from source for Windows
if(CMAKE_TOOLCHAIN_FILE MATCHES "mingw")
    # Download and build GLFW for Windows
    include(FetchContent)
    FetchContent_Declare(
        glfw
        GIT_REPOSITORY https://github.com/glfw/glfw.git
        GIT_TAG 3.4
    )
    FetchContent_GetProperties(glfw)
    if(NOT glfw_POPULATED)
        FetchContent_Populate(glfw)
        set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
        set(GLFW_INSTALL ON CACHE BOOL "" FORCE)
        add_subdirectory(${glfw_SOURCE_DIR} ${glfw_BINARY_DIR})
    endif()
    
    # Download GLM (header-only library) - just populate, don't create target
    FetchContent_Declare(
        glm_fc
        GIT_REPOSITORY https://github.com/g-truc/glm.git
        GIT_TAG 1.0.1
    )
    FetchContent_GetProperties(glm_fc)
    if(NOT glm_fc_POPULATED)
        FetchContent_Populate(glm_fc)
    endif()
    
    # Use populated GLM source directory for include paths
    target_include_directories(glm INTERFACE ${glm_fc_SOURCE_DIR})
else()
    find_package(glfw3 CONFIG REQUIRED)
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
    glm
)

# Windows-specific libraries
if(WIN32)
    target_link_libraries(cubica PRIVATE opengl32 gdi32 shell32 user32 advapi32)
endif()

# Static linking for cross-compilation (Windows)
if(CMAKE_TOOLCHAIN_FILE MATCHES "mingw")
    target_link_options(cubica PRIVATE -static-libgcc -static-libstdc++)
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

# Create Windows release package (zip)
if(CMAKE_TOOLCHAIN_FILE MATCHES "mingw")
    add_custom_target(package
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/package
        COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:cubica> ${CMAKE_BINARY_DIR}/package/
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/package/shaders
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/shaders ${CMAKE_BINARY_DIR}/package/shaders
        COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_BINARY_DIR}/package/assets
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/assets ${CMAKE_BINARY_DIR}/package/assets
        COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/README-Windows.md ${CMAKE_BINARY_DIR}/package/
        COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_BINARY_DIR}/package zip -r ../cubica-windows-x86_64.zip .
        COMMAND ${CMAKE_COMMAND} -E echo "Windows package created: ${CMAKE_BINARY_DIR}/cubica-windows-x86_64.zip"
        DEPENDS cubica
        COMMENT "Creating Windows release package"
        VERBATIM
    )
endif()