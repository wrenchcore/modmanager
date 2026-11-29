#ifndef BUS_H
#define BUS_H

#include <stddef.h>
#include <stdint.h>

#include "mpack.h"

/* The C side of the bus (package bus): one connection to the router per process, which serves named services, calls
   others, and publishes and receives events. The frame and its kinds are bus/frame.go's: u32 length (LE, of the
   rest) | u8 kind | u8 to_len | to | u8 from_len | from | u64 id (LE) | msgpack body. */

#define BUS_PIPE L"\\\\.\\pipe\\wrenchcore"
/* How BUS_PIPE is opened, as bus/pipe_windows.go does: under Wine a client that opens a pipe while its server creates
   an instance gets a pipe nobody accepts. Clients open one at a time under BUS_CONNECT_MUTEX, only while the router
   sets BUS_READY_EVENT for its waiting instance, and let the next go once it sets BUS_ACCEPTED_EVENT. */
#define BUS_READY_EVENT L"Local\\wrenchcore-bus-ready"
#define BUS_ACCEPTED_EVENT L"Local\\wrenchcore-bus-accepted"
#define BUS_CONNECT_MUTEX L"Local\\wrenchcore-bus-connect"
/* The router owns it while it runs; a client waiting for BUS_ACCEPTED_EVENT sees it abandoned when the router died
   first, and gives up its turn instead of holding BUS_CONNECT_MUTEX for good. */
#define BUS_ALIVE_MUTEX L"Local\\wrenchcore-bus-alive"
/* The router publishes {"name", "services"} on these when a connection joins or takes a service, and when it leaves. */
#define BUS_TOPIC_JOINED "bus.joined"
#define BUS_TOPIC_LEFT "bus.left"

enum {
    BUS_HELLO = 1,
    BUS_CALL = 2,
    BUS_REPLY = 3,
    BUS_PUSH = 4,
    BUS_END = 5,
    BUS_CANCEL = 6,
    BUS_EVENT = 7,
};

#define BUS_NAME_MAX 255
#define BUS_FRAME_MAX (64u << 20)

typedef struct {
    uint8_t kind;
    char to[BUS_NAME_MAX + 1];
    char from[BUS_NAME_MAX + 1];
    uint64_t id;
    const char *body;
    size_t body_len;
} bus_frame;

/* Answers one call from the connection caller: method and its argument, args, a missing node when the caller sent
   none. On success it writes exactly one value, the result, to result and returns 0; otherwise -1 with why in err.
   It runs on a thread of its own, so it may wait. Unlike a Go service's, it is not told when the caller cancels:
   it runs to its end and its answer is dropped. */
typedef int (*bus_handler)(const char *caller, const char *method, mpack_node_t args, mpack_writer_t *result,
                           char *err, size_t errlen);

typedef struct {
    const char *name;
    bus_handler handler;
} bus_service;

/* An answer to a call made with bus_call: kind is BUS_REPLY, BUS_PUSH or BUS_END and body the frame's, {"r"} or
   {"e"}. It runs on the connection's reading thread, so it must not wait; after BUS_REPLY or BUS_END no other comes. */
typedef void (*bus_answer_fn)(void *ctx, uint8_t kind, const char *body, size_t len);

typedef struct {
    const bus_service *services;
    size_t service_count;
    const char *const *topics;
    size_t topic_count;
    /* An event on one of topics; on the connection's reading thread, so it must not wait. May be NULL. */
    void (*event)(const char *topic, const char *body, size_t len);
    /* Called on the reading thread each time the connection is up, before anything arrives on it. May be NULL. */
    void (*connected)(void);
    void (*log_line)(const char *fmt, ...);
} bus_config;

/* Writes f as a frame into a buffer the caller frees with free; returns its length, 0 when a name or the frame is
   too long. */
size_t bus_frame_write(const bus_frame *f, char **out);
/* Reads the frame in data, the bytes after its length; f->body points into data. Returns 0, or -1 when cut short. */
int bus_frame_read(const char *data, size_t len, bus_frame *f);

/* The hello listing services and topics, as a frame body the caller frees with free. */
size_t bus_hello_body(const bus_config *config, char **out);
/* Runs the call in body, from caller, against service and writes the answer's body, {"r": result} or {"e": error},
   which the caller frees with free. */
size_t bus_answer(const bus_service *service, const char *caller, const char *body, size_t len, char **out);
/* {"e": reason}, as a body the caller frees with free. */
size_t bus_error_body(const char *reason, char **out);
/* Writes node, any msgpack value, to w as it is. */
void bus_copy(mpack_writer_t *w, mpack_node_t node);

/* Connects to the router on a thread of its own and serves config's services and topics, connecting again whenever
   the connection ends. config and what it points to must outlive the program. Returns 0, or -1 when the thread did
   not start. */
int bus_start(const bus_config *config);
/* Calls service with body, {"m": method, "a": argument}; answers go to fn. Returns the call's id, 0 when the bus is
   not connected, service has more than BUS_NAME_MAX bytes or the call could not be sent, in which case fn is never
   called. */
uint64_t bus_call(const char *service, const char *body, size_t len, bus_answer_fn fn, void *ctx);
/* Tells service the call id is no longer waited for; fn hears nothing more of it. */
void bus_cancel(const char *service, uint64_t id);
/* Publishes body to topic; dropped when the bus is not connected or topic has more than BUS_NAME_MAX bytes. */
void bus_publish(const char *topic, const char *body, size_t len);

#endif
