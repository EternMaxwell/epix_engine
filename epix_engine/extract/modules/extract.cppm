module;
#ifndef EPIX_IMPORT_STD
#include <concepts>
#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_set>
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
