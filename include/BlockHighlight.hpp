#pragma once

#include <glad/glad.h>

#include "BlockRaycaster.hpp"
#include "Camera.hpp"
#include "Shader.hpp"

class BlockHighlight {
public:
    bool Initialize();

    void Render(
        const BlockRaycastResult& target,
        const Camera& camera,
        Shader& shader
    ) const;

    void Shutdown();

private:
    GLuint VAO_ = 0;
    GLuint VBO_ = 0;
    GLuint EBO_ = 0;

    bool initialized_ = false;
};