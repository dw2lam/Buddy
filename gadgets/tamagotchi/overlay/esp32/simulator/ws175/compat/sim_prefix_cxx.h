#pragma once
/*
 * sim_prefix.h for C++ firmware sources: its allocator/file macros (free,
 * remove, open, ...) would mangle the C++ library's own declarations, so the
 * library headers those sources use come first.
 */
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <string_view>
#include <type_traits>
#include "sim_prefix.h"
