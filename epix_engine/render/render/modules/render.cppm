module;
#include <epix/common.hpp>
#ifndef EPIX_IMPORT_STD
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <future>
#include <memory>
#include <ranges>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#endif
#include <spdlog/spdlog.h>

#include <glm/ext.hpp>
#include <glm/glm.hpp>

export module epix.render;
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.ecs;
import epix.app;
import epix.extract;
import epix.assets;
import epix.shader;
import epix.mesh;
import BS.thread_pool;
import webgpu;
extern "C++" {
#include <epix/render.hpp>
}
