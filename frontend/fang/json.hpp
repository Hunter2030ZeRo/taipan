#pragma once

#include <json-c/json.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

namespace fang {
// json-c children are borrowed on lookup and consumed on insertion.
struct Json {
    std::shared_ptr<json_object> data;
    explicit Json(json_object* value = nullptr) : data(value, json_object_put) {}
    Json(const std::string& value) : Json(json_object_new_string_len(value.data(), value.size())) {}
    Json(const char* value) : Json(json_object_new_string(value)) {}
    Json(int value) : Json(json_object_new_int(value)) {}
    Json(bool value) : Json(json_object_new_boolean(value)) {}

    json_object* raw() const { return data.get(); }
    bool is(json_type type) const { return json_object_is_type(raw(), type); }
    bool has(const char* key) const { return json_object_object_get_ex(raw(), key, nullptr); }
    Json operator[](const char* key) const { return Json(json_object_get(json_object_object_get(raw(), key))); }
    Json at(size_t i) const { return Json(json_object_get(json_object_array_get_idx(raw(), i))); }
    size_t size() const { return is(json_type_array) ? json_object_array_length(raw()) : 0; }
    std::string text() const {
        if (!is(json_type_string)) throw std::invalid_argument("expected a string");
        return {json_object_get_string(raw()), size_t(json_object_get_string_len(raw()))};
    }
    int number() const {
        if (!is(json_type_int)) throw std::invalid_argument("expected an integer");
        return json_object_get_int(raw());
    }
    std::string dump() const { return json_object_to_json_string_ext(raw(), JSON_C_TO_STRING_PLAIN); }
    void put(const std::string& key, const Json& value) const {
        json_object_object_add(raw(), key.c_str(), json_object_get(value.raw()));
    }
    bool yes() const { return is(json_type_boolean) && json_object_get_boolean(raw()); }
    void add(const Json& value) const { json_object_array_add(raw(), json_object_get(value.raw())); }
    static Json parse(const std::string& input) {
        std::unique_ptr<json_tokener, decltype(&json_tokener_free)> tok(json_tokener_new(), json_tokener_free);
        json_tokener_set_flags(tok.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
        Json result(json_tokener_parse_ex(tok.get(), input.data(), input.size()));
        if (json_tokener_get_error(tok.get()) != json_tokener_success) throw std::invalid_argument("invalid JSON");
        return result;
    }
};

inline Json obj(std::initializer_list<std::pair<const char*, Json>> fields) {
    Json result(json_object_new_object());
    for (const auto& [key, value] : fields)
        json_object_object_add(result.raw(), key, json_object_get(value.raw()));
    return result;
}
inline Json array(std::initializer_list<Json> items = {}) {
    Json result(json_object_new_array());
    for (const auto& value : items)
        result.add(value);
    return result;
}
} // namespace fang
