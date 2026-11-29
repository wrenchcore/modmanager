#define WIN32_LEAN_AND_MEAN
#define UNICODE
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus/native/bus.h"

/* How long a connection that ended waits before the next, and how often the ready event is looked for. */
#define RETRY_MS 500

static const bus_config *config;

/* Threads that run calls to this process's services; a call into the game may wait for its next frame, so several
   run at once. Made once: a thread made per call cost under Wine what a call to the game costs. */
#define WORKERS 64

/* One connection to the router; the reader and every call it started hold a reference, the last one closes it. Its
   overlapped I/O waits on one event for reads, which the reading thread alone makes, and one for writes, under
   write_lock: an event made per transfer cost under Wine as much as the transfer. */
typedef struct {
    HANDLE pipe;
    LONG refs;
    CRITICAL_SECTION write_lock;
    HANDLE read_done, write_done;
} connection;

/* A call this process made and still waits on. */
typedef struct {
    uint64_t id;
    bus_answer_fn fn;
    void *ctx;
} waiting_call;

/* The connection that is up, the calls waiting on it and the next call's id; under state_lock. */
static SRWLOCK state_lock = SRWLOCK_INIT;
static connection *current;
static waiting_call *waiting;
static size_t waiting_count, waiting_capacity;
static uint64_t next_id;

static void release(connection *c) {
    if (InterlockedDecrement(&c->refs)) return;
    CloseHandle(c->pipe);
    if (c->read_done) CloseHandle(c->read_done);
    if (c->write_done) CloseHandle(c->write_done);
    DeleteCriticalSection(&c->write_lock);
    free(c);
}

/* The connection that is up, with a reference the caller releases; NULL when there is none. */
static connection *acquire(void) {
    AcquireSRWLockShared(&state_lock);
    connection *c = current;
    if (c) InterlockedIncrement(&c->refs);
    ReleaseSRWLockShared(&state_lock);
    return c;
}

/* The pipe is opened for overlapped I/O: on a synchronous handle a write waits for the pending read, and the reading
   thread always has one pending. Each transfer waits on done, which ReadFile and WriteFile reset as they start. */
static int transfer(HANDLE pipe, HANDLE done, int reading, char *data, size_t len) {
    while (len) {
        OVERLAPPED o = {0};
        o.hEvent = done;
        DWORD moved = 0;
        BOOL ok = reading ? ReadFile(pipe, data, (DWORD)len, &moved, &o) : WriteFile(pipe, data, (DWORD)len, &moved, &o);
        if (!ok && GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResult(pipe, &o, &moved, TRUE);
        if (!ok || !moved) return -1;
        data += moved;
        len -= moved;
    }
    return 0;
}

static int send_frame(connection *c, const bus_frame *f) {
    char *data;
    size_t len = bus_frame_write(f, &data);
    if (!len) return -1;
    EnterCriticalSection(&c->write_lock);
    int rc = transfer(c->pipe, c->write_done, 0, data, len);
    LeaveCriticalSection(&c->write_lock);
    free(data);
    return rc;
}

/* Reads one frame into a buffer the caller frees; returns its length, 0 when the connection ended. Reading thread
   only. */
static size_t read_frame(connection *c, char **out) {
    unsigned char head[4];
    if (transfer(c->pipe, c->read_done, 1, (char *)head, 4)) return 0;
    size_t len = (size_t)head[0] | (size_t)head[1] << 8 | (size_t)head[2] << 16 | (size_t)head[3] << 24;
    if (!len || len > BUS_FRAME_MAX) return 0;
    char *data = malloc(len);
    if (!data || transfer(c->pipe, c->read_done, 1, data, len)) {
        free(data);
        return 0;
    }
    *out = data;
    return len;
}

typedef struct pending_call {
    struct pending_call *next;
    connection *conn;
    const bus_service *service;
    char *data;
    bus_frame frame;
} pending_call;

/* The calls the workers have not taken yet, oldest first; under calls_lock. */
static SRWLOCK calls_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE calls_waiting = CONDITION_VARIABLE_INIT;
static pending_call *calls_head, *calls_tail;

static void run_call(pending_call *call) {
    char *body;
    size_t len = bus_answer(call->service, call->frame.from, call->frame.body, call->frame.body_len, &body);
    if (len) {
        bus_frame reply = {.kind = BUS_REPLY, .id = call->frame.id, .body = body, .body_len = len};
        strcpy(reply.to, call->frame.from);
        send_frame(call->conn, &reply);
        free(body);
    }
    release(call->conn);
    free(call->data);
    free(call);
}

static DWORD WINAPI work(void *param) {
    (void)param;
    for (;;) {
        AcquireSRWLockExclusive(&calls_lock);
        while (!calls_head) SleepConditionVariableSRW(&calls_waiting, &calls_lock, INFINITE, 0);
        pending_call *call = calls_head;
        calls_head = call->next;
        if (!calls_head) calls_tail = NULL;
        ReleaseSRWLockExclusive(&calls_lock);
        run_call(call);
    }
    return 0;
}

static const bus_service *find_service(const char *name) {
    for (size_t i = 0; i < config->service_count; i++)
        if (strcmp(config->services[i].name, name) == 0) return &config->services[i];
    return NULL;
}

/* Hands a call to one of this process's services to the workers; takes data. */
static void start_call(connection *c, const bus_frame *f, char *data) {
    const bus_service *service = find_service(f->to);
    pending_call *call = service ? malloc(sizeof *call) : NULL;
    if (!call) {
        /* The caller waits for an answer, as frame.go's callers do: it gets the reason. */
        char reason[BUS_NAME_MAX + 64], *body;
        snprintf(reason, sizeof reason, service ? "%s: out of memory" : "%s is not served here", f->to);
        size_t len = bus_error_body(reason, &body);
        if (len) {
            bus_frame reply = {.kind = BUS_REPLY, .id = f->id, .body = body, .body_len = len};
            strcpy(reply.to, f->from);
            send_frame(c, &reply);
            free(body);
        }
        free(data);
        return;
    }
    *call = (pending_call){.conn = c, .service = service, .data = data, .frame = *f};
    InterlockedIncrement(&c->refs);
    AcquireSRWLockExclusive(&calls_lock);
    if (calls_tail)
        calls_tail->next = call;
    else
        calls_head = call;
    calls_tail = call;
    ReleaseSRWLockExclusive(&calls_lock);
    WakeConditionVariable(&calls_waiting);
}

/* Takes the waiting call id off the list when last, and returns it; fn is NULL when none waits. */
static waiting_call take_waiting(uint64_t id, int last) {
    waiting_call found = {0};
    AcquireSRWLockExclusive(&state_lock);
    for (size_t i = 0; i < waiting_count; i++) {
        if (waiting[i].id != id) continue;
        found = waiting[i];
        if (last) waiting[i] = waiting[--waiting_count];
        break;
    }
    ReleaseSRWLockExclusive(&state_lock);
    return found;
}

/* Takes each frame the router sends until the connection ends. */
static void serve(connection *c) {
    for (;;) {
        char *data;
        size_t len = read_frame(c, &data);
        if (!len) return;
        bus_frame f;
        if (bus_frame_read(data, len, &f)) {
            free(data);
            continue;
        }
        switch (f.kind) {
        case BUS_CALL:
            start_call(c, &f, data);
            continue;
        case BUS_REPLY:
        case BUS_PUSH:
        case BUS_END: {
            waiting_call w = take_waiting(f.id, f.kind != BUS_PUSH);
            if (w.fn) w.fn(w.ctx, f.kind, f.body, f.body_len);
            break;
        }
        case BUS_EVENT:
            if (config->event) config->event(f.to, f.body, f.body_len);
            break;
        }
        free(data);
    }
}

/* Logs a step of connecting, so a connection that never comes shows where it waits. */
static void trace(const char *step) {
    if (config->log_line) config->log_line("%s", step);
}

/* Waits for the router to set accepted for this client; returns 0 when BUS_ALIVE_MUTEX tells that it died first. */
static int wait_accepted(HANDLE accepted) {
    HANDLE alive = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, BUS_ALIVE_MUTEX);
    if (!alive) return 0;
    HANDLE both[2] = {accepted, alive};
    DWORD state = WaitForMultipleObjects(2, both, FALSE, INFINITE);
    if (state == WAIT_OBJECT_0 + 1 || state == WAIT_ABANDONED_0 + 1) ReleaseMutex(alive);
    CloseHandle(alive);
    return state == WAIT_OBJECT_0;
}

/* Opens the router's pipe in this client's turn; see BUS_CONNECT_MUTEX. */
static HANDLE open_pipe(void) {
    HANDLE mutex = CreateMutexW(NULL, FALSE, BUS_CONNECT_MUTEX);
    HANDLE ready = CreateEventW(NULL, TRUE, FALSE, BUS_READY_EVENT);
    HANDLE accepted = CreateEventW(NULL, FALSE, FALSE, BUS_ACCEPTED_EVENT);
    HANDLE pipe = INVALID_HANDLE_VALUE;
    if (mutex && ready && accepted) {
        trace("bus: waiting for the turn to connect");
        DWORD turn = WaitForSingleObject(mutex, INFINITE);
        if (turn == WAIT_OBJECT_0 || turn == WAIT_ABANDONED) {
            /* A client that died between its open and its turn's end left an acceptance nobody took. */
            ResetEvent(accepted);
            trace("bus: waiting for the router's pipe");
            if (WaitForSingleObject(ready, INFINITE) == WAIT_OBJECT_0) {
                pipe = CreateFileW(BUS_PIPE, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED,
                                   NULL);
                trace("bus: pipe opened; waiting for the router to accept");
                if (pipe != INVALID_HANDLE_VALUE && !wait_accepted(accepted)) {
                    trace("bus: the router ended before it accepted");
                    CloseHandle(pipe);
                    pipe = INVALID_HANDLE_VALUE;
                }
            }
            ReleaseMutex(mutex);
        }
    }
    if (mutex) CloseHandle(mutex);
    if (ready) CloseHandle(ready);
    if (accepted) CloseHandle(accepted);
    return pipe;
}

/* Opens the router's pipe and says hello; NULL when it could not. */
static connection *connect_router(void) {
    HANDLE pipe = open_pipe();
    if (pipe == INVALID_HANDLE_VALUE) return NULL;
    connection *c = calloc(1, sizeof *c);
    if (!c) {
        CloseHandle(pipe);
        return NULL;
    }
    c->pipe = pipe;
    c->refs = 1;
    InitializeCriticalSection(&c->write_lock);
    c->read_done = CreateEventW(NULL, TRUE, FALSE, NULL);
    c->write_done = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!c->read_done || !c->write_done) {
        release(c);
        return NULL;
    }
    char *body;
    size_t len = bus_hello_body(config, &body);
    bus_frame hello = {.kind = BUS_HELLO, .body = body, .body_len = len};
    int sent = len && !send_frame(c, &hello);
    free(body);
    trace(sent ? "bus: hello sent; waiting for the router's answer" : "bus: the hello could not be sent");
    char *data = NULL;
    bus_frame welcome;
    size_t got = sent ? read_frame(c, &data) : 0;
    int welcomed = got && !bus_frame_read(data, got, &welcome) && welcome.kind == BUS_HELLO;
    free(data);
    if (!welcomed) {
        release(c);
        return NULL;
    }
    return c;
}

/* Forgets the connection: every call still waiting hears that it ended. */
static void disconnect(connection *c) {
    AcquireSRWLockExclusive(&state_lock);
    current = NULL;
    waiting_call *calls = waiting;
    size_t count = waiting_count;
    waiting = NULL;
    waiting_count = waiting_capacity = 0;
    ReleaseSRWLockExclusive(&state_lock);
    char *body;
    size_t len = bus_error_body("the connection to the router ended", &body);
    for (size_t i = 0; i < count; i++) calls[i].fn(calls[i].ctx, BUS_REPLY, body, len);
    free(body);
    free(calls);
    release(c);
}

static DWORD WINAPI keep_connected(void *param) {
    (void)param;
    for (int failed = 0;; Sleep(RETRY_MS)) {
        connection *c = connect_router();
        if (!c) {
            if (!failed && config->log_line)
                config->log_line("bus: the router cannot be reached (error %lu); trying again", GetLastError());
            failed = 1;
            continue;
        }
        failed = 0;
        if (config->log_line) config->log_line("bus: connected");
        AcquireSRWLockExclusive(&state_lock);
        current = c;
        ReleaseSRWLockExclusive(&state_lock);
        if (config->connected) config->connected();
        serve(c);
        if (config->log_line) config->log_line("bus: the connection ended; connecting again");
        disconnect(c);
    }
    return 0;
}

int bus_start(const bus_config *given) {
    config = given;
    for (int i = 0; i < WORKERS; i++) {
        HANDLE worker = CreateThread(NULL, 0, work, NULL, 0, NULL);
        if (!worker) return -1;
        CloseHandle(worker);
    }
    HANDLE thread = CreateThread(NULL, 0, keep_connected, NULL, 0, NULL);
    if (!thread) return -1;
    CloseHandle(thread);
    return 0;
}

uint64_t bus_call(const char *service, const char *body, size_t len, bus_answer_fn fn, void *ctx) {
    if (strlen(service) > BUS_NAME_MAX) return 0;
    connection *c = acquire();
    if (!c) return 0;
    AcquireSRWLockExclusive(&state_lock);
    uint64_t id = 0;
    if (waiting_count == waiting_capacity) {
        size_t capacity = waiting_capacity ? waiting_capacity * 2 : 16;
        waiting_call *grown = realloc(waiting, capacity * sizeof *waiting);
        if (grown) waiting = grown, waiting_capacity = capacity;
    }
    if (waiting_count < waiting_capacity && current == c) {
        id = ++next_id;
        waiting[waiting_count++] = (waiting_call){id, fn, ctx};
    }
    ReleaseSRWLockExclusive(&state_lock);
    if (id) {
        bus_frame f = {.kind = BUS_CALL, .id = id, .body = body, .body_len = len};
        strncpy(f.to, service, BUS_NAME_MAX);
        /* When the call is no longer waiting, disconnect already answered it: the id stays, so fn heard of it. */
        if (send_frame(c, &f) && take_waiting(id, 1).fn) id = 0;
    }
    release(c);
    return id;
}

void bus_cancel(const char *service, uint64_t id) {
    take_waiting(id, 1);
    connection *c = strlen(service) > BUS_NAME_MAX ? NULL : acquire();
    if (!c) return;
    bus_frame f = {.kind = BUS_CANCEL, .id = id};
    strncpy(f.to, service, BUS_NAME_MAX);
    send_frame(c, &f);
    release(c);
}

void bus_publish(const char *topic, const char *body, size_t len) {
    connection *c = strlen(topic) > BUS_NAME_MAX ? NULL : acquire();
    if (!c) return;
    bus_frame f = {.kind = BUS_EVENT, .body = body, .body_len = len};
    strncpy(f.to, topic, BUS_NAME_MAX);
    send_frame(c, &f);
    release(c);
}
