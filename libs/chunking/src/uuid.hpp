#pragma once

#include <uuid/uuid.h>

#include <string>

namespace kb::chunking {

inline std::string makeUuid() {
    uuid_t id{};
    uuid_generate_random(id);
    char buf[37] = {};
    uuid_unparse_lower(id, buf);
    return std::string(buf);
}

} // namespace kb::chunking
