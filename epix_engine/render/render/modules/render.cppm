module;
#include <epix/common.hpp>
#ifndef EPIX_IMPORT_STD
#include <algorithm>
#include <array>
#include <atomic>
#include <tuple>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#endif
#include <spdlog/spdlog.h>
#include <stdexec/execution.hpp>

#include <glm/ext.hpp>
#include <glm/glm.hpp>

export module epix.render;
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.ecs;
import epix.app;
import epix.extract;
import epix.camera;
import epix.transform;
import epix.window;
import epix.assets;
import epix.image;
import epix.shader;
import BS.thread_pool;
import webgpu;
extern "C++" {
#include <epix/render.hpp>
#include <epix/render/window.hpp>
}
