#include "bus/native/bus.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define METHOD_MAX 128
#define ERROR_MAX 512

size_t bus_frame_write(const bus_frame *f, char **out) {
    size_t to = strlen(f->to), from = strlen(f->from);
    if (to > BUS_NAME_MAX || from > BUS_NAME_MAX) return 0;
    size_t rest = 1 + 1 + to + 1 + from + 8 + f->body_len;
    /* The reader on the other side drops the connection on a longer frame, as frame.go's does. */
    if (rest > BUS_FRAME_MAX) return 0;
    char *buf = malloc(4 + rest);
    if (!buf) return 0;
    char *p = buf;
    for (int i = 0; i < 4; i++) *p++ = (char)(rest >> (8 * i));
    *p++ = (char)f->kind;
    *p++ = (char)to;
    memcpy(p, f->to, to);
    p += to;
    *p++ = (char)from;
    memcpy(p, f->from, from);
    p += from;
    for (int i = 0; i < 8; i++) *p++ = (char)(f->id >> (8 * i));
    if (f->body_len) memcpy(p, f->body, f->body_len);
    *out = buf;
    return 4 + rest;
}

static int read_name(const char **p, const char *end, char *name) {
    if (*p >= end) return -1;
    size_t n = (unsigned char)**p;
    (*p)++;
    if ((size_t)(end - *p) < n) return -1;
    memcpy(name, *p, n);
    name[n] = 0;
    *p += n;
    return 0;
}

int bus_frame_read(const char *data, size_t len, bus_frame *f) {
    const char *p = data, *end = data + len;
    if (p >= end) return -1;
    f->kind = (uint8_t)*p++;
    if (read_name(&p, end, f->to) || read_name(&p, end, f->from) || end - p < 8) return -1;
    f->id = 0;
    for (int i = 0; i < 8; i++) f->id |= (uint64_t)(unsigned char)p[i] << (8 * i);
    p += 8;
    f->body = p;
    f->body_len = (size_t)(end - p);
    return 0;
}

size_t bus_hello_body(const bus_config *config, char **out) {
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, out, &size);
    mpack_start_map(&w, 2);
    mpack_write_cstr(&w, "services");
    mpack_start_array(&w, (uint32_t)config->service_count);
    for (size_t i = 0; i < config->service_count; i++) mpack_write_cstr(&w, config->services[i].name);
    mpack_finish_array(&w);
    mpack_write_cstr(&w, "topics");
    mpack_start_array(&w, (uint32_t)config->topic_count);
    for (size_t i = 0; i < config->topic_count; i++) mpack_write_cstr(&w, config->topics[i]);
    mpack_finish_array(&w);
    mpack_finish_map(&w);
    return mpack_writer_destroy(&w) == mpack_ok ? size : 0;
}

void bus_copy(mpack_writer_t *w, mpack_node_t node) {
    switch (mpack_node_type(node)) {
    case mpack_type_bool:
        mpack_write_bool(w, mpack_node_bool(node));
        break;
    case mpack_type_int:
        mpack_write_i64(w, mpack_node_i64(node));
        break;
    case mpack_type_uint:
        mpack_write_u64(w, mpack_node_u64(node));
        break;
    case mpack_type_float:
        mpack_write_float(w, mpack_node_float(node));
        break;
    case mpack_type_double:
        mpack_write_double(w, mpack_node_double(node));
        break;
    case mpack_type_str:
        mpack_write_str(w, mpack_node_str(node), (uint32_t)mpack_node_strlen(node));
        break;
    case mpack_type_bin:
        mpack_write_bin(w, mpack_node_bin_data(node), (uint32_t)mpack_node_bin_size(node));
        break;
    case mpack_type_array: {
        size_t n = mpack_node_array_length(node);
        mpack_start_array(w, (uint32_t)n);
        for (size_t i = 0; i < n; i++) bus_copy(w, mpack_node_array_at(node, i));
        mpack_finish_array(w);
        break;
    }
    case mpack_type_map: {
        size_t n = mpack_node_map_count(node);
        mpack_start_map(w, (uint32_t)n);
        for (size_t i = 0; i < n; i++) {
            bus_copy(w, mpack_node_map_key_at(node, i));
            bus_copy(w, mpack_node_map_value_at(node, i));
        }
        mpack_finish_map(w);
        break;
    }
    default:
        mpack_write_nil(w);
    }
}

size_t bus_error_body(const char *reason, char **out) {
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, out, &size);
    mpack_start_map(&w, 1);
    mpack_write_cstr(&w, "e");
    mpack_write_cstr(&w, reason);
    mpack_finish_map(&w);
    return mpack_writer_destroy(&w) == mpack_ok ? size : 0;
}

size_t bus_answer(const bus_service *service, const char *caller, const char *body, size_t len, char **out) {
    mpack_tree_t tree;
    mpack_tree_init_data(&tree, body, len);
    mpack_tree_parse(&tree);
    mpack_node_t root = mpack_tree_root(&tree);
    mpack_node_t m = mpack_node_map_cstr_optional(root, "m");
    mpack_node_t args = mpack_node_map_cstr_optional(root, "a");
    char method[METHOD_MAX] = "";
    if (mpack_node_type(m) == mpack_type_str) mpack_node_copy_utf8_cstr(m, method, sizeof method);
    char err[ERROR_MAX] = "";
    if (mpack_tree_error(&tree) != mpack_ok || !method[0]) {
        mpack_tree_destroy(&tree);
        return bus_error_body("the call names no method", out);
    }
    size_t size = 0;
    mpack_writer_t w;
    mpack_writer_init_growable(&w, out, &size);
    mpack_start_map(&w, 1);
    mpack_write_cstr(&w, "r");
    int failed = service->handler(caller, method, args, &w, err, sizeof err);
    mpack_finish_map(&w);
    mpack_error_t written = mpack_writer_destroy(&w);
    mpack_tree_destroy(&tree);
    if (!failed && written == mpack_ok) return size;
    free(*out);
    *out = NULL;
    if (!failed) snprintf(err, sizeof err, "%s: the result could not be written", method);
    return bus_error_body(err, out);
}
