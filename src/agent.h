#ifndef TATTIE_AGENT_H
#define TATTIE_AGENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "jsonc.h"
#include "strbuf.h"

#define TT_AGENT_SKILL_PATH ".claude/skills/tattie/SKILL.md"
#define TT_AGENT_SETTINGS_PATH ".claude/settings.json"
#define TT_AGENT_BINARY_PATH "build/debug/tattie"
#define TT_AGENT_STATE_DIR "build/agent"
#define TT_AGENT_SHOTS_DIR "build/shots"

typedef enum TtSkillState {
    TT_SKILL_CURRENT,
    TT_SKILL_GENERATED,
    TT_SKILL_MODIFIED
} TtSkillState;

uint64_t tt_agent_hash(const char *data, size_t len);
bool tt_agent_text_equal(const char *a, size_t a_len, const char *b, size_t b_len);
bool tt_agent_skill_render(TtStrBuf *out);
TtSkillState tt_agent_skill_classify(const char *existing, size_t len, const char *rendered,
                                     size_t rendered_len);

char *tt_agent_find_root(const char *start);
char *tt_agent_hook_root(const TtJsoncValue *input);
char *tt_agent_join(const char *root, const char *relative);
const char *tt_agent_relative(const char *root, const char *path);

int tt_agent_hook_post_tool_use(bool json_mode);
int tt_agent_hook_stop(bool json_mode);
int tt_agent_hook_session_start(bool json_mode);

#endif
