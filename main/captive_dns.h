#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

// Pure captive-portal DNS reply builder. The DNS task feeds raw UDP query
// bytes here and sends back the returned packet (empty means "ignore").
namespace captive_dns {

constexpr uint8_t kCaptiveIpv4[4] = {192, 168, 4, 1};
constexpr size_t kMaxQueryBytes = 512;

// Handles a single standard query:
//   - validates QR/opcode/QDCOUNT/QCLASS and the question name;
//   - rebuilds the question uncompressed (so compression pointers in queries
//     are safe), copies RD, sets RA, zeros NSCOUNT/ARCOUNT (EDNS OPT and other
//     additional records are dropped);
//   - returns one A answer (TTL 60) for A/IN queries, or a NODATA reply
//     (ANCOUNT=0) for other QTYPEs such as AAAA/HTTPS.
// Returns an empty vector for malformed/unsupported queries.
std::vector<uint8_t> buildReply(const uint8_t *query, size_t query_len);

}  // namespace captive_dns
