#ifdef USE_HOST

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "esphome/components/http_request/http_request.h"
#include "esphome/components/http_request/ota/ota_http_request.h"
#include "esphome/components/md5/md5.h"

namespace esphome::http_request::testing {

// Serves a firmware file in parts, and fails or stops answering where told to
struct FirmwareServer {
  std::string file;
  size_t fail_at{SIZE_MAX};
  bool stall{false};
  int ends{0};
};

class FirmwareContainer final : public HttpContainer {
 public:
  explicit FirmwareContainer(FirmwareServer &server) : server_(server) {
    this->status_code = HTTP_STATUS_OK;
    this->content_length = server.file.size();
  }
  int read(uint8_t *buf, size_t max_len) override {
    if (this->bytes_read_ >= this->server_.fail_at)
      return this->server_.stall ? 0 : -1;
    const size_t len = std::min(
        {max_len, size_t{100}, std::min(this->server_.fail_at, this->server_.file.size()) - this->bytes_read_});
    std::memcpy(buf, this->server_.file.data() + this->bytes_read_, len);
    this->bytes_read_ += len;
    return static_cast<int>(len);
  }
  void end() override { this->server_.ends++; }

 protected:
  FirmwareServer &server_;
};

class FirmwareRequest final : public HttpRequestComponent {
 public:
  explicit FirmwareRequest(FirmwareServer &server) : server_(server) {}

 protected:
  std::shared_ptr<HttpContainer> perform(const char *url, const char *method, const std::string &body,
                                         const std::vector<Header> &request_headers,
                                         const std::vector<std::string> &lower_case_collect_headers,
                                         uint32_t timeout_ms) override {
    return std::make_shared<FirmwareContainer>(this->server_);
  }
  FirmwareServer &server_;
};

// The list of global listeners has no remove, so one listener serves every test
struct ErrorRecorder final : public ota::OTAGlobalStateListener {
  void on_ota_global_state(ota::OTAState state, float progress, uint8_t error, ota::OTAComponent *component) override {
    if (state == ota::OTA_ERROR && component == this->expected)
      this->error = error;
  }
  ota::OTAComponent *expected{nullptr};
  uint8_t error{0};
};

static ErrorRecorder &recorder() {
  static ErrorRecorder *instance = [] {
    auto *created = new ErrorRecorder();  // NOLINT(cppcoreguidelines-owning-memory)
    ota::get_global_ota_callback()->add_global_state_listener(created);
    return created;
  }();
  return *instance;
}

static std::string md5_of(const std::string &data) {
  md5::MD5Digest digest;
  digest.init();
  digest.add(reinterpret_cast<const uint8_t *>(data.data()), data.size());
  digest.calculate();
  char hex[33];
  digest.get_hex(hex);
  return hex;
}

// Every image here is text, which the host refuses at the very end, so that error means that all of the file was
// taken and its MD5 matched. A good image would restart the test program.
static uint8_t flash(FirmwareServer &server, const std::string &md5) {
  FirmwareRequest request(server);
  request.set_timeout(50);
  OtaHttpRequestComponent ota;
  ota.set_parent(&request);
  recorder().expected = &ota;
  recorder().error = 0;
  ota.set_url("http://example.invalid/firmware.bin");
  ota.set_md5(md5);
  ota.flash();
  recorder().expected = nullptr;
  EXPECT_GE(server.ends, 1);
  return recorder().error;
}

static const std::string IMAGE(5000, 'x');

// IMAGE in a gzip file with a 4 KB window:
//   c = zlib.compressobj(9, zlib.DEFLATED, 16 + 12)
//   c.compress(b"x" * 5000) + c.flush()
static std::string gzip_image() {
  static const uint8_t GZIP[] = {0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x03, 0xed, 0xc1, 0x31, 0x01,
                                 0x00, 0x00, 0x00, 0xc2, 0xa0, 0xda, 0x8b, 0x6f, 0x0a, 0x3f, 0xa0, 0x00, 0x00, 0x00,
                                 0x00, 0x80, 0xb7, 0x01, 0x26, 0xf0, 0xdb, 0x00, 0x88, 0x13, 0x00, 0x00};
  return {reinterpret_cast<const char *>(GZIP), sizeof(GZIP)};
}

TEST(HttpRequestOta, TakesPlainAndGzipFiles) {
  for (const auto &file : {IMAGE, gzip_image()}) {
    FirmwareServer server{file};
    EXPECT_EQ(flash(server, md5_of(file)), ota::OTA_RESPONSE_ERROR_UPDATE_END) << file.size() << " bytes";
  }
}

TEST(HttpRequestOta, ChecksTheMd5OfTheFileAsServed) {
  FirmwareServer plain{IMAGE};
  EXPECT_EQ(flash(plain, md5_of(gzip_image())), ota::OTA_RESPONSE_ERROR_MD5_MISMATCH);
  FirmwareServer gzip{gzip_image()};
  EXPECT_EQ(flash(gzip, md5_of(IMAGE)), ota::OTA_RESPONSE_ERROR_MD5_MISMATCH);
}

TEST(HttpRequestOta, ReportsABrokenGzipFile) {
  // Neither the header nor the data may be cut short, whatever the MD5 says
  for (const size_t len : {size_t{5}, size_t{15}}) {
    const std::string file = gzip_image().substr(0, len);
    FirmwareServer server{file};
    EXPECT_EQ(flash(server, md5_of(file)), OTA_INFLATE_ERROR) << len << " bytes";
  }
}

TEST(HttpRequestOta, ReportsALostConnection) {
  std::string gzip = gzip_image();
  // A comment moves the data to a later read than the header
  gzip[3] = 0x10;
  gzip.insert(10, std::string(200, 'c') + std::string(1, 0));
  for (const auto &file : {IMAGE, gzip}) {
    for (const size_t fail_at : {size_t{0}, size_t{100}, size_t{200}, file.size() - 1}) {
      for (const bool stall : {false, true}) {
        FirmwareServer server{file, fail_at, stall};
        EXPECT_EQ(flash(server, md5_of(file)), OTA_CONNECTION_ERROR)
            << file.size() << " bytes, fails at " << fail_at << ", stall " << stall;
      }
    }
  }
}

}  // namespace esphome::http_request::testing

#endif
