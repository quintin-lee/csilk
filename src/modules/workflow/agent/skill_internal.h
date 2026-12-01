#pragma once
/**
 * @file skill_internal.h
 * @brief Shared internal structures and helpers for Agent Skill implementation.
 * @copyright MIT License
 */

#include "csilk/drivers/ai/skill.h"
#include "csilk/core/types.h"

#define SKILL_REMOTE_DEFAULT_TIMEOUT_MS 30000

struct csilk_ai_skill_s {
    csilk_skill_meta_t     meta;
    csilk_skill_backend_t  backend;
    csilk_skill_load_fn    load;
    void*                  user_data;
    csilk_skill_exec_cfg_t exec_cfg;
};

CSILK_INTERNAL char* _csilk_skill_json_escape_result(const char* skill_name, const char* content);
