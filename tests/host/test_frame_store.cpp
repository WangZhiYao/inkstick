// Host tests for frame_store: INKF header validation, the count=64 offset-table
// regression (offsets[count+1]), atomic init failure, malformed blobs/offsets,
// RLE decoding and render error paths.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "canvas.h"
#include "frame_store.h"
#include "ui_test_helpers.h"

namespace {

constexpr size_t kFrameBytes = 96000;
constexpr size_t kHeaderBytes = 12;

std::vector<uint8_t> solidRaw(uint8_t value)
{
    return std::vector<uint8_t>(kFrameBytes, value);
}

std::vector<uint8_t> patternRaw(uint8_t seed)
{
    std::vector<uint8_t> raw(kFrameBytes);
    uint32_t state = static_cast<uint32_t>(seed) * 2654435761U + 0x9E3779B9U;
    for (size_t i = 0; i < raw.size(); ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        raw[i] = static_cast<uint8_t>(state & 0xFFU);
    }
    return raw;
}

std::vector<uint8_t> encodeRle(const std::vector<uint8_t> &raw)
{
    std::vector<uint8_t> out;
    size_t i = 0;
    while (i < raw.size()) {
        size_t j = i + 1;
        while (j < raw.size() && raw[j] == raw[i] && j - i < 255) {
            ++j;
        }
        out.push_back(static_cast<uint8_t>(j - i));
        out.push_back(raw[i]);
        i = j;
    }
    return out;
}

struct BlobOptions {
    int count_override = -1;
    uint16_t reserved = 0;
    uint32_t frame_size = static_cast<uint32_t>(kFrameBytes);
    const char *magic = "INKF";
    uint8_t version = 1;
    int offset_entries_override = -1;
};

std::vector<uint8_t> buildBlob(const std::vector<std::vector<uint8_t>> &streams,
                               const BlobOptions &options = BlobOptions{})
{
    const int count = options.count_override >= 0 ? options.count_override
                                                  : static_cast<int>(streams.size());
    std::vector<uint32_t> offsets(1, 0);
    for (const auto &stream : streams) {
        offsets.push_back(offsets.back() + static_cast<uint32_t>(stream.size()));
    }

    std::vector<uint8_t> blob;
    blob.resize(kHeaderBytes);
    std::memcpy(blob.data(), options.magic, 4);
    blob[4] = options.version;
    blob[5] = static_cast<uint8_t>(count);
    blob[6] = static_cast<uint8_t>(options.reserved & 0xFFU);
    blob[7] = static_cast<uint8_t>((options.reserved >> 8) & 0xFFU);
    const uint32_t frame_size = options.frame_size;
    blob[8] = static_cast<uint8_t>(frame_size & 0xFFU);
    blob[9] = static_cast<uint8_t>((frame_size >> 8) & 0xFFU);
    blob[10] = static_cast<uint8_t>((frame_size >> 16) & 0xFFU);
    blob[11] = static_cast<uint8_t>((frame_size >> 24) & 0xFFU);

    const int entries = options.offset_entries_override >= 0
                            ? options.offset_entries_override
                            : static_cast<int>(offsets.size());
    for (int i = 0; i < entries; ++i) {
        const uint32_t value = i < static_cast<int>(offsets.size()) ? offsets[i] : 0U;
        blob.push_back(static_cast<uint8_t>(value & 0xFFU));
        blob.push_back(static_cast<uint8_t>((value >> 8) & 0xFFU));
        blob.push_back(static_cast<uint8_t>((value >> 16) & 0xFFU));
        blob.push_back(static_cast<uint8_t>((value >> 24) & 0xFFU));
    }
    for (const auto &stream : streams) {
        blob.insert(blob.end(), stream.begin(), stream.end());
    }
    return blob;
}

void writeLe32(std::vector<uint8_t> &blob, size_t offset, uint32_t value)
{
    if (offset + 4 > blob.size()) {
        return;
    }
    blob[offset] = static_cast<uint8_t>(value & 0xFFU);
    blob[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    blob[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    blob[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFFU);
}

void setOffset(std::vector<uint8_t> &blob, int index, uint32_t value)
{
    writeLe32(blob, kHeaderBytes + 4U * static_cast<size_t>(index), value);
}

uint32_t blobDataBytes(const std::vector<uint8_t> &blob)
{
    if (blob.size() < kHeaderBytes) {
        return 0;
    }
    const int count = blob[5];
    const size_t header = kHeaderBytes + 4U * static_cast<size_t>(count + 1);
    return blob.size() > header ? static_cast<uint32_t>(blob.size() - header) : 0U;
}

struct StoreSnapshot {
    const uint8_t *data = nullptr;
    int count = 0;
    uint32_t offsets[FrameStore::kMaxFrames + 1] = {};

    static StoreSnapshot capture(const FrameStore &store)
    {
        StoreSnapshot snapshot;
        snapshot.data = store.data;
        snapshot.count = store.count;
        std::memcpy(snapshot.offsets, store.offsets, sizeof(snapshot.offsets));
        return snapshot;
    }

    bool equals(const FrameStore &store) const
    {
        return data == store.data && count == store.count &&
               std::memcmp(offsets, store.offsets, sizeof(offsets)) == 0;
    }
};

void expectInitRejected(FrameStore &store, const std::vector<uint8_t> &blob,
                        const char *name)
{
    const StoreSnapshot before = StoreSnapshot::capture(store);
    const esp_err_t err =
        frame_store_init(store, blob.data(), blob.data() + blob.size(), name);
    if (err == ESP_OK) {
        std::fprintf(stderr, "FAIL: blob unexpectedly accepted: %s\n", name);
        ++g_failures;
    }
    // Failure must leave the previous store (valid or default-invalid) intact.
    if (!before.equals(store)) {
        std::fprintf(stderr, "FAIL: failed init modified store: %s\n", name);
        ++g_failures;
    }
}

void testValidBlobAndRender()
{
    const std::vector<uint8_t> raw0 = solidRaw(0x00U);
    const std::vector<uint8_t> raw1 = patternRaw(11);
    const std::vector<uint8_t> raw2 = solidRaw(0xFFU);
    const std::vector<std::vector<uint8_t>> streams = {encodeRle(raw0), encodeRle(raw1),
                                                       encodeRle(raw2)};
    const std::vector<uint8_t> blob = buildBlob(streams);

    FrameStore store;
    CHECK_EQ(frame_store_count(store), 0);
    CHECK_EQ(frame_store_init(store, blob.data(), blob.data() + blob.size(), "valid.rle"),
             ESP_OK);
    CHECK_EQ(frame_store_count(store), 3);
    CHECK_EQ(store.offsets[0], 0U);
    CHECK_EQ(store.offsets[1], static_cast<uint32_t>(streams[0].size()));
    CHECK_EQ(store.offsets[2],
             static_cast<uint32_t>(streams[0].size() + streams[1].size()));
    CHECK_EQ(store.offsets[3], blobDataBytes(blob));

    std::vector<uint8_t> buffer(kFrameBytes, 0xAAU);
    Canvas landscape(800, 480, buffer.data(), buffer.size());
    CHECK_EQ(frame_store_render(store, 0, landscape), ESP_OK);
    CHECK(frameEqual(buffer.data(), raw0.data(), kFrameBytes));
    CHECK_EQ(frame_store_render(store, 1, landscape), ESP_OK);
    CHECK(frameEqual(buffer.data(), raw1.data(), kFrameBytes));
    CHECK_EQ(frame_store_render(store, 2, landscape), ESP_OK);
    CHECK(frameEqual(buffer.data(), raw2.data(), kFrameBytes));

    // Portrait frames are the same 96,000-byte payload into a 480x800 canvas.
    std::vector<uint8_t> portrait_buffer(kFrameBytes, 0xAAU);
    Canvas portrait(480, 800, portrait_buffer.data(), portrait_buffer.size());
    CHECK_EQ(frame_store_render(store, 1, portrait), ESP_OK);
    CHECK(frameEqual(portrait_buffer.data(), raw1.data(), kFrameBytes));
}

void testSingleFrameBlob()
{
    const std::vector<uint8_t> raw = patternRaw(3);
    const std::vector<uint8_t> stream = encodeRle(raw);
    const std::vector<uint8_t> blob = buildBlob({stream});

    FrameStore store;
    CHECK_EQ(frame_store_init(store, blob.data(), blob.data() + blob.size(), "single.rle"),
             ESP_OK);
    CHECK_EQ(frame_store_count(store), 1);
    CHECK_EQ(store.offsets[0], 0U);
    CHECK_EQ(store.offsets[1], static_cast<uint32_t>(stream.size()));
    std::vector<uint8_t> buffer(kFrameBytes, 0U);
    Canvas canvas(800, 480, buffer.data(), buffer.size());
    CHECK_EQ(frame_store_render(store, 0, canvas), ESP_OK);
    CHECK(frameEqual(buffer.data(), raw.data(), kFrameBytes));
}

void testCount64()
{
    // Regression: offsets[64] used to overflow the 64-entry table and count=64
    // wrote one past the end. 64 frames must init, expose offsets[64] and
    // render the first and last frames.
    std::vector<std::vector<uint8_t>> streams;
    std::vector<std::vector<uint8_t>> raws;
    streams.reserve(64);
    raws.reserve(64);
    for (int i = 0; i < 64; ++i) {
        std::vector<uint8_t> raw = patternRaw(static_cast<uint8_t>(i + 1));
        // Give each frame a distinguishing byte at the end as well.
        raw[kFrameBytes - 1] = static_cast<uint8_t>(i ^ 0x5A);
        raws.push_back(raw);
        streams.push_back(encodeRle(raw));
    }
    const std::vector<uint8_t> blob = buildBlob(streams);
    FrameStore store;
    CHECK_EQ(frame_store_init(store, blob.data(), blob.data() + blob.size(), "count64.rle"),
             ESP_OK);
    CHECK_EQ(frame_store_count(store), 64);
    CHECK_EQ(store.offsets[0], 0U);
    CHECK_EQ(store.offsets[64], blobDataBytes(blob));
    for (int i = 1; i <= 64; ++i) {
        CHECK(store.offsets[i] > store.offsets[i - 1]);
    }

    std::vector<uint8_t> buffer(kFrameBytes, 0U);
    Canvas canvas(800, 480, buffer.data(), buffer.size());
    for (int index : {0, 1, 31, 62, 63}) {
        CHECK_EQ(frame_store_render(store, index, canvas), ESP_OK);
        CHECK(frameEqual(buffer.data(), raws[static_cast<size_t>(index)].data(),
                         kFrameBytes));
    }

    // A 65th offset in the table (count=64) must not be read: appending garbage
    // after the RLE data is rejected because offsets[64] != data_bytes.
    std::vector<uint8_t> trailing = blob;
    trailing.push_back(0x00);
    trailing.push_back(0x00);
    FrameStore rejected;
    expectInitRejected(rejected, trailing, "count64-trailing");

    // count=64 with a truncated offset table is rejected without touching the
    // valid store.
    std::vector<uint8_t> truncated = blob;
    truncated.resize(kHeaderBytes + 4U * 64U);  // 64 offsets instead of 65
    expectInitRejected(store, truncated, "count64-truncated-offsets");
    CHECK_EQ(store.count, 64);
    CHECK_EQ(frame_store_render(store, 63, canvas), ESP_OK);
    CHECK(frameEqual(buffer.data(), raws[63].data(), kFrameBytes));
}

void testMalformedBlobs()
{
    const std::vector<uint8_t> raw0 = solidRaw(0x11U);
    const std::vector<uint8_t> raw1 = solidRaw(0x22U);
    const std::vector<uint8_t> stream0 = encodeRle(raw0);
    const std::vector<uint8_t> stream1 = encodeRle(raw1);
    const std::vector<uint8_t> valid = buildBlob({stream0, stream1});

    FrameStore store;
    CHECK_EQ(frame_store_init(store, valid.data(), valid.data() + valid.size(), "base.rle"),
             ESP_OK);
    const StoreSnapshot snapshot = StoreSnapshot::capture(store);

    // Empty / null / reversed ranges.
    {
        FrameStore fresh;
        CHECK(frame_store_init(fresh, nullptr, nullptr, "null") != ESP_OK);
        CHECK_EQ(frame_store_count(fresh), 0);
        CHECK(fresh.data == nullptr);
        CHECK(frame_store_init(fresh, valid.data(), valid.data(), "equal") != ESP_OK);
        CHECK(frame_store_init(fresh, valid.data() + 4, valid.data(), "reversed") != ESP_OK);
        CHECK_EQ(frame_store_count(fresh), 0);
    }

    // Header too short, magic/version/reserved/frame_size/count errors.
    {
        std::vector<uint8_t> short_blob(valid.begin(), valid.begin() + 11);
        expectInitRejected(store, short_blob, "short-header");
    }
    {
        std::vector<uint8_t> bad = valid;
        bad[3] = 'X';
        expectInitRejected(store, bad, "bad-magic");
    }
    {
        std::vector<uint8_t> bad = valid;
        bad[4] = 2;
        expectInitRejected(store, bad, "bad-version");
    }
    {
        std::vector<uint8_t> bad = valid;
        bad[6] = 1;
        expectInitRejected(store, bad, "nonzero-reserved");
    }
    {
        std::vector<uint8_t> bad = valid;
        bad[7] = 0x80;
        expectInitRejected(store, bad, "nonzero-reserved-high");
    }
    {
        std::vector<uint8_t> bad = buildBlob({stream0}, BlobOptions{0});
        expectInitRejected(store, bad, "count-zero");
    }
    {
        std::vector<uint8_t> bad = buildBlob({stream0}, BlobOptions{65});
        expectInitRejected(store, bad, "count-65");
    }
    {
        std::vector<uint8_t> bad = buildBlob({stream0}, BlobOptions{255});
        expectInitRejected(store, bad, "count-255");
    }
    {
        std::vector<uint8_t> bad = buildBlob({stream0, stream1}, BlobOptions{-1, 0, 95999});
        expectInitRejected(store, bad, "frame-size-small");
    }
    {
        std::vector<uint8_t> bad = buildBlob({stream0, stream1}, BlobOptions{-1, 0, 96001});
        expectInitRejected(store, bad, "frame-size-large");
    }
    {
        std::vector<uint8_t> bad = buildBlob({stream0, stream1}, BlobOptions{-1, 0, 0});
        expectInitRejected(store, bad, "frame-size-zero");
    }
    {
        // Header says 2 frames but only one offset follows (data re-used as
        // offsets -> out of bounds).
        std::vector<uint8_t> bad = buildBlob({stream0}, BlobOptions{2});
        expectInitRejected(store, bad, "count-larger-than-offsets");
    }
    {
        // Header says 1 frame but the table/streams hold two: last offset does
        // not cover the data.
        std::vector<uint8_t> bad = buildBlob({stream0, stream1}, BlobOptions{1});
        expectInitRejected(store, bad, "count-smaller-than-streams");
    }
    {
        std::vector<uint8_t> bad = valid;
        bad.resize(kHeaderBytes + 4U * 2U);  // truncated offset table
        expectInitRejected(store, bad, "truncated-offset-table");
    }

    // Offset table corruption.
    {
        std::vector<uint8_t> bad = valid;
        setOffset(bad, 0, 2);
        expectInitRejected(store, bad, "first-offset-nonzero");
    }
    {
        std::vector<uint8_t> bad = valid;
        setOffset(bad, 1, blobDataBytes(bad) + 2U);
        expectInitRejected(store, bad, "offset-beyond-data");
    }
    {
        std::vector<uint8_t> bad = valid;
        setOffset(bad, 1, 0xFFFFFFFFU);
        expectInitRejected(store, bad, "offset-huge");
    }
    {
        std::vector<uint8_t> bad = valid;
        // Non-monotonic: frame 1 starts before frame 0 ends.
        setOffset(bad, 1, static_cast<uint32_t>(stream0.size() + 2U));
        setOffset(bad, 2, static_cast<uint32_t>(stream0.size()));
        expectInitRejected(store, bad, "offset-decreasing");
    }
    {
        std::vector<uint8_t> bad = valid;
        // Zero-length frame: offsets[1] == offsets[2].
        setOffset(bad, 1, static_cast<uint32_t>(stream0.size() + stream1.size()));
        setOffset(bad, 2, static_cast<uint32_t>(stream0.size() + stream1.size()));
        expectInitRejected(store, bad, "zero-length-frame");
    }
    {
        std::vector<uint8_t> bad = valid;
        // Last offset stops before the end of the blob (trailing garbage).
        setOffset(bad, 2, static_cast<uint32_t>(stream0.size() + stream1.size() - 2));
        expectInitRejected(store, bad, "last-offset-short");
    }
    {
        std::vector<uint8_t> bad = valid;
        // Last offset beyond the data.
        setOffset(bad, 2, static_cast<uint32_t>(stream0.size() + stream1.size() + 2));
        expectInitRejected(store, bad, "last-offset-long");
    }
    {
        // Odd stream length: RLE consists of (run,value) pairs only.
        std::vector<uint8_t> odd_stream = stream0;
        odd_stream.push_back(0x00);
        std::vector<uint8_t> bad = buildBlob({odd_stream, stream1});
        // The offsets are internally consistent/even overall, but the first
        // frame's stream is odd. Adjust last offset to cover the data.
        expectInitRejected(store, bad, "odd-stream-length");
    }
    {
        // Frame 0 odd, total data even: offsets[1] odd, offsets[2] even.
        std::vector<uint8_t> odd_stream = stream0;
        odd_stream.push_back(0x00);
        std::vector<uint8_t> bad = buildBlob({odd_stream, stream1});
        setOffset(bad, 1, static_cast<uint32_t>(odd_stream.size()));
        setOffset(bad, 2, static_cast<uint32_t>(odd_stream.size() + stream1.size()));
        expectInitRejected(store, bad, "odd-first-stream");
    }

    // Previous store must still be intact and usable after all failures.
    CHECK(snapshot.equals(store));
    std::vector<uint8_t> buffer(kFrameBytes, 0U);
    Canvas canvas(800, 480, buffer.data(), buffer.size());
    CHECK_EQ(frame_store_render(store, 0, canvas), ESP_OK);
    CHECK(frameEqual(buffer.data(), raw0.data(), kFrameBytes));
    CHECK_EQ(frame_store_render(store, 1, canvas), ESP_OK);
    CHECK(frameEqual(buffer.data(), raw1.data(), kFrameBytes));

    // A default store that failed init stays clearly invalid.
    FrameStore fresh;
    std::vector<uint8_t> bad_magic_fresh = valid;
    bad_magic_fresh[3] = 'X';
    expectInitRejected(fresh, bad_magic_fresh, "fresh-store-failure");
    CHECK(fresh.data == nullptr);
    CHECK_EQ(fresh.count, 0);
    CHECK_EQ(frame_store_count(fresh), 0);
    CHECK_EQ(frame_store_render(fresh, 0, canvas), ESP_ERR_INVALID_ARG);
}

void testRenderErrors()
{
    const std::vector<uint8_t> raw0 = patternRaw(7);
    const std::vector<uint8_t> stream0 = encodeRle(raw0);
    const std::vector<uint8_t> blob = buildBlob({stream0});
    FrameStore store;
    CHECK_EQ(frame_store_init(store, blob.data(), blob.data() + blob.size(), "render.rle"),
             ESP_OK);
    std::vector<uint8_t> buffer(kFrameBytes, 0U);
    Canvas canvas(800, 480, buffer.data(), buffer.size());

    // Index / store validity.
    CHECK_EQ(frame_store_render(store, -1, canvas), ESP_ERR_INVALID_ARG);
    CHECK_EQ(frame_store_render(store, 1, canvas), ESP_ERR_INVALID_ARG);
    CHECK_EQ(frame_store_render(store, 64, canvas), ESP_ERR_INVALID_ARG);
    {
        FrameStore empty;
        CHECK_EQ(frame_store_render(empty, 0, canvas), ESP_ERR_INVALID_ARG);
        FrameStore no_data = store;
        no_data.data = nullptr;
        CHECK_EQ(frame_store_render(no_data, 0, canvas), ESP_ERR_INVALID_ARG);
        FrameStore bad_count = store;
        bad_count.count = 65;
        CHECK_EQ(frame_store_render(bad_count, 0, canvas), ESP_ERR_INVALID_ARG);
        FrameStore zero_count = store;
        zero_count.count = 0;
        CHECK_EQ(frame_store_render(zero_count, 0, canvas), ESP_ERR_INVALID_ARG);
    }
    // Manually corrupted offset bounds must not cause out-of-bounds reads.
    {
        FrameStore bad = store;
        bad.offsets[0] = 4;
        bad.offsets[1] = 2;
        CHECK_EQ(frame_store_render(bad, 0, canvas), ESP_ERR_INVALID_ARG);
        bad = store;
        bad.offsets[1] = bad.offsets[0] + 3U;  // odd length
        CHECK_EQ(frame_store_render(bad, 0, canvas), ESP_ERR_INVALID_SIZE);
        bad = store;
        bad.offsets[1] = bad.offsets[0] + 2U;  // valid pair but not 96,000 bytes
        CHECK_EQ(frame_store_render(bad, 0, canvas), ESP_ERR_INVALID_SIZE);
    }

    // Wrong canvas geometry.
    {
        std::vector<uint8_t> small_buffer(96000U, 0U);
        Canvas wrong_size(640, 480, small_buffer.data(), small_buffer.size());
        CHECK_EQ(frame_store_render(store, 0, wrong_size), ESP_ERR_INVALID_STATE);
        Canvas old_loose(960, 400, small_buffer.data(), small_buffer.size());
        CHECK_EQ(frame_store_render(store, 0, old_loose), ESP_ERR_INVALID_STATE);
        Canvas null_buffer(800, 480, nullptr, 0);
        CHECK_EQ(frame_store_render(store, 0, null_buffer), ESP_ERR_INVALID_STATE);
        Canvas short_height(800, 479, small_buffer.data(), small_buffer.size());
        CHECK_EQ(frame_store_render(store, 0, short_height), ESP_ERR_INVALID_STATE);
    }

    // Corrupt RLE streams can init structurally (even/consistent offsets) but
    // must fail cleanly at render.
    struct CorruptCase {
        const char *name;
        std::vector<uint8_t> stream;
    };
    std::vector<CorruptCase> cases;
    {
        // run == 0.
        std::vector<uint8_t> s;
        s.push_back(0);
        s.push_back(0x00);
        s.push_back(255);
        s.push_back(0x00);
        cases.push_back({"zero-run", s});
    }
    {
        // Overrun: 376*255 + 121 = 96,001 bytes.
        std::vector<uint8_t> s;
        for (int i = 0; i < 376; ++i) {
            s.push_back(255);
            s.push_back(0x00);
        }
        s.push_back(121);
        s.push_back(0x00);
        cases.push_back({"overrun", s});
    }
    {
        // Underrun: 95,000 bytes total (even stream length).
        std::vector<uint8_t> raw(95000U, 0x55U);
        cases.push_back({"underrun", encodeRle(raw)});
    }
    {
        // First pair ok, then a corrupt zero run.
        std::vector<uint8_t> s;
        s.push_back(255);
        s.push_back(0x55);
        s.push_back(0);
        s.push_back(0x55);
        cases.push_back({"zero-run-later", s});
    }
    {
        // Two frames' worth of RLE in one frame: overruns exactly.
        std::vector<uint8_t> s = stream0;
        s.insert(s.end(), stream0.begin(), stream0.end());
        cases.push_back({"double-frame", s});
    }

    for (const CorruptCase &test_case : cases) {
        // Each corrupt stream must have even length to pass init.
        std::vector<uint8_t> stream = test_case.stream;
        if ((stream.size() & 1U) != 0U) {
            stream.push_back(0x00);
        }
        const std::vector<uint8_t> bad_blob = buildBlob({stream});
        FrameStore bad_store;
        const esp_err_t init_err = frame_store_init(
            bad_store, bad_blob.data(), bad_blob.data() + bad_blob.size(), test_case.name);
        CHECK_EQ(init_err, ESP_OK);
        if (init_err != ESP_OK) {
            continue;
        }

        // Guard bytes after the 96,000-byte frame must stay untouched even
        // when the RLE stream would overrun the frame.
        constexpr size_t kGuard = 64;
        std::vector<uint8_t> guarded(kFrameBytes + 2 * kGuard, 0xA5U);
        Canvas guarded_canvas(800, 480, guarded.data(), guarded.size());
        const esp_err_t err =
            frame_store_render(bad_store, 0, guarded_canvas);
        if (err == ESP_OK) {
            std::fprintf(stderr, "FAIL: corrupt RLE accepted: %s\n", test_case.name);
            ++g_failures;
        } else {
            CHECK_EQ(err, ESP_ERR_INVALID_SIZE);
        }
        for (size_t i = kFrameBytes; i < guarded.size(); ++i) {
            if (guarded[i] != 0xA5U) {
                std::fprintf(stderr, "FAIL: corrupt RLE wrote past frame: %s\n",
                             test_case.name);
                ++g_failures;
                break;
            }
        }
        // The valid store must still decode normally afterwards.
        CHECK_EQ(frame_store_render(store, 0, canvas), ESP_OK);
        CHECK(frameEqual(buffer.data(), raw0.data(), kFrameBytes));
    }
}

}  // namespace

int main()
{
    testValidBlobAndRender();
    testSingleFrameBlob();
    testCount64();
    testMalformedBlobs();
    testRenderErrors();
    return finishTest("test_frame_store");
}
