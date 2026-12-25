/*
  mpg_port.c - second serial port on a TCP socket, for a MPG/pendant

  Part of grblHAL Simulator

  grblHAL is free software: you can redistribute it and/or modify
  it under the terms of the GNU General Public License as published by
  the Free Software Foundation, either version 3 of the License, or
  (at your option) any later version.

  grblHAL is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
  GNU General Public License for more details.

  You should have received a copy of the GNU General Public License
  along with grblHAL. If not, see <http://www.gnu.org/licenses/>.
*/

#include <stdatomic.h>

#ifdef WIN32
#include <winsock2.h> // before windows.h
#endif

#include "mcu.h"
#include "simulator.h"
#include "mpg_port.h"

#include "grbl/hal.h"
#include "grbl/protocol.h"

// After the grbl headers: st_mtime is a macro on Linux and breaks grbl/vfs.h
#ifdef WIN32
#include <ws2tcpip.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#endif

#ifdef WIN32
typedef SOCKET socket_t;
#define NO_SOCKET INVALID_SOCKET
#define close_socket(s) closesocket(s)
#define would_block() (WSAGetLastError() == WSAEWOULDBLOCK)
#else
typedef int socket_t;
#define NO_SOCKET -1
#define close_socket(s) close(s)
#define would_block() (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 // main() ignores SIGPIPE
#endif

#define IDLE_POLL_SLOTS 8 // byte slots between looking at an idle socket, 0.7 ms

static socket_t listener = NO_SOCKET, client = NO_SOCKET;
static atomic_bool connected = false;
static volatile bool rx_disabled = false;

static stream_tx_buffer_t txbuffer = {0};
static stream_rx_buffer_t rxbuffer = {0};
static enqueue_realtime_command_ptr enqueue_realtime_command = protocol_enqueue_realtime_command;

//
// Sockets, used on the simulator thread only
//

static void set_non_blocking (socket_t s)
{
#ifdef WIN32
    u_long mode = 1;
    ioctlsocket(s, FIONBIO, &mode);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
}

bool mpg_port_open (uint16_t port)
{
#ifdef WIN32
    WSADATA wsaData;

    if(WSAStartup(MAKEWORD(2,2), &wsaData) != 0)
        return false;
#endif

    struct sockaddr_in addr = {0};

    if((listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)) == NO_SOCKET)
        return false;

#ifndef WIN32
    int on = 1; // allows a restart right after the previous run
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#endif

    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if(bind(listener, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(listener, 1) != 0) {
        mpg_port_close();
        return false;
    }

    set_non_blocking(listener);

    return true;
}

static void disconnect (void)
{
    if(client != NO_SOCKET) {
        close_socket(client);
        client = NO_SOCKET;
    }
    atomic_store(&connected, false);
}

void mpg_port_close (void)
{
    disconnect();

    if(listener != NO_SOCKET) {
        close_socket(listener);
        listener = NO_SOCKET;
    }
}

// A new connection replaces the old one, so a pendant that was cut off can always return.
static void accept_client (void)
{
    int nodelay = 1;
    socket_t s = accept(listener, NULL, NULL);

    if(s == NO_SOCKET)
        return;

    disconnect();
    set_non_blocking(s);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&nodelay, sizeof(nodelay));
    client = s;
    atomic_store(&connected, true);
}

// Returns the next received byte or -1.
static int socket_getc (void)
{
    static uint8_t buf[256];
    static int len = 0, pos = 0;
    static uint_fast8_t slot = 0;

    if(pos == len && ++slot >= IDLE_POLL_SLOTS) {

        slot = 0;
        pos = len = 0;

        accept_client();

        if(client != NO_SOCKET) {
            if((len = recv(client, (char *)buf, sizeof(buf), 0)) == 0 || (len < 0 && !would_block()))
                disconnect();
            if(len < 0)
                len = 0;
        }
    }

    return pos < len ? buf[pos++] : -1;
}

// Sends whole lines, a client that does not read them is disconnected.
static void socket_putc (uint8_t c)
{
    static char buf[128];
    static int len = 0;

    buf[len++] = (char)c;

    if(c == '\n' || len == sizeof(buf)) {
        if(client != NO_SOCKET && send(client, buf, len, MSG_NOSIGNAL) != len)
            disconnect();
        len = 0;
    }
}

//
// Stream, called from the grbl thread
//

static bool mpg_is_connected (void)
{
    return atomic_load(&connected);
}

static int32_t mpg_getc (void)
{
    int32_t data;
    uint_fast16_t bptr = rxbuffer.tail;

    if(bptr == rxbuffer.head)
        return SERIAL_NO_DATA;

    atomic_thread_fence(memory_order_acquire);

    data = (int32_t)rxbuffer.data[bptr++];
    rxbuffer.tail = bptr & (RX_BUFFER_SIZE - 1);

    return data;
}

static uint16_t mpg_rx_count (void)
{
    uint_fast16_t head = rxbuffer.head, tail = rxbuffer.tail;

    return BUFCOUNT(head, tail, RX_BUFFER_SIZE);
}

static uint16_t mpg_rx_free (void)
{
    return (RX_BUFFER_SIZE - 1) - mpg_rx_count();
}

static void mpg_rx_flush (void)
{
    rxbuffer.tail = rxbuffer.head;
    rxbuffer.overflow = false;
}

static void mpg_rx_cancel (void)
{
    mpg_rx_flush();
    rxbuffer.data[rxbuffer.head] = ASCII_CAN;
    rxbuffer.head = (rxbuffer.tail + 1) & (RX_BUFFER_SIZE - 1);
}

static bool mpg_putc (const uint8_t c)
{
    uint_fast16_t next_head = (txbuffer.head + 1) & (TX_BUFFER_SIZE - 1);

    while(txbuffer.tail == next_head) {
        if(!hal.stream_blocking_callback())
            return false;
    }

    txbuffer.data[txbuffer.head] = c;
    atomic_thread_fence(memory_order_release);
    txbuffer.head = next_head;

    return true;
}

static void mpg_write (const char *s)
{
    while(*s)
        mpg_putc((uint8_t)*s++);
}

static uint16_t mpg_tx_count (void)
{
    uint_fast16_t head = txbuffer.head, tail = txbuffer.tail;

    return BUFCOUNT(head, tail, TX_BUFFER_SIZE);
}

static bool mpg_disable_rx (bool disable)
{
    rx_disabled = disable;

    return true;
}

static enqueue_realtime_command_ptr mpg_set_rt_handler (enqueue_realtime_command_ptr handler)
{
    enqueue_realtime_command_ptr prev = enqueue_realtime_command;

    if(handler)
        enqueue_realtime_command = handler;

    return prev;
}

// Runs once per byte time on the simulator thread, moves one byte in each direction.
static void mpg_interrupt_handler (void)
{
    static uint32_t pulse_seen = 0;

    int c;
    uint_fast16_t bptr = txbuffer.tail;

    if(bptr != txbuffer.head) {
        atomic_thread_fence(memory_order_acquire);
        socket_putc(txbuffer.data[bptr]);
        txbuffer.tail = (bptr + 1) & (TX_BUFFER_SIZE - 1);
    }

    // At most one byte per grbl main loop pass and only when there is room for it, see simulate_serial()
    if(sim.grbl_pulse == pulse_seen || mpg_rx_free() == 0 || (c = socket_getc()) < 0)
        return;

    pulse_seen = sim.grbl_pulse;

    if(!rx_disabled && !enqueue_realtime_command((uint8_t)c)) {
        rxbuffer.data[rxbuffer.head] = (uint8_t)c;
        atomic_thread_fence(memory_order_release);
        rxbuffer.head = (rxbuffer.head + 1) & (RX_BUFFER_SIZE - 1);
    }
}

const io_stream_t *mpg_port_init (void)
{
    static const io_stream_t stream = {
        .type = StreamType_Serial,
        .instance = 1,
        .is_connected = mpg_is_connected,
        .read = mpg_getc,
        .write = mpg_write,
        .write_char = mpg_putc,
        .get_rx_buffer_free = mpg_rx_free,
        .get_rx_buffer_count = mpg_rx_count,
        .get_tx_buffer_count = mpg_tx_count,
        .reset_read_buffer = mpg_rx_flush,
        .cancel_read_buffer = mpg_rx_cancel,
        .disable_rx = mpg_disable_rx,
        .set_enqueue_rt_handler = mpg_set_rt_handler
    };

    mcu_register_irq_handler(mpg_interrupt_handler, MPG_IRQ);

    return &stream;
}
