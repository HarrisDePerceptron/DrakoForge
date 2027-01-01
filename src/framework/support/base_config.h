#pragma once

#include "app_namespace.h"

#include <glaze/glaze.hpp>

#include <concepts>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace APP_NAMESPACE {

namespace config_detail {

inline std::string_view trim(std::string_view value) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = value.find_first_not_of(whitespace);
    if (first == std::string_view::npos)
        return {};
    return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

inline bool valid_environment_name(std::string_view name) {
    constexpr std::string_view characters =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789";
    return !name.empty() && !(name.front() >= '0' && name.front() <= '9') &&
           name.find_first_not_of(characters) == std::string_view::npos;
}

inline std::string read_json_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input)
        throw std::runtime_error("could not open " + path.string());
    return {std::istreambuf_iterator<char>(input), {}};
}

inline std::string environment_name(std::string_view parent,
                                    std::string_view key) {
    std::string name(parent);
    name += '_';
    for (const char character : key) {
        if (character >= 'a' && character <= 'z') {
            name += static_cast<char>(character - 'a' + 'A');
        } else {
            name += character;
        }
    }
    return name;
}

struct EnvAssignment {
    std::string value;
    std::size_t line{};
};

using Dotenv = std::map<std::string, EnvAssignment>;

template <class T>
void apply_environment(T& config, std::string_view parent, Dotenv& dotenv,
                       bool use_dotenv = true) {
    std::size_t index = 0;
    glz::for_each_field(config, [&](auto& field) {
        const auto name =
            environment_name(parent, glz::reflect<T>::keys[index++]);
        const auto* process_value = std::getenv(name.c_str());
        // Remove reflected settings so they cannot become process overrides on
        // a subsequent load. A process parent masks the dotenv subtree.
        const auto assignment = dotenv.extract(name);
        const auto* configured = process_value;
        if (!configured && use_dotenv && !assignment.empty())
            configured = assignment.mapped().value.c_str();
        using Field = std::remove_cvref_t<decltype(field)>;
        if (configured) {
            if constexpr (std::same_as<Field, std::string> ||
                          std::same_as<Field, std::optional<std::string>>) {
                field = std::string(configured);
            } else {
                const std::string_view json(configured);
                Field replacement{};
                if (glz::validate_json(json) ||
                    glz::read_json(replacement, json))
                    throw std::runtime_error("invalid value for " + name);
                field = std::move(replacement);
            }
        }
        if constexpr (glz::reflectable<Field>)
            apply_environment(field, name, dotenv,
                              use_dotenv && !process_value);
    });
}

template <class Accept>
void read_environment(const std::filesystem::path& env_path, Accept accept) {
    if (!std::filesystem::exists(env_path))
        return;
    std::ifstream input(env_path);
    if (!input)
        throw std::runtime_error("could not open .env");

    std::size_t line_number = 0;
    std::string line;
    while (std::getline(input, line)) {
        ++line_number;
        const auto assignment = config_detail::trim(line);
        if (assignment.empty() || assignment.starts_with('#'))
            continue;

        const auto equal = assignment.find('=');
        const auto name = config_detail::trim(assignment.substr(0, equal));
        if (equal == std::string_view::npos ||
            !config_detail::valid_environment_name(name) ||
            assignment.contains('\0')) {
            throw std::runtime_error("invalid .env assignment on line " +
                                     std::to_string(line_number));
        }

        auto value = config_detail::trim(assignment.substr(equal + 1));
        if (value.starts_with('"') || value.starts_with('\'')) {
            if (value.size() < 2 || value.back() != value.front()) {
                throw std::runtime_error("unclosed .env quote on line " +
                                         std::to_string(line_number));
            }
            value = value.substr(1, value.size() - 2);
        }

        accept(name, value, line_number);
    }
    if (input.bad())
        throw std::runtime_error("could not read .env");
}

inline void export_environment(const std::string& name,
                               const std::string& value, std::size_t line) {
    if (setenv(name.c_str(), value.c_str(), 0) != 0)
        throw std::runtime_error("could not load .env assignment on line " +
                                 std::to_string(line));
}

template <typename T> void validate(const T& config) {
    if constexpr (requires {
                      { config.validate() } -> std::same_as<void>;
                  })
        config.validate();
}

template <glz::reflectable T>
T read_config(const std::filesystem::path& path, Dotenv dotenv) {
    const auto json = read_json_file(path);
    T config{};
    if (glz::validate_json(json) || glz::read_json(config, json)) {
        throw std::runtime_error("invalid config.json fields or JSON syntax");
    }

    apply_environment(config, "APP", dotenv);
    for (const auto& [name, assignment] : dotenv)
        export_environment(name, assignment.value, assignment.line);
    config_detail::validate(config);
    return config;
}

}

inline void load_environment(const std::filesystem::path& env_path) {
    config_detail::read_environment(
        env_path, [](auto name, auto value, auto line) {
            config_detail::export_environment(std::string(name),
                                              std::string(value), line);
        });
}

template <glz::reflectable T> T read_config(const std::filesystem::path& path) {
    return config_detail::read_config<T>(path, {});
}

template <glz::reflectable T> T load_config(const std::filesystem::path& root) {
    config_detail::Dotenv dotenv;
    config_detail::read_environment(
        root / ".env", [&dotenv](auto name, auto value, auto line) {
            dotenv.try_emplace(
                std::string(name),
                config_detail::EnvAssignment{std::string(value), line});
        });
    return config_detail::read_config<T>(root / "config.json",
                                         std::move(dotenv));
}

}
