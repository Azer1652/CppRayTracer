// Live preview window (freeglut). Like the 2017 version, the image appears
// in a window while it is being traced; now tile by tile from all threads,
// and the final image is still written to disk afterwards.
#include <GL/freeglut.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Preview.h"

namespace rt {

namespace {

struct PreviewState {
    int width = 0, height = 0;
    float zoom = 1;
    std::mutex mutex;
    std::vector<unsigned char> rgb;  // row 0 at the top
    std::atomic<bool> dirty{true};
    std::atomic<bool> finished{false};
    std::atomic<bool> cancel{false};
    std::atomic<int> tilesDone{0};
    int tilesTotal = 1;
    int lastPercent = -1;
};

PreviewState* g_state = nullptr;

void display() {
    PreviewState& s = *g_state;
    glClear(GL_COLOR_BUFFER_BIT);
    {
        std::lock_guard<std::mutex> lock(s.mutex);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glRasterPos2i(-1, 1);  // top-left corner; draw rows downwards
        glPixelZoom(s.zoom, -s.zoom);
        glDrawPixels(s.width, s.height, GL_RGB, GL_UNSIGNED_BYTE, s.rgb.data());
    }
    glutSwapBuffers();
}

void timer(int) {
    PreviewState& s = *g_state;
    if (s.dirty.exchange(false)) glutPostRedisplay();
    const int percent = s.finished ? 100 : 100 * s.tilesDone / s.tilesTotal;
    if (percent != s.lastPercent) {
        s.lastPercent = percent;
        const std::string title = s.finished ? "C++ Ray Tracer By Janssens Arthur - done (Esc closes)"
                                             : "C++ Ray Tracer By Janssens Arthur - " + std::to_string(percent) + "%";
        glutSetWindowTitle(title.c_str());
    }
    glutTimerFunc(50, timer, 0);
}

void keyboard(unsigned char key, int, int) {
    if (key == 27 || key == 'q') glutLeaveMainLoop();
}

}  // namespace

bool previewAvailable() { return true; }

Image renderWithPreview(Renderer& renderer, int width, int height) {
    PreviewState state;
    g_state = &state;
    state.width = width;
    state.height = height;
    state.zoom = std::min(1.0f, std::min(1600.0f / width, 900.0f / height));
    state.tilesTotal = ((width + 15) / 16) * ((height + 15) / 16);
    // Dark checkerboard so unfinished tiles are recognisable.
    state.rgb.resize(static_cast<size_t>(width) * height * 3);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            std::fill_n(&state.rgb[(static_cast<size_t>(y) * width + x) * 3], 3,
                        static_cast<unsigned char>(((x / 16 + y / 16) & 1) ? 40 : 60));

    int argc = 1;
    char name[] = "raytracer";
    char* argv[] = {name, nullptr};
    glutInit(&argc, argv);
    glutSetOption(GLUT_ACTION_ON_WINDOW_CLOSE, GLUT_ACTION_GLUTMAINLOOP_RETURNS);
    glutInitDisplayMode(GLUT_RGB | GLUT_DOUBLE);
    glutInitWindowSize(static_cast<int>(width * state.zoom), static_cast<int>(height * state.zoom));
    glutInitWindowPosition(50, 50);
    glutCreateWindow("C++ Ray Tracer By Janssens Arthur");
    glutDisplayFunc(display);
    glutKeyboardFunc(keyboard);
    glutTimerFunc(50, timer, 0);

    Image result;
    std::thread worker([&] {
        result = renderer.render(
            [&](const Tile& t, const Image& img) {
                std::lock_guard<std::mutex> lock(state.mutex);
                for (int y = t.y0; y < t.y1; ++y)
                    for (int x = t.x0; x < t.x1; ++x)
                        for (int c = 0; c < 3; ++c) {
                            const double v = std::clamp(img.at(x, y)[c], 0.0, 1.0);
                            state.rgb[(static_cast<size_t>(y) * width + x) * 3 + c] = static_cast<unsigned char>(v * 255 + 0.5);
                        }
                ++state.tilesDone;
                state.dirty = true;
            },
            &state.cancel);
        state.finished = true;
        state.dirty = true;
    });

    glutMainLoop();  // returns when the window is closed or Esc is pressed
    if (!state.finished) {
        std::fprintf(stderr, "\npreview closed; stopping the render\n");
        state.cancel = true;
    }
    worker.join();
    g_state = nullptr;
    return result;
}

}  // namespace rt
