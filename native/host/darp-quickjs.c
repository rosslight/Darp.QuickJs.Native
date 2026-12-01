// darp-quickjs runs one plain-JS bundle as a server that speaks framed messages over stdio, such as a language server.
// The bundle sees the host interface that README.md describes: the global `host` object, the standard timers and
// console.
//
// Usage: darp-quickjs <bundle.js>

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <wctype.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

// A message or a file larger than this is an error.
#define MAX_SIZE (64 * 1024 * 1024)
// The header of a message ends within this many bytes.
#define MAX_HEADER 4096
// The JavaScript heap. A server that needs more ends, and its client starts a new one.
#define MEMORY_LIMIT ((size_t)1024 * 1024 * 1024)
// The JavaScript stack. Windows executables reserve 8 MiB for the main thread, as Linux and macOS give it.
#define STACK_LIMIT (4 * 1024 * 1024)

typedef struct Timer {
    struct Timer *next;
    double id;
    double due;
    JSValue callback;
    int argc;
    JSValue *argv;
} Timer;

typedef struct Rejection {
    JSValue promise;
    JSValue reason;
} Rejection;

typedef struct Buffer {
    char *data;
    size_t length;
    size_t capacity;
} Buffer;

// Timers in the order they run: by due time, then by creation.
static Timer *timers;
static double last_timer_id;
// Promises rejected without a handler, reported once the jobs that could still handle them have run.
static Rejection *rejections;
static size_t rejection_count;
static size_t rejection_capacity;
// The status that host.exit() asked for; negative while the server runs.
static int exit_status = -1;
// Set when the heap reached its limit: the server ends.
static bool out_of_memory;
// Bytes read from stdin that are not yet a whole message.
static Buffer input;

static double now_ms(void)
{
#ifdef _WIN32
    static LARGE_INTEGER frequency;
    if (frequency.QuadPart == 0)
        QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER counter;
    QueryPerformanceCounter(&counter);
    return (double)counter.QuadPart * 1000.0 / (double)frequency.QuadPart;
#else
    struct timespec time;
    clock_gettime(CLOCK_MONOTONIC, &time);
    return (double)time.tv_sec * 1000.0 + (double)time.tv_nsec / 1e6;
#endif
}

static void log_text(const char *text, size_t length)
{
    // A stack's text ends with a line break of its own.
    while (length > 0 && (text[length - 1] == '\n' || text[length - 1] == '\r'))
        length--;
    fwrite(text, 1, length, stderr);
    fputc('\n', stderr);
    fflush(stderr);
}

static void log_line(const char *text)
{
    log_text(text, strlen(text));
}

static void log_value(JSContext *ctx, JSValueConst value)
{
    size_t length;
    const char *text = JS_ToCStringLen(ctx, &length, value);
    if (text) {
        log_text(text, length);
        JS_FreeCString(ctx, text);
    } else {
        JSValue error = JS_GetException(ctx);
        JS_FreeValue(ctx, error);
        log_line("(a value that has no text)");
    }
}

// Whether an error may come from the memory limit: QuickJS throws an InternalError then, or null when even that does
// not fit.
static bool may_be_out_of_memory(JSContext *ctx, JSValueConst error)
{
    if (JS_IsNull(error))
        return true;
    if (!JS_IsError(error))
        return false;
    JSValue message = JS_GetPropertyStr(ctx, error, "message");
    const char *text = JS_IsString(message) ? JS_ToCString(ctx, message) : NULL;
    bool result = text && strcmp(text, "out of memory") == 0;
    JS_FreeCString(ctx, text);
    JS_FreeValue(ctx, message);
    return result;
}

// Logs an error with its stack. A server at its memory limit would fail every request from then on, so it ends, and
// its client starts a new one.
static void log_error(JSContext *ctx, JSValueConst error, const char *context)
{
    fprintf(stderr, "%s: ", context);
    log_value(ctx, error);
    if (JS_IsError(error)) {
        JSValue stack = JS_GetPropertyStr(ctx, error, "stack");
        if (JS_IsString(stack))
            log_value(ctx, stack);
        JS_FreeValue(ctx, stack);
    }
    if (may_be_out_of_memory(ctx, error)) {
        JSMemoryUsage usage;
        JS_ComputeMemoryUsage(JS_GetRuntime(ctx), &usage);
        if (usage.malloc_size > (int64_t)(MEMORY_LIMIT - MEMORY_LIMIT / 16)) {
            log_line("The server ends: it reached its memory limit");
            out_of_memory = true;
        }
    }
}

static void log_exception(JSContext *ctx, const char *context)
{
    JSValue error = JS_GetException(ctx);
    log_error(ctx, error, context);
    JS_FreeValue(ctx, error);
}

static void track_rejection(JSContext *ctx, JSValueConst promise, JSValueConst reason, bool is_handled, void *opaque)
{
    (void)opaque;
    if (is_handled) {
        for (size_t i = 0; i < rejection_count; i++) {
            if (JS_IsSameValue(ctx, rejections[i].promise, promise)) {
                JS_FreeValue(ctx, rejections[i].promise);
                JS_FreeValue(ctx, rejections[i].reason);
                rejections[i] = rejections[--rejection_count];
                return;
            }
        }
        return;
    }
    if (rejection_count == rejection_capacity) {
        size_t capacity = rejection_capacity ? rejection_capacity * 2 : 16;
        Rejection *grown = realloc(rejections, capacity * sizeof(Rejection));
        if (!grown)
            return;
        rejections = grown;
        rejection_capacity = capacity;
    }
    rejections[rejection_count++] = (Rejection){ JS_DupValue(ctx, promise), JS_DupValue(ctx, reason) };
}

// Runs the pending promise jobs, then reports the rejections that are still unhandled.
static void run_jobs(JSRuntime *runtime, JSContext *ctx)
{
    JSContext *job_ctx;
    int job;
    while (exit_status < 0 && !out_of_memory && (job = JS_ExecutePendingJob(runtime, &job_ctx)) != 0) {
        if (job < 0)
            log_exception(job_ctx, "Uncaught exception in a job");
    }
    for (size_t i = 0; i < rejection_count; i++) {
        log_error(ctx, rejections[i].reason, "Unhandled promise rejection");
        JS_FreeValue(ctx, rejections[i].promise);
        JS_FreeValue(ctx, rejections[i].reason);
    }
    rejection_count = 0;
}

// Writes all bytes to stdout. Returns false when the client is gone.
static bool write_all(const char *data, size_t length)
{
#ifdef _WIN32
    HANDLE output = GetStdHandle(STD_OUTPUT_HANDLE);
    while (length > 0) {
        DWORD written;
        DWORD chunk = length > 0x40000000 ? 0x40000000 : (DWORD)length;
        if (!WriteFile(output, data, chunk, &written, NULL))
            return false;
        data += written;
        length -= written;
    }
#else
    while (length > 0) {
        ssize_t written = write(STDOUT_FILENO, data, length);
        if (written < 0 && errno == EINTR)
            continue;
        if (written <= 0)
            return false;
        data += written;
        length -= (size_t)written;
    }
#endif
    return true;
}

static JSValue host_send(JSContext *ctx, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "host.send expects a string");
    size_t length;
    const char *body = JS_ToCStringLen(ctx, &length, argv[0]);
    if (!body)
        return JS_EXCEPTION;
    char header[64];
    int header_length = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n", length);
    bool sent = write_all(header, (size_t)header_length) && write_all(body, length);
    JS_FreeCString(ctx, body);
    return sent ? JS_UNDEFINED : JS_ThrowInternalError(ctx, "Cannot write to stdout");
}

static JSValue host_log(JSContext *ctx, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "host.log expects a string");
    size_t length;
    const char *text = JS_ToCStringLen(ctx, &length, argv[0]);
    if (!text)
        return JS_EXCEPTION;
    log_text(text, length);
    JS_FreeCString(ctx, text);
    return JS_UNDEFINED;
}

// Writes a value as console.log does: strings as they are, other objects as JSON, anything else as its text.
static void write_value(JSContext *ctx, JSValueConst value)
{
    JSValue text = JS_IsObject(value) && !JS_IsError(value) && !JS_IsFunction(ctx, value)
        ? JS_JSONStringify(ctx, value, JS_UNDEFINED, JS_UNDEFINED)
        : JS_ToString(ctx, value);
    size_t length;
    const char *chars = JS_IsException(text) ? NULL : JS_ToCStringLen(ctx, &length, text);
    if (chars) {
        fwrite(chars, 1, length, stderr);
        JS_FreeCString(ctx, chars);
    } else {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeValue(ctx, text);
}

// console.log, info, warn, error and debug: their values on a line of stderr, errors with their stack.
static JSValue console_log(JSContext *ctx, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    for (int i = 0; i < argc; i++) {
        if (i > 0)
            fputc(' ', stderr);
        write_value(ctx, argv[i]);
        if (JS_IsError(argv[i])) {
            JSValue stack = JS_GetPropertyStr(ctx, argv[i], "stack");
            if (JS_IsString(stack)) {
                fputc('\n', stderr);
                write_value(ctx, stack);
            }
            JS_FreeValue(ctx, stack);
        }
    }
    fputc('\n', stderr);
    fflush(stderr);
    return JS_UNDEFINED;
}

#ifdef _WIN32
// Whether a path names a file on the network: a UNC path, or a path on a drive that is mapped to a share. A link on a
// local drive that leads to a share is not caught.
static bool is_remote(const wchar_t *path)
{
    DWORD size = GetFullPathNameW(path, 0, NULL, NULL);
    wchar_t *full = size > 0 ? malloc((size_t)size * sizeof(wchar_t)) : NULL;
    if (!full || GetFullPathNameW(path, size, full, NULL) == 0) {
        free(full);
        return false;
    }
    const wchar_t *rest = full;
    bool remote = false;
    if (wcsncmp(rest, L"\\\\?\\", 4) == 0) {
        rest += 4;
        remote = _wcsnicmp(rest, L"UNC\\", 4) == 0;
    } else if (wcsncmp(rest, L"\\\\", 2) == 0) {
        // \\server\share, but not a device such as \\.\pipe.
        remote = wcsncmp(rest, L"\\\\.\\", 4) != 0;
        rest = L"";
    }
    if (!remote && iswalpha(rest[0]) && rest[1] == L':') {
        wchar_t root[] = {rest[0], L':', L'\\', 0};
        remote = GetDriveTypeW(root) == DRIVE_REMOTE;
    }
    free(full);
    return remote;
}
#endif

// Opens a regular file to read. Anything else, such as a FIFO without a writer or a console, fails at once instead of
// blocking the server. With local_only, a file on the network fails too, on Windows. Returns NULL with the reason in
// *error.
static FILE *open_file(const char *path, bool local_only, const char **error)
{
#ifdef _WIN32
    int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    wchar_t *wide = length > 0 ? malloc((size_t)length * sizeof(wchar_t)) : NULL;
    if (!wide) {
        *error = "Invalid file name";
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, length);
    if (local_only && is_remote(wide)) {
        free(wide);
        *error = "On a network drive or share";
        return NULL;
    }
    HANDLE handle = CreateFileW(wide, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    free(wide);
    if (handle == INVALID_HANDLE_VALUE) {
        DWORD code = GetLastError();
        *error = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND ? "No such file or directory"
            : code == ERROR_ACCESS_DENIED ? "Permission denied or not a regular file"
            : "The file cannot be opened";
        return NULL;
    }
    if (GetFileType(handle) != FILE_TYPE_DISK) {
        CloseHandle(handle);
        *error = "Not a regular file";
        return NULL;
    }
    int fd = _open_osfhandle((intptr_t)handle, _O_RDONLY);
    if (fd < 0) {
        CloseHandle(handle);
        *error = "The file cannot be opened";
        return NULL;
    }
    FILE *file = _fdopen(fd, "rb");
    if (!file) {
        _close(fd);
        *error = "The file cannot be opened";
    }
    return file;
#else
    (void)local_only;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        *error = strerror(errno);
        return NULL;
    }
    struct stat status;
    if (fstat(fd, &status) != 0 || !S_ISREG(status.st_mode)) {
        close(fd);
        *error = "Not a regular file";
        return NULL;
    }
    FILE *file = fdopen(fd, "rb");
    if (!file) {
        *error = strerror(errno);
        close(fd);
    }
    return file;
#endif
}

// Reads a whole file. Returns NULL with errno set when it cannot.
static char *read_file(FILE *file, size_t *length)
{
    if (fseek(file, 0, SEEK_END) != 0)
        return NULL;
    long size = ftell(file);
    if (size < 0 || fseek(file, 0, SEEK_SET) != 0)
        return NULL;
    if (size > MAX_SIZE) {
        errno = EFBIG;
        return NULL;
    }
    char *data = malloc((size_t)size + 1);
    if (!data) {
        errno = ENOMEM;
        return NULL;
    }
    if (fread(data, 1, (size_t)size, file) != (size_t)size) {
        free(data);
        errno = EIO;
        return NULL;
    }
    data[size] = '\0';
    *length = (size_t)size;
    return data;
}

static JSValue host_read_file(JSContext *ctx, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "host.readFile expects a path");
    const char *path = JS_ToCString(ctx, argv[0]);
    if (!path)
        return JS_EXCEPTION;
    size_t length = 0;
    char *data = NULL;
    const char *reason = NULL;
    FILE *file = open_file(path, true, &reason);
    if (file) {
        data = read_file(file, &length);
        fclose(file);
        if (!data)
            reason = strerror(errno);
    }
    if (!data) {
        JSValue error = JS_ThrowTypeError(ctx, "Cannot read '%s': %s", path, reason);
        JS_FreeCString(ctx, path);
        return error;
    }
    JS_FreeCString(ctx, path);
    // A UTF-8 byte order mark is no part of the text.
    size_t start = length >= 3 && memcmp(data, "\xEF\xBB\xBF", 3) == 0 ? 3 : 0;
    JSValue text = JS_NewStringLen(ctx, data + start, length - start);
    free(data);
    return text;
}

static JSValue host_exit(JSContext *ctx, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    int32_t status = 0;
    if (argc > 0 && JS_ToInt32(ctx, &status, argv[0]) < 0)
        return JS_EXCEPTION;
    exit_status = status < 0 || status > 255 ? 1 : status;
    return JS_UNDEFINED;
}

static void free_timer(JSContext *ctx, Timer *timer)
{
    JS_FreeValue(ctx, timer->callback);
    for (int i = 0; i < timer->argc; i++)
        JS_FreeValue(ctx, timer->argv[i]);
    free(timer->argv);
    free(timer);
}

static JSValue set_timeout(JSContext *ctx, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "setTimeout expects a function");
    double delay = 0;
    if (argc > 1 && JS_ToFloat64(ctx, &delay, argv[1]) < 0)
        return JS_EXCEPTION;
    // As browsers: a delay that is not a number or below zero is zero, and one above 32 bits is too.
    if (!(delay >= 0) || delay > 2147483647.0)
        delay = 0;
    Timer *timer = calloc(1, sizeof(Timer));
    if (!timer)
        return JS_ThrowOutOfMemory(ctx);
    if (argc > 2) {
        timer->argv = malloc((size_t)(argc - 2) * sizeof(JSValue));
        if (!timer->argv) {
            free(timer);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (int i = 2; i < argc; i++)
            timer->argv[timer->argc++] = JS_DupValue(ctx, argv[i]);
    }
    timer->id = ++last_timer_id;
    timer->due = now_ms() + floor(delay);
    timer->callback = JS_DupValue(ctx, argv[0]);
    Timer **next = &timers;
    while (*next && (*next)->due <= timer->due)
        next = &(*next)->next;
    timer->next = *next;
    *next = timer;
    return JS_NewFloat64(ctx, timer->id);
}

static JSValue clear_timeout(JSContext *ctx, JSValueConst this_value, int argc, JSValueConst *argv)
{
    (void)this_value;
    double id;
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &id, argv[0]) < 0)
        return JS_UNDEFINED;
    for (Timer **next = &timers; *next; next = &(*next)->next) {
        if ((*next)->id == id) {
            Timer *timer = *next;
            *next = timer->next;
            free_timer(ctx, timer);
            break;
        }
    }
    return JS_UNDEFINED;
}

// Runs the first timer when it is due. Returns how long until the next one is due: 0 to run it now, -1 without one.
static int32_t run_timer(JSContext *ctx)
{
    if (!timers)
        return -1;
    double wait = timers->due - now_ms();
    if (wait > 0)
        return wait > INT32_MAX ? INT32_MAX : (int32_t)ceil(wait);
    Timer *timer = timers;
    timers = timer->next;
    JSValue result = JS_Call(ctx, timer->callback, JS_UNDEFINED, timer->argc, timer->argv);
    if (JS_IsException(result))
        log_exception(ctx, "Uncaught exception in a timer");
    JS_FreeValue(ctx, result);
    free_timer(ctx, timer);
    return 0;
}

static bool append(Buffer *buffer, const char *data, size_t length)
{
    if (buffer->capacity - buffer->length < length) {
        size_t capacity = buffer->capacity ? buffer->capacity : 65536;
        while (capacity - buffer->length < length) {
            if (capacity > MAX_SIZE * 2)
                return false;
            capacity *= 2;
        }
        char *grown = realloc(buffer->data, capacity);
        if (!grown)
            return false;
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->length, data, length);
    buffer->length += length;
    return true;
}

#ifdef _WIN32
// Windows pipes cannot be polled: a thread reads stdin into this buffer, and the main thread waits for its event.
static CRITICAL_SECTION received_lock;
static HANDLE received_event;
static Buffer received;
static bool received_end;

static DWORD WINAPI read_stdin(LPVOID parameter)
{
    (void)parameter;
    HANDLE stdin_handle = GetStdHandle(STD_INPUT_HANDLE);
    static char chunk[65536];
    for (;;) {
        DWORD length = 0;
        bool read = ReadFile(stdin_handle, chunk, sizeof(chunk), &length, NULL);
        EnterCriticalSection(&received_lock);
        if (!read || length == 0 || !append(&received, chunk, length))
            received_end = true;
        SetEvent(received_event);
        bool end = received_end;
        LeaveCriticalSection(&received_lock);
        if (end)
            return 0;
    }
}
#endif

// Waits up to timeout milliseconds, or without end for -1, and appends what arrived to the input.
// Returns 1 when bytes arrived, 0 when the time passed, and -1 when stdin ended or failed.
static int receive(int32_t timeout)
{
#ifdef _WIN32
    if (WaitForSingleObject(received_event, timeout < 0 ? INFINITE : (DWORD)timeout) == WAIT_TIMEOUT)
        return 0;
    EnterCriticalSection(&received_lock);
    bool appended = received.length > 0 && append(&input, received.data, received.length);
    received.length = 0;
    bool end = received_end;
    // Once the reader has ended, no one sets the event again: it stays set, and the next call reports the end.
    if (!end)
        ResetEvent(received_event);
    LeaveCriticalSection(&received_lock);
    return appended ? 1 : end ? -1 : 0;
#else
    struct pollfd stdin_poll = { .fd = STDIN_FILENO, .events = POLLIN };
    int ready = poll(&stdin_poll, 1, timeout);
    if (ready < 0)
        return errno == EINTR ? 0 : -1;
    if (ready == 0)
        return 0;
    static char chunk[65536];
    ssize_t length = read(STDIN_FILENO, chunk, sizeof(chunk));
    if (length < 0)
        return errno == EINTR || errno == EAGAIN ? 0 : -1;
    return length > 0 && append(&input, chunk, (size_t)length) ? 1 : -1;
#endif
}

static bool header_is(const char *line, size_t length, const char *name)
{
    size_t name_length = strlen(name);
    if (length < name_length)
        return false;
    for (size_t i = 0; i < name_length; i++) {
        char c = line[i];
        if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != name[i])
            return false;
    }
    return true;
}

// Finds the first whole message in the input. Returns 1 with its body, 0 when more bytes are needed, and -1 for a
// header that is not valid.
static int next_message(size_t *body, size_t *length)
{
    size_t end = 0;
    for (size_t i = 3; i < input.length && i < MAX_HEADER; i++) {
        if (memcmp(input.data + i - 3, "\r\n\r\n", 4) == 0) {
            end = i + 1;
            break;
        }
    }
    if (end == 0)
        return input.length >= MAX_HEADER ? -1 : 0;

    bool found = false;
    size_t content_length = 0;
    for (size_t line = 0; line < end - 2;) {
        const char *start = input.data + line;
        const char *stop = memchr(start, '\r', end - line);
        size_t line_length = (size_t)(stop - start);
        if (header_is(start, line_length, "content-length:")) {
            size_t i = 15;
            while (i < line_length && (start[i] == ' ' || start[i] == '\t'))
                i++;
            size_t digits = i;
            for (; i < line_length && start[i] >= '0' && start[i] <= '9' && content_length <= MAX_SIZE; i++)
                content_length = content_length * 10 + (size_t)(start[i] - '0');
            while (i < line_length && (start[i] == ' ' || start[i] == '\t'))
                i++;
            if (found || i == digits || i != line_length)
                return -1;
            found = true;
        }
        line += line_length + 2;
    }
    if (!found || content_length > MAX_SIZE)
        return -1;
    if (input.length - end < content_length)
        return 0;
    *body = end;
    *length = content_length;
    return 1;
}

static void consume(size_t count)
{
    memmove(input.data, input.data + count, input.length - count);
    input.length -= count;
}

static void dispatch(JSContext *ctx, JSValueConst host, const char *body, size_t length)
{
    JSValue listener = JS_GetPropertyStr(ctx, host, "onmessage");
    if (!JS_IsFunction(ctx, listener)) {
        JS_FreeValue(ctx, listener);
        log_line("A message arrived, but host.onmessage is not a function");
        return;
    }
    JSValue message = JS_NewStringLen(ctx, body, length);
    JSValue result = JS_IsException(message) ? message : JS_Call(ctx, listener, host, 1, &message);
    if (JS_IsException(result))
        log_exception(ctx, "Uncaught exception in host.onmessage");
    JS_FreeValue(ctx, result);
    JS_FreeValue(ctx, message);
    JS_FreeValue(ctx, listener);
}

// Takes turns between messages and due timers, each followed by the promise jobs it queued, until host.exit() or
// the end of stdin. After the end, the messages that arrived whole before it still run. Returns the exit status.
static int run_loop(JSRuntime *runtime, JSContext *ctx, JSValueConst host)
{
    bool ended = false;
    run_jobs(runtime, ctx);
    while (exit_status < 0 && !out_of_memory) {
        size_t body, length;
        int message = next_message(&body, &length);
        if (message < 0) {
            log_line("Received a message with an invalid header");
            return 1;
        }
        if (message > 0) {
            dispatch(ctx, host, input.data + body, length);
            consume(body + length);
            run_jobs(runtime, ctx);
            if (exit_status >= 0 || out_of_memory)
                break;
        } else if (ended) {
            // The client is gone without asking the server to exit.
            return 1;
        }
        int32_t wait = run_timer(ctx);
        if (wait == 0)
            run_jobs(runtime, ctx);
        // After a message or a timer, more may be ready: only look for input then.
        if (!ended && receive(message > 0 ? 0 : wait) < 0)
            ended = true;
    }
    return out_of_memory ? 1 : exit_status;
}

static void define_function(JSContext *ctx, JSValueConst object, const char *name, JSCFunction *function, int length)
{
    JS_SetPropertyStr(ctx, object, name, JS_NewCFunction(ctx, function, name, length));
}

static int run_bundle(const char *path, const char *source, size_t length)
{
    JSRuntime *runtime = JS_NewRuntime();
    if (!runtime)
        return 1;
    JS_SetMemoryLimit(runtime, MEMORY_LIMIT);
    JS_SetMaxStackSize(runtime, STACK_LIMIT);
    JS_SetHostPromiseRejectionTracker(runtime, track_rejection, NULL);
    JSContext *ctx = JS_NewContext(runtime);
    if (!ctx) {
        JS_FreeRuntime(runtime);
        return 1;
    }

    JSValue global = JS_GetGlobalObject(ctx);
    JSValue host = JS_NewObject(ctx);
    define_function(ctx, host, "send", host_send, 1);
    define_function(ctx, host, "log", host_log, 1);
    define_function(ctx, host, "readFile", host_read_file, 1);
    define_function(ctx, host, "exit", host_exit, 1);
    JS_SetPropertyStr(ctx, global, "host", JS_DupValue(ctx, host));
    JSValue console = JS_NewObject(ctx);
    const char *levels[] = { "log", "info", "warn", "error", "debug" };
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); i++)
        define_function(ctx, console, levels[i], console_log, 1);
    JS_SetPropertyStr(ctx, global, "console", console);
    define_function(ctx, global, "setTimeout", set_timeout, 2);
    define_function(ctx, global, "clearTimeout", clear_timeout, 1);
    JS_FreeValue(ctx, global);

    // The process ends with the loop: the runtime's memory goes with it, so nothing is freed.
    JSValue result = JS_Eval(ctx, source, length, path, JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(result)) {
        log_exception(ctx, "The bundle failed to start");
        return 1;
    }
    return run_loop(runtime, ctx, host);
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
#else
int main(int argc, char **argv)
#endif
{
    if (argc != 2) {
        fputs("Usage: darp-quickjs <bundle.js>\n", stderr);
        return 2;
    }
#ifdef _WIN32
    int path_length = WideCharToMultiByte(CP_UTF8, 0, argv[1], -1, NULL, 0, NULL, NULL);
    char *path = path_length > 0 ? malloc((size_t)path_length) : NULL;
    if (!path)
        return 1;
    WideCharToMultiByte(CP_UTF8, 0, argv[1], -1, path, path_length, NULL, NULL);
#else
    const char *path = argv[1];
#endif
    size_t length = 0;
    char *source = NULL;
    const char *reason = NULL;
    FILE *bundle = open_file(path, false, &reason);
    if (bundle) {
        source = read_file(bundle, &length);
        fclose(bundle);
        if (!source)
            reason = strerror(errno);
    }
    if (!source) {
        fprintf(stderr, "Cannot read the bundle '%s': %s\n", path, reason);
        return 1;
    }
#ifdef _WIN32
    InitializeCriticalSection(&received_lock);
    received_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!received_event || !CreateThread(NULL, 0, read_stdin, NULL, 0, NULL)) {
        fputs("Cannot start reading stdin\n", stderr);
        return 1;
    }
#endif
    return run_bundle(path, source, length);
}
