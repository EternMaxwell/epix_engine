module;
#ifndef EPIX_IMPORT_STD
#include <algorithm>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#endif
#include <epix/common.hpp>
export module epix.extract;
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.ecs;
import epix.app;
extern "C++" {
#include <epix/extract.hpp>
}
