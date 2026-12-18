// Used when the project is built without GLUT.
#include "Preview.h"

namespace rt {

bool previewAvailable() { return false; }

Image renderWithPreview(Renderer& renderer, int, int) { return renderer.render(); }

}  // namespace rt
