#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <variant>
#include <vector>

namespace mt::bencode {

struct Value {
    using Integer = std::int64_t;
    using String = std::string;
    using List = std::vector<Value>;
    using Dict = std::map<String, Value>;

    std::variant<Integer, String, List, Dict> data;
};

}  // namespace mt::bencode