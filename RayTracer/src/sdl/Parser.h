// Parser for the thesis' scene description language (.sdl).
//
// Every scene written for the 2017 version is still accepted. On top of that
// the language is now whitespace-insensitive (one object per line is fine),
// supports comments, named materials, n-ary BOOL blocks with their own
// transform and material, and a few new blocks and keys. See README.md.
#pragma once

#include <stdexcept>
#include <string>
#include <vector>

namespace rt {

class Scene;

class ParseError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct ParseOutput {
    std::vector<std::string> warnings;
};

// Throws ParseError (with file:line:column) on malformed input.
ParseOutput parseSceneFile(const std::string& path, Scene& scene);

// `baseDir` is used to resolve texture and mesh file names.
ParseOutput parseSceneString(const std::string& text, const std::string& baseDir, Scene& scene,
                             const std::string& sourceName = "<string>");

}  // namespace rt
