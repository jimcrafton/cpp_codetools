#pragma once

// What a class inherits that its own code can call: its base classes and their public and protected methods. Answered
// from the project index when it holds every base, else from a libclang parse of the class's header.

#include <cstddef>
#include <string>
#include <vector>

#include "cpptools/projectindex.h"

namespace cpptools {

struct ApiMethod {
    std::string name;
    std::string signature;   // "bool close(int code) const"
    Access access = Access::Public;
};

struct ClassApi {
    std::string name;        // qualified: "newui::RootController"
    std::vector<ApiMethod> methods;
    bool cut = false;        // it has more than ClassApiLimits::maxMethods
};

struct ClassApiLimits {
    std::size_t maxClasses = 8;
    std::size_t maxMethods = 60;   // per class
};

// The base classes of `className` (nearest first, each once), from the index. False when the class or any base is not
// indexed, or a base is not a plain class (a template argument, a dependent type): then parse instead.
bool baseClassApi(const ProjectIndex& index, const std::string& className, std::vector<ClassApi>& out,
                  const ClassApiLimits& limits = {});

// The same from a libclang parse of `text` as the file `path` (it need not be saved), with compile `args`. Empty when the
// class isn't defined there or its bases can't be resolved (a missing #include).
std::vector<ClassApi> baseClassApi(const std::string& path, const std::string& text, const std::string& className,
                                   const std::vector<std::string>& args, const ClassApiLimits& limits = {});

// The file that defines className (as a .newui names a component's class: "FormController" or "app::FormController"),
// for the document at documentPath: a class with exactly that qualified name first; else the only class of that short
// name; else, of several, the one defined under the document's folder, closest to it. Empty when none fits or the
// closest are equally close - the caller then guesses "<Class>.h" beside the document.
std::string classDefinitionFile(const ProjectIndex& index, const std::string& className, const std::string& documentPath);

} // namespace cpptools
