#ifndef TATTIE_TEST_FILE_H
#define TATTIE_TEST_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "diag.h"
#include "jsonc.h"
#include "schema.h"

#define TT_TEST_FILE_VERSION 1
#define TT_TEST_EXTENSION ".test.jsonc"
#define TT_TEST_DEFAULT_TOLERANCE 1e-4
#define TT_TEST_HASH_DIGITS 16u
#define TT_TEST_SHOT_DEFAULT_WIDTH 480u
#define TT_TEST_SHOT_DEFAULT_HEIGHT 270u
#define TT_TEST_SHOT_MAX_SIZE 4096u
#define TT_TEST_SHOT_DEFAULT_THRESHOLD 0.03
#define TT_TEST_SHOT_DEFAULT_MAX_DIFF_RATIO 0.001

typedef enum TtExpectKind {
    TT_EXPECT_FIELD,
    TT_EXPECT_ALIVE,
    TT_EXPECT_ENTITY_COUNT,
    TT_EXPECT_HASH,
    TT_EXPECT_SHOT
} TtExpectKind;

typedef struct TtExpectation {
    TtExpectKind kind;
    uint32_t line;
    uint32_t col;
    const char *label;
    const char *entity;
    size_t entity_len;
    const TtComponentSchema *schema;
    const TtFieldDesc *field;
    const TtJsoncValue *expected;
    double tolerance;
    bool alive;
    uint64_t entity_count;
    char hash[TT_TEST_HASH_DIGITS + 1u];
    char *golden_path;
    char *style_path;
    uint32_t style_line;
    uint32_t style_col;
    const char *camera;
    uint32_t camera_line;
    uint32_t camera_col;
    uint32_t width;
    uint32_t height;
    double threshold;
    double max_diff_ratio;
} TtExpectation;

typedef struct TtTestCase {
    const char *name;
    uint32_t line;
    uint32_t col;
    uint64_t seed;
    uint32_t hz;
    uint64_t frames;
    TtExpectation *expectations;
    size_t expectation_count;
    size_t expectation_capacity;
    size_t shot_count;
} TtTestCase;

typedef struct TtTestFile {
    char *source;
    TtJsoncDoc *doc;
    char *scene_path;
    uint32_t scene_line;
    uint32_t scene_col;
    char *style_path;
    uint32_t style_line;
    uint32_t style_col;
    TtTestCase *cases;
    size_t case_count;
} TtTestFile;

bool tt_test_file_load(const char *path, TtTestFile *out, TtDiagnostics *diags);
bool tt_test_file_check_scene(const char *path, const TtTestFile *file, TtDiagnostics *diags);
void tt_test_file_free(TtTestFile *file);

#endif
