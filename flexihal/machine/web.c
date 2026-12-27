/*
  web.c - web server of the virtual machine, see web.h

  One thread serves all connections. The controller sees the sender as a
  WebSocket stream, connected and disconnected in the foreground task like the
  networking plugin does. Received bytes are handed over by the 1 ms timer.
*/

// First: st_mtime of grbl/vfs.h is a macro in the system headers
#include "driver.h"
#include "web.h"
#include "machine.h"

extern void sd_file_name (char *name); // flexihal_board.c

#include "grbl/hal.h"
#include "grbl/protocol.h"
#include "grbl/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <dirent.h>
#include <signal.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>

#define MAX_CLIENTS     24
#define MAX_HEADER      16384
#define MAX_UPLOAD      (64 * 1024 * 1024)
#define MAX_BACKLOG     (1024 * 1024) // a page that is this far behind is disconnected
#define STATE_PERIOD_MS 16

typedef struct {
    uint8_t *data;
    size_t length, size;
} buffer_t;

typedef enum { Client_Http = 0, Client_Sender, Client_Page } client_type_t;

typedef struct {
    int fd; // 0: free
    client_type_t type;
    bool close; // when all is sent
    buffer_t in, out;
} client_t;

static web_options_t options;
static int listener = -1, wake[2] = { -1, -1 };
static client_t clients[MAX_CLIENTS];

static bool append (buffer_t *b, const void *data, size_t length)
{
    if(b->length + length > b->size) {
        size_t size = (b->length + length) * 2 + 256;
        uint8_t *p = realloc(b->data, size);
        if(!p)
            return false;
        b->data = p;
        b->size = size;
    }
    memcpy(b->data + b->length, data, length);
    b->length += length;

    return true;
}

static void consume (buffer_t *b, size_t length)
{
    b->length -= length;
    memmove(b->data, b->data + length, b->length);
}

// ===========================================================================
// STREAM TO THE CONTROLLER
// ===========================================================================

static stream_rx_buffer_t rxbuffer;
static enqueue_realtime_command_ptr enqueue_realtime_command = protocol_enqueue_realtime_command;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER; // for the next three
static buffer_t received, to_send;
static bool sender_connected;

static int32_t stream_read (void)
{
    uint_fast16_t tail = rxbuffer.tail;

    if(tail == rxbuffer.head)
        return SERIAL_NO_DATA;

    atomic_thread_fence(memory_order_acquire);
    int32_t c = (int32_t)rxbuffer.data[tail];
    rxbuffer.tail = (tail + 1) & (RX_BUFFER_SIZE - 1);

    return c;
}

static uint16_t stream_rx_count (void)
{
    uint_fast16_t head = rxbuffer.head, tail = rxbuffer.tail;

    return BUFCOUNT(head, tail, RX_BUFFER_SIZE);
}

static uint16_t stream_rx_free (void)
{
    return (RX_BUFFER_SIZE - 1) - stream_rx_count();
}

static void stream_rx_flush (void)
{
    rxbuffer.tail = rxbuffer.head;
    rxbuffer.overflow = false;
}

static void stream_rx_cancel (void)
{
    stream_rx_flush();
    rxbuffer.data[rxbuffer.head] = ASCII_CAN;
    rxbuffer.head = (rxbuffer.tail + 1) & (RX_BUFFER_SIZE - 1);
}

static bool stream_suspend (bool suspend)
{
    return stream_rx_suspend(&rxbuffer, suspend);
}

static void stream_write_n (const uint8_t *s, uint16_t length)
{
    pthread_mutex_lock(&lock);
    if(sender_connected && to_send.length < MAX_BACKLOG)
        append(&to_send, s, length);
    pthread_mutex_unlock(&lock);

    // Whole lines go out at once, the rest within a few ms
    if(length && s[length - 1] == '\n' && write(wake[1], "", 1) < 0) {
        // the pipe is full, so the thread is awake
    }
}

static void stream_write (const char *s)
{
    stream_write_n((const uint8_t *)s, (uint16_t)strlen(s));
}

static bool stream_write_char (const uint8_t c)
{
    stream_write_n(&c, 1);

    return true;
}

static enqueue_realtime_command_ptr stream_set_rt_handler (enqueue_realtime_command_ptr handler)
{
    enqueue_realtime_command_ptr previous = enqueue_realtime_command;

    if(handler)
        enqueue_realtime_command = handler;

    return previous;
}

static const io_stream_t websocket_stream = {
    .type = StreamType_WebSocket,
    .is_connected = stream_connected,
    .read = stream_read,
    .write = stream_write,
    .write_n = stream_write_n,
    .write_char = stream_write_char,
    .get_rx_buffer_free = stream_rx_free,
    .get_rx_buffer_count = stream_rx_count,
    .reset_read_buffer = stream_rx_flush,
    .cancel_read_buffer = stream_rx_cancel,
    .suspend_read = stream_suspend,
    .set_enqueue_rt_handler = stream_set_rt_handler
};

static void stream_changed (void *data)
{
    if(data)
        stream_connect(&websocket_stream);
    else
        stream_disconnect(&websocket_stream);
}

// On the simulator thread, as an interrupt
static void on_tick (void)
{
    static bool connected = false, started = false;
    static uint32_t settle = 0;

    pthread_mutex_lock(&lock);

    // The end of a macro restores the stream it was started from. So a sender that comes
    // while the startup line runs P200 has to wait, or it would never be listened to
    if(!started && sender_connected && hal.stream.file)
        ;
    else if(sender_connected != connected) {
        started = true;
        connected = sender_connected;
        settle = 20; // ms for the foreground to change the stream
        stream_rx_flush();
        task_add_immediate(stream_changed, connected ? (void *)1 : NULL);
    } else if(settle)
        settle--;
    else if(received.length) {

        size_t n = 0;

        while(n < received.length && n < 512) {
            uint_fast16_t next = (rxbuffer.head + 1) & (RX_BUFFER_SIZE - 1);
            if(next == rxbuffer.tail)
                break;
            uint8_t c = received.data[n++];
            if(!enqueue_realtime_command(c)) {
                rxbuffer.data[rxbuffer.head] = c;
                atomic_thread_fence(memory_order_release);
                rxbuffer.head = next;
            }
        }
        consume(&received, n);
    }

    pthread_mutex_unlock(&lock);
}

// ===========================================================================
// WEBSOCKET
// ===========================================================================

static void sha1 (const uint8_t *data, size_t length, uint8_t digest[20])
{
    uint32_t h[5] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0 };
    uint8_t block[64];
    size_t total = ((length + 8) / 64 + 1) * 64;

    for(size_t pos = 0; pos < total; pos += 64) {
        uint32_t w[80];
        for(size_t i = 0; i < 64; i++) {
            size_t at = pos + i;
            block[i] = at < length ? data[at] : at == length ? 0x80 : at >= total - 8 ? (uint8_t)(((uint64_t)length * 8) >> (8 * (total - 1 - at))) : 0;
        }
        for(int i = 0; i < 16; i++)
            w[i] = (uint32_t)block[i * 4] << 24 | (uint32_t)block[i * 4 + 1] << 16 | (uint32_t)block[i * 4 + 2] << 8 | block[i * 4 + 3];
        for(int i = 16; i < 80; i++) {
            uint32_t v = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16];
            w[i] = v << 1 | v >> 31;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for(int i = 0; i < 80; i++) {
            uint32_t f = i < 20 ? ((b & c) | (~b & d)) + 0x5A827999 : i < 40 ? (b ^ c ^ d) + 0x6ED9EBA1 :
                         i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDC : (b ^ c ^ d) + 0xCA62C1D6;
            uint32_t t = (a << 5 | a >> 27) + f + e + w[i];
            e = d; d = c; c = b << 30 | b >> 2; b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }

    for(int i = 0; i < 20; i++)
        digest[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
}

static void accept_key (const char *key, char out[29])
{
    static const char table[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char text[320];
    uint8_t d[21] = {0};

    snprintf(text, sizeof(text), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    sha1((uint8_t *)text, strlen(text), d);
    for(int i = 0; i < 7; i++) {
        uint32_t v = (uint32_t)d[i * 3] << 16 | (uint32_t)d[i * 3 + 1] << 8 | d[i * 3 + 2];
        for(int k = 0; k < 4; k++)
            out[i * 4 + k] = table[(v >> (18 - 6 * k)) & 63];
    }
    out[27] = '=';
    out[28] = '\0';
}

static void send_frame (client_t *c, uint8_t opcode, const void *data, size_t length)
{
    uint8_t header[10] = { (uint8_t)(0x80 | opcode) };
    size_t n = 2;

    if(length < 126)
        header[1] = (uint8_t)length;
    else if(length < 65536) {
        header[1] = 126;
        header[2] = (uint8_t)(length >> 8);
        header[3] = (uint8_t)length;
        n = 4;
    } else {
        header[1] = 127;
        for(int i = 0; i < 8; i++)
            header[2 + i] = (uint8_t)((uint64_t)length >> (56 - 8 * i));
        n = 10;
    }
    append(&c->out, header, n);
    append(&c->out, data, length);
}

static void drop (client_t *c)
{
    if(c->type == Client_Sender) {
        pthread_mutex_lock(&lock);
        sender_connected = false;
        received.length = to_send.length = 0;
        pthread_mutex_unlock(&lock);
    }
    close(c->fd);
    free(c->in.data);
    free(c->out.data);
    memset(c, 0, sizeof(client_t));
}

// Returns false when the connection is over
static bool read_frames (client_t *c)
{
    while(c->in.length >= 2) {

        uint8_t *p = c->in.data;
        uint8_t opcode = p[0] & 0x0F;
        uint64_t length = p[1] & 0x7F;
        size_t n = 2;

        if(length >= 126) {
            size_t bytes = length == 126 ? 2 : 8;
            if(c->in.length < n + bytes)
                return true;
            length = 0;
            while(bytes--)
                length = length << 8 | p[n++];
        }
        if(!(p[1] & 0x80) || length > MAX_BACKLOG) // clients always mask
            return false;
        if(c->in.length < n + 4 + length)
            return true;

        uint8_t *mask = p + n, *data = mask + 4;
        for(size_t i = 0; i < length; i++)
            data[i] ^= mask[i & 3];

        if(opcode == 0x8) {
            send_frame(c, 0x8, data, length < 2 ? 0 : 2);
            return false;
        } else if(opcode == 0x9)
            send_frame(c, 0xA, data, length);
        else if(opcode <= 0x2 && c->type == Client_Sender) {
            pthread_mutex_lock(&lock);
            bool ok = received.length < MAX_BACKLOG && append(&received, data, length);
            pthread_mutex_unlock(&lock);
            if(!ok)
                return false;
        } else if(opcode == 0x1) {
            char line[128];
            snprintf(line, sizeof(line), "%.*s", (int)length, (char *)data);
            machine_command(line);
        }

        consume(&c->in, n + 4 + length);
    }

    return true;
}

// ===========================================================================
// PAGE
// ===========================================================================

static void send_geometry (client_t *c)
{
    const machine_model_t *mm = machine_model;
    char text[4096];

    int n = snprintf(text, sizeof(text),
        "{\"machine\":{\"id\":\"%s\",\"name\":\"%s\",\"movingTable\":%d,\"travel\":[%g,%g,%g],\"nose\":%g,"
        "\"rack\":{\"x\":%g,\"y\":%g,\"z\":%g,\"pitch\":%g,\"pockets\":%d,\"carousel\":%d,\"slide\":%g},\"table\":[%g,%g],"
        "\"setter\":{\"x\":%g,\"y\":%g,\"height\":%g,\"radius\":%g},"
        "\"fixture\":{\"w\":%g,\"d\":%g,\"h\":%g,\"featureH\":%g,\"featureDepth\":%g,\"round\":%g,\"square\":%g,\"roundX\":%g,\"squareX\":%g,\"bossY\":%g,\"pocketY\":%g},\"tools\":[",
        mm->id, mm->name, mm->moving_table, mm->travel[0], mm->travel[1], mm->travel[2], NOSE_HEIGHT,
        mm->rack_x, mm->rack_y, mm->rack_z, mm->rack_pitch, mm->pockets, mm->carousel, mm->slide, mm->table_x[0], mm->table_x[1],
        mm->setter_x, mm->setter_y, mm->setter_height, SETTER_RADIUS,
        FIXTURE_W, FIXTURE_D, FIXTURE_H, FEATURE_H, FEATURE_DEPTH, ROUND_D, SQUARE_W, ROUND_X, SQUARE_X, BOSS_Y, POCKET_Y);

    for(int i = 0; i < N_MACHINE_TOOLS; i++) {
        const machine_tool_t *t = &machine_tools[i];
        n += snprintf(text + n, sizeof(text) - (size_t)n, "%s{\"id\":%d,\"kind\":%d,\"d\":%g,\"l\":%g,\"name\":\"%s\"}", i ? "," : "", t->id, t->kind, t->diameter, t->length, t->name);
    }
    n += snprintf(text + n, sizeof(text) - (size_t)n, "]}}");

    send_frame(c, 0x1, text, (size_t)n);
}

static char last_state_text[1024];

static void send_state (void)
{
    char text[1024];
    machine_state_t s;
    bool sender;

    machine_get_state(&s);
    pthread_mutex_lock(&lock);
    sender = sender_connected;
    pthread_mutex_unlock(&lock);

    int n = snprintf(text, sizeof(text),
        "{\"p\":[%.3f,%.3f,%.3f],\"state\":\"%s\",\"sender\":%d,\"tool\":%d,\"loose\":%d,\"ctool\":%d,\"drawbar\":%.2f,\"open\":%d,\"air\":%d,\"button\":%d,\"link\":%d,"
        "\"rpm\":%.0f,\"flood\":%d,\"mist\":%d,\"blow\":%d,\"lost\":%u,\"fixture\":[%.2f,%.2f,%.2f]",
        s.pos[0], s.pos[1], s.pos[2], s.state, sender, s.tool >= 0 ? machine_tools[s.tool].id : 0, s.tool_loose, s.controller_tool, s.drawbar, s.drawbar_cmd, s.air, s.button, s.probe_link,
        s.rpm, s.flood, s.mist, s.setter_air, (unsigned)s.lost_steps, s.fixture_x, s.fixture_y, s.fixture_angle);

    if(machine_model->carousel)
        n += snprintf(text + n, sizeof(text) - (size_t)n, ",\"carousel\":{\"slide\":%.4f,\"angle\":%.2f,\"moving\":%d,\"idle\":%d,\"alarm\":%d,\"homed\":%d,\"fault\":%d}",
            s.carousel.slide, s.carousel.angle, s.carousel.moving, s.carousel.idle, s.carousel.alarm, s.carousel.homed, s.carousel.fault);
    n += snprintf(text + n, sizeof(text) - (size_t)n, ",\"at\":[");
    for(int i = 0; i < N_MACHINE_TOOLS; i++)
        n += snprintf(text + n, sizeof(text) - (size_t)n, "%s%d", i ? "," : "", s.tool_at[i]);
    n += snprintf(text + n, sizeof(text) - (size_t)n, "],\"sensors\":[");
    for(int i = 0; i < N_SENSORS; i++)
        n += snprintf(text + n, sizeof(text) - (size_t)n, "%s%d", i ? "," : "", s.sensor[i]);
    n += snprintf(text + n, sizeof(text) - (size_t)n, "],\"forced\":[");
    for(int i = 0; i < N_SENSORS; i++)
        n += snprintf(text + n, sizeof(text) - (size_t)n, "%s%d", i ? "," : "", s.forced[i]);
    n += snprintf(text + n, sizeof(text) - (size_t)n, "]}");

    bool changed = strcmp(text, last_state_text) != 0;
    strcpy(last_state_text, text);

    char event[200], message[256];
    while(machine_get_event(event, sizeof(event))) {
        // Texts are our own and have no characters to escape
        int length = snprintf(message, sizeof(message), "{\"event\":\"%s\",\"crash\":%d}", event + 1, event[0] == 'c');
        printf("%s%s\n", event[0] == 'c' ? "[machine] CRASH: " : "[machine] ", event + 1);
        fflush(stdout);
        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].fd && clients[i].type == Client_Page)
                send_frame(&clients[i], 0x1, message, (size_t)length);
        }
    }

    if(changed) {
        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].fd && clients[i].type == Client_Page && clients[i].out.length < 65536)
                send_frame(&clients[i], 0x1, text, (size_t)n);
        }
    }
}

// ===========================================================================
// HTTP
// ===========================================================================

static void respond (client_t *c, const char *status, const char *type, const void *body, size_t length)
{
    char header[512];

    int n = snprintf(header, sizeof(header),
        "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-cache\r\n"
        "Access-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n", status, type, length);
    append(&c->out, header, (size_t)n);
    append(&c->out, body, length);
    c->close = true;
}

static void respond_text (client_t *c, const char *status, const char *text)
{
    respond(c, status, "text/plain; charset=utf-8", text, strlen(text));
}

static bool get_header (const char *request, const char *name, char *value, size_t size)
{
    size_t n = strlen(name);

    for(const char *line = strstr(request, "\r\n"); line && line[2] != '\r'; line = strstr(line + 2, "\r\n")) {
        if(!strncasecmp(line + 2, name, n) && line[2 + n] == ':') {
            const char *p = line + 3 + n;
            p += strspn(p, " \t");
            snprintf(value, size, "%.*s", (int)strcspn(p, "\r"), p);
            return true;
        }
    }

    return false;
}

static const char *mime_type (const char *path)
{
    static const char *types[][2] = {
        { ".html", "text/html; charset=utf-8" }, { ".js", "text/javascript; charset=utf-8" }, { ".css", "text/css; charset=utf-8" },
        { ".png", "image/png" }, { ".svg", "image/svg+xml" }, { ".json", "application/json" }
    };
    const char *ext = strrchr(path, '.');

    for(size_t i = 0; ext && i < sizeof(types) / sizeof(types[0]); i++) {
        if(!strcmp(ext, types[i][0]))
            return types[i][1];
    }

    return "application/octet-stream";
}

static bool read_file (const char *path, buffer_t *b)
{
    char data[16384];
    size_t n;
    struct stat st;

    if(stat(path, &st) || !S_ISREG(st.st_mode))
        return false;

    FILE *file = fopen(path, "rb");
    if(!file)
        return false;
    while((n = fread(data, 1, sizeof(data), file)) > 0)
        append(b, data, n);
    fclose(file);

    return true;
}

// FlexiSender's page has the address of a real controller, change it to ours
static void set_address (buffer_t *page, const char *host)
{
    static const char attribute[] = "value=\"ws://";
    buffer_t out = {0};

    if(strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-:[]") != strlen(host))
        return;

    append(page, "", 1);
    char *start = strstr((char *)page->data, attribute), *end = start ? strchr(start + sizeof(attribute) - 1, '"') : NULL;
    page->length--;
    if(!end)
        return;

    start += sizeof(attribute) - 1;
    append(&out, page->data, (size_t)(start - (char *)page->data));
    append(&out, host, strlen(host));
    append(&out, end, page->length - (size_t)(end - (char *)page->data));
    free(page->data);
    *page = out;
}

static void serve_file (client_t *c, const char *folder, const char *name, const char *host)
{
    char path[1024];
    buffer_t body = {0};

    if(strstr(name, "..") || strchr(name, '%') || strchr(name, '\\'))
        respond_text(c, "404 Not Found", "Not found");
    else {
        snprintf(path, sizeof(path), "%s/%s", folder, name);
        if(read_file(path, &body)) {
            if(!strcmp(name, "flexisender.html"))
                set_address(&body, host);
            respond(c, "200 OK", mime_type(path), body.data ? body.data : (uint8_t *)"", body.length);
        } else
            respond_text(c, "404 Not Found", folder == options.sender
                ? "FlexiSender was not found. Start the simulator with --sender <folder of flexisender.html>" : "Not found");
        free(body.data);
    }
}

static void list_files (client_t *c)
{
    buffer_t b = {0};
    char item[600], path[1024];
    struct dirent *entry;
    struct stat st;
    bool first = true;
    DIR *dir = opendir(options.sd);

    append(&b, "{\"files\":[", 10);
    while(dir && (entry = readdir(dir))) {
        snprintf(path, sizeof(path), "%s/%s", options.sd, entry->d_name);
        if(stat(path, &st) || !S_ISREG(st.st_mode) || strpbrk(entry->d_name, "\"\\"))
            continue;
        int n = snprintf(item, sizeof(item), "%s{\"name\":\"%s\",\"size\":%lld}", first ? "" : ",", entry->d_name, (long long)st.st_size);
        append(&b, item, (size_t)n);
        first = false;
    }
    if(dir)
        closedir(dir);
    append(&b, "]}", 2);
    respond(c, "200 OK", "application/json", b.data, b.length);
    free(b.data);
}

static uint8_t *find (uint8_t *data, size_t length, const char *text)
{
    size_t n = strlen(text);

    for(size_t i = 0; i + n <= length; i++) {
        if(data[i] == (uint8_t)text[0] && !memcmp(data + i, text, n))
            return data + i;
    }

    return NULL;
}

// One file as multipart/form-data
static void upload (client_t *c, const char *type, uint8_t *body, size_t length)
{
    char boundary[128], name[128], path[1024];
    const char *p = strstr(type, "boundary=");
    uint8_t *end = body + length;
    bool ok = false;

    if(p) {
        p += 9 + (p[9] == '"');
        snprintf(boundary, sizeof(boundary), "\r\n--%.*s", (int)strcspn(p, "\";"), p);
        uint8_t *file = find(body, length, "filename=\"");
        uint8_t *data = file ? find(file, (size_t)(end - file), "\r\n\r\n") : NULL;
        uint8_t *stop = data ? find(data + 4, (size_t)(end - data - 4), boundary) : NULL;
        if(stop) {
            snprintf(name, sizeof(name), "%.*s", (int)strcspn((char *)file + 10, "\"\r\n"), (char *)file + 10);
            if(*name && *name != '.' && !strpbrk(name, "/\\")) {
                sd_file_name(name);
                snprintf(path, sizeof(path), "%s/%s", options.sd, name);
                FILE *out = fopen(path, "wb");
                if(out) {
                    size_t size = (size_t)(stop - data - 4);
                    ok = fwrite(data + 4, 1, size, out) == size;
                    ok = fclose(out) == 0 && ok;
                }
            }
        }
    }

    respond_text(c, ok ? "200 OK" : "400 Bad Request", ok ? "ok" : "Upload failed");
}

static void upgrade (client_t *c, bool page, const char *key)
{
    char accept[29], header[256];

    accept_key(key, accept);
    int n = snprintf(header, sizeof(header), "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", accept);
    append(&c->out, header, (size_t)n);

    if(page) {
        c->type = Client_Page;
        send_geometry(c);
        send_frame(c, 0x1, last_state_text, strlen(last_state_text));
        return;
    }

    // One sender at a time, the last one wins
    bool replaced = false;
    for(int i = 0; i < MAX_CLIENTS; i++) {
        if(clients[i].fd && clients[i].type == Client_Sender) {
            drop(&clients[i]);
            replaced = true;
        }
    }
    if(replaced)
        usleep(20000); // for the controller to notice

    c->type = Client_Sender;
    pthread_mutex_lock(&lock);
    received.length = to_send.length = 0;
    sender_connected = true;
    pthread_mutex_unlock(&lock);
}

// Returns false when the connection is over
static bool read_request (client_t *c)
{
    char method[8], path[512], value[256], host[128] = "localhost";

    uint8_t *end = find(c->in.data, c->in.length < MAX_HEADER ? c->in.length : MAX_HEADER, "\r\n\r\n");
    if(!end)
        return c->in.length < MAX_HEADER;

    size_t header = (size_t)(end - c->in.data) + 4;
    char *request = strndup((char *)c->in.data, header);
    bool ok = request && sscanf(request, "%7s %511s", method, path) == 2;

    if(ok) {
        path[strcspn(path, "?#")] = '\0';
        get_header(request, "Host", host, sizeof(host));

        if(get_header(request, "Sec-WebSocket-Key", value, 64)) {
            consume(&c->in, header);
            upgrade(c, !strcmp(path, "/machine"), value);
            ok = read_frames(c);
        } else if(!strcmp(method, "POST") && !strcmp(path, "/upload")) {
            long long length = get_header(request, "Content-Length", value, sizeof(value)) ? atoll(value) : -1;
            if(length < 0 || length > MAX_UPLOAD)
                respond_text(c, "413 Content Too Large", "Too large");
            else if(c->in.length >= header + (size_t)length) {
                get_header(request, "Content-Type", value, sizeof(value));
                upload(c, value, c->in.data + header, (size_t)length);
            }
        } else if(strcmp(method, "GET"))
            respond_text(c, "405 Method Not Allowed", "Only GET");
        else if(!strcmp(path, "/sdfiles"))
            list_files(c);
        else if(!strcmp(path, "/sender")) {
            static const char redirect[] = "HTTP/1.1 302 Found\r\nLocation: /sender/\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            append(&c->out, redirect, sizeof(redirect) - 1);
            c->close = true;
        } else if(!strncmp(path, "/sender/", 8))
            serve_file(c, options.sender, path[8] ? path + 8 : "flexisender.html", host);
        else
            serve_file(c, options.web, path[1] ? path + 1 : "index.html", host);
    }
    free(request);

    return ok;
}

// ===========================================================================
// THREAD
// ===========================================================================

static void accept_client (void)
{
    int fd = accept(listener, NULL, NULL), on = 1;

    if(fd < 0)
        return;

    for(int i = 0; i < MAX_CLIENTS; i++) {
        if(!clients[i].fd) {
            fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
            setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
            clients[i].fd = fd;
            return;
        }
    }
    close(fd);
}

static bool receive (client_t *c)
{
    char data[65536];
    ssize_t n;

    while((n = recv(c->fd, data, sizeof(data), 0)) > 0) {
        if(c->in.length > MAX_UPLOAD + MAX_HEADER || !append(&c->in, data, (size_t)n))
            return false;
    }
    if(n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
        return false;

    return c->close || (c->type == Client_Http ? read_request(c) : read_frames(c));
}

static bool transmit (client_t *c)
{
    if(c->out.length) {
        ssize_t n = send(c->fd, c->out.data, c->out.length, MSG_NOSIGNAL);
        if(n > 0)
            consume(&c->out, (size_t)n);
        else if(errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)
            return false;
    }

    return c->out.length ? c->out.length < MAX_UPLOAD : !c->close;
}

static uint32_t now_ms (void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);

    return (uint32_t)(t.tv_sec * 1000 + t.tv_nsec / 1000000);
}

static void *server (void *arg)
{
    (void)arg;
    uint32_t last_state = now_ms(), last_save = last_state;

    while(true) {

        struct pollfd fds[MAX_CLIENTS + 2] = { { .fd = listener, .events = POLLIN }, { .fd = wake[0], .events = POLLIN } };
        int index[MAX_CLIENTS + 2], n = 2;
        char data[256];

        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].fd) {
                index[n] = i;
                fds[n++] = (struct pollfd){ .fd = clients[i].fd, .events = (short)(POLLIN | (clients[i].out.length ? POLLOUT : 0)) };
            }
        }

        poll(fds, (nfds_t)n, 4);

        while(read(wake[0], data, sizeof(data)) > 0);

        for(int i = 2; i < n; i++) {
            client_t *c = &clients[index[i]];
            // A client may have been dropped for a new sender
            if(c->fd == fds[i].fd && (fds[i].revents & (POLLIN | POLLHUP | POLLERR)) && !receive(c)) {
                transmit(c);
                drop(c);
            }
        }

        pthread_mutex_lock(&lock);
        for(int i = 0; i < MAX_CLIENTS && to_send.length; i++) {
            if(clients[i].fd && clients[i].type == Client_Sender) {
                // Binary, as a line may be split inside a UTF-8 character
                send_frame(&clients[i], 0x2, to_send.data, to_send.length);
                to_send.length = 0;
            }
        }
        pthread_mutex_unlock(&lock);

        uint32_t now = now_ms();
        if(now - last_state >= STATE_PERIOD_MS) {
            last_state = now;
            send_state();
        }
        if(now - last_save >= 1000) {
            last_save = now;
            machine_save();
        }

        for(int i = 0; i < MAX_CLIENTS; i++) {
            if(clients[i].fd && !transmit(&clients[i]))
                drop(&clients[i]);
        }

        if(fds[0].revents & POLLIN)
            accept_client();
    }

    return NULL;
}

bool web_listen (const web_options_t *opt)
{
    int on = 1;
    struct sockaddr_in address = { .sin_family = AF_INET };

    options = *opt;
    address.sin_port = htons(options.port);
    address.sin_addr.s_addr = htonl(options.public_ ? INADDR_ANY : INADDR_LOOPBACK);

    if((listener = socket(AF_INET, SOCK_STREAM, 0)) < 0 || pipe(wake))
        return false;

    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    for(int i = 0; i < 2; i++)
        fcntl(wake[i], F_SETFL, O_NONBLOCK);

    return bind(listener, (struct sockaddr *)&address, sizeof(address)) == 0 && listen(listener, 16) == 0;
}

void web_start (void)
{
    pthread_t thread;
    sigset_t all, old;

    machine_on_tick = on_tick;

    // Signals are for the main thread
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &old);
    if(pthread_create(&thread, NULL, server, NULL) == 0)
        pthread_detach(thread);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
}
