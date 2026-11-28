#include "BlockHighlight.hpp"

#include <glm/gtc/matrix_transform.hpp>

#include <array>


bool BlockHighlight::Initialize() {
    constexpr float e = 0.003f;

    // Slightly expand the outline to reduce z-fighting.
    constexpr std::array<float, 24> vertices = {
        // Bottom
        -0.5f-e, -e, -0.5f-e,
         0.5f+e, -e, -0.5f-e,
         0.5f+e, -e,  0.5f+e,
        -0.5f-e, -e,  0.5f+e,

        // Top
        -0.5f-e, 1.0f+e, -0.5f-e,
         0.5f+e, 1.0f+e, -0.5f-e,
         0.5f+e, 1.0f+e,  0.5f+e,
        -0.5f-e, 1.0f+e,  0.5f+e
    };

    constexpr std::array<unsigned int, 24> indices = {
        // Bottom face
        0, 1, 1, 2, 2, 3, 3, 0,

        // Top face
        4, 5, 5, 6, 6, 7, 7, 4,

        // Connecting edges
        0, 4, 1, 5, 2, 6, 3, 7
    };

    glGenVertexArrays(1, &VAO_);
    glGenBuffers(1, &VBO_);
    glGenBuffers(1, &EBO_);

    glBindVertexArray(VAO_);

    glBindBuffer(GL_ARRAY_BUFFER, VBO_);
    glBufferData(
        GL_ARRAY_BUFFER,
        sizeof(vertices),
        vertices.data(),
        GL_STATIC_DRAW
    );

    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, EBO_);
    glBufferData(
        GL_ELEMENT_ARRAY_BUFFER,
        sizeof(indices),
        indices.data(),
        GL_STATIC_DRAW
    );

    glVertexAttribPointer(
        0,
        3,
        GL_FLOAT,
        GL_FALSE,
        3 * sizeof(float),
        nullptr
    );

    glEnableVertexAttribArray(0);

    glBindVertexArray(0);

    initialized_ = true;
    return true;
}


void BlockHighlight::Render(
    const BlockRaycastResult& target,
    const Camera& camera,
    Shader& shader
) const {
    if (!initialized_ || target.status != RaycastStatus::Hit)
        return;

    shader.Activate();

    const glm::mat4 model = glm::translate(
        glm::mat4(1.0f),
        glm::vec3(target.blockPosition)
    );

    shader.SetMat4("model", model);

    shader.SetVec4(
        "outlineColor",
        glm::vec4(1.0f, 0.85f, 0.15f, 1.0f)
    );

    camera.SetUniformMatrix(shader, "camMatrix");

    GLfloat previousLineWidth = 1.0f;
    glGetFloatv(GL_LINE_WIDTH, &previousLineWidth);

    glLineWidth(2.0f);

    glBindVertexArray(VAO_);

    glDrawElements(
        GL_LINES,
        24,
        GL_UNSIGNED_INT,
        nullptr
    );

    glBindVertexArray(0);

    glLineWidth(previousLineWidth);
}


void BlockHighlight::Shutdown() {
    if (!initialized_)
        return;

    glDeleteBuffers(1, &EBO_);
    glDeleteBuffers(1, &VBO_);
    glDeleteVertexArrays(1, &VAO_);

    VAO_ = 0;
    VBO_ = 0;
    EBO_ = 0;

    initialized_ = false;
}