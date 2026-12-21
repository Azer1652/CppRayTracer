# CppRayTracer

![A sunlit Greek temple on the sea: fluted columns, a reflecting pool, glass lanterns and a gold sphereflake](docs/images/temple.jpg)

A multi-threaded CPU ray tracer with constructive solid geometry, written by
**Janssens Arthur** as a bachelor thesis (2016–2017) and reworked in 2026. It
reads scenes in its own small scene language (`.sdl`), traces them with
Whitted-style recursive ray tracing and writes PNG, JPG, BMP, TGA or PPM images,
optionally showing the image in a window while it renders.

**[Try it in your browser](https://azer1652.github.io/CppRayTracer/)**: the same
renderer on your GPU with WebGPU, or compiled to WebAssembly on every CPU core,
with every scene below and an editor (see [the web version](#the-web-version)).

* Spheres, boxes, cylinders, cones and planes, freely scaled, rotated and moved
* Constructive solid geometry: union, difference and intersection of any of them, nested as deep as you like
* Triangle meshes from OBJ and PLY files (the Stanford dragon, 871,414 triangles, renders in seconds)
* Phong materials with reflection, refraction (Fresnel, total internal reflection), coloured glass and transparent shadows
* Textures (PNG, JPG, BMP, TGA) with planar, box, spherical and cylindrical mapping, a 3D checkerboard and procedural ripples
* Anti-aliasing, soft shadows from spherical lights and depth of field
* A BVH (bounding volume hierarchy) over the scene and inside every mesh
* Runs on Windows, Linux, macOS and in the browser, on the CPU (WebAssembly) or the GPU (a WebGPU compute shader); tested with unit tests, scene tests and sanitizers in CI

## The big scenes

One remark on the original thesis was that there were no really big scenes.
These three are generated or downloaded by scripts in `RayTracer/tools`.

| | |
|---|---|
| ![Temple](docs/images/temple.jpg) | **Temple** (`scenes/Temple.sdl`) — 8,038 objects: 32 Doric columns, each a cylinder with 20 flutes carved out of it by CSG, an entablature with triglyphs and dentils, a reflecting pool with rippled water, 16 glass lanterns, four amphora meshes and a gold [sphereflake](https://en.wikipedia.org/wiki/Sphereflake) of 7,381 spheres. Evening sun with soft shadows, a sky gradient and the sea. |
| ![Gallery](docs/images/gallery.jpg) | **Gallery** (`scenes/Gallery.sdl`) — 8,121 objects: a copper Menger sponge built from 8,000 boxes, a mirror wall, CSG sculptures in ruby and sapphire glass, a chrome torus-knot mesh and a spiral of glass and chrome spheres. |
| ![Dragon](docs/images/dragon.jpg) | **Dragon** (`scenes/Dragon.sdl`) — the [Stanford dragon](http://graphics.stanford.edu/data/3Dscanrep/) three times, in green glass, gold and silver: 2.6 million triangles that share one copy of the mesh in memory. The model is not part of this repository; `python3 tools/fetch_dragon.py` downloads it. |

Render times at 1920×1080 on 4 cores of a cloud VM, with 2 shadow rays per
light: Temple 4 min 18 s and Gallery 6 min 32 s at 64 samples per pixel, Dragon
13 min 24 s at 36 samples per pixel and depth 10 (1.4 billion rays).

The 27 scenes of the original thesis are in `scenes/classic`. They still parse
and render; the renders differ from 2017 where 2017 was wrong (see
[what changed](#what-changed-since-2017)).

![The original scenes, rendered in 2017 and now](docs/images/classic.jpg)

## Building

You need CMake 3.16 or newer and a C++17 compiler (Visual Studio 2019+, GCC 9+
or Clang 10+). There are no other dependencies: image loading and writing use
the bundled [stb](https://github.com/nothings/stb) headers.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
ctest --test-dir build -C Release        # unit tests + every bundled scene
```

The live preview window (`--preview`) is built in when CMake finds OpenGL and
[freeglut](https://freeglut.sourceforge.net/) (`apt install freeglut3-dev`,
`vcpkg install freeglut`, ...); without them the renderer is built without it.

| CMake option | Default | |
|---|---|---|
| `RT_PREVIEW` | `ON` | build the live preview window if OpenGL and freeglut are found |
| `RT_BUILD_TESTS` | `ON` | build `rt_tests` and register the scene tests with CTest |
| `RT_SANITIZE` | `OFF` | build with AddressSanitizer and UndefinedBehaviorSanitizer (GCC/Clang) |

## Rendering

```
raytracer <scene.sdl> [options]
  -o, --output FILE      image to write (.png .ppm .bmp .tga .jpg); default <scene>.png
  -s, --size WxH         image size in pixels (default 800x800)
  -n, --samples N        samples per pixel: anti-aliasing, soft shadows, depth of field (default 1)
  -d, --depth N          maximum reflection/refraction depth (default 4)
  -t, --threads N        worker threads (default: all cores)
      --light-samples N  shadow rays per area light per sample (default 1)
      --no-shadows       disable shadow rays
      --gamma G          display gamma for the output file (default 1.0, as in 2017)
      --no-clamp         do not clamp every bounce to [0,1]
      --min-weight W     skip reflections/refractions that change the pixel by less than W
                         (default 0.002; 0 traces every bounce up to --depth)
      --seed N           random seed (default 1)
      --preview          show a window while rendering
  -q, --quiet            no progress output
```

For example:

```sh
cd RayTracer
../build/raytracer scenes/classic/Dice.sdl --preview
../build/raytracer scenes/Temple.sdl -s 1920x1080 -n 64 --light-samples 2 -d 6 -o temple.png
python3 tools/fetch_dragon.py && ../build/raytracer scenes/Dragon.sdl -s 1280x720 -n 16 -d 10
```

With the default settings (1 sample per pixel, depth 4, gamma 1.0) the classic
scenes look like they did in 2017. Rendering is deterministic: the same
scene, settings and seed always give the same image, whatever the number of threads.

## The web version

[azer1652.github.io/CppRayTracer](https://azer1652.github.io/CppRayTracer/) runs
the renderer in the browser. Pick a scene or open your own, edit it, and render
it with your choice of size, samples and bounces; parse errors link to the line
in the editor. Meshes and textures can be dropped onto the page (the Stanford
dragon too, after `fetch_dragon.py`). Nothing is uploaded: everything runs on
your own computer.

The C++ code is compiled to WebAssembly with [Emscripten](https://emscripten.org/)
(`RayTracer/src/web/WebApi.cpp` is the interface). The page starts one Web
Worker per CPU core, each with its own copy of the renderer and the scene, and
hands out 32×32 tiles from the centre outwards: first a quick pass at one sample
per pixel, then the real one. Every pixel has its own random sequence, so the
image does not depend on which worker renders which tile, and it is the same,
byte for byte, as the desktop program's. CI checks that on every push
(`web/test/compare.mjs`), and `.github/workflows/pages.yml` publishes the site.
In Chromium it renders about 1.5 times slower than the native build.

### On the GPU

In browsers with WebGPU the page can render on the GPU instead. The *Renderer*
setting is *Automatic* by default: a render starts on the GPU, and if it is not
done soon the page also measures the CPU on the same scene and goes on with the
faster one (`?engine=gpu` or `?engine=cpu` in the address chooses one). The C++
code still reads the scene: `GpuScene` (`RayTracer/src/render/GpuScene.cpp`)
flattens it into six arrays the GPU can read: the BVHs, the objects with their
inverse transforms, the triangles and normals of the meshes (one BVH per mesh,
shared by its instances), the materials, and the lights, textures and CSG
programs. `web/trace.wgsl` is the renderer ported to WGSL compute shaders: the
same intersection code, the same shading, and every bounce still clamped as in
2017. The image is sampled one pass after another, so it sharpens while you
watch.

A straight port was slow, on a phone about ten times slower than its CPU. A GPU
runs 64 or 128 threads in lockstep, each with a handful of registers; what
does not fit goes to memory, which on a phone is the main memory. So the shader
is built around that:

* **Two small kernels instead of one large one.** `traceRays` finds what a ray
  hits; `shade` works out the next ray a path needs. They take turns over a pool
  of 65,536 paths kept in a buffer. A path that is done makes room for the next
  pixel, so threads do not wait for the longest path in their group. When no
  pixels are left, the paths still going are gathered every few steps, so that
  the last few do not keep the whole pool running.
* **No stack for the BVH.** A node holds the boxes of both its children and the
  index of its parent, and one bit per level remembers whether the farther child
  is still to be visited. The BVH builder keeps to 32 levels.
* **No lists for CSG.** The CPU merges lists of intervals along the ray. The
  shader asks a solid instead whether the ray is inside it just after some time,
  and before what time that cannot change; it goes from one such time to the
  next until the answer changes. That needs no arrays at all, and a ray that
  misses a column never looks at its twenty flutes.
* **Only what the scene needs.** Scenes without meshes or CSG get a kernel
  without the code for them.
* **Work sent ahead**, in batches of about 30 ms, so the GPU never waits for the
  page.

What that does, according to Mesa's compiler for the Adreno 830 (the GPU of a
Galaxy S25), and in a test on SwiftShader, a GPU emulated on the CPU:

| | one kernel | two kernels |
|---|---|---|
| Instructions to trace a ray | 17,169 (all in one) | 2,231 (+ 4,667 to shade) |
| Loads and stores to private memory in the code | 3,310 | 0 |
| Registers | 48 (all there are) | 24 (19 to shade) |
| Groups of threads a core runs at once | 4 | 8 (10 to shade) |
| Threads with work to do, Temple / Gallery | 53% / 43% | 94% / 92% |
| Temple, 320×180, 4 samples, SwiftShader | 20.8 s | 7.2 s |
| Gallery, 320×180, 4 samples, SwiftShader | 34.2 s | 7.3 s |

CSG trees become small programs. Chains of the same operation (a cube minus
three cylinders, a union of forty spheres) are flattened, so a tree needs to
hold as many intermediate results as it has *alternations* of operations, not
levels; the shader holds four, which is more than any scene here needs. A scene
that needs more, or that does not fit in the GPU's memory, is rendered on the
CPU, with a note saying why.

The GPU computes in 32-bit floats and draws its own random numbers, so its
images are not byte for byte the desktop program's: a few pixels on the edges of
shapes differ, and soft shadows and anti-aliasing have different noise. CI
checks both (`web/test/gpu.mjs`, in headless Chromium on SwiftShader, a GPU
emulated on the CPU): scenes lit by point lights must match the native images
except on a few edge pixels, and noisy scenes may differ from the native image
by no more than a second native image with another random seed does. Unit
tests also trace rays through the flattened arrays with the shader's algorithms
and check every hit against the C++ scene. The shader is also valid for naga,
the WGSL compiler of Firefox and wgpu.

To build and serve it yourself (Ubuntu 24.04: `apt install emscripten`, or the
[emsdk](https://emscripten.org/docs/getting_started/downloads.html)):

```sh
emcmake cmake -S . -B build-web -DCMAKE_BUILD_TYPE=Release
cmake --build build-web
python3 web/build_site.py build-web site
python3 -m http.server -d site 8000        # then open http://localhost:8000
```

To run the GPU test: `npm install playwright && npx playwright install chromium`,
then `node web/test/gpu.mjs site build/raytracer` (with the native program built
in `build/`).

## The scene language

A scene is a list of blocks inside `OBJECTS[ ... ]`. Keywords are not case
sensitive; `//`, `#` and `/* */` start comments. A section can be written
the 2017 way, one value per line, or compactly:

```
POSITION(
    x=0;
    y=1;
    z=0;
)
POSITION(0 1 0)
```

A complete scene, `scenes/Example.sdl`:

```
OBJECTS[
    CAMERA{ POSITION(0 2 -6) LOOKAT(0 1 0) UP(0 1 0) fov=50; }
    LIGHT{ POSITION(-4 8 -6) COLOR(1 1 1) radius=0.5; }
    SCENE{ AMBIENT(0.4 0.4 0.4) BACKGROUND(0.2 0.3 0.6) HORIZON(0.9 0.8 0.7) }

    MATERIAL red( WALL; diffuse=0.8 0.1 0.1; )

    PLANE{ MATERIAL(CHECKER; diffuse=0.8;) }
    SPHERE{ POSITION(-1.2 1 0) MATERIAL(GLASS) }
    BOOL< SUBSTRACT:
        BAR{}
        SPHERE{ DIMENSIONS(1.3 1.3 1.3) }
        POSITION(1.5 1 1) ROTATION(0 30 0) MATERIAL(red)
    >
]
```

![The example scene: a glass sphere and a red box with a sphere cut out of it on a checkerboard](docs/images/example.jpg)

### Camera, lights and settings

| Block | Contents |
|---|---|
| `CAMERA{ }` | `POSITION`, `LOOKAT`, `UP`; `fov=` vertical field of view in degrees (90); `aperture=` lens radius for depth of field (0 = sharp); `focus=` focus distance (default: the distance to `LOOKAT`) |
| `LIGHT{ }` | `POSITION`, `COLOR(r g b)`; `radius=` makes it a spherical light with soft shadows; `intensity=` multiplies the colour. Any number of lights. |
| `SCENE{ }` | `AMBIENT(r g b)` ambient light (0.8); `BACKGROUND(r g b)` colour of rays that hit nothing; `HORIZON(r g b)` turns the background into a sky that fades from this colour at the horizon to `BACKGROUND` overhead; `ior=` refractive index of the air (1.000293) |

### Objects

| Object | Shape before its transform |
|---|---|
| `SPHERE{ }` | sphere of radius 1 around the origin |
| `BAR{ }` (or `BOX`, `CUBE`) | box from −1 to 1 on every axis |
| `CYLINDER{ }` | radius 1 around the z axis, from z = 0 to z = 1, closed |
| `CONE{ }` | apex at the origin, opening along +z to radius 1 at z = 1, closed |
| `PLANE{ }` | the plane y = 0; everything below it is inside (so it works in `BOOL`) |
| `MESH{ file=model.obj; }` | a triangle mesh from an OBJ or PLY file (`smooth=1` interpolates normals); found next to the scene or in `meshes/` |

Every object takes `DIMENSIONS(a b c)` (a scale along x, y and z),
`ROTATION(a b c)` (degrees around x, then y, then z) and `POSITION(x y z)`,
applied in that order, and a `MATERIAL(...)`.

### Constructive solid geometry

```
BOOL< SUBSTRACT:  first  second  third ...  [POSITION(...) ROTATION(...) DIMENSIONS(...) MATERIAL(...)] >
```

`ADD` (or `UNION`), `SUBSTRACT` (`SUBTRACT`, `DIFFERENCE`) and `MULTIPLY`
(`INTERSECT`, `INTERSECTION`) take two or more children: `SUBSTRACT` removes all
others from the first. Children can be any solid, including other `BOOL`s. The
transform of the `BOOL` applies to all of its children, and a `MATERIAL` on the
`BOOL` replaces the materials of its children.

### Materials

`MATERIAL( ... )` starts from a preset or a named material and changes keys:

| Key | |
|---|---|
| `WALL`, `MIRROR`, `GLASS`, `CHECKER` | the presets of the thesis (`GLASS` now uses Fresnel reflection) |
| `ambient=`, `diffuse=`, `specular=`, `emissive=` | colours, `r g b` or one value; the 2017 keys `diffuseR=` etc. also work |
| `shininess=` (`specularExponent=`) | size of the highlight (20) |
| `reflectivity=`, `reflectTint=` | mirror reflection and its colour (gold, copper, ...) |
| `transparency=`, `ior=`, `tint=`, `fresnel=` | refraction, the refractive index, the colour of the glass, angle-dependent reflection |
| `texture=file.png`, `mapping=`, `textureScale=`, `textureType=emissive` | an image instead of the diffuse (or emissive) colour; mapping `planar` (2017), `box`, `spherical` or `cylindrical` |
| `checker=1`, `checkerScale=`, `checkerFactor=` | 3D checkerboard: cells per unit (4), brightness of the dark cells (0.4) |
| `bump=`, `bumpScale=` | procedural ripples on the surface (water, hammered metal) |

`MATERIAL name( ... )` at the top level defines a material; `MATERIAL(name)` uses
it and `MATERIAL(name; shininess=50;)` uses a changed copy.

## Tools

All in `RayTracer/tools`, Python 3 with only the standard library.

* `generate_showcase.py` writes `Temple.sdl`, `Gallery.sdl` and the meshes they use. Change the script to change the scenes; `--flake` and `--menger` set their size.
* `fetch_dragon.py` downloads the Stanford dragon (`--res 2..4` for the lighter versions Stanford provides; `--mirror npm` if Stanford's site is unreachable).
* `migrate_2017_scene.py` converts scenes written for the 2017 program (it was used on `scenes/classic`).

## What changed since 2017

The 2026 rework kept the scene language, the materials and the look of the
thesis, and rewrote the rest. These were the problems in the original:

* **Refraction bent light the wrong way.** The sign of one term in Snell's law was flipped, so even glass with the same index as the air bent rays. A unit test now checks the angle and that index-matched glass is invisible.
* **Wrong normals.** The normal where a ray leaves a sphere was computed from the wrong point, and normals were transformed with the object matrix instead of its inverse transpose, so stretched spheres (ellipsoids) were lit as if they were round.
* **Rotation before scale.** Objects were rotated and then scaled, which shears a rotated box into a parallelogram. Objects now scale first; `migrate_2017_scene.py` reordered the dimensions of the classic scenes, so they still mean what they meant.
* **Constructive solid geometry** gave wrong results in some cases (the `MULTIPLY` in `BoolObjCubeTest`) and allocated memory on every hit. It is now done with intervals along the ray (Roth, 1982), which is exact for any nesting.
* **Memory leaks and undefined behaviour**: rays allocated with `new` and never freed, `new[]` released with `delete`. The code now uses value types and no manual memory management, and CI runs the tests and every scene under AddressSanitizer, LeakSanitizer and UndefinedBehaviorSanitizer.
* **Cones had no base**, and the `CHECKERS` preset was commented out.
* **Speed.** A BVH replaced testing every ray against every object: the classic scenes render 2 to 9 times faster and use 9 to 20 times less memory (`SphereScene`, 400×400: 1.11 s and 83 MB before, 0.13 s and 9 MB now).
* **Portability.** The Windows-only Eclipse project (`windows.h`, GLUT) became a CMake project with `std::thread` that builds on Windows, Linux and macOS.

New since 2017: anti-aliasing, soft shadows, depth of field, Fresnel and total
internal reflection, coloured transparent shadows, meshes, PNG/JPG textures and
mappings, ripples, sky gradients, metal tints, named materials, a parser that
reports errors with line and column, and the scripts and scenes above.

### Layout

```
CMakeLists.txt             build for the library, the program and the tests
RayTracer/src/math         vectors, matrices, transforms, random numbers
RayTracer/src/geometry     rays, bounding boxes, primitives, CSG, meshes, BVH
RayTracer/src/scene        camera, lights, materials, textures, the scene
RayTracer/src/render       the renderer, images, and the scene flattened for the GPU
RayTracer/src/sdl          the scene language parser
RayTracer/src/app          command line program and preview window
RayTracer/src/web          the WebAssembly interface for the web version
RayTracer/tests            unit tests
RayTracer/scenes           showcase scenes, classic/ (2017), textures/, meshes/
RayTracer/tools            scene generator, dragon download, 2017 scene migration
RayTracer/third_party/stb  stb_image and stb_image_write
web/                       the web version: page, Web Worker, WebGPU renderer
                           (gpu.js, trace.wgsl), site builder, tests
```

## Credits

* Ray tracer: Janssens Arthur, bachelor thesis, 2016–2017.
* [stb_image and stb_image_write](https://github.com/nothings/stb) by Sean Barrett and contributors, public domain (or MIT).
* The Stanford dragon is from the [Stanford 3D Scanning Repository](http://graphics.stanford.edu/data/3Dscanrep/), Stanford Computer Graphics Laboratory. It is not included here and has its own terms of use.
