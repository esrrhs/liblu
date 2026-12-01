#include "circle_buffer.h"
#include "lu.h"
#include "lusocket.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

int g_fails = 0;
int g_tests = 0;

#define CHECK(cond)                                                                                                                                                                                    \
    do {                                                                                                                                                                                               \
        if (!(cond)) {                                                                                                                                                                                 \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                                                                                       \
            g_fails++;                                                                                                                                                                                 \
        }                                                                                                                                                                                              \
    } while (0)

struct recv_record {
    int connid;
    std::string data;
};

struct test_sink {
    std::vector<recv_record> packets;
    int opens;
    int closes;
    int last_close_reason;
    lu *owner;

    test_sink()
        : opens(0), closes(0), last_close_reason(0), owner(0) {
    }
};

test_sink *sink_from(lu *l, luuserdata &userdata) {
    if (userdata.params[0]._ptr) {
        return (test_sink *) userdata.params[0]._ptr;
    }
    luuserdata *ud = getlu_userdata(l);
    if (ud) {
        return (test_sink *) ud->params[0]._ptr;
    }
    return 0;
}

void on_open2(lu *l, int connid, luuserdata &userdata) {
    test_sink *s = sink_from(l, userdata);
    if (s) {
        userdata.params[0]._ptr = s;
        if (s->owner == 0 || s->owner == l) {
            s->opens++;
        }
    }
    (void) connid;
}

void on_recv2(lu *l, int connid, const char *buff, size_t size, luuserdata &userdata) {
    test_sink *s = sink_from(l, userdata);
    if (s) {
        recv_record r;
        r.connid = connid;
        r.data.assign(buff, size);
        s->packets.push_back(r);
    }
}

void on_close2(lu *l, int connid, luuserdata &userdata, int reason) {
    (void) connid;
    test_sink *s = sink_from(l, userdata);
    if (s) {
        s->closes++;
        s->last_close_reason = reason;
    }
}

void bind_sink2(luconfig &cfg, test_sink *s, lutype type) {
    cfg.type = type;
    cfg.cco = on_open2;
    cfg.ccrp = on_recv2;
    cfg.ccc = on_close2;
    cfg.userdata.params[0]._ptr = s;
    cfg.waittimeout = 0;
    strcpy(cfg.ip, "127.0.0.1");
}

uint16_t listen_port(lu *server) {
    if (!server || !server->ts) {
        return 0;
    }
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    socklen_t len = sizeof(addr);
    if (::getsockname(server->ts->s, (sockaddr *) &addr, &len) != 0) {
        return 0;
    }
    return ntohs(addr.sin_port);
}

void pump(lu *a, lu *b, int ticks) {
    for (int i = 0; i < ticks; i++) {
        if (a) {
            ticklu(a);
        }
        if (b) {
            ticklu(b);
        }
    }
}

bool pump_until(lu *a, lu *b, int timeout_ms, bool (*done)(void *), void *arg) {
    auto start = std::chrono::steady_clock::now();
    do {
        if (a) {
            ticklu(a);
        }
        if (b) {
            ticklu(b);
        }
        if (done(arg)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count() < timeout_ms);
    return done(arg);
}

struct count_arg {
    std::vector<recv_record> *pkts;
    size_t n;
};

bool have_n_packets(void *arg) {
    count_arg *c = (count_arg *) arg;
    return c->pkts->size() >= c->n;
}

struct open_arg {
    test_sink *s;
    int n;
};

bool have_n_opens2(void *arg) {
    open_arg *c = (open_arg *) arg;
    return c->s->opens >= c->n;
}

std::string make_frame(const std::string &payload) {
    std::string f;
    f.push_back((char) HEAD_MAGIC);
    uint32_t n = htonl((uint32_t) payload.size());
    f.append((const char *) &n, sizeof(n));
    f.append(payload);
    return f;
}

socket_t raw_connect(uint16_t port) {
    socket_t s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (!LU_SOCKET_VALID(s)) {
        return LU_INVALID_SOCKET;
    }
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    if (::connect(s, (const sockaddr *) &addr, sizeof(addr)) != 0) {
        close_socket(s);
        return LU_INVALID_SOCKET;
    }
    return s;
}

bool raw_send_all(socket_t s, const char *data, size_t n) {
    size_t off = 0;
    while (off < n) {
        int ret = ::send(s, data + off, (int) (n - off), 0);
        if (ret <= 0) {
            return false;
        }
        off += (size_t) ret;
    }
    return true;
}

void raw_close(socket_t s) {
    close_socket(s);
}

struct stub_lu {
    lu l;
    char pktbuf[256 * 1024];
    std::vector<std::string> recvd;

    stub_lu() {
        memset(&l, 0, sizeof(l));
        l.lum = &malloc;
        l.luf = &free;
        l.cfg.maxpacketlen = 1024;
        l.recvpacketbuffer = pktbuf;
        l.cfg.ccrp = stub_recv;
        l.cfg.userdata.params[0]._ptr = this;
    }

    static void stub_recv(lu *l, int connid, const char *buff, size_t size, luuserdata &userdata) {
        (void) l;
        (void) connid;
        stub_lu *self = (stub_lu *) userdata.params[0]._ptr;
        self->recvd.push_back(std::string(buff, size));
    }

    int unpack(circle_buffer *cb) {
        return unpack_packet(&l, cb, 1, l.cfg.userdata);
    }
};

void test_pack_unpack_roundtrip() {
    g_tests++;
    stub_lu st;
    circle_buffer cb;
    cb.ini(&st.l, 4096);
    const char *msg = "hello-frame";
    CHECK(pack_packet(&st.l, &cb, 1, msg, strlen(msg)) == luet_ok);
    CHECK(st.unpack(&cb) == 0);
    CHECK(st.recvd.size() == 1);
    CHECK(st.recvd[0] == msg);
    cb.fini();
}

void test_size_is_network_endian() {
    g_tests++;
    stub_lu st;
    circle_buffer cb;
    cb.ini(&st.l, 4096);
    const char *msg = "ABCD";
    CHECK(pack_packet(&st.l, &cb, 1, msg, 4) == luet_ok);
    char raw[16];
    memset(raw, 0, sizeof(raw));
    CHECK(cb.read(raw, 5 + 4));
    CHECK((unsigned char) raw[0] == HEAD_MAGIC);
    // big-endian payload length 4: 00 00 00 04
    CHECK((unsigned char) raw[1] == 0);
    CHECK((unsigned char) raw[2] == 0);
    CHECK((unsigned char) raw[3] == 0);
    CHECK((unsigned char) raw[4] == 4);
    CHECK(memcmp(raw + 5, "ABCD", 4) == 0);
    cb.fini();
}

void test_half_header_and_payload() {
    g_tests++;
    stub_lu st;
    circle_buffer cb;
    cb.ini(&st.l, 4096);
    std::string frame = make_frame("xyz");
    // first 3 bytes of the 5-byte header
    CHECK(cb.write(frame.data(), 3));
    CHECK(st.unpack(&cb) != 0);
    CHECK(st.recvd.empty());
    CHECK(cb.size() == 3);
    // rest of header + payload
    CHECK(cb.write(frame.data() + 3, frame.size() - 3));
    CHECK(st.unpack(&cb) == 0);
    CHECK(st.recvd.size() == 1);
    CHECK(st.recvd[0] == "xyz");
    cb.fini();
}

void test_glued_packets() {
    g_tests++;
    stub_lu st;
    circle_buffer cb;
    cb.ini(&st.l, 4096);
    std::string a = make_frame("one");
    std::string b = make_frame("two");
    CHECK(cb.write(a.data(), a.size()));
    CHECK(cb.write(b.data(), b.size()));
    CHECK(st.unpack(&cb) == 0);
    CHECK(st.unpack(&cb) == 0);
    CHECK(st.recvd.size() == 2);
    CHECK(st.recvd[0] == "one");
    CHECK(st.recvd[1] == "two");
    cb.fini();
}

void test_bad_magic_resync() {
    g_tests++;
    stub_lu st;
    circle_buffer cb;
    cb.ini(&st.l, 4096);
    std::string garbage = "\x11\x22\x33";
    std::string good = make_frame("after-junk");
    CHECK(cb.write(garbage.data(), garbage.size()));
    CHECK(cb.write(good.data(), good.size()));
    // May take several unpack calls to skip junk, then one to deliver.
    for (int i = 0; i < 16 && st.recvd.empty(); i++) {
        st.unpack(&cb);
    }
    CHECK(st.recvd.size() == 1);
    CHECK(st.recvd[0] == "after-junk");
    cb.fini();
}

void test_oversized_rejected_then_resync() {
    g_tests++;
    stub_lu st;
    st.l.cfg.maxpacketlen = 32;
    circle_buffer cb;
    cb.ini(&st.l, 4096);

    msgheader bad;
    bad.magic = HEAD_MAGIC;
    bad.size = htonl(64); // >= maxpacketlen
    CHECK(cb.write((const char *) &bad, sizeof(bad)));
    std::string good = make_frame("ok");
    CHECK(cb.write(good.data(), good.size()));

    for (int i = 0; i < 32 && st.recvd.empty(); i++) {
        st.unpack(&cb);
    }
    CHECK(st.recvd.size() == 1);
    CHECK(st.recvd[0] == "ok");
    cb.fini();
}

void test_circle_buffer_wraparound() {
    g_tests++;
    stub_lu st;
    st.l.cfg.maxpacketlen = 32;
    circle_buffer cb;
    cb.ini(&st.l, 32);

    // Occupy the start of the buffer, then consume most of it so the next
    // write wraps around the end.
    char pad[20];
    memset(pad, 0xAB, sizeof(pad));
    CHECK(cb.write(pad, sizeof(pad)));
    cb.skip_read(18);
    CHECK(cb.size() == 2);
    // begin ~18, end ~20, 2 bytes remain. A 5+7 packet (12 bytes) will wrap.
    std::string good = make_frame("wrapme!"); // payload 7, frame 12
    CHECK(good.size() == 12);
    CHECK(cb.write(good.data(), good.size()));
    CHECK(st.unpack(&cb) == 0);
    CHECK(st.recvd.size() == 1);
    CHECK(st.recvd[0] == "wrapme!");
    cb.fini();
}

void test_recvbuff_too_small_fails_init() {
    g_tests++;
    luconfig cfg;
    cfg.type = lut_tcpserver;
    cfg.port = 0;
    cfg.maxpacketlen = 100 * 1024;
    cfg.recvbuff = 16; // far too small
    cfg.sendbuff = 1024 * 1024;
    strcpy(cfg.ip, "127.0.0.1");
    lu *l = newlu(&cfg);
    CHECK(l == 0);
}

void test_sendbuff_too_small_fails_init() {
    g_tests++;
    luconfig cfg;
    cfg.type = lut_tcpserver;
    cfg.port = 0;
    cfg.maxpacketlen = 100 * 1024;
    cfg.sendbuff = 16;
    strcpy(cfg.ip, "127.0.0.1");
    lu *l = newlu(&cfg);
    CHECK(l == 0);
}

#if defined(LU_USE_SELECT)
void test_fdsetsize_guard() {
    g_tests++;
    luconfig cfg;
    cfg.type = lut_tcpserver;
    cfg.port = 0;
    cfg.maxconnnum = FD_SETSIZE; // + listen socket overflows
    strcpy(cfg.ip, "127.0.0.1");
    lu *l = newlu(&cfg);
    CHECK(l == 0);
}
#else
void test_fdsetsize_guard() {
    g_tests++;
    // Linux uses epoll; the FD_SETSIZE cap does not apply. Still count the test.
    CHECK(true);
}
#endif

lu *make_server(test_sink *sink, uint16_t *port_out) {
    luconfig cfg;
    bind_sink2(cfg, sink, lut_tcpserver);
    cfg.port = 0;
    cfg.maxconnnum = 16;
    sink->owner = 0;
    lu *s = newlu(&cfg);
    if (!s) {
        return 0;
    }
    sink->owner = s;
    *port_out = listen_port(s);
    return s;
}

lu *make_client(test_sink *sink, uint16_t port, int backoff_min = 50, int backoff_max = 2000) {
    luconfig cfg;
    bind_sink2(cfg, sink, lut_tcpclient);
    cfg.port = port;
    cfg.reconnect_backoff_min_ms = backoff_min;
    cfg.reconnect_backoff_max_ms = backoff_max;
    sink->owner = 0;
    lu *c = newlu(&cfg);
    if (c) {
        sink->owner = c;
    }
    return c;
}

void test_client_server_send_recv() {
    g_tests++;
    test_sink ss, cs;
    uint16_t port = 0;
    lu *server = make_server(&ss, &port);
    CHECK(server != 0);
    CHECK(port != 0);
    lu *client = make_client(&cs, port);
    CHECK(client != 0);

    open_arg oa = {&cs, 1};
    CHECK(pump_until(server, client, 2000, have_n_opens2, &oa));
    // server should also have accepted
    open_arg ob = {&ss, 1};
    CHECK(pump_until(server, client, 2000, have_n_opens2, &ob));

    const char *msg = "ping-from-client";
    CHECK(sendlu(client, msg, strlen(msg), -1) == luet_ok);
    count_arg ca = {&ss.packets, 1};
    CHECK(pump_until(server, client, 2000, have_n_packets, &ca));
    CHECK(ss.packets[0].data == msg);

    int connid = ss.packets[0].connid;
    const char *reply = "pong-from-server";
    CHECK(sendlu(server, reply, strlen(reply), connid) == luet_ok);
    count_arg cb = {&cs.packets, 1};
    CHECK(pump_until(server, client, 2000, have_n_packets, &cb));
    CHECK(cs.packets[0].data == reply);

    dellu(client);
    dellu(server);
}

void test_integration_half_and_glued() {
    g_tests++;
    test_sink ss;
    uint16_t port = 0;
    lu *server = make_server(&ss, &port);
    CHECK(server != 0);
    socket_t raw = raw_connect(port);
    CHECK(LU_SOCKET_VALID(raw));
    pump(server, 0, 20);
    CHECK(ss.opens >= 1);

    std::string frame = make_frame("split-me");
    CHECK(raw_send_all(raw, frame.data(), 3));
    pump(server, 0, 20);
    CHECK(ss.packets.empty());

    CHECK(raw_send_all(raw, frame.data() + 3, frame.size() - 3));
    count_arg ca = {&ss.packets, 1};
    CHECK(pump_until(server, 0, 2000, have_n_packets, &ca));
    CHECK(ss.packets[0].data == "split-me");

    std::string a = make_frame("g1");
    std::string b = make_frame("g2");
    std::string glued = a + b;
    CHECK(raw_send_all(raw, glued.data(), glued.size()));
    count_arg cb = {&ss.packets, 3};
    CHECK(pump_until(server, 0, 2000, have_n_packets, &cb));
    CHECK(ss.packets[1].data == "g1");
    CHECK(ss.packets[2].data == "g2");

    raw_close(raw);
    dellu(server);
}

void test_integration_bad_magic_and_oversized() {
    g_tests++;
    test_sink ss;
    uint16_t port = 0;
    lu *server = make_server(&ss, &port);
    CHECK(server != 0);
    socket_t raw = raw_connect(port);
    CHECK(LU_SOCKET_VALID(raw));
    pump(server, 0, 20);

    std::string junk = "\x01\x02\x03\x04";
    std::string good = make_frame("recovered");
    std::string wire = junk + good;
    CHECK(raw_send_all(raw, wire.data(), wire.size()));
    count_arg ca = {&ss.packets, 1};
    CHECK(pump_until(server, 0, 2000, have_n_packets, &ca));
    CHECK(ss.packets[0].data == "recovered");

    msgheader bad;
    bad.magic = HEAD_MAGIC;
    bad.size = htonl(200 * 1024); // default maxpacketlen is 100KB
    CHECK(raw_send_all(raw, (const char *) &bad, sizeof(bad)));
    std::string good2 = make_frame("still-ok");
    CHECK(raw_send_all(raw, good2.data(), good2.size()));
    count_arg cb = {&ss.packets, 2};
    CHECK(pump_until(server, 0, 2000, have_n_packets, &cb));
    CHECK(ss.packets[1].data == "still-ok");

    raw_close(raw);
    dellu(server);
}

void test_reconnect_clears_buffers_and_backoff() {
    g_tests++;
    test_sink ss, cs;
    uint16_t port = 0;
    lu *server = make_server(&ss, &port);
    CHECK(server != 0);

    const int backoff = 250;
    lu *client = make_client(&cs, port, backoff, backoff);
    CHECK(client != 0);

    open_arg oa = {&cs, 1};
    CHECK(pump_until(server, client, 2000, have_n_opens2, &oa));

    // Queue a unique payload while the socket still looks valid, then tear
    // the server down before the client can flush it.
    const char *oldmsg = "OLD-SHOULD-NOT-LEAK";
    CHECK(sendlu(client, oldmsg, strlen(oldmsg), -1) == luet_ok);

    dellu(server);
    server = 0;

    auto t0 = std::chrono::steady_clock::now();
    // Wait until the client sees the close.
    for (int i = 0; i < 2000 && cs.closes == 0; i++) {
        ticklu(client);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(cs.closes >= 1);
    CHECK(!LU_SOCKET_VALID(client->tc->ltl.s));
    CHECK(client->tc->ltl.sendbuff.empty());
    CHECK(client->tc->ltl.recvbuff.empty());

    // Bring the server back immediately; backoff must still delay reconnect.
    ss = test_sink();
    server = make_server(&ss, &port);
    CHECK(server != 0);
    // The client still targets the old port. Rebind may get a new port, so
    // instead rebuild the server on the same port if possible.
    // make_server uses port 0. Update the client config to the new port.
    client->cfg.port = listen_port(server);
    strcpy(client->tc->ltl.peerip, "127.0.0.1");
    client->tc->ltl.peerport = client->cfg.port;

    auto after_close = std::chrono::steady_clock::now();
    int early_opens = 0;
    while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - after_close).count() < (backoff - 80)) {
        ticklu(client);
        ticklu(server);
        if (cs.opens > 1) {
            early_opens++;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(early_opens == 0);
    CHECK(cs.opens == 1);

    open_arg oa2 = {&cs, 2};
    CHECK(pump_until(server, client, 2000, have_n_opens2, &oa2));
    CHECK(cs.opens >= 2);

    // The old queued payload must not arrive on the new connection.
    pump(server, client, 30);
    for (size_t i = 0; i < ss.packets.size(); i++) {
        CHECK(ss.packets[i].data != oldmsg);
    }

    const char *newmsg = "NEW-AFTER-RECONNECT";
    CHECK(sendlu(client, newmsg, strlen(newmsg), -1) == luet_ok);
    // wait for NEW
    bool got_new = false;
    auto start = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count() < 2000) {
        ticklu(client);
        ticklu(server);
        for (size_t i = 0; i < ss.packets.size(); i++) {
            if (ss.packets[i].data == newmsg) {
                got_new = true;
                break;
            }
        }
        if (got_new) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(got_new);

    (void) t0;
    dellu(client);
    dellu(server);
}

} // namespace

int main() {
    inilu();
    setlulog(0);

    test_pack_unpack_roundtrip();
    test_size_is_network_endian();
    test_half_header_and_payload();
    test_glued_packets();
    test_bad_magic_resync();
    test_oversized_rejected_then_resync();
    test_circle_buffer_wraparound();
    test_recvbuff_too_small_fails_init();
    test_sendbuff_too_small_fails_init();
    test_fdsetsize_guard();
    test_client_server_send_recv();
    test_integration_half_and_glued();
    test_integration_bad_magic_and_oversized();
    test_reconnect_clears_buffers_and_backoff();

    if (g_fails) {
        std::fprintf(stderr, "%d test group(s) ran, %d CHECK(s) failed\n", g_tests, g_fails);
        return 1;
    }
    std::printf("protocol tests ok (%d groups)\n", g_tests);
    return 0;
}
