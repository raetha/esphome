#include "gzip_inflater.h"
#ifdef USE_OTA_DEFLATE

namespace esphome::http_request {

// RFC 1952
static constexpr uint8_t GZIP_MAGIC_2 = 0x8B;
static constexpr uint8_t GZIP_METHOD_DEFLATE = 8;
static constexpr uint8_t GZIP_FLAG_HCRC = 0x02;
static constexpr uint8_t GZIP_FLAG_EXTRA = 0x04;
static constexpr uint8_t GZIP_FLAG_NAME = 0x08;
static constexpr uint8_t GZIP_FLAG_COMMENT = 0x10;
static constexpr uint8_t GZIP_FLAGS_RESERVED = 0xE0;
// The modification time, the extra flags and the operating system
static constexpr size_t GZIP_SKIPPED_FIELDS = 6;

int GzipInflater::read_more(OtaInflateState *state) {
  GzipInflater *self = static_cast<State *>(state)->parent;
  const uint8_t *data;
  const size_t len = self->read_(self->context_, data);
  if (len == 0)
    return -1;
  state->source = data + 1;
  state->source_limit = data + len;
  return data[0];
}

int GzipInflater::next_byte_() {
  if (this->state_.source < this->state_.source_limit)
    return *this->state_.source++;
  return read_more(&this->state_);
}

bool GzipInflater::skip_(size_t count) {
  while (count-- != 0) {
    if (this->next_byte_() < 0)
      return false;
  }
  return true;
}

bool GzipInflater::skip_string_() {
  int byte;
  do {
    byte = this->next_byte_();
  } while (byte > 0);
  return byte == 0;
}

bool GzipInflater::begin(const uint8_t *data, size_t len, ReadCallback read, void *context) {
  this->read_ = read;
  this->context_ = context;
  ota_inflate_init(&this->state_, this->window_, sizeof(this->window_));
  this->state_.parent = this;
  this->state_.source = data;
  this->state_.source_limit = data + len;
  this->state_.source_read_cb = read_more;

  if (this->next_byte_() != GZIP_MAGIC_1 || this->next_byte_() != GZIP_MAGIC_2 ||
      this->next_byte_() != GZIP_METHOD_DEFLATE)
    return false;
  const int flags = this->next_byte_();
  if (flags < 0 || (flags & GZIP_FLAGS_RESERVED) != 0 || !this->skip_(GZIP_SKIPPED_FIELDS))
    return false;
  if ((flags & GZIP_FLAG_EXTRA) != 0) {
    const int low = this->next_byte_();
    const int high = this->next_byte_();
    if (low < 0 || high < 0 || !this->skip_(low | (high << 8)))
      return false;
  }
  if ((flags & GZIP_FLAG_NAME) != 0 && !this->skip_string_())
    return false;
  if ((flags & GZIP_FLAG_COMMENT) != 0 && !this->skip_string_())
    return false;
  return (flags & GZIP_FLAG_HCRC) == 0 || this->skip_(2);
}

int GzipInflater::inflate() {
  const int result = ota_inflate(&this->state_);
  // A stored block keeps emitting zeros after a failed read
  return this->state_.eof ? static_cast<int>(OTA_INFLATE_DATA_ERROR) : result;
}

}  // namespace esphome::http_request

#endif  // USE_OTA_DEFLATE
