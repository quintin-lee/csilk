#pragma once
/**
 * @file otlp_internal.h
 * @brief Module-private OTLP serialization helpers (csilk_observability).
 *
 * Formerly exported as csilk_otlp_exporter_export_json() and
 * csilk_otlp_export_span_json(); internalized during the SOVERSION 4 API
 * convergence.  Applications receive serialized OTLP/JSON through
 * csilk_otlp_exporter_set_flush_cb().  Not installed.
 *
 * @copyright MIT License
 */

#include <stddef.h>

#include "csilk/observability/otlp_trace.h"

CSILK_INTERNAL int
_csilk_otlp_exporter_export_json(csilk_otlp_exporter_t* exp, char* out_buf, size_t buf_size);
CSILK_INTERNAL int _csilk_otlp_export_span_json(const csilk_otlp_span_t* span,
                                                char*                    out_buf,
                                                size_t                   cap,
                                                size_t*                  out_len);
