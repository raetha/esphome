#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "esphome/components/http_request/ota/gzip_inflater.h"

namespace esphome::http_request::testing {

// build_plain() compressed with the window the decoder has, and with gzip's default of 32 KB, whose last
// back reference reaches further than that:
//   DEFLATED = zlib.compress(plain, 9, wbits=-12)
//   DEFLATED_32K = zlib.compress(plain, 9, wbits=-15)
static const uint8_t DEFLATED[] = {
    0xed, 0xc1, 0xa1, 0x0e, 0x44, 0x70, 0x00, 0x07, 0xe0, 0x73, 0x2f, 0x70, 0x41, 0x33, 0x9b, 0x47, 0x30, 0x85, 0x62,
    0x13, 0x05, 0xf5, 0x7f, 0x36, 0x13, 0x24, 0x04, 0x4d, 0xb8, 0xcd, 0x98, 0x4d, 0x30, 0x92, 0xab, 0x2e, 0x5e, 0xbd,
    0xe0, 0x0d, 0x4c, 0x93, 0x24, 0x09, 0x81, 0xa1, 0x79, 0x80, 0x2b, 0xca, 0x3d, 0xc5, 0xb5, 0xdf, 0xf7, 0xb5, 0x71,
    0xe2, 0x69, 0xe7, 0x76, 0x92, 0x6f, 0xbd, 0x44, 0xec, 0x9a, 0x51, 0x8d, 0x30, 0xeb, 0xfe, 0x4d, 0x75, 0x9d, 0xcc,
    0xf8, 0xe4, 0xb2, 0x71, 0xe8, 0x74, 0xd8, 0xa7, 0xef, 0x41, 0x26, 0x77, 0x5e, 0xaa, 0x6c, 0x73, 0xba, 0x06, 0x65,
    0xb7, 0x33, 0x8f, 0xc2, 0x1a, 0x5f, 0x4f, 0x4e, 0x11, 0x2f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xf0, 0x77, 0x6d, 0x9c, 0x78, 0xda, 0xb9, 0x9d, 0xe4, 0x5b, 0x2f, 0x11, 0xbb, 0x66, 0x54, 0x23, 0xcc, 0xba, 0x7f,
    0x53, 0x5d, 0x27, 0x33, 0x3e, 0xb9, 0x6c, 0x1c, 0x3a, 0x1d, 0xf6, 0xe9, 0x7b, 0x90, 0xc9, 0x9d, 0x97, 0x2a, 0xdb,
    0x9c, 0xae, 0x41, 0xd9, 0xed, 0xcc, 0xa3, 0xb0, 0xc6, 0xd7, 0x93, 0x53, 0xc4, 0x1f};
static const uint8_t DEFLATED_32K[] = {
    0x3b, 0x56, 0xd7, 0x98, 0xed, 0xfd, 0xfb, 0xd1, 0xef, 0x90, 0x6f, 0x7b, 0xef, 0xd7, 0xc8, 0x3c, 0x6c, 0x67,
    0xdc, 0x6f, 0x78, 0x2f, 0xac, 0x88, 0xdf, 0x3d, 0x3d, 0xad, 0x3d, 0x72, 0x55, 0x87, 0x4d, 0xe4, 0xab, 0x30,
    0xe1, 0xea, 0x4b, 0xad, 0x0b, 0x6f, 0xd8, 0x84, 0x84, 0xea, 0x9b, 0xaf, 0x4b, 0x8d, 0xbe, 0xc5, 0x54, 0x39,
    0xe3, 0xcc, 0x63, 0xa9, 0xb2, 0xbe, 0xf8, 0x9b, 0x33, 0xfb, 0xe5, 0xed, 0xcd, 0x18, 0x46, 0xc1, 0x28, 0x18,
    0x05, 0xa3, 0x60, 0x14, 0x8c, 0x82, 0x51, 0x30, 0x0a, 0x46, 0xc1, 0x28, 0x18, 0x05, 0xa3, 0x60, 0x14, 0x8c,
    0x82, 0x51, 0x30, 0x0a, 0x46, 0xc1, 0x28, 0x18, 0x05, 0x34, 0x07, 0xc7, 0x28, 0x1c, 0xc7, 0x03, 0x00};

static std::vector<uint8_t> build_plain() {
  std::vector<uint8_t> noise(64);
  uint32_t x = 1;
  for (auto &byte : noise) {
    x = x * 1103515245 + 12345;
    byte = x >> 16;
  }
  std::vector<uint8_t> plain = noise;
  plain.resize(plain.size() + 5000);
  plain.insert(plain.end(), noise.begin(), noise.end());
  return plain;
}

// The CRC and the size, which the inflater leaves to its caller
static const std::vector<uint8_t> TRAILER(8, 0xEE);

template<size_t N>
static std::vector<uint8_t> gzip_file(const uint8_t (&deflated)[N], uint8_t flags = 0,
                                      const std::vector<uint8_t> &fields = {}) {
  std::vector<uint8_t> file{0x1F, 0x8B, 8, flags, 0x11, 0x22, 0x33, 0x44, 2, 3};
  file.insert(file.end(), fields.begin(), fields.end());
  file.insert(file.end(), deflated, deflated + N);
  file.insert(file.end(), TRAILER.begin(), TRAILER.end());
  return file;
}

// A file that arrives in parts of a fixed size, each in the same buffer
struct Source {
  const std::vector<uint8_t> &file;
  size_t part;
  size_t pos{0};
  std::vector<uint8_t> buf{};

  size_t next() {
    const size_t len = std::min(this->part, this->file.size() - this->pos);
    this->buf.assign(this->file.begin() + this->pos, this->file.begin() + this->pos + len);
    this->pos += len;
    return len;
  }
  static size_t read(void *context, const uint8_t *&data) {
    auto *self = static_cast<Source *>(context);
    const size_t len = self->next();
    data = self->buf.data();
    return len;
  }
};

struct Result {
  bool begun{false};
  int inflated{0};
  std::vector<uint8_t> output{};
};

static Result inflate_file(const std::vector<uint8_t> &file, size_t part) {
  Result result;
  Source source{file, part};
  auto inflater = std::make_unique<GzipInflater>();
  const size_t len = source.next();
  result.begun = inflater->begin(source.buf.data(), len, Source::read, &source);
  if (!result.begun)
    return result;
  do {
    result.inflated = inflater->inflate();
    if (result.inflated >= 0)
      result.output.insert(result.output.end(), inflater->output(), inflater->output() + inflater->output_size());
  } while (result.inflated == OTA_INFLATE_OK);
  return result;
}

TEST(GzipInflater, InflatesInPartsOfAnySize) {
  const auto file = gzip_file(DEFLATED);
  for (const size_t part : {size_t{1}, size_t{2}, size_t{9}, size_t{10}, size_t{11}, size_t{256}, file.size()}) {
    const auto result = inflate_file(file, part);
    EXPECT_TRUE(result.begun) << "part " << part;
    EXPECT_EQ(result.inflated, OTA_INFLATE_DONE) << "part " << part;
    EXPECT_EQ(result.output, build_plain()) << "part " << part;
  }
}

TEST(GzipInflater, SkipsTheOptionalHeaderFields) {
  const std::vector<uint8_t> extra{3, 0, 'a', 0, 'c'};
  const std::vector<uint8_t> name{'f', '.', 'b', 'i', 'n', 0};
  const std::vector<uint8_t> comment{'x', 0};
  const std::vector<uint8_t> header_crc{0, 0xFF};
  std::vector<uint8_t> all = extra;
  all.insert(all.end(), name.begin(), name.end());
  all.insert(all.end(), comment.begin(), comment.end());
  all.insert(all.end(), header_crc.begin(), header_crc.end());
  const struct {
    uint8_t flags;
    const std::vector<uint8_t> &fields;
  } headers[] = {{0x01, {}}, {0x02, header_crc}, {0x04, extra}, {0x08, name}, {0x10, comment}, {0x1F, all}};
  for (const auto &header : headers) {
    const auto file = gzip_file(DEFLATED, header.flags, header.fields);
    for (const size_t part : {size_t{1}, file.size()}) {
      const auto result = inflate_file(file, part);
      EXPECT_EQ(result.inflated, OTA_INFLATE_DONE) << "flags " << +header.flags << " part " << part;
      EXPECT_EQ(result.output, build_plain()) << "flags " << +header.flags << " part " << part;
    }
  }
}

TEST(GzipInflater, RejectsOtherFiles) {
  for (const size_t byte : {size_t{0}, size_t{1}, size_t{2}, size_t{3}}) {
    auto file = gzip_file(DEFLATED);
    file[byte] ^= 0x80;  // the magic, the method, or a reserved flag
    EXPECT_FALSE(inflate_file(file, 256).begun) << "byte " << byte;
  }
}

TEST(GzipInflater, ReportsALargerWindow) {
  const auto result = inflate_file(gzip_file(DEFLATED_32K), 256);
  EXPECT_TRUE(result.begun);
  EXPECT_EQ(result.inflated, OTA_INFLATE_DICT_ERROR);
}

TEST(GzipInflater, FailsOnAFileCutShort) {
  const auto file = gzip_file(DEFLATED, 0x1C, {3, 0, 'a', 0, 'c', 'n', 0, 'x', 0});
  const size_t header = file.size() - TRAILER.size() - sizeof(DEFLATED);
  for (size_t len = 0; len < file.size() - TRAILER.size(); len++) {
    const auto result = inflate_file({file.begin(), file.begin() + len}, 7);
    if (len < header) {
      EXPECT_FALSE(result.begun) << "length " << len;
    } else {
      EXPECT_LT(result.inflated, 0) << "length " << len;
    }
  }
}

}  // namespace esphome::http_request::testing
