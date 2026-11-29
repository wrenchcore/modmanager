#include "bus/native/bus.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
            failures++;                                                 \
        }                                                               \
    } while (0)

/* Answers "Same" with its argument's "folder", "Caller" with the caller, fails anything else. */
static int handler(const char *caller, const char *method, mpack_node_t args, mpack_writer_t *result, char *err,
                   size_t errlen) {
    if (strcmp(method, "Caller") == 0) {
        mpack_write_cstr(result, caller);
        return 0;
    }
    if (strcmp(method, "Same") != 0) {
        snprintf(err, errlen, "no method %s", method);
        return -1;
    }
    char folder[64];
    mpack_node_copy_utf8_cstr(mpack_node_map_cstr(args, "folder"), folder, sizeof folder);
    mpack_write_cstr(result, folder);
    return 0;
}

static const bus_service service = {"echo", handler};

static size_t call_body(const char *method, const char *folder, char **out) {
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, out, &size);
    mpack_start_map(&w, 2);
    mpack_write_cstr(&w, "m");
    mpack_write_cstr(&w, method);
    mpack_write_cstr(&w, "a");
    mpack_start_map(&w, 1);
    mpack_write_cstr(&w, "folder");
    mpack_write_cstr(&w, folder);
    mpack_finish_map(&w);
    mpack_finish_map(&w);
    mpack_writer_destroy(&w);
    return size;
}

/* The answer's value under key, copied as a string. */
static void answer_string(const char *body, size_t len, const char *key, char *out, size_t size) {
    mpack_tree_t tree;
    mpack_tree_init_data(&tree, body, len);
    mpack_tree_parse(&tree);
    mpack_node_t value = mpack_node_map_cstr_optional(mpack_tree_root(&tree), key);
    out[0] = 0;
    if (mpack_node_type(value) == mpack_type_str) mpack_node_copy_utf8_cstr(value, out, size);
    mpack_tree_destroy(&tree);
}

static void test_frames(void) {
    bus_frame in = {.kind = BUS_CALL, .to = "modmanager", .from = "c7", .id = 1ull << 40, .body = "\x80", .body_len = 1};
    char *data;
    size_t len = bus_frame_write(&in, &data);
    CHECK(len == 4 + 1 + 1 + 10 + 1 + 2 + 8 + 1);
    CHECK((unsigned char)data[0] == len - 4);
    bus_frame out;
    CHECK(bus_frame_read(data + 4, len - 4, &out) == 0);
    CHECK(out.kind == BUS_CALL && strcmp(out.to, "modmanager") == 0 && strcmp(out.from, "c7") == 0);
    CHECK(out.id == in.id && out.body_len == 1 && out.body[0] == '\x80');
    CHECK(bus_frame_read(data + 4, 5, &out) == -1);
    free(data);
}

static void test_answers(void) {
    char *body, *answer;
    char got[64];
    size_t len = call_body("Same", "TrafficTweaks", &body);
    size_t answer_len = bus_answer(&service, "c7", body, len, &answer);
    answer_string(answer, answer_len, "r", got, sizeof got);
    CHECK(strcmp(got, "TrafficTweaks") == 0);
    free(body);
    free(answer);

    len = call_body("Caller", "", &body);
    answer_len = bus_answer(&service, "c7", body, len, &answer);
    answer_string(answer, answer_len, "r", got, sizeof got);
    CHECK(strcmp(got, "c7") == 0);
    free(body);
    free(answer);

    len = call_body("Drop", "TrafficTweaks", &body);
    answer_len = bus_answer(&service, "c7", body, len, &answer);
    answer_string(answer, answer_len, "e", got, sizeof got);
    CHECK(strcmp(got, "no method Drop") == 0);
    free(body);
    free(answer);

    answer_len = bus_answer(&service, "c7", "\xc0", 1, &answer);
    answer_string(answer, answer_len, "e", got, sizeof got);
    CHECK(strcmp(got, "the call names no method") == 0);
    free(answer);
}

/* bus_copy writes back the very bytes of every kind of value. */
static void test_copy(void) {
    char *original;
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, &original, &size);
    mpack_start_map(&w, 2);
    mpack_write_cstr(&w, "list");
    mpack_start_array(&w, 7);
    mpack_write_nil(&w);
    mpack_write_bool(&w, true);
    mpack_write_i64(&w, -5);
    mpack_write_u64(&w, 1ull << 40);
    mpack_write_double(&w, 0.5);
    mpack_write_bin(&w, "\x01\x02", 2);
    mpack_write_cstr(&w, "text");
    mpack_finish_array(&w);
    mpack_write_cstr(&w, "empty");
    mpack_start_map(&w, 0);
    mpack_finish_map(&w);
    mpack_finish_map(&w);
    CHECK(mpack_writer_destroy(&w) == mpack_ok);

    mpack_tree_t tree;
    mpack_tree_init_data(&tree, original, size);
    mpack_tree_parse(&tree);
    char *copy;
    size_t copy_size = 0;
    mpack_writer_init_growable(&w, &copy, &copy_size);
    bus_copy(&w, mpack_tree_root(&tree));
    CHECK(mpack_writer_destroy(&w) == mpack_ok);
    CHECK(copy_size == size && memcmp(copy, original, size) == 0);
    mpack_tree_destroy(&tree);
    free(original);
    free(copy);
}

int main(void) {
    test_frames();
    test_answers();
    test_copy();
    if (failures) return 1;
    printf("bus: all tests passed\n");
    return 0;
}
