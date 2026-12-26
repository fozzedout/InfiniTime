// Custom LVGL v7 image decoder for the compact lossless RLE Sport watch-face images.
// Son-build Sport watch face only. No heap allocation in the decoder callbacks.
#ifdef INFINITIME_SON_BUILD

#include "displayapp/screens/SportRle.h"
#include "displayapp/screens/SportDigits.h"

#include <lvgl/lvgl.h>
#include <cstdint>

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace SportRle {
        namespace {
          lv_res_t InfoCb(lv_img_decoder_t* decoder, const void* src, lv_img_header_t* header) {
            (void)decoder;
            if (lv_img_src_get_type(src) != LV_IMG_SRC_VARIABLE) {
              return LV_RES_INV;
            }
            const lv_img_dsc_t* img = static_cast<const lv_img_dsc_t*>(src);
            if (img->header.cf != LV_IMG_CF_USER_ENCODED_0) {
              return LV_RES_INV;
            }
            header->w = img->header.w;
            header->h = img->header.h;
            header->cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
            return LV_RES_OK;
          }

          lv_res_t OpenCb(lv_img_decoder_t* decoder, lv_img_decoder_dsc_t* dsc) {
            (void)decoder;
            if (dsc->src_type != LV_IMG_SRC_VARIABLE) {
              return LV_RES_INV;
            }
            const lv_img_dsc_t* img = static_cast<const lv_img_dsc_t*>(dsc->src);
            if (img->header.cf != LV_IMG_CF_USER_ENCODED_0 || img->data == nullptr || img->data_size < 4u) {
              return LV_RES_INV;
            }
            dsc->header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
            dsc->img_data = nullptr;
            return LV_RES_OK;
          }

          lv_res_t ReadLineCb(lv_img_decoder_t* decoder,
                              lv_img_decoder_dsc_t* dsc,
                              lv_coord_t x,
                              lv_coord_t y,
                              lv_coord_t len,
                              uint8_t* buf) {
            (void)decoder;
            if (dsc->src_type != LV_IMG_SRC_VARIABLE) {
              return LV_RES_INV;
            }
            const lv_img_dsc_t* img = static_cast<const lv_img_dsc_t*>(dsc->src);
            const uint32_t w = img->header.w;
            const uint32_t h = img->header.h;
            if (img->header.cf != LV_IMG_CF_USER_ENCODED_0 || img->data == nullptr || img->data_size < 4u) {
              return LV_RES_INV;
            }
            if (y < 0 || static_cast<uint32_t>(y) >= h || x < 0 || len < 0 ||
                static_cast<uint32_t>(x) + static_cast<uint32_t>(len) > w) {
              return LV_RES_INV;
            }
            if (len == 0) {
              return LV_RES_OK;
            }

            const uint8_t* data = img->data;
            const uint32_t dataSize = img->data_size;
            const uint32_t rowIndex = static_cast<uint32_t>(y);
            if (h > (dataSize - 4u) / 2u) {
              return LV_RES_INV;
            }
            const uint32_t offset = static_cast<uint32_t>(data[4u + 2u * rowIndex]) |
                                    (static_cast<uint32_t>(data[4u + 2u * rowIndex + 1u]) << 8);
            if (offset >= dataSize) {
              return LV_RES_INV;
            }

            const uint32_t startX = static_cast<uint32_t>(x);
            const uint32_t endX = startX + static_cast<uint32_t>(len);
            const uint8_t* end = data + dataSize;

            uint8_t rowHi = 0;
            uint8_t rowLo = 0;
            uint8_t edgeHi = 0;
            uint8_t edgeLo = 0;
            const uint8_t* p = data + offset;
            const uint8_t fmt = data[0];
            if (fmt == 1u) {
              edgeHi = data[2];
              edgeLo = data[3];
              rowHi = edgeHi;
              rowLo = edgeLo;
            } else if (fmt == 2u) {
              const uint32_t paletteIndex = static_cast<uint32_t>(data[1]) + rowIndex;
              if (paletteIndex >= SportDigits::kMinuteRows) {
                return LV_RES_INV;
              }
              const uint16_t c16 = SportDigits::minuteRowColors[paletteIndex];
              rowHi = static_cast<uint8_t>(c16 >> 8);
              rowLo = static_cast<uint8_t>(c16 & 0xFFu);
              edgeHi = rowHi;
              edgeLo = rowLo;
            } else if (fmt == 3u) {
              if (dataSize - offset < 2u) {
                return LV_RES_INV;
              }
              rowHi = data[offset];
              rowLo = data[offset + 1u];
              p += 2u;
              edgeHi = data[2];
              edgeLo = data[3];
            } else {
              return LV_RES_INV;
            }

            uint32_t col = 0;
            while (col < endX) {
              if (p >= end) {
                return LV_RES_INV;
              }
              const uint8_t ctrl = *p++;
              const uint8_t kind = ctrl >> 6;
              const uint32_t length = static_cast<uint32_t>(ctrl & 0x3Fu) + 1u;

              if (kind == 0u || kind == 1u) {
                if (col + length > w) {
                  return LV_RES_INV;
                }
                if (col + length > startX && col < endX) {
                  const uint32_t from = col > startX ? col : startX;
                  const uint32_t to = col + length < endX ? col + length : endX;
                  uint8_t* out = buf + (from - startX) * 3u;
                  const uint8_t b0 = kind == 0u ? 0u : rowHi;
                  const uint8_t b1 = kind == 0u ? 0u : rowLo;
                  const uint8_t b2 = kind == 0u ? 0u : 255u;
                  for (uint32_t k = from; k < to; ++k) {
                    out[0] = b0;
                    out[1] = b1;
                    out[2] = b2;
                    out += 3;
                  }
                }
                col += length;
              } else if (kind == 2u) {
                if (ctrl == 0xBFu) {
                  if (col >= w || static_cast<uint32_t>(end - p) < 3u) {
                    return LV_RES_INV;
                  }
                  const uint8_t hi = p[0];
                  const uint8_t lo = p[1];
                  const uint8_t alpha = p[2];
                  p += 3u;
                  if (col >= startX && col < endX) {
                    uint8_t* out = buf + (col - startX) * 3u;
                    out[0] = hi;
                    out[1] = lo;
                    out[2] = alpha;
                  }
                  ++col;
                } else {
                  if (col + length > w || static_cast<uint32_t>(end - p) < length) {
                    return LV_RES_INV;
                  }
                  if (col + length > startX && col < endX) {
                    const uint32_t from = col > startX ? col : startX;
                    const uint32_t to = col + length < endX ? col + length : endX;
                    uint8_t* out = buf + (from - startX) * 3u;
                    for (uint32_t k = from; k < to; ++k) {
                      out[0] = edgeHi;
                      out[1] = edgeLo;
                      out[2] = p[k - col];
                      out += 3;
                    }
                  }
                  p += length;
                  col += length;
                }
              } else {
                const uint32_t nBytes = length * 2u;
                if (col + length > w || static_cast<uint32_t>(end - p) < nBytes) {
                  return LV_RES_INV;
                }
                if (col + length > startX && col < endX) {
                  const uint32_t from = col > startX ? col : startX;
                  const uint32_t to = col + length < endX ? col + length : endX;
                  uint8_t* out = buf + (from - startX) * 3u;
                  for (uint32_t k = from; k < to; ++k) {
                    const uint32_t idx = (k - col) * 2u;
                    out[0] = p[idx];
                    out[1] = p[idx + 1u];
                    out[2] = 255u;
                    out += 3;
                  }
                }
                p += nBytes;
                col += length;
              }
            }
            return LV_RES_OK;
          }

          void CloseCb(lv_img_decoder_t* decoder, lv_img_decoder_dsc_t* dsc) {
            (void)decoder;
            (void)dsc;
          }

          bool registered = false;
        }

        void RegisterDecoder() {
          if (registered) {
            return;
          }
          lv_img_decoder_t* dec = lv_img_decoder_create();
          if (dec == nullptr) {
            return;
          }
          lv_img_decoder_set_info_cb(dec, InfoCb);
          lv_img_decoder_set_open_cb(dec, OpenCb);
          lv_img_decoder_set_read_line_cb(dec, ReadLineCb);
          lv_img_decoder_set_close_cb(dec, CloseCb);
          registered = true;
        }
      }
    }
  }
}

#endif
