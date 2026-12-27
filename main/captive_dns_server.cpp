#include "captive_dns_server.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

#include "captive_dns.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

namespace {

constexpr char kDnsTag[] = "ink.dns";
constexpr int kDnsTaskStackBytes = 4096;
constexpr int kDnsTaskPriority = 4;
constexpr int kDnsRecvTimeoutMs = 200;
constexpr int kDnsStopTimeoutMs = 1500;

// State shared with the DNS task only. Heap allocated so a task that overruns
// the bounded stop wait can never touch a destroyed server object.
struct DnsContext {
    std::atomic<bool> stop{false};
    SemaphoreHandle_t done = nullptr;
};

void dnsTask(void *arg)
{
    auto *ctx = static_cast<DnsContext *>(arg);
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGW(kDnsTag, "DNS socket create failed");
        if (ctx->done != nullptr) xSemaphoreGive(ctx->done);
        vTaskDelete(nullptr);
        return;
    }

    const int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = htonl(0xC0A80401U);  // 192.168.4.1 (AP address)
    bool bound = bind(sock, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0;
    if (!bound) {
        // Fallback: any address, so the captive DNS still works even if the AP
        // netif address was not ready when the socket was created.
        ESP_LOGW(kDnsTag, "DNS bind to %s failed (errno %d); binding any address",
                 "192.168.4.1", errno);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bound = bind(sock, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0;
    }
    if (!bound) {
        ESP_LOGW(kDnsTag, "DNS bind failed (errno %d)", errno);
        close(sock);
        if (ctx->done != nullptr) xSemaphoreGive(ctx->done);
        vTaskDelete(nullptr);
        return;
    }

    struct timeval tv;
    std::memset(&tv, 0, sizeof(tv));
    tv.tv_sec = 0;
    tv.tv_usec = kDnsRecvTimeoutMs * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    ESP_LOGI(kDnsTag, "Captive DNS listening on 192.168.4.1:53");
    while (!ctx->stop.load(std::memory_order_relaxed)) {
        uint8_t query[captive_dns::kMaxQueryBytes];
        struct sockaddr_in from;
        std::memset(&from, 0, sizeof(from));
        socklen_t from_len = sizeof(from);
        const int received = recvfrom(sock, query, sizeof(query), 0,
                                      reinterpret_cast<struct sockaddr *>(&from), &from_len);
        if (received <= 0) continue;
        const std::vector<uint8_t> reply =
            captive_dns::buildReply(query, static_cast<size_t>(received));
        if (reply.empty()) continue;
        sendto(sock, reply.data(), reply.size(), 0, reinterpret_cast<struct sockaddr *>(&from),
               from_len);
    }
    close(sock);
    if (ctx->done != nullptr) xSemaphoreGive(ctx->done);
    vTaskDelete(nullptr);
}

}  // namespace

struct CaptiveDnsServer::Impl {
    DnsContext *ctx = nullptr;
};

CaptiveDnsServer::CaptiveDnsServer() : impl_(new (std::nothrow) Impl()) {}

CaptiveDnsServer::~CaptiveDnsServer()
{
    stop();
    delete impl_;
}

bool CaptiveDnsServer::start()
{
    if (impl_ == nullptr) return false;
    if (impl_->ctx != nullptr) return true;
    auto *ctx = new (std::nothrow) DnsContext();
    if (ctx == nullptr) {
        ESP_LOGW(kDnsTag, "DNS context alloc failed");
        return false;
    }
    ctx->done = xSemaphoreCreateBinary();
    if (ctx->done == nullptr) {
        ESP_LOGW(kDnsTag, "DNS semaphore create failed");
        delete ctx;
        return false;
    }
    if (xTaskCreate(&dnsTask, "ink_dns", kDnsTaskStackBytes, ctx, kDnsTaskPriority, nullptr) !=
        pdPASS) {
        ESP_LOGW(kDnsTag, "DNS task create failed");
        vSemaphoreDelete(ctx->done);
        delete ctx;
        return false;
    }
    impl_->ctx = ctx;
    return true;
}

void CaptiveDnsServer::stop()
{
    if (impl_ == nullptr || impl_->ctx == nullptr) return;
    DnsContext *ctx = impl_->ctx;
    impl_->ctx = nullptr;
    ctx->stop.store(true, std::memory_order_relaxed);
    const bool exited =
        ctx->done != nullptr &&
        xSemaphoreTake(ctx->done, pdMS_TO_TICKS(kDnsStopTimeoutMs)) == pdTRUE;
    if (!exited) {
        // Do not hang shutdown waiting for the task. The context is leaked on
        // purpose so the task can still signal it safely; it never references
        // the server object.
        ESP_LOGW(kDnsTag, "DNS task did not exit within %d ms", kDnsStopTimeoutMs);
        return;
    }
    vSemaphoreDelete(ctx->done);
    delete ctx;
}

bool CaptiveDnsServer::running() const
{
    return impl_ != nullptr && impl_->ctx != nullptr;
}
