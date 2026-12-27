#include "captive_dns.h"

#include <array>
#include <cstdint>

namespace captive_dns {

namespace {

constexpr size_t kHeaderBytes = 12;
constexpr size_t kMaxDnsNameBytes = 255;
constexpr uint16_t kTypeA = 1;
constexpr uint16_t kClassIn = 1;
constexpr uint32_t kAnswerTtlSeconds = 60;
constexpr int kMaxPointerJumps = 32;
constexpr uint8_t kQuestionNameOffset = 0x0C;  // reply question starts at byte 12

uint16_t readU16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

void pushU16(std::vector<uint8_t> &out, uint16_t value)
{
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(value & 0xFF));
}

void pushU32(std::vector<uint8_t> &out, uint32_t value)
{
    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(value & 0xFF));
}

}  // namespace

std::vector<uint8_t> buildReply(const uint8_t *query, size_t query_len)
{
    if (query == nullptr || query_len < kHeaderBytes || query_len > kMaxQueryBytes) {
        return {};
    }

    // Only standard queries (QR=0, opcode=0, RCODE=0) are answered.
    const bool rd = (query[2] & 0x01U) != 0;
    if ((query[2] & 0x80U) != 0) return {};  // QR=1: a response, not a query
    if ((query[2] & 0x78U) != 0) return {};  // opcode != 0 (IQUERY/STATUS/NOTIFY/...)
    if ((query[3] & 0x0FU) != 0) return {};  // RCODE set in a query: malformed

    const uint16_t qdcount = readU16(query + 4);
    if (qdcount != 1) return {};

    // Parse the question name (labels, optional compression pointers) and
    // rebuild it uncompressed for the reply. Pointers may point anywhere inside
    // the query from byte 12 on; seen[] plus a jump budget reject loops.
    std::vector<uint8_t> qname;
    qname.reserve(64);
    std::array<bool, kMaxQueryBytes> seen{};
    size_t pos = kHeaderBytes;
    size_t after_question_name = 0;
    bool jumped = false;
    int jumps = 0;

    for (;;) {
        if (pos >= query_len) return {};
        if (seen[pos]) return {};
        seen[pos] = true;
        const uint8_t len = query[pos];

        if (len == 0) {
            qname.push_back(0);
            if (!jumped) after_question_name = pos + 1;
            break;
        }

        if ((len & 0xC0U) == 0xC0U) {
            if (pos + 1 >= query_len) return {};
            const uint16_t target = static_cast<uint16_t>(
                (static_cast<uint16_t>(len & 0x3FU) << 8) | query[pos + 1]);
            // A name pointer may never point into the 12-byte DNS header or
            // outside the datagram.
            if (target < kHeaderBytes || target >= query_len) return {};
            if (seen[target]) return {};
            if (!jumped) {
                after_question_name = pos + 2;
                jumped = true;
            }
            if (++jumps > kMaxPointerJumps) return {};
            pos = target;
            continue;
        }

        if ((len & 0xC0U) != 0) return {};  // reserved label types 0x40/0x80
        if (len > 63) return {};
        if (pos + 1 + len > query_len) return {};  // truncated label
        // Keep room for the terminating root label: wire names are <= 255 bytes.
        if (qname.size() + 1 + len + 1 > kMaxDnsNameBytes) return {};
        qname.push_back(len);
        qname.insert(qname.end(), query + pos + 1, query + pos + 1 + len);
        pos += 1 + len;
    }
    if (qname.size() > kMaxDnsNameBytes) return {};

    if (after_question_name + 4 > query_len) return {};  // missing QTYPE/QCLASS
    const uint16_t qtype = readU16(query + after_question_name);
    const uint16_t qclass = readU16(query + after_question_name + 2);
    // Only IN-class queries are supported; CH/HS etc. are ignored.
    if (qclass != kClassIn) return {};

    const bool answer_a = qtype == kTypeA;

    std::vector<uint8_t> reply;
    reply.reserve(kHeaderBytes + qname.size() + 4 + (answer_a ? 16 : 0));

    // Header: copy ID, set QR=1, copy RD, set RA=1, QD=1, AN=1 only for A/IN;
    // NSCOUNT/ARCOUNT are zero (EDNS OPT and any other additional records are
    // dropped rather than echoed).
    reply.push_back(query[0]);
    reply.push_back(query[1]);
    reply.push_back(static_cast<uint8_t>(0x80U | (rd ? 0x01U : 0x00U)));
    reply.push_back(0x80U);  // RA=1, Z=0, RCODE=0
    pushU16(reply, 1);                 // QDCOUNT
    pushU16(reply, answer_a ? 1 : 0);  // ANCOUNT (NODATA for AAAA/HTTPS/other)
    pushU16(reply, 0);                 // NSCOUNT
    pushU16(reply, 0);                 // ARCOUNT

    // Uncompressed question, unchanged QTYPE/QCLASS.
    reply.insert(reply.end(), qname.begin(), qname.end());
    pushU16(reply, qtype);
    pushU16(reply, qclass);

    if (answer_a) {
        // Pointer to the question name at offset 12, A/IN, TTL 60, 4-byte RDATA.
        reply.push_back(0xC0U);
        reply.push_back(kQuestionNameOffset);
        pushU16(reply, kTypeA);
        pushU16(reply, kClassIn);
        pushU32(reply, kAnswerTtlSeconds);
        pushU16(reply, 4);
        for (const uint8_t byte : kCaptiveIpv4) reply.push_back(byte);
    }

    // The largest legal question is 259 bytes; the reply is at most 287 bytes.
    if (reply.size() > kMaxQueryBytes) return {};
    return reply;
}

}  // namespace captive_dns
