// Utility helpers.
#include <string>

namespace util {

// Returns a greeting for the given name.
std::string greet(const std::string& name) {
    // Build the greeting.
    return "Hello, " + name;
}

} // namespace util
