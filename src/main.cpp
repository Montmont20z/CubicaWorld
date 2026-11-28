#include <glad/glad.h>
#include <GLFW/glfw3.h>
#include <glm/fwd.hpp>
#include <math.h>
#include <stb/stb_image.h>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/vec3.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <array>
#include <cstdint>
#include <memory>
#include <string>

#include "CharacterController.hpp"
#include "Logger.hpp"
#include "ChunkManager.hpp"
#include "Shader.hpp"
#include "Texture.hpp"
#include "Camera.hpp"
#include "Mesh.hpp"
#include "RenderSettings.hpp"
#include "PerformanceMetrics.hpp"
#include "DebugOverlay.hpp"
#include "Player.hpp"
#include "BlockRaycaster.hpp"
#include "BlockHighlight.hpp"
#include "BlockType.hpp"

int screenWidth = 1200;
int screenHeight = 1200;

void frameBufferCallback(GLFWwindow* window, int width, int height) {
    glViewport(0, 0, width, height);
    Camera* cam = static_cast<Camera*>(glfwGetWindowUserPointer(window));
    if (cam) cam->SetViewportSize(width, height);
}

static void errorCallback(int error, const char* description) {
    LOG_ERROR("GLFW error " + std::to_string(error) + ": " + description);
}

#ifdef DEBUG_MODE
void APIENTRY OpenGLDebugCallback(
    GLenum source, GLenum type, GLuint id, GLenum severity,
    GLsizei length, const GLchar* message, const void* userParam) {
    (void)source; (void)type; (void)userParam;
    LogLevel level;
    switch (severity) {
        case GL_DEBUG_SEVERITY_HIGH:   level = LogLevel::Error; break;
        case GL_DEBUG_SEVERITY_MEDIUM: level = LogLevel::Warning; break;
        case GL_DEBUG_SEVERITY_LOW:    level = LogLevel::Debug; break;
        case GL_DEBUG_SEVERITY_NOTIFICATION: return;
        default: level = LogLevel::Warning; break;
    }
    Logger::Log(level, "OpenGL [" + std::to_string(id) + "] " + std::string(message, length));
}
#endif

static void ProcessSpectatorMovement(
    GLFWwindow* window,
    Camera& camera,
    float deltaTime
) {
    if (glfwGetKey(window, GLFW_KEY_ESCAPE) == GLFW_PRESS) {
        glfwSetWindowShouldClose(window, true);
    }

    glm::vec3 movement(0.0f);

    if (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS)
        movement += camera.GetFront();

    if (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS)
        movement -= camera.GetFront();

    if (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS)
        movement += camera.GetRight();

    if (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS)
        movement -= camera.GetRight();

    if (glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS)
        movement += camera.GetWorldUp();

    if (glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS)
        movement -= camera.GetWorldUp();

    // Prevent faster diagonal movement.
    if (glm::length(movement) > 0.0f) {
        movement = glm::normalize(movement);
    }

    constexpr float WALK_SPEED = 8.0f;
    constexpr float SPRINT_SPEED = 100.0f;

    const float speed =
        glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS
        ? SPRINT_SPEED
        : WALK_SPEED;

    camera.SetPosition(
        camera.GetPosition() + movement * speed * deltaTime
    );
}

int main() {
    Logger::Init("logs/CubicaWorld.log");
    LOG_INFO("Application starting");

    glfwSetErrorCallback(errorCallback);
    if (!glfwInit()) {
        LOG_ERROR("Failed to initialize GLFW");
        glfwTerminate();
        Logger::Shutdown();
        return -1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 3);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE); // do not use deprecated functions (eg glBegin, glEnd)
#ifdef DEBUG_MODE
    LOG_DEBUG("Debug Mode Enabled");
    glfwWindowHint(GLFW_OPENGL_DEBUG_CONTEXT, GLFW_TRUE);
#endif

    GLFWwindow* window = glfwCreateWindow(screenWidth, screenHeight, "Cubica World", nullptr, nullptr);
    if (!window) {
        LOG_ERROR("Failed to create GLFW window");
        glfwTerminate();
        Logger::Shutdown();
        return -1;
    }
    glfwMakeContextCurrent(window);
    if (!gladLoadGLLoader((GLADloadproc)glfwGetProcAddress)) {
        LOG_ERROR("Failed to initialize GLAD");
        glfwDestroyWindow(window);
        glfwTerminate();
        Logger::Shutdown();
        return -1;
    }

    glfwSwapInterval(0); // Uncapped performance testing; use 1 for normal V-Sync gameplay.

    glViewport(0,0, screenWidth, screenHeight); // Maps normalized device coordinates (NDC, range [-1,1]) to window pixels. // need to change Screen width & height if resize window
                                                
    { // Destroy ChunkManager, Shader and Texture while the OpenGL context is still alive.
    Shader chunkShader("shaders/chunk.vert.glsl", "shaders/chunk.frag.glsl");
    ChunkManager chunkManager(VIEW_DISTANCE, IS_SINGLE_THREADED);

    const glm::vec4 lightColor(1.0f);
    const glm::vec3 lightPos(1.5f, 0.5f, 0.0f);

    auto textureAtlas = std::make_unique<Texture>(
        "assets/DefaultPack.png", GL_TEXTURE_2D, GL_TEXTURE0, GL_UNSIGNED_BYTE);
    textureAtlas->Bind(0);
    chunkShader.Activate();
    glUniform1i(glGetUniformLocation(chunkShader.ID, "atlasTiles"), 16);
    chunkShader.AttachTextureUnit(0, "tex0");
    
    Shader blockOutlineShader(
        "shaders/block_outline.vert.glsl",
        "shaders/block_outline.frag.glsl"
    );

    BlockHighlight blockHighlight;

    const bool highlightInitialized = blockHighlight.Initialize();

    if (!highlightInitialized) {
        LOG_ERROR("Failed to initialize block highlight renderer");
    }

    Camera camera(screenWidth, screenHeight, glm::vec3(0.0f, 68.0f, 0.0f));
    Player player(glm::vec3(0.0f, 68.0f - Player::DEFAULT_EYE_HEIGHT, 0.0f));
    CharacterController characterController;
    glfwSetWindowUserPointer(window, &camera);
    glfwSetFramebufferSizeCallback(window, frameBufferCallback);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glDepthFunc(GL_LESS);

#ifdef DEBUG_MODE
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    glDebugMessageCallback(OpenGLDebugCallback, nullptr);
#endif

    const bool overlayInitialized = DebugOverlay::Initialize(window);
    if (!overlayInitialized) {
        LOG_ERROR("Failed to initialize Dear ImGui debug overlay; continuing without the overlay");
    }

    // Start with the overlay visible. F3 toggles it during runtime.
    bool showDebugOverlay = overlayInitialized;
    bool mouseLookActive = false;
    glfwSetInputMode(window, GLFW_CURSOR, GLFW_CURSOR_NORMAL );

    // Asynchronous GPU timer-query ring. Never wait for a result in the same frame.
    constexpr std::size_t GPU_QUERY_COUNT = 5;
    std::array<GLuint, GPU_QUERY_COUNT> gpuQueries{};
    std::array<bool, GPU_QUERY_COUNT> gpuQueryPending{};
    std::array<std::uint64_t, GPU_QUERY_COUNT> gpuQueryFrame{};
    std::uint64_t frameCounter = 0;
    std::uint64_t latestGpuFrame = 0;
    glGenQueries(static_cast<GLsizei>(GPU_QUERY_COUNT), gpuQueries.data());
    std::size_t nextGpuQuery = 0;
    double latestGpuChunkMs = 0.0;

    double previousFrameStart = glfwGetTime();
    bool f3WasDown = false;
    
    enum class GameMode {
        Spectator,
        Survival
    };

    GameMode gameMode = GameMode::Survival;

    bool f1WasDown = false;
    bool jumpWasPressed = false;
    bool leftMouseWasDown = false;

    while (!glfwWindowShouldClose(window)) {
        const double frameStart = glfwGetTime();
        const double deltaSeconds = frameStart - previousFrameStart;
        previousFrameStart = frameStart;
        PerformanceMetrics::Instance().RecordFrameTime(deltaSeconds * 1000.0);

        glfwPollEvents();
        
        // 1. Read player input
        const bool leftMouseDown =
        glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;

        const bool leftMousePressed = leftMouseDown && !leftMouseWasDown;

        leftMouseWasDown = leftMouseDown;
        
        // 2. Handle game mode switching
        const bool f1Down = glfwGetKey(window, GLFW_KEY_F1) == GLFW_PRESS;
        
        if (f1Down && !f1WasDown){
            if (gameMode == GameMode::Spectator){
                // Camera position represents the player's eye position.
                player.SetPosition(camera.GetPosition() - glm::vec3(0.0f, player.GetEyeHeight(), 0.0f));
                
                player.SetVelocity(glm::vec3(0.0f));
                player.SetGrounded(false);
                gameMode = GameMode::Survival;
            } else {
                gameMode = GameMode::Spectator;
            }
        }
        f1WasDown = f1Down;


        // 3. Update the active controller

        // 4. Handle block interaction

        
        // 5. Update camera matrices
        const bool f3Down = glfwGetKey(window, GLFW_KEY_F3) == GLFW_PRESS;
        if (f3Down && !f3WasDown && overlayInitialized) {
            showDebugOverlay = !showDebugOverlay;
            // glfwSetInputMode(window, GLFW_CURSOR,
            //     showDebugOverlay ? GLFW_CURSOR_NORMAL : GLFW_CURSOR_DISABLED);
        }
        f3WasDown = f3Down;
        
        // camera.ProcessInput(window);
        // Right mouse button activates mouse look.
        // The debug overlay always takes priority.
        const bool wantsMouseLook = glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_RIGHT) == GLFW_PRESS;
        
        if (wantsMouseLook != mouseLookActive) {
            glfwSetInputMode(window, GLFW_CURSOR,
                wantsMouseLook ? GLFW_CURSOR_DISABLED : GLFW_CURSOR_NORMAL
            );

            mouseLookActive = wantsMouseLook;
        }
        
        // Camera only handles orientation.
        camera.ProcessMouseLook(window, mouseLookActive);
        
        // Handle Player Movement 
        if (gameMode == GameMode::Spectator) {
            ProcessSpectatorMovement(
                window,
                camera,
                static_cast<float>(deltaSeconds)
            );
        } else {
            PlayerInput input{};
            input.forward =
                (glfwGetKey(window, GLFW_KEY_W) == GLFW_PRESS ? 1.0f : 0.0f) -
                (glfwGetKey(window, GLFW_KEY_S) == GLFW_PRESS ? 1.0f : 0.0f);

            input.right =
                (glfwGetKey(window, GLFW_KEY_D) == GLFW_PRESS ? 1.0f : 0.0f) -
                (glfwGetKey(window, GLFW_KEY_A) == GLFW_PRESS ? 1.0f : 0.0f);

            const bool isJumpPressed = glfwGetKey(window, GLFW_KEY_SPACE) == GLFW_PRESS;

            input.jumpPressed = isJumpPressed && !jumpWasPressed;
            input.sprintHeld = glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS;

            jumpWasPressed = isJumpPressed;

            characterController.Update(
                player,
                input,
                camera,
                chunkManager,
                static_cast<float>(deltaSeconds)
            );

            // Camera follows the player's eyes.
            camera.SetPosition(player.GetEyePosition());
        }

        // 5. Update camera matrices
        camera.UpdateMatrix(45.0f, 0.1f, 500.0f);

        // Resolve completed queries without stalling the CPU.
        for (std::size_t i = 0; i < GPU_QUERY_COUNT; ++i) {
            if (!gpuQueryPending[i]) continue;
            GLint available = GL_FALSE;
            glGetQueryObjectiv(gpuQueries[i], GL_QUERY_RESULT_AVAILABLE, &available);
            if (available == GL_TRUE) {
                GLuint64 elapsedNanoseconds = 0;
                glGetQueryObjectui64v(gpuQueries[i], GL_QUERY_RESULT, &elapsedNanoseconds);
                if (gpuQueryFrame[i] >= latestGpuFrame) {
                    latestGpuChunkMs = static_cast<double>(elapsedNanoseconds) / 1'000'000.0;
                    latestGpuFrame = gpuQueryFrame[i];
                    PerformanceMetrics::Instance().SetGpuChunkTime(latestGpuChunkMs);
                }
                gpuQueryPending[i] = false;
            }
        }

        // 6. Update and render world
        glClearColor(0.53f, 0.82f, 0.98f, 1.0f); // sky blue
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        chunkShader.Activate();
        chunkShader.SetVec3("lightPos", lightPos);
        chunkShader.SetVec4("lightColor", lightColor);

        // Select a free query. If all are pending, skip querying this frame rather than block.
        int activeQueryIndex = -1;
        for (std::size_t offset = 0; offset < GPU_QUERY_COUNT; ++offset) {
            const std::size_t candidate = (nextGpuQuery + offset) % GPU_QUERY_COUNT;
            if (!gpuQueryPending[candidate]) {
                activeQueryIndex = static_cast<int>(candidate);
                break;
            }
        }

        if (activeQueryIndex >= 0) {
            glBeginQuery(GL_TIME_ELAPSED, gpuQueries[static_cast<std::size_t>(activeQueryIndex)]);
        }
        chunkManager.Update(camera.GetPosition(), chunkShader, camera);
        BlockRaycastResult targetBlock{};

        if (gameMode == GameMode::Survival && !showDebugOverlay) {

            // 1. Cast from the player's eye position.
            constexpr float BLOCK_REACH = 15.0f;

            targetBlock = BlockRaycaster::Cast(
                camera.GetPosition(),
                camera.GetFront(),
                BLOCK_REACH,
                chunkManager
            );

            // 2. Break the selected block on a fresh left click.
            if (leftMousePressed &&
                targetBlock.status == RaycastStatus::Hit) {

                const bool hasEntryFace =
                    targetBlock.faceNormal.x != 0 ||
                    targetBlock.faceNormal.y != 0 ||
                    targetBlock.faceNormal.z != 0;

                // Don't break a block when the ray starts inside it.
                if (hasEntryFace) {

                    const bool broken = chunkManager.SetBlock(
                        targetBlock.blockPosition,
                        BlockType::Air
                    );

                    if (broken) {
                        LOG_DEBUG(
                            "Block broken at " +
                            std::to_string(targetBlock.blockPosition.x) + ", " +
                            std::to_string(targetBlock.blockPosition.y) + ", " +
                            std::to_string(targetBlock.blockPosition.z)
                        );

                        // Hide the old selection immediately.
                        targetBlock.status = RaycastStatus::Miss;
                    }
                }
            }

            // 3. Draw the selection outline.
            if (highlightInitialized) {
                blockHighlight.Render(
                    targetBlock,
                    camera,
                    blockOutlineShader
                );
            }
        }
        if (activeQueryIndex >= 0) {
            glEndQuery(GL_TIME_ELAPSED);
            gpuQueryPending[static_cast<std::size_t>(activeQueryIndex)] = true;
            gpuQueryFrame[static_cast<std::size_t>(activeQueryIndex)] = frameCounter;
            nextGpuQuery = (static_cast<std::size_t>(activeQueryIndex) + 1) % GPU_QUERY_COUNT;
        }

        if (showDebugOverlay && overlayInitialized) {
            DebugOverlay::BeginFrame();
            DebugOverlay::Draw(chunkManager, PerformanceMetrics::Instance().GetSnapshot());
            DebugOverlay::Render();
        }

        glfwSwapBuffers(window);
        ++frameCounter;
    }

    glDeleteQueries(static_cast<GLsizei>(GPU_QUERY_COUNT), gpuQueries.data());
    if (overlayInitialized) DebugOverlay::Shutdown();
    
    blockHighlight.Shutdown();

    glDeleteQueries(
        static_cast<GLsizei>(GPU_QUERY_COUNT),
        gpuQueries.data()
    );

    if (overlayInitialized) DebugOverlay::Shutdown();

    } // Destroy ChunkManager, Shader and Texture while the OpenGL context is still alive.

    LOG_INFO("Application shutting down");
    glfwDestroyWindow(window);
    glfwTerminate();
    Logger::Shutdown();
    return 0;
}