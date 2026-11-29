/**
 * @file ext_registry.h
 * @brief Unified internal name -> value/vtable extension registry.
 *
 * Replaces separate ad-hoc registries (observability collectors/routes,
 * cross-plugin service locator, AI tool registry) with a single thread-safe,
 * scope- and namespace-partitioned registry living in csilk_base.
 *
 * @copyright MIT License
 */

#ifndef CSILK_EXT_REGISTRY_H
#define CSILK_EXT_REGISTRY_H

#include <stdbool.h>
#include <stddef.h>

#include "csilk/core/types.h"

typedef struct csilk_ext_registry_s csilk_ext_registry_t;

/** @brief Optional entry destructor invoked outside the registry mutex. */
typedef void (*csilk_ext_dtor_fn)(const void* value, void* user_data);

/** @brief Visitor callback invoked outside the registry mutex during foreach. */
typedef void (*csilk_ext_visit_fn)(const char* name, const void* value, void* user_data, void* ctx);

/** @brief Short synchronous reader callback invoked while holding the registry mutex. */
typedef int (*csilk_ext_read_fn)(const void* value, void* user_data, void* ctx);

CSILK_INTERNAL csilk_ext_registry_t* _csilk_ext_registry_new(void);
CSILK_INTERNAL void                  _csilk_ext_registry_free(csilk_ext_registry_t* reg);
CSILK_INTERNAL csilk_ext_registry_t* _csilk_ext_registry_global(void);

CSILK_INTERNAL int    _csilk_ext_registry_register(csilk_ext_registry_t* reg,
                                                   const void*           scope,
                                                   const char*           ns,
                                                   const char*           name,
                                                   const void*           value,
                                                   void*                 user_data,
                                                   csilk_ext_dtor_fn     dtor,
                                                   bool                  overwrite);
CSILK_INTERNAL int    _csilk_ext_registry_get(csilk_ext_registry_t* reg,
                                              const void*           scope,
                                              const char*           ns,
                                              const char*           name,
                                              const void**          out_value,
                                              void**                out_user_data);
CSILK_INTERNAL int    _csilk_ext_registry_read(csilk_ext_registry_t* reg,
                                               const void*           scope,
                                               const char*           ns,
                                               const char*           name,
                                               csilk_ext_read_fn     reader,
                                               void*                 ctx);
CSILK_INTERNAL int    _csilk_ext_registry_unregister(csilk_ext_registry_t* reg,
                                                     const void*           scope,
                                                     const char*           ns,
                                                     const char*           name);
CSILK_INTERNAL void   _csilk_ext_registry_clear_scope(csilk_ext_registry_t* reg, const void* scope);
CSILK_INTERNAL void   _csilk_ext_registry_foreach(csilk_ext_registry_t* reg,
                                                  const void*           scope,
                                                  const char*           ns,
                                                  csilk_ext_visit_fn    visitor,
                                                  void*                 ctx);
CSILK_INTERNAL size_t _csilk_ext_registry_count(csilk_ext_registry_t* reg,
                                                const void*           scope,
                                                const char*           ns);

#endif /* CSILK_EXT_REGISTRY_H */
