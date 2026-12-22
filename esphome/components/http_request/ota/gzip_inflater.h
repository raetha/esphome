#pragma once

#include "esphome/core/defines.h"
#ifdef USE_OTA_DEFLATE

#include <cstddef>
#include <cstdint>

#include "esphome/components/ota/ota_inflate.h"

namespace esphome::http_request {

static constexpr uint8_t GZIP_MAGIC_1 = 0x1F;

/// Inflates a gzip file as it arrives, a window at a time.
///
/// The file must be compressed with a window of at most OTA_INFLATE_WINDOW_SIZE bytes, which the gzip header does not
/// say; one with a larger window ends in OTA_INFLATE_DICT_ERROR. The trailer is left to the caller, which
/// checks the MD5 of the whole file.
class GzipInflater {
 public:
  /// Points data at the next part of the file and returns its length, or 0 when there is no more or on an error.
  using ReadCallback = size_t (*)(void *context, const uint8_t *&data);

  /// Start with the part of the file already read; false when it is not a gzip file this can inflate.
  bool begin(const uint8_t *data, size_t len, ReadCallback read, void *context);

  /// Inflate up to a window: OTA_INFLATE_OK with more to come, OTA_INFLATE_DONE at the end, or a negative error.
  /// The output is only valid when the result is not an error, and until the next call.
  int inflate();
  uint8_t *output() { return this->window_; }
  size_t output_size() const { return this->state_.dest - this->window_; }

 protected:
  /// OtaInflateState hands itself to its read callback; this is how that finds the inflater.
  struct State : OtaInflateState {
    GzipInflater *parent;
  };
  static int read_more(OtaInflateState *state);
  int next_byte_();
  bool skip_(size_t count);
  bool skip_string_();

  State state_{};
  ReadCallback read_{nullptr};
  void *context_{nullptr};
  uint8_t window_[OTA_INFLATE_WINDOW_SIZE]{};
};

}  // namespace esphome::http_request

#endif  // USE_OTA_DEFLATE
