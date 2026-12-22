#include "ota_http_request.h"
#include "gzip_inflater.h"

#include <cctype>

#include "esphome/core/application.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include "esphome/components/watchdog/watchdog.h"

namespace esphome::http_request {

ESPHOME_LOG_TAG(TAG, "http_request.ota");

void OtaHttpRequestComponent::dump_config() { ESP_LOGCONFIG(TAG, "Over-The-Air updates via HTTP request"); };

OtaHttpRequestComponent::Request &OtaHttpRequestComponent::get_request_() {
  if (this->request_ == nullptr)
    this->request_ = make_unique<Request>();
  return *this->request_;
}

void OtaHttpRequestComponent::set_md5_url(const std::string &url) {
  if (!this->validate_url_(url)) {
    if (this->request_ != nullptr)
      this->request_->md5_url.clear();  // URL was not valid; prevent flashing until it is
    return;
  }
  Request &request = this->get_request_();
  request.md5_url = url;
  request.md5_expected.clear();  // to be retrieved later
}

void OtaHttpRequestComponent::set_url(const std::string &url) {
  if (!this->validate_url_(url)) {
    if (this->request_ != nullptr)
      this->request_->url.clear();  // URL was not valid; prevent flashing until it is
    return;
  }
  this->get_request_().url = url;
}

void OtaHttpRequestComponent::flash() {
  if (this->request_ == nullptr || this->request_->url.empty()) {
    ESP_LOGE(TAG, "URL not set; cannot start update");
    return;
  }

  ESP_LOGI(TAG, "Starting update");
#ifdef USE_OTA_STATE_LISTENER
  this->notify_state_(ota::OTA_STARTED, 0.0f, 0);
#endif

  auto ota_status = this->do_ota_();

  switch (ota_status) {
    case ota::OTA_RESPONSE_OK:
#ifdef USE_OTA_STATE_LISTENER
      this->notify_state_(ota::OTA_COMPLETED, 100.0f, ota_status);
#endif
      App.safe_reboot();
      break;

    default:
#ifdef USE_OTA_STATE_LISTENER
      this->notify_state_(ota::OTA_ERROR, 0.0f, ota_status);
#endif
      this->request_->md5_computed.clear();  // will be reset at next attempt
      this->request_->md5_expected.clear();  // will be reset at next attempt
      break;
  }
}

void OtaHttpRequestComponent::cleanup_(ota::OTABackendPtr backend, const std::shared_ptr<HttpContainer> &container,
                                       bool abort_backend) {
  if (abort_backend) {
    ESP_LOGV(TAG, "Aborting OTA backend");
    backend->abort();
  }
  ESP_LOGV(TAG, "Aborting HTTP connection");
  container->end();
};

int OtaHttpRequestComponent::read_firmware_(Download &download) {
  HttpContainer &container = *download.container;
  // NOTE: HttpContainer::read() has non-BSD socket semantics - see http_request.h
  // Use http_read_loop_result() helper instead of checking return values directly
  while (container.get_bytes_read() < container.content_length) {
    // read a maximum of chunk_size bytes into buf. (real read size returned, or negative error code)
    int bufsize_or_error = container.read(download.buf, sizeof(download.buf));
    ESP_LOGVV(TAG, "bytes_read_ = %u, body_length_ = %u, bufsize_or_error = %i", container.get_bytes_read(),
              container.content_length, bufsize_or_error);

    // feed watchdog and give other tasks a chance to run
    App.feed_wdt();
    yield();

    auto result = http_read_loop_result(bufsize_or_error, download.last_data_time, this->parent_->get_timeout(),
                                        container.is_read_complete());
    if (result == HttpReadLoopResult::RETRY)
      continue;
    // For non-chunked responses, COMPLETE is unreachable (loop condition checks bytes_read < content_length).
    // For chunked responses, the decoder sets content_length = bytes_read when the final chunk arrives,
    // which causes the loop condition to terminate. But COMPLETE can still be returned if the decoder
    // finishes mid-read, so this is needed for correctness.
    if (result == HttpReadLoopResult::COMPLETE)
      break;
    if (result != HttpReadLoopResult::DATA) {
      if (result == HttpReadLoopResult::TIMEOUT) {
        ESP_LOGE(TAG, "Timeout reading data");
      } else {
        ESP_LOGE(TAG, "Error reading data: %d", bufsize_or_error);
      }
      return -1;
    }

    download.md5.add(download.buf, bufsize_or_error);

    if (download.progress_log.allow(millis()) || container.get_bytes_read() == container.content_length) {
      float percentage = container.get_bytes_read() * 100.0f / container.content_length;
      ESP_LOGD(TAG, "Progress: %0.1f%%", percentage);
#ifdef USE_OTA_STATE_LISTENER
      this->notify_state_(ota::OTA_IN_PROGRESS, percentage, 0);
#endif
    }
    return bufsize_or_error;
  }
  return 0;
}

#ifdef USE_OTA_DEFLATE
uint8_t OtaHttpRequestComponent::write_gzip_(ota::OTABackendPtr &backend, Download &download, size_t len) {
  // About 6 KB, in PSRAM where there is some
  auto inflater = RAMAllocator<GzipInflater>().make_unique();
  if (inflater == nullptr) {
    ESP_LOGE(TAG, "No memory to inflate");
    return OTA_INFLATE_ERROR;
  }
  struct Source {
    Download &download;
    bool failed;
  } source{download, false};
  auto read = [](void *context, const uint8_t *&data) -> size_t {
    auto *source = static_cast<Source *>(context);
    int len = source->download.self->read_firmware_(source->download);
    source->failed = len < 0;
    data = source->download.buf;
    return len > 0 ? len : 0;
  };

  size_t written = 0;
  int result = inflater->begin(download.buf, len, read, &source) ? OTA_INFLATE_OK : OTA_INFLATE_DATA_ERROR;
  while (result == OTA_INFLATE_OK) {
    result = inflater->inflate();
    if (result < 0)
      break;
    auto error_code = backend->write(inflater->output(), inflater->output_size());
    if (error_code != ota::OTA_RESPONSE_OK) {
      ESP_LOGE(TAG, "Error code (%02X) writing binary data to flash at offset %zu", error_code, written);
      return error_code;
    }
    written += inflater->output_size();
    // A compressible region yields many windows per read
    App.feed_wdt();
  }
  if (source.failed)
    return OTA_CONNECTION_ERROR;  // already logged
  if (result == OTA_INFLATE_DICT_ERROR) {
    ESP_LOGE(TAG, "gzip file needs a window larger than %u bytes", (unsigned) OTA_INFLATE_WINDOW_SIZE);
    return OTA_INFLATE_ERROR;
  }
  if (result < 0) {
    ESP_LOGE(TAG, "Invalid gzip file");
    return OTA_INFLATE_ERROR;
  }
  // The trailer, which counts towards the MD5
  int rest;
  do {
    rest = this->read_firmware_(download);
  } while (rest > 0);
  if (rest < 0)
    return OTA_CONNECTION_ERROR;
  ESP_LOGD(TAG, "Inflated %zu bytes from %zu", written, download.container->get_bytes_read());
  return ota::OTA_RESPONSE_OK;
}
#endif  // USE_OTA_DEFLATE

uint8_t OtaHttpRequestComponent::do_ota_() {
  uint32_t update_start_time = millis();
  char md5_receive_str[33];

  if (this->request_->md5_expected.empty() && !this->http_get_md5_()) {
    return OTA_MD5_INVALID;
  }

  ESP_LOGD(TAG, "MD5 expected: %s", this->request_->md5_expected.c_str());

  auto url_with_auth = this->get_url_with_auth_(this->request_->url);
  if (url_with_auth.empty()) {
    return OTA_BAD_URL;
  }
  ESP_LOGVV(TAG, "url_with_auth: %s", url_with_auth.c_str());
  ESP_LOGI(TAG, "Connecting to: %s", this->request_->url.c_str());

  auto container = this->parent_->get(url_with_auth);

  if (container == nullptr || container->status_code != HTTP_STATUS_OK) {
    if (container != nullptr)
      container->end();
    return OTA_CONNECTION_ERROR;
  }

  Download download;
  download.self = this;
  download.container = container;
  download.last_data_time = millis();
  // we will compute MD5 on the fly for verification -- Arduino OTA seems to ignore it
  download.md5.init();

  // The first bytes tell whether the file is compressed, which the backend needs to know first
  int len = this->read_firmware_(download);
  if (len < 0) {
    container->end();
    return OTA_CONNECTION_ERROR;
  }
  bool gzip = false;
#ifdef USE_OTA_DEFLATE
  // Elsewhere the backend stores a gzip file as it is
  gzip = len > 0 && download.buf[0] == GZIP_MAGIC_1;
#endif

  ESP_LOGV(TAG, "MD5Digest initialized, OTA backend begin");
  auto backend = ota::make_ota_backend();
  // The size of the image inside a gzip file is only known at its end
  auto error_code = backend->begin(gzip ? 0 : container->content_length);
  if (error_code != ota::OTA_RESPONSE_OK) {
    ESP_LOGW(TAG, "backend->begin error: %d", error_code);
    // Nothing to abort: begin() failed, so no OTA handle was opened
    this->cleanup_(std::move(backend), container, /*abort_backend=*/false);
    return error_code;
  }
  download.last_data_time = millis();  // begin() may have taken a while

#ifdef USE_OTA_DEFLATE
  if (gzip) {
    uint8_t gzip_error = this->write_gzip_(backend, download, len);
    if (gzip_error != ota::OTA_RESPONSE_OK) {
      this->cleanup_(std::move(backend), container, /*abort_backend=*/true);
      return gzip_error;
    }
  } else
#endif
  {
    while (len > 0) {
      // write bytes to OTA backend
      error_code = backend->write(download.buf, len);
      if (error_code != ota::OTA_RESPONSE_OK) {
        // error code explanation available at
        // https://github.com/esphome/esphome/blob/dev/esphome/components/ota/ota_backend.h
        ESP_LOGE(TAG, "Error code (%02X) writing binary data to flash at offset %zu and size %zu", error_code,
                 container->get_bytes_read() - len, container->content_length);
        this->cleanup_(std::move(backend), container, /*abort_backend=*/true);
        return error_code;
      }
      len = this->read_firmware_(download);
    }
    if (len < 0) {
      this->cleanup_(std::move(backend), container, /*abort_backend=*/true);
      return OTA_CONNECTION_ERROR;
    }
  }

  ESP_LOGI(TAG, "Done in %.0f seconds", float(millis() - update_start_time) / 1000);

  // verify MD5 is as expected and act accordingly
  download.md5.calculate();
  download.md5.get_hex(md5_receive_str);
  this->request_->md5_computed = md5_receive_str;
  if (strncmp(this->request_->md5_computed.c_str(), this->request_->md5_expected.c_str(), MD5_SIZE) != 0) {
    ESP_LOGE(TAG, "MD5 computed: %s - Aborting due to MD5 mismatch", this->request_->md5_computed.c_str());
    this->cleanup_(std::move(backend), container, /*abort_backend=*/true);
    return ota::OTA_RESPONSE_ERROR_MD5_MISMATCH;
  }
  // The backend checks the MD5 of what it is given, which for a gzip file is the image inside
  if (!gzip)
    backend->set_update_md5(md5_receive_str);

  container->end();

  // feed watchdog and give other tasks a chance to run
  App.feed_wdt();
  yield();
  delay(100);  // NOLINT

  error_code = backend->end();
  if (error_code != ota::OTA_RESPONSE_OK) {
    ESP_LOGW(TAG, "Error ending update! error_code: %d", error_code);
    this->cleanup_(std::move(backend), container, /*abort_backend=*/true);
    return error_code;
  }

  ESP_LOGI(TAG, "Update complete");
  return ota::OTA_RESPONSE_OK;
}

// URL-encode characters that are not unreserved per RFC 3986 section 2.3.
// This is needed for embedding userinfo (username/password) in URLs safely.
static std::string url_encode(const std::string &str) {
  std::string result;
  result.reserve(str.size());
  for (char c : str) {
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' || c == '~') {
      result += c;
    } else {
      result += '%';
      result += format_hex_pretty_char((static_cast<uint8_t>(c) >> 4) & 0x0F);
      result += format_hex_pretty_char(static_cast<uint8_t>(c) & 0x0F);
    }
  }
  return result;
}

void OtaHttpRequestComponent::set_password(const std::string &password) {
  this->get_request_().password = url_encode(password);
}
void OtaHttpRequestComponent::set_username(const std::string &username) {
  this->get_request_().username = url_encode(username);
}

std::string OtaHttpRequestComponent::get_url_with_auth_(const std::string &url) {
  if (this->request_->username.empty() || this->request_->password.empty()) {
    return url;
  }

  auto start_char = url.find("://");
  if ((start_char == std::string::npos) || (start_char < 4)) {
    ESP_LOGE(TAG, "Incorrect URL prefix");
    return {};
  }

  ESP_LOGD(TAG, "Using basic HTTP authentication");

  start_char += 3;  // skip '://' characters
  auto url_with_auth = url.substr(0, start_char) + this->request_->username + ":" + this->request_->password + "@" +
                       url.substr(start_char);
  return url_with_auth;
}

bool OtaHttpRequestComponent::http_get_md5_() {
  if (this->request_->md5_url.empty()) {
    return false;
  }

  auto url_with_auth = this->get_url_with_auth_(this->request_->md5_url);
  if (url_with_auth.empty()) {
    return false;
  }

  ESP_LOGVV(TAG, "url_with_auth: %s", url_with_auth.c_str());
  ESP_LOGI(TAG, "Connecting to: %s", this->request_->md5_url.c_str());
  auto container = this->parent_->get(url_with_auth);
  if (container == nullptr) {
    ESP_LOGE(TAG, "Failed to connect to MD5 URL");
    return false;
  }
  size_t length = container->content_length;
  if (length == 0) {
    container->end();
    return false;
  }
  if (length < MD5_SIZE) {
    ESP_LOGE(TAG, "MD5 file must be %u bytes; %u bytes reported by HTTP server. Aborting", MD5_SIZE, length);
    container->end();
    return false;
  }

  this->request_->md5_expected.resize(MD5_SIZE);
  auto result = http_read_fully(container.get(), (uint8_t *) this->request_->md5_expected.data(), MD5_SIZE, MD5_SIZE,
                                this->parent_->get_timeout());
  container->end();

  if (result.status != HttpReadStatus::OK) {
    if (result.status == HttpReadStatus::TIMEOUT) {
      ESP_LOGE(TAG, "Timeout reading MD5");
    } else {
      ESP_LOGE(TAG, "Error reading MD5: %d", result.error_code);
    }
    return false;
  }
  return true;
}

bool OtaHttpRequestComponent::validate_url_(const std::string &url) {
  if ((url.length() < 8) || !url.starts_with("http") || (url.find("://") == std::string::npos)) {
    ESP_LOGE(TAG, "URL is invalid and/or must be prefixed with 'http://' or 'https://'");
    return false;
  }
  return true;
}

}  // namespace esphome::http_request
