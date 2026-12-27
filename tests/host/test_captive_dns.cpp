// Host tests for the pure captive-portal DNS reply builder.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#include "captive_dns.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const char *expr, const char *file, int line)
{
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL %s:%d: %s\n", file, line, expr);
    }
}

template <typename A, typename B>
void checkEq(const A &a, const B &b, const char *expr_a, const char *expr_b,
             const char *file, int line)
{
    ++g_checks;
    if (!(a == b)) {
        ++g_failures;
        std::ostringstream sa;
        std::ostringstream sb;
        sa << a;
        sb << b;
        std::printf("FAIL %s:%d: %s == %s\n  got:  %s\n  want: %s\n", file, line, expr_a,
                    expr_b, sa.str().c_str(), sb.str().c_str());
    }
}

#define CHECK(expr) check((expr), #expr, __FILE__, __LINE__)
#define CHECK_EQ(a, b) checkEq((a), (b), #a, #b, __FILE__, __LINE__)

using Bytes = std::vector<uint8_t>;

uint16_t u16(const Bytes &b, size_t off)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(b[off]) << 8) | b[off + 1]);
}

uint32_t u32(const Bytes &b, size_t off)
{
    return (static_cast<uint32_t>(b[off]) << 24) | (static_cast<uint32_t>(b[off + 1]) << 16) |
           (static_cast<uint32_t>(b[off + 2]) << 8) | b[off + 3];
}

Bytes makeHeader(uint16_t id, uint16_t flags, uint16_t qd, uint16_t an = 0, uint16_t ns = 0,
                 uint16_t ar = 0)
{
    Bytes q;
    q.push_back(static_cast<uint8_t>(id >> 8));
    q.push_back(static_cast<uint8_t>(id & 0xFF));
    q.push_back(static_cast<uint8_t>(flags >> 8));
    q.push_back(static_cast<uint8_t>(flags & 0xFF));
    q.push_back(static_cast<uint8_t>(qd >> 8));
    q.push_back(static_cast<uint8_t>(qd & 0xFF));
    q.push_back(static_cast<uint8_t>(an >> 8));
    q.push_back(static_cast<uint8_t>(an & 0xFF));
    q.push_back(static_cast<uint8_t>(ns >> 8));
    q.push_back(static_cast<uint8_t>(ns & 0xFF));
    q.push_back(static_cast<uint8_t>(ar >> 8));
    q.push_back(static_cast<uint8_t>(ar & 0xFF));
    return q;
}

// Encodes a dotted name ("example.com") into uncompressed wire format.
Bytes encodeName(const std::string &dotted)
{
    Bytes out;
    size_t start = 0;
    while (start < dotted.size()) {
        size_t dot = dotted.find('.', start);
        if (dot == std::string::npos) dot = dotted.size();
        const size_t len = dot - start;
        out.push_back(static_cast<uint8_t>(len));
        out.insert(out.end(), dotted.begin() + static_cast<std::ptrdiff_t>(start),
                   dotted.begin() + static_cast<std::ptrdiff_t>(dot));
        start = dot + 1;
    }
    out.push_back(0);
    return out;
}

void appendQuestion(Bytes &q, const Bytes &wire_name, uint16_t qtype, uint16_t qclass)
{
    q.insert(q.end(), wire_name.begin(), wire_name.end());
    q.push_back(static_cast<uint8_t>(qtype >> 8));
    q.push_back(static_cast<uint8_t>(qtype & 0xFF));
    q.push_back(static_cast<uint8_t>(qclass >> 8));
    q.push_back(static_cast<uint8_t>(qclass & 0xFF));
}

Bytes makeQuery(const std::string &dotted, uint16_t qtype = 1, uint16_t qclass = 1,
                uint16_t id = 0x1234, uint16_t flags = 0x0100)
{
    Bytes q = makeHeader(id, flags, 1);
    appendQuestion(q, encodeName(dotted), qtype, qclass);
    return q;
}

// Question bytes of a simple uncompressed query (from offset 12 to the end).
Bytes questionBytes(const std::string &dotted, uint16_t qtype = 1, uint16_t qclass = 1)
{
    Bytes q;
    appendQuestion(q, encodeName(dotted), qtype, qclass);
    return q;
}

void checkHeader(const Bytes &reply, uint16_t id, bool rd, uint16_t ancount)
{
    CHECK(reply.size() >= 12);
    if (reply.size() < 12) return;
    CHECK_EQ(u16(reply, 0), id);
    // QR=1, opcode=0, AA=0, TC=0, RD copied.
    CHECK_EQ(static_cast<int>(reply[2]), rd ? 0x81 : 0x80);
    // RA=1, Z=0, RCODE=0.
    CHECK_EQ(static_cast<int>(reply[3]), 0x80);
    CHECK_EQ(u16(reply, 4), static_cast<uint16_t>(1));  // QDCOUNT
    CHECK_EQ(u16(reply, 6), ancount);                   // ANCOUNT
    CHECK_EQ(u16(reply, 8), static_cast<uint16_t>(0));  // NSCOUNT
    CHECK_EQ(u16(reply, 10), static_cast<uint16_t>(0)); // ARCOUNT
}

void checkAnswerA(const Bytes &reply, size_t question_len)
{
    const size_t off = 12 + question_len;
    CHECK_EQ(reply.size(), off + 16);
    if (reply.size() < off + 16) return;
    CHECK_EQ(static_cast<int>(reply[off]), 0xC0);
    CHECK_EQ(static_cast<int>(reply[off + 1]), 0x0C);  // pointer to offset 12
    CHECK_EQ(u16(reply, off + 2), static_cast<uint16_t>(1));   // TYPE A
    CHECK_EQ(u16(reply, off + 4), static_cast<uint16_t>(1));   // CLASS IN
    CHECK_EQ(u32(reply, off + 6), static_cast<uint32_t>(60));  // TTL 60
    CHECK_EQ(u16(reply, off + 10), static_cast<uint16_t>(4));  // RDLENGTH
    CHECK_EQ(static_cast<int>(reply[off + 12]), 192);
    CHECK_EQ(static_cast<int>(reply[off + 13]), 168);
    CHECK_EQ(static_cast<int>(reply[off + 14]), 4);
    CHECK_EQ(static_cast<int>(reply[off + 15]), 1);
}

void testAQuery()
{
    const Bytes query = makeQuery("example.com", 1, 1, 0xABCD, 0x0100);
    const Bytes qquestion = questionBytes("example.com");
    const Bytes reply = captive_dns::buildReply(query.data(), query.size());

    CHECK_EQ(reply.size(), static_cast<size_t>(12 + qquestion.size() + 16));
    if (reply.size() < 12) return;
    checkHeader(reply, 0xABCD, true, 1);
    CHECK(std::equal(qquestion.begin(), qquestion.end(), reply.begin() + 12));
    checkAnswerA(reply, qquestion.size());

    // RD=0 is copied as RD=0; RA is still 1.
    const Bytes no_rd = makeQuery("example.com", 1, 1, 0x0001, 0x0000);
    const Bytes reply_no_rd = captive_dns::buildReply(no_rd.data(), no_rd.size());
    CHECK(!reply_no_rd.empty());
    checkHeader(reply_no_rd, 0x0001, false, 1);
    checkAnswerA(reply_no_rd, qquestion.size());

    // AD/CD/Z bits in a query are ignored; the reply has clean Z bits.
    const Bytes with_cd = makeQuery("example.com", 1, 1, 0x0002, 0x0130);
    const Bytes reply_cd = captive_dns::buildReply(with_cd.data(), with_cd.size());
    CHECK(!reply_cd.empty());
    checkHeader(reply_cd, 0x0002, true, 1);
}

void testIdsPreserved()
{
    for (const uint16_t id : {static_cast<uint16_t>(0x0000), static_cast<uint16_t>(0xFFFF),
                              static_cast<uint16_t>(0x5A3C)}) {
        const Bytes query = makeQuery("a.b", 1, 1, id);
        const Bytes reply = captive_dns::buildReply(query.data(), query.size());
        CHECK(!reply.empty());
        if (reply.size() >= 2) CHECK_EQ(u16(reply, 0), id);
    }
}

void testNonAQueriesAreNodata()
{
    for (const uint16_t qtype : {static_cast<uint16_t>(28), static_cast<uint16_t>(65),
                                 static_cast<uint16_t>(15), static_cast<uint16_t>(16),
                                 static_cast<uint16_t>(255)}) {
        const Bytes query = makeQuery("captive.apple.com", qtype, 1, 0x1111, 0x0100);
        const Bytes qquestion = questionBytes("captive.apple.com", qtype, 1);
        const Bytes reply = captive_dns::buildReply(query.data(), query.size());
        CHECK(!reply.empty());
        if (reply.empty()) continue;
        CHECK_EQ(reply.size(), static_cast<size_t>(12 + qquestion.size()));
        checkHeader(reply, 0x1111, true, 0);  // NODATA: ANCOUNT=0, RCODE=0
        CHECK(std::equal(qquestion.begin(), qquestion.end(), reply.begin() + 12));
    }
}

void testEdnsAndExtraRecordsDropped()
{
    // A/IN query + EDNS0 OPT record in the additional section.
    Bytes query = makeQuery("connectivitycheck.gstatic.com", 1, 1, 0x2222, 0x0100);
    query[10] = 0x00;
    query[11] = 0x01;  // ARCOUNT=1
    const uint8_t opt[] = {0x00, 0x00, 0x29, 0x04, 0xD0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    query.insert(query.end(), std::begin(opt), std::end(opt));
    const Bytes qquestion = questionBytes("connectivitycheck.gstatic.com");
    const Bytes reply = captive_dns::buildReply(query.data(), query.size());
    CHECK(!reply.empty());
    if (reply.empty()) return;
    checkHeader(reply, 0x2222, true, 1);  // NSCOUNT=0, ARCOUNT=0 (OPT dropped)
    CHECK_EQ(reply.size(), static_cast<size_t>(12 + qquestion.size() + 16));
    CHECK(std::equal(qquestion.begin(), qquestion.end(), reply.begin() + 12));
    checkAnswerA(reply, qquestion.size());

    // AAAA + EDNS: NODATA, ARCOUNT zero.
    Bytes aaaa = makeQuery("connectivitycheck.gstatic.com", 28, 1, 0x2223, 0x0100);
    aaaa[11] = 0x01;
    aaaa.insert(aaaa.end(), std::begin(opt), std::end(opt));
    const Bytes aaaa_question = questionBytes("connectivitycheck.gstatic.com", 28, 1);
    const Bytes aaaa_reply = captive_dns::buildReply(aaaa.data(), aaaa.size());
    CHECK(!aaaa_reply.empty());
    if (aaaa_reply.empty()) return;
    checkHeader(aaaa_reply, 0x2223, true, 0);
    CHECK_EQ(aaaa_reply.size(), static_cast<size_t>(12 + aaaa_question.size()));

    // NSCOUNT/ARCOUNT in the query are zeroed even if trailing records exist.
    Bytes with_ns = makeQuery("example.org", 1, 1, 0x2224, 0x0100);
    with_ns[9] = 0x01;  // NSCOUNT=1
    for (int i = 0; i < 11; ++i) with_ns.push_back(0xAA);
    const Bytes ns_reply = captive_dns::buildReply(with_ns.data(), with_ns.size());
    CHECK(!ns_reply.empty());
    if (!ns_reply.empty()) checkHeader(ns_reply, 0x2224, true, 1);
}

void testCompressedQname()
{
    // Question at offset 12 is a pointer to a name stored after QTYPE/QCLASS
    // (forward reference, the only way to compress a single question). The
    // reply must rebuild the question uncompressed and point the answer at 12.
    Bytes query = makeHeader(0x3333, 0x0100, 1);
    query.push_back(0xC0);
    query.push_back(0x12);  // pointer to offset 18
    query.push_back(0x00);
    query.push_back(0x01);  // QTYPE A
    query.push_back(0x00);
    query.push_back(0x01);  // QCLASS IN
    const Bytes name = encodeName("example.com");
    CHECK_EQ(query.size(), static_cast<size_t>(18));
    query.insert(query.end(), name.begin(), name.end());

    const Bytes reply = captive_dns::buildReply(query.data(), query.size());
    const Bytes expected_question = questionBytes("example.com");
    CHECK(!reply.empty());
    if (reply.empty()) return;
    CHECK_EQ(reply.size(), static_cast<size_t>(12 + expected_question.size() + 16));
    checkHeader(reply, 0x3333, true, 1);
    CHECK(std::equal(expected_question.begin(), expected_question.end(), reply.begin() + 12));
    checkAnswerA(reply, expected_question.size());

    // Chained pointers: "www" + pointer -> "example.com".
    Bytes chained = makeHeader(0x3334, 0x0100, 1);
    chained.push_back(0xC0);
    chained.push_back(0x12);  // -> 18
    chained.push_back(0x00);
    chained.push_back(0x01);
    chained.push_back(0x00);
    chained.push_back(0x01);
    // offset 18: "www" + pointer to 24
    chained.push_back(0x03);
    chained.push_back('w');
    chained.push_back('w');
    chained.push_back('w');
    chained.push_back(0xC0);
    chained.push_back(0x18);  // -> 24
    CHECK_EQ(chained.size(), static_cast<size_t>(24));
    chained.insert(chained.end(), name.begin(), name.end());
    const Bytes chained_reply = captive_dns::buildReply(chained.data(), chained.size());
    const Bytes chained_question = questionBytes("www.example.com");
    CHECK(!chained_reply.empty());
    if (!chained_reply.empty()) {
        checkHeader(chained_reply, 0x3334, true, 1);
        CHECK_EQ(chained_reply.size(),
                 static_cast<size_t>(12 + chained_question.size() + 16));
        CHECK(std::equal(chained_question.begin(), chained_question.end(),
                         chained_reply.begin() + 12));
        checkAnswerA(chained_reply, chained_question.size());
    }

    // Compressed QNAME + AAAA still yields NODATA with an uncompressed question.
    Bytes aaaa = makeHeader(0x3335, 0x0100, 1);
    aaaa.push_back(0xC0);
    aaaa.push_back(0x12);
    aaaa.push_back(0x00);
    aaaa.push_back(0x1C);  // QTYPE AAAA (28)
    aaaa.push_back(0x00);
    aaaa.push_back(0x01);
    aaaa.insert(aaaa.end(), name.begin(), name.end());
    const Bytes aaaa_reply = captive_dns::buildReply(aaaa.data(), aaaa.size());
    const Bytes aaaa_question = questionBytes("example.com", 28, 1);
    CHECK(!aaaa_reply.empty());
    if (!aaaa_reply.empty()) {
        checkHeader(aaaa_reply, 0x3335, true, 0);
        CHECK_EQ(aaaa_reply.size(), static_cast<size_t>(12 + aaaa_question.size()));
        CHECK(std::equal(aaaa_question.begin(), aaaa_question.end(),
                         aaaa_reply.begin() + 12));
    }
}

void testRootName()
{
    Bytes query = makeHeader(0x4444, 0x0100, 1);
    query.push_back(0x00);  // root QNAME
    query.push_back(0x00);
    query.push_back(0x01);
    query.push_back(0x00);
    query.push_back(0x01);
    const Bytes reply = captive_dns::buildReply(query.data(), query.size());
    CHECK(!reply.empty());
    if (reply.empty()) return;
    CHECK_EQ(reply.size(), static_cast<size_t>(12 + 5 + 16));
    checkHeader(reply, 0x4444, true, 1);
    // Question: root label, A, IN.
    CHECK_EQ(static_cast<int>(reply[12]), 0);
    CHECK_EQ(u16(reply, 13), static_cast<uint16_t>(1));
    CHECK_EQ(u16(reply, 15), static_cast<uint16_t>(1));
    checkAnswerA(reply, 5);
}

void testMalformedQueries()
{
    const Bytes good = makeQuery("example.com");
    CHECK(captive_dns::buildReply(nullptr, good.size()).empty());
    CHECK(captive_dns::buildReply(good.data(), 0).empty());
    CHECK(captive_dns::buildReply(good.data(), 11).empty());

    // QR=1, opcode != 0, RCODE != 0.
    {
        Bytes q = good;
        q[2] |= 0x80;
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    for (const uint8_t opcode : {0x08, 0x10, 0x18, 0x78}) {
        Bytes q = good;
        q[2] |= opcode;
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    {
        Bytes q = good;
        q[3] |= 0x03;
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    // QDCOUNT must be exactly 1.
    {
        Bytes q = good;
        q[5] = 0;
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    {
        Bytes q = good;
        q[5] = 2;
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    // QCLASS must be IN.
    for (const uint16_t qclass : {static_cast<uint16_t>(0), static_cast<uint16_t>(3),
                                  static_cast<uint16_t>(255)}) {
        const Bytes q = makeQuery("example.com", 1, qclass);
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }

    // Truncated question / QTYPE / QCLASS.
    {
        Bytes q = good;
        q.pop_back();
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    {
        Bytes q = good;
        q.resize(q.size() - 5);
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    // Label runs past the end of the datagram.
    {
        Bytes q = makeHeader(0x5555, 0x0100, 1);
        q.push_back(0x05);
        q.push_back('a');
        q.push_back('b');
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    // Reserved label types 0x40 / 0x80.
    for (const uint8_t label : {static_cast<uint8_t>(0x40), static_cast<uint8_t>(0x80)}) {
        Bytes q = makeHeader(0x5556, 0x0100, 1);
        q.push_back(label);
        q.push_back(0x00);
        q.push_back(0x00);
        q.push_back(0x01);
        q.push_back(0x00);
        q.push_back(0x01);
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }

    // Pointer into the header, out of bounds, truncated, self loop, loop pair.
    {
        Bytes q = makeHeader(0x5557, 0x0100, 1);
        q.push_back(0xC0);
        q.push_back(0x00);
        q.push_back(0x00);
        q.push_back(0x01);
        q.push_back(0x00);
        q.push_back(0x01);
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    {
        Bytes q = makeHeader(0x5557, 0x0100, 1);
        q.push_back(0xC0);
        q.push_back(0xFF);
        q.push_back(0x00);
        q.push_back(0x01);
        q.push_back(0x00);
        q.push_back(0x01);
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    {
        Bytes q = makeHeader(0x5557, 0x0100, 1);
        q.push_back(0x03);
        q.push_back('a');
        q.push_back('b');
        q.push_back('c');
        q.push_back(0xC0);  // truncated pointer
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    {
        Bytes q = makeHeader(0x5558, 0x0100, 1);
        q.push_back(0xC0);
        q.push_back(0x0C);  // points to itself
        q.push_back(0x00);
        q.push_back(0x01);
        q.push_back(0x00);
        q.push_back(0x01);
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }
    {
        Bytes q = makeHeader(0x5559, 0x0100, 1);
        q.push_back(0xC0);
        q.push_back(0x12);  // -> 18
        q.push_back(0x00);
        q.push_back(0x01);
        q.push_back(0x00);
        q.push_back(0x01);
        CHECK_EQ(q.size(), static_cast<size_t>(18));
        q.push_back(0xC0);
        q.push_back(0x0C);  // -> 12 (loop)
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }

    // Name length limit: wire name must be <= 255 bytes (label bytes included).
    auto make_long_name_query = [](const std::vector<uint8_t> &label_lengths) {
        Bytes q = makeHeader(0x6666, 0x0100, 1);
        for (const uint8_t len : label_lengths) {
            q.push_back(len);
            for (uint8_t i = 0; i < len; ++i) q.push_back(static_cast<uint8_t>('a' + (i % 26)));
        }
        q.push_back(0x00);
        q.push_back(0x00);
        q.push_back(0x01);
        q.push_back(0x00);
        q.push_back(0x01);
        return q;
    };
    // 255 bytes: 3*64 (labels 63) + 62 (label 61) + 1 (root) = 255. Accepted.
    const Bytes name255 = make_long_name_query({63, 63, 63, 61});
    const Bytes reply255 = captive_dns::buildReply(name255.data(), name255.size());
    CHECK(!reply255.empty());
    if (!reply255.empty()) {
        checkHeader(reply255, 0x6666, true, 1);
        // Question is name255[12 .. 12+255+4) (uncompressed already).
        CHECK_EQ(reply255.size(), static_cast<size_t>(12 + 255 + 4 + 16));
        CHECK(std::equal(name255.begin() + 12, name255.end(), reply255.begin() + 12));
    }
    // 256 bytes: 3*64 (labels 63) + 63 (label 62) + 1 (root) = 256. Rejected.
    const Bytes name256 = make_long_name_query({63, 63, 63, 62});
    CHECK(captive_dns::buildReply(name256.data(), name256.size()).empty());

    // Max 512-byte query datagram; 513 bytes rejected.
    {
        Bytes q = makeQuery("example.com");
        q[11] = 0x01;  // ARCOUNT=1: the padding represents dropped additional data
        q.resize(512, 0x00);
        const Bytes reply = captive_dns::buildReply(q.data(), q.size());
        CHECK(!reply.empty());
        if (!reply.empty()) {
            checkHeader(reply, 0x1234, true, 1);
            checkAnswerA(reply, questionBytes("example.com").size());
        }
        q.push_back(0x00);
        CHECK_EQ(q.size(), static_cast<size_t>(513));
        CHECK(captive_dns::buildReply(q.data(), q.size()).empty());
    }

    // Random/zero/fill fuzz: must never crash or return a bogus short reply.
    for (size_t len = 0; len <= 40; ++len) {
        const Bytes zeros(len, 0x00);
        CHECK(captive_dns::buildReply(len == 0 ? nullptr : zeros.data(), len).empty());
        const Bytes ones(len, 0xFF);
        CHECK(captive_dns::buildReply(len == 0 ? nullptr : ones.data(), len).empty());
    }
    uint32_t state = 0x12345678U;
    auto next_random = [&state]() {
        state = state * 1664525U + 1013904223U;
        return state;
    };
    for (int iter = 0; iter < 300; ++iter) {
        const size_t len = 12 + (next_random() % 80);
        Bytes buf(len);
        for (size_t i = 0; i < len; ++i) buf[i] = static_cast<uint8_t>(next_random() >> 24);
        const Bytes reply = captive_dns::buildReply(buf.data(), buf.size());
        // Any non-empty reply must be a well-formed header with QDCOUNT=1,
        // NSCOUNT=ARCOUNT=0 and fit in 512 bytes.
        if (!reply.empty()) {
            CHECK(reply.size() >= 12 && reply.size() <= 512);
            CHECK_EQ(u16(reply, 4), static_cast<uint16_t>(1));
            CHECK_EQ(u16(reply, 8), static_cast<uint16_t>(0));
            CHECK_EQ(u16(reply, 10), static_cast<uint16_t>(0));
            CHECK((reply[2] & 0x80U) != 0);
        }
    }
}

}  // namespace

int main()
{
    testAQuery();
    testIdsPreserved();
    testNonAQueriesAreNodata();
    testEdnsAndExtraRecordsDropped();
    testCompressedQname();
    testRootName();
    testMalformedQueries();

    if (g_failures == 0) {
        std::printf("PASS test_captive_dns (%d checks)\n", g_checks);
        return 0;
    }
    std::printf("FAILED test_captive_dns: %d/%d checks failed\n", g_failures, g_checks);
    return 1;
}
