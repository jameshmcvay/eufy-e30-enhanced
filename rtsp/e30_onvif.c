/* Explicit HTTP endpoint for PullPoint events. One bounded nonblocking poll loop.
 * Built into e30_motion to share its static libc on flash, run as a separate process. */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include "onvif_feed.h"
#include "onvif_xml.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../hksv3/srtp.h"
#pragma GCC diagnostic pop

#define SOAP "http://www.w3.org/2003/05/soap-envelope"
#define DEV "http://www.onvif.org/ver10/device/wsdl"
#define EVT "http://www.onvif.org/ver10/events/wsdl"
#define TT "http://www.onvif.org/ver10/schema"
#define TN "http://www.onvif.org/ver10/topics"
#define WSA "http://www.w3.org/2005/08/addressing"
#define WSN "http://docs.oasis-open.org/wsn/b-2"
#define WST "http://docs.oasis-open.org/wsn/t-1"
#define WSSE_BASE "http://docs.oasis-open.org/wss/2004/01/oasis-200401-wss-"
#define WSSE WSSE_BASE "wssecurity-secext-1.0.xsd"
#define WSU WSSE_BASE "wssecurity-utility-1.0.xsd"
#define DIGEST WSSE_BASE "username-token-profile-1.0#PasswordDigest"
#define DIALECT "http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet"
#define CONCRETE "http://docs.oasis-open.org/wsn/t-1/TopicExpression/Concrete"
#define TOPICS 2
#define DEVICE "/onvif/device_service"
#define EVENTS "/onvif/events"
#define SUB EVENTS "/sub/"
#define CLIENTS 8
#define SUBSCRIBERS 4
#define REQUEST 8192
#define REPLY 8192

static const char *credentials, *feed;
static char base[64];
static struct motion_history history;
static unsigned serial;
static const char *const topic_paths[TOPICS] = {"RuleEngine/CellMotionDetector/Motion", "VideoSource/MotionAlarm"};
static struct subscription {
    unsigned id, topics;                /* topics: one bit per entry of topic_paths */
    int64_t expiry, generation;
    uint64_t cursor;
    struct motion_event initial;
    int initialized, part;              /* part: the next topic to send for the current event */
} subs[SUBSCRIBERS];

struct client {
    int fd, received, length, sent, limit;
    int64_t deadline;
    unsigned pulling, delivering;
    char data[REQUEST + 1], reply[REPLY], message_id[128];
};
static struct client clients[CLIENTS];

static int64_t ticks(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static void stamp(time_t t, char out[32])
{
    strftime(out, 32, "%Y-%m-%dT%H:%M:%SZ", gmtime(&t));
}

static int read_credentials(char buf[100], char **pwd)
{
    int fd = open(credentials, O_RDONLY);
    if (fd < 0) return 0;
    ssize_t n = read(fd, buf, 99);
    close(fd);
    if (n <= 0 || n >= 99 || memchr(buf, 0, n)) return 0;
    if (buf[n - 1] == '\n') --n;
    buf[n] = 0;
    *pwd = strchr(buf, ':');
    if (!*pwd) return 0;
    *(*pwd)++ = 0;
    const char *chars = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._~-";
    return *buf && strlen(buf) <= 32 && strlen(*pwd) >= 8 && strlen(*pwd) <= 64 &&
           buf[strspn(buf, chars)] == 0 && (*pwd)[strspn(*pwd, chars)] == 0;
}

static int decode(struct span s, uint8_t *out, unsigned cap)
{
    const char *alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (!s.n || s.n % 4) return -1;
    unsigned value = 0, bits = 0, n = 0;
    size_t i = 0;
    for (; i < s.n && s.p[i] != '='; ++i) {
        const char *c = strchr(alphabet, s.p[i]);
        if (!c) return -1;
        value = (value << 6) | (unsigned)(c - alphabet);
        bits += 6;
        if (bits >= 8) {
            if (n == cap) return -1;
            bits -= 8;
            out[n++] = value >> bits;
        }
    }
    if ((value & ((1u << bits) - 1)) || s.n - i != bits / 2) return -1;
    for (; i < s.n; ++i) if (s.p[i] != '=') return -1;
    return (int)n;
}

/* Compare canonical UTC seconds lexically, including clients with fractional seconds. */
static int fresh(struct span s)
{
    char lo[32], hi[32], t[32];
    if (s.n < 20 || s.n > 30 || s.p[s.n - 1] != 'Z') return 0;
    for (int i = 0; i < 19; ++i) {
        char shape = "0000-00-00T00:00:00"[i];
        if (shape == '0' ? !isdigit((unsigned char)s.p[i]) : s.p[i] != shape) return 0;
    }
    if (s.n > 20) {
        if (s.n == 21 || s.p[19] != '.') return 0;
        for (size_t i = 20; i + 1 < s.n; ++i) if (!isdigit((unsigned char)s.p[i])) return 0;
    }
    memcpy(t, s.p, 19);
    strcpy(t + 19, "Z");
    time_t now = time(NULL);
    stamp(now - 60, lo);
    stamp(now + 60, hi);
    return strcmp(lo, t) <= 0 && strcmp(t, hi) <= 0;
}

static int authenticated(struct document *d, int header)
{
    static struct { uint8_t digest[20]; int64_t until; } recent[512];
    int token = child(d, child(d, header, WSSE, "Security"), WSSE, "UsernameToken");
    int password = child(d, token, WSSE, "Password");
    struct span created = d->nodes[child(d, token, WSU, "Created")].value;
    char user[100], *pwd;
    if (!equals(attr(d, password, "Type"), DIGEST) || !fresh(created) ||
        !read_credentials(user, &pwd) ||
        !equals(d->nodes[child(d, token, WSSE, "Username")].value, user)) return 0;
    uint8_t nonce[64], given[20], digest[20];
    int n = decode(d->nodes[child(d, token, WSSE, "Nonce")].value, nonce, sizeof nonce);
    if (n <= 0 || decode(d->nodes[password].value, given, sizeof given) != 20) return 0;
    struct sha1 sha;
    sha1_init(&sha);
    sha1_add(&sha, nonce, n);
    sha1_add(&sha, (const uint8_t *)created.p, created.n);
    sha1_add(&sha, (const uint8_t *)pwd, strlen(pwd));
    sha1_end(&sha, digest);
    unsigned diff = 0;
    for (int i = 0; i < 20; ++i) diff |= digest[i] ^ given[i];
    if (diff) return 0;
    int64_t now = ticks();
    int slot = -1;
    for (int i = 0; i < 512; ++i) {
        if (recent[i].until <= now) slot = i;
        else if (!memcmp(recent[i].digest, digest, 20)) return 0;
    }
    if (slot < 0) return 0;
    memcpy(recent[slot].digest, digest, 20);
    recent[slot].until = now + 121000;
    return 1;
}

static void refresh(void)
{
    struct motion_history h;
    int fd = open(feed, O_RDONLY);
    if (fd < 0) return;
    if (read(fd, &h, sizeof h) == sizeof h && h.count) history = h;
    close(fd);
}

static void snapshot(struct subscription *s)
{
    s->generation = history.generation;
    s->cursor = history.count;
    s->initialized = 1;
    s->part = 0;
    s->initial = (struct motion_event){time(NULL), history.count ?
        history.events[(history.count - 1) % HISTORY].active : 0};
}

static struct subscription *lookup(unsigned id)
{
    for (int i = 0; i < SUBSCRIBERS; ++i)
        if (id && subs[i].id == id && subs[i].expiry > ticks()) return &subs[i];
    return NULL;
}

static void append(struct client *c, const char *fmt, ...)
{
    if (c->length < 0) return;
    va_list ap;
    va_start(ap, fmt);
    int left = REPLY - c->length;
    int n = vsnprintf(c->reply + c->length, left, fmt, ap);
    va_end(ap);
    c->length = n < 0 || n >= left ? -1 : c->length + n;
}

/* HTTP/1.0 closes after the envelope, so no length backpatch or chunk encoding. */
static void begin(struct client *c, const char *status, const char *action)
{
    c->length = 0;
    c->deadline = ticks() + 3000;
    c->pulling = 0;
    append(c, "HTTP/1.0 %s\r\nConnection: close\r\nContent-Type: application/soap+xml; charset=utf-8\r\n\r\n"
           "<s:Envelope xmlns:s=\"" SOAP "\" xmlns:d=\"" DEV "\" xmlns:t=\"" EVT "\" xmlns:tt=\"" TT
           "\" xmlns:w=\"" WSA "\" xmlns:b=\"" WSN "\" xmlns:wstop=\"" WST "\" xmlns:tns1=\"" TN
           "\" xmlns:xs=\"http://www.w3.org/2001/XMLSchema\" xmlns:ter=\"http://www.onvif.org/ver10/error\">"
           "<s:Header><w:Action>%s</w:Action>", status, action);
    if (c->message_id[0]) append(c, "<w:RelatesTo>%s</w:RelatesTo>", c->message_id);
    append(c, "</s:Header><s:Body>");
}

static void end(struct client *c) { append(c, "</s:Body></s:Envelope>"); }

static void fault(struct client *c, const char *status, const char *code)
{
    begin(c, status, WSA "/fault");
    append(c, "<s:Fault><s:Code><s:Value>s:Sender</s:Value><s:Subcode><s:Value>%s</s:Value></s:Subcode>"
           "</s:Code><s:Reason><s:Text xml:lang=\"en\">%s</s:Text></s:Reason></s:Fault>", code, code);
    end(c);
}

static void times(struct client *c, struct subscription *s, const char *prefix)
{
    time_t now = time(NULL);
    char current[32], expiry[32];
    stamp(now, current);
    stamp(now + (s->expiry - ticks() + 999) / 1000, expiry);
    append(c, "<%s:CurrentTime>%s</%s:CurrentTime><%s:TerminationTime>%s</%s:TerminationTime>",
           prefix, current, prefix, prefix, expiry, prefix);
}

static int next_topic(unsigned topics, int from)
{
    while (from < TOPICS && !(topics >> from & 1)) ++from;
    return from;
}

static void pull(struct client *c)
{
    struct subscription *s = lookup(c->pulling);
    if (!s) { fault(c, "400 Bad Request", "b:ResourceUnknownFault"); return; }
    if (s->generation != history.generation || history.count - s->cursor > HISTORY) snapshot(s);
    if (!s->initialized && s->cursor == history.count && ticks() < c->deadline) return;
    begin(c, "200 OK", EVT "/PullPointSubscription/PullMessagesResponse");
    append(c, "<t:PullMessagesResponse>");
    times(c, s, "t");
    c->delivering = s->id;
    for (int i = 0; i < c->limit && (s->initialized || s->cursor < history.count); ++i) {
        int initial = s->initialized;
        struct motion_event e = initial ? s->initial : history.events[s->cursor % HISTORY];
        int part = next_topic(s->topics, s->part);
        char utc[32];
        stamp(e.utc, utc);
        append(c, "<b:NotificationMessage><b:Topic Dialect=\"" CONCRETE "\">tns1:%s</b:Topic><b:Message>"
               "<tt:Message UtcTime=\"%s\" PropertyOperation=\"%s\"><tt:Source>",
               topic_paths[part], utc, initial ? "Initialized" : "Changed");
        if (part) append(c, "<tt:SimpleItem Name=\"Source\" Value=\"Video0\"/>");
        else append(c, "<tt:SimpleItem Name=\"VideoSourceConfigurationToken\" Value=\"Video0\"/>"
                    "<tt:SimpleItem Name=\"VideoAnalyticsConfigurationToken\" Value=\"Analytics0\"/>"
                    "<tt:SimpleItem Name=\"Rule\" Value=\"Motion\"/>");
        append(c, "</tt:Source><tt:Data><tt:SimpleItem Name=\"%s\" Value=\"%s\"/></tt:Data></tt:Message>"
               "</b:Message></b:NotificationMessage>", part ? "State" : "IsMotion", e.active ? "true" : "false");
        s->part = next_topic(s->topics, part + 1);
        if (s->part == TOPICS) { s->part = 0; s->initialized = 0; s->cursor += !initial; }
    }
    append(c, "</t:PullMessagesResponse>");
    end(c);
}

static int number(struct span v, int maximum)
{
    if (!v.n || v.n > 9) return -1;
    int n = 0;
    for (size_t i = 0; i < v.n; ++i) {
        if (!isdigit((unsigned char)v.p[i])) return -1;
        n = n * 10 + v.p[i] - '0';
    }
    return n > maximum ? -1 : n;
}

/* Bounded relative durations in seconds or minutes. */
static int duration(struct span v, int maximum)
{
    if (v.n < 4 || memcmp(v.p, "PT", 2)) return -1;
    char unit = v.p[v.n - 1];
    if (unit != 'S' && unit != 'M') return -1;
    int scale = unit == 'M' ? 60 : 1;
    int n = number((struct span){v.p + 2, v.n - 3}, maximum / scale);
    return n < 0 ? -1 : n * scale;
}

static void properties(struct client *c)
{
    begin(c, "200 OK", EVT "/EventPortType/GetEventPropertiesResponse");
    append(c, "<t:GetEventPropertiesResponse><t:TopicNamespaceLocation>"
           "http://www.onvif.org/onvif/ver10/topics/topicns.xml</t:TopicNamespaceLocation>"
           "<b:FixedTopicSet>true</b:FixedTopicSet><wstop:TopicSet><tns1:RuleEngine><CellMotionDetector>"
           "<Motion wstop:topic=\"true\"><tt:MessageDescription IsProperty=\"true\"><tt:Source>"
           "<tt:SimpleItemDescription Name=\"VideoSourceConfigurationToken\" Type=\"tt:ReferenceToken\"/>"
           "<tt:SimpleItemDescription Name=\"VideoAnalyticsConfigurationToken\" Type=\"tt:ReferenceToken\"/>"
           "<tt:SimpleItemDescription Name=\"Rule\" Type=\"xs:string\"/></tt:Source><tt:Data>"
           "<tt:SimpleItemDescription Name=\"IsMotion\" Type=\"xs:boolean\"/></tt:Data></tt:MessageDescription>"
           "</Motion></CellMotionDetector></tns1:RuleEngine>"
           "<tns1:VideoSource><MotionAlarm wstop:topic=\"true\"><tt:MessageDescription IsProperty=\"true\"><tt:Source>"
           "<tt:SimpleItemDescription Name=\"Source\" Type=\"tt:ReferenceToken\"/></tt:Source><tt:Data>"
           "<tt:SimpleItemDescription Name=\"State\" Type=\"xs:boolean\"/></tt:Data></tt:MessageDescription>"
           "</MotionAlarm></tns1:VideoSource></wstop:TopicSet>"
           "<b:TopicExpressionDialect>" CONCRETE "</b:TopicExpressionDialect>"
           "<b:TopicExpressionDialect>" DIALECT "</b:TopicExpressionDialect>"
           "<t:MessageContentSchemaLocation>http://www.onvif.org/onvif/ver10/schema/onvif.xsd"
           "</t:MessageContentSchemaLocation></t:GetEventPropertiesResponse>");
    end(c);
}

/* One advertised topic under a prefix bound to the ONVIF topic namespace: its bit, else 0. */
static unsigned filter_topic(const struct document *d, int expr, struct span topic)
{
    const char *colon = topic.p ? memchr(topic.p, ':', topic.n) : NULL;
    if (!colon || colon == topic.p || colon - topic.p > 40) return 0;
    size_t prefix = colon - topic.p;
    unsigned bit = 0;
    for (int i = 0; i < TOPICS; ++i)
        if (equals((struct span){colon + 1, topic.n - prefix - 1}, topic_paths[i])) bit = 1u << i;
    char decl[48] = "xmlns:";
    memcpy(decl + 6, topic.p, prefix);
    for (int i = expr; bit && i; i = d->nodes[i].parent) {
        struct span ns = attr(d, i, decl);
        if (ns.p) return equals(ns, TN) ? bit : 0;
    }
    return 0;
}

/* The topics a subscription asks for, all of them without a filter; 0 for a filter not offered. */
static unsigned motion_filter(const struct document *d, int op)
{
    unsigned all = (1u << TOPICS) - 1, topics = 0;
    int filter = child(d, op, EVT, "Filter");
    if (!filter) return all;
    int expr = child(d, filter, WSN, "TopicExpression");
    for (int i = filter + 1; i <= d->count; ++i)
        if (d->nodes[i].parent == filter && i != expr) return 0;
    if (!expr) return d->nodes[filter].value.n ? 0 : all;
    struct span dialect = attr(d, expr, "Dialect"), rest = d->nodes[expr].value;
    int set = equals(dialect, DIALECT);             /* only the set dialect joins topics with | */
    if (!set && !equals(dialect, CONCRETE)) return 0;
    for (;;) {
        const char *bar = set && rest.p ? memchr(rest.p, '|', rest.n) : NULL;
        struct span topic = {rest.p, bar ? (size_t)(bar - rest.p) : rest.n};
        unsigned bit = filter_topic(d, expr, topic);
        if (!bit) return 0;
        topics |= bit;
        if (!bar) return topics;
        rest = (struct span){bar + 1, rest.n - topic.n - 1};
    }
}

static void dispatch(struct client *c, char *path, const char *xml)
{
    struct document d = {0};
    if (!parse_xml(&d, xml) || !named(&d, 1, SOAP, "Envelope")) goto invalid;
    int header = child(&d, 1, SOAP, "Header");
    int body = child(&d, 1, SOAP, "Body");
    int op = body + 1;
    if (!body || op > d.count || d.nodes[op].parent != body) goto invalid;
    for (int i = op + 1; i <= d.count; ++i) if (d.nodes[i].parent == body) goto invalid;
    if (!authenticated(&d, header)) { fault(c, "401 Unauthorized", "ter:NotAuthorized"); return; }
    struct span mid = d.nodes[child(&d, header, WSA, "MessageID")].value;
    if (mid.n) {
        if (!copy_text(mid, c->message_id, sizeof c->message_id) ||
            strpbrk(c->message_id, "<>&\"'")) { c->message_id[0] = 0; goto invalid; }
    }
    refresh();
    if (!strcmp(path, DEVICE) && named(&d, op, DEV, "GetCapabilities")) {
        begin(c, "200 OK", DEV "/GetCapabilitiesResponse");
        append(c, "<d:GetCapabilitiesResponse><d:Capabilities><tt:Device><tt:XAddr>%s" DEVICE
               "</tt:XAddr></tt:Device><tt:Events><tt:XAddr>%s" EVENTS "</tt:XAddr>"
               "<tt:WSSubscriptionPolicySupport>false</tt:WSSubscriptionPolicySupport>"
               "<tt:WSPullPointSupport>true</tt:WSPullPointSupport>"
               "<tt:WSPausableSubscriptionManagerInterfaceSupport>false</tt:WSPausableSubscriptionManagerInterfaceSupport>"
               "</tt:Events></d:Capabilities></d:GetCapabilitiesResponse>", base, base);
    } else if (!strcmp(path, DEVICE) && named(&d, op, DEV, "GetServices")) {
        begin(c, "200 OK", DEV "/GetServicesResponse");
        append(c, "<d:GetServicesResponse>");
        for (int i = 0; i < 2; ++i)
            append(c, "<d:Service><d:Namespace>%s</d:Namespace><d:XAddr>%s%s</d:XAddr>"
                   "<d:Version><tt:Major>1</tt:Major><tt:Minor>0</tt:Minor></d:Version></d:Service>",
                   i ? EVT : DEV, base, i ? EVENTS : DEVICE);
        append(c, "</d:GetServicesResponse>");
    } else if (!strcmp(path, EVENTS) && named(&d, op, EVT, "GetEventProperties")) {
        properties(c);
        return;
    } else if (!strcmp(path, EVENTS) && named(&d, op, EVT, "CreatePullPointSubscription")) {
        unsigned topics = motion_filter(&d, op);
        if (!topics) { fault(c, "400 Bad Request", "b:InvalidFilterFault"); return; }
        int term = child(&d, op, EVT, "InitialTerminationTime");
        int life = term ? duration(d.nodes[term].value, 3600) : 60;
        if (life < 1) goto invalid;
        struct subscription *s = NULL;
        for (int i = 0; i < SUBSCRIBERS; ++i) if (subs[i].expiry <= ticks()) { s = &subs[i]; break; }
        if (!s) { fault(c, "503 Service Unavailable", "ter:MaxPullPointsReached"); return; }
        s->id = ++serial;
        s->topics = topics;
        s->expiry = ticks() + life * 1000;
        snapshot(s);
        begin(c, "200 OK", EVT "/EventPortType/CreatePullPointSubscriptionResponse");
        append(c, "<t:CreatePullPointSubscriptionResponse><t:SubscriptionReference><w:Address>%s" SUB
               "%u</w:Address></t:SubscriptionReference>", base, s->id);
        times(c, s, "b");
        append(c, "</t:CreatePullPointSubscriptionResponse>");
    } else if (!strncmp(path, SUB, sizeof SUB - 1)) {
        const char *id = path + sizeof SUB - 1;
        struct subscription *s = lookup(number((struct span){id, strlen(id)}, INT_MAX));
        if (!s) { fault(c, "400 Bad Request", "b:ResourceUnknownFault"); return; }
        if (named(&d, op, EVT, "PullMessages")) {
            int wait = duration(d.nodes[child(&d, op, EVT, "Timeout")].value, 300);
            int limit = number(d.nodes[child(&d, op, EVT, "MessageLimit")].value, INT_MAX);
            if (wait < 0 || limit < 1) goto invalid;
            for (int i = 0; i < CLIENTS; ++i)
                if (clients[i].pulling == s->id || clients[i].delivering == s->id) goto invalid;
            c->deadline = ticks() + wait * 1000;
            c->pulling = s->id;
            c->limit = limit > 8 ? 8 : limit;
            pull(c);
            return;
        } else if (named(&d, op, EVT, "SetSynchronizationPoint")) {
            snapshot(s);
            begin(c, "200 OK", EVT "/PullPointSubscription/SetSynchronizationPointResponse");
            append(c, "<t:SetSynchronizationPointResponse/>");
        } else if (named(&d, op, WSN, "Renew")) {
            int life = duration(d.nodes[child(&d, op, WSN, "TerminationTime")].value, 3600);
            if (life < 1) goto invalid;
            s->expiry = ticks() + life * 1000;
            begin(c, "200 OK", "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/RenewResponse");
            char expiry[32], now[32];
            stamp(time(NULL) + life, expiry);
            stamp(time(NULL), now);
            append(c, "<b:RenewResponse><b:TerminationTime>%s</b:TerminationTime><b:CurrentTime>%s</b:CurrentTime>"
                   "</b:RenewResponse>", expiry, now);
        } else if (named(&d, op, WSN, "Unsubscribe")) {
            s->id = 0; s->expiry = 0;
            begin(c, "200 OK", "http://docs.oasis-open.org/wsn/bw-2/SubscriptionManager/UnsubscribeResponse");
            append(c, "<b:UnsubscribeResponse/>");
        } else goto invalid;
    } else goto invalid;
    end(c);
    return;
invalid:
    fault(c, "400 Bad Request", "ter:InvalidArgVal");
}

static void receive_request(struct client *c)
{
    ssize_t n = read(c->fd, c->data + c->received, REQUEST - c->received);
    if (n <= 0) {
        if (!n || (errno != EAGAIN && errno != EINTR)) c->length = -1;
        return;
    }
    if (memchr(c->data + c->received, 0, n)) goto invalid;
    c->received += n;
    c->data[c->received] = 0;
    char *end_headers = strstr(c->data, "\r\n\r\n");
    if (end_headers) {
        char *line = strstr(c->data, "\r\n");
        if (strncmp(c->data, "POST ", 5)) goto invalid;
        char *path = c->data + 5;
        char *space = memchr(path, ' ', line > path ? (size_t)(line - path) : 0);
        if (!space || line - space != 9 || strncmp(space, " HTTP/1.", 8) ||
            (space[8] != '0' && space[8] != '1')) goto invalid;
        int length = -1;
        for (line += 2; line < end_headers; ) {
            char *end = strstr(line, "\r\n");
            char *colon = memchr(line, ':', end - line);
            if (!colon || colon == line || isspace((unsigned char)colon[-1])) goto invalid;
            if (colon - line == 17 && !strncasecmp(line, "Transfer-Encoding", 17)) goto invalid;
            if (colon - line == 14 && !strncasecmp(line, "Content-Length", 14)) {
                if (length >= 0) goto invalid;
                const char *v = colon + 1;
                while (v < end && (*v == ' ' || *v == '\t')) ++v;
                length = number((struct span){v, (size_t)(end - v)}, INT_MAX);
                if (length < 0) goto invalid;
            }
            line = end + 2;
        }
        int header_bytes = (int)(end_headers + 4 - c->data);
        if (length > REQUEST - header_bytes) goto large;
        if (length < 0 || c->received > header_bytes + length) goto invalid;
        if (c->received == header_bytes + length) {
            *space = 0;
            dispatch(c, path, end_headers + 4);
            return;
        }
    }
    if (c->received < REQUEST) return;
large:
    fault(c, "413 Payload Too Large", "ter:InvalidArgVal"); return;
invalid:
    fault(c, "400 Bad Request", "ter:InvalidArgVal");
}

static void attach(int fd)
{
    if (fcntl(fd, F_SETFL, O_NONBLOCK) >= 0) {
        for (int i = 0; i < CLIENTS; ++i) if (clients[i].fd < 0) {
            clients[i] = (struct client){.fd = fd, .deadline = ticks() + 3000};
            return;
        }
    }
    close(fd);
}

static void serve(int listener)
{
    struct pollfd p[CLIENTS + 1];
    for (;;) {
        int waiting = 0;
        p[CLIENTS] = (struct pollfd){listener, POLLIN, 0};
        for (int i = 0; i < CLIENTS; ++i) {
            struct client *c = &clients[i];
            p[i] = (struct pollfd){c->fd, c->length > 0 ? POLLOUT : POLLIN, 0};
            if (c->fd >= 0) waiting = 1;
        }
        if (poll(p, CLIENTS + 1, waiting ? 150 : -1) < 0) {
            if (errno == EINTR) continue;
            return;
        }
        int updated = 0;
        for (int i = 0; i < CLIENTS; ++i) {
            struct client *c = &clients[i];
            if (c->fd < 0) continue;
            short ready = p[i].revents;
            if (ready & (POLLERR | POLLNVAL | POLLHUP)) c->length = -1;
            else if (c->pulling) {
                if (ready & POLLIN) c->length = -1;
                else {
                    if (!updated) { refresh(); updated = 1; }
                    pull(c);
                }
            } else if (ready & POLLIN) receive_request(c);
            else if (ready & POLLOUT) {
                ssize_t n = write(c->fd, c->reply + c->sent, c->length - c->sent);
                if (n > 0) c->sent += n;
                else if (n == 0 || (errno != EINTR && errno != EAGAIN)) c->length = -1;
                if (c->sent == c->length) { c->delivering = 0; c->length = -1; }
            }
            if (c->length < 0 || (!c->pulling && ticks() >= c->deadline)) {
                struct subscription *lost = lookup(c->delivering);
                if (lost) snapshot(lost);
                close(c->fd); c->fd = -1; c->pulling = c->delivering = 0;
            }
        }
        if (p[CLIENTS].revents & POLLIN) {
            int fd = accept(listener, NULL, NULL);
            if (fd >= 0) attach(fd);
        }
    }
}

int onvif_main(int argc, char **argv)
{
    if (argc != 4) return 2;
    setpriority(PRIO_PROCESS, 0, 10);                 /* a busy client must not take time from the streams */
    credentials = argv[2]; feed = argv[3];
    char user[100], *pwd;
    if (!read_credentials(user, &pwd)) return 1;
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(8081)};
    if (!inet_aton(argv[1], &addr.sin_addr) || addr.sin_addr.s_addr == INADDR_ANY) return 2;
    snprintf(base, sizeof base, "http://%s:8081", inet_ntoa(addr.sin_addr));
    for (int i = 0; i < CLIENTS; ++i) clients[i].fd = -1;
    serial = (unsigned)ticks() % 900000000;
    signal(SIGPIPE, SIG_IGN);
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (fd < 0) return 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) || listen(fd, CLIENTS) ||
        fcntl(fd, F_SETFL, O_NONBLOCK) < 0) { close(fd); return 1; }
    serve(fd);
    close(fd);
    return 1;
}
