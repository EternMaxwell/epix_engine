module;
#include <epix/common.hpp>
#ifndef EPIX_IMPORT_STD
#include <algorithm>
#include <array>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#endif
#include <slang.h>
#include <zpp_bits.h>

#include <asio/awaitable.hpp>
#include <stdexec/execution.hpp>

export module epix.shader;
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.ecs;
import epix.app;
import epix.assets;
import webgpu;
extern "C++" {
#include <epix/shader.hpp>
}
