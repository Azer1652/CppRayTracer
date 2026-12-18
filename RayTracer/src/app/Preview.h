// Optional live window (the 2017 version drew the image with GLUT while it
// was being traced). Built only when CMake finds OpenGL and GLUT.
#pragma once

#include "../render/Renderer.h"

namespace rt {

bool previewAvailable();

// Renders in a background thread and shows tiles as they finish. Returns the
// finished image; closing the window (or pressing Esc) cancels the render.
Image renderWithPreview(Renderer& renderer, int width, int height);

}  // namespace rt
