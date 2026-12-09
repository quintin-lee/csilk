#pragma once
/**
 * @file csilk/core/sys_io.h
 * @brief Portable async I/O abstraction over libuv.
 *
 * Exposes a unified set of typedefs, macros, and inline wrappers around the
 * libuv event loop and handle types.
 *
 * @copyright MIT License
 */

#include "csilk/core/sys_io_backend.h"
#include "csilk/core/sys_io_compat.h"
