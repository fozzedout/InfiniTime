// Custom LVGL v7 image decoder for the generated Sport watch-face RLE images.
// Son-build Sport watch face only. No heap allocation in the decoder callbacks.
#ifdef INFINITIME_SON_BUILD

#include "displayapp/screens/SportRle.h"
#include "displayapp/screens/SportDigits.h"

#include <lvgl/lvgl.h>
#include <cstdint>
#include <cstring>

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
            // Report the format LVGL should draw as (RGB565 + alpha byte) so alpha is honored.
            header->cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
            return LV_RES_OK;
          }

          lv_res_t OpenCb(lv_img_decoder_t* decoder, lv_img_decoder_dsc_t* dsc) {
            (void)decoder;
            if (dsc->src_type != LV_IMG_SRC_VARIABLE) {
              return LV_RES_INV;
            }
            const lv_img_dsc_t* img = static_cast<const lv_img_dsc_t*>(dsc->src);
            if (img->header.cf != LV_IMG_CF_USER_ENCODED_0 || img->data == nullptr) {
              return LV_RES_INV;
            }
            if (img->data_size < static_cast<uint32_t>(2u * img->header.h)) {
              return LV_RES_INV;
            }
            dsc->header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
            // No whole-image buffer: LVGL will call read_line for each strip row.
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
            if (img->header.cf != LV_IMG_CF_USER_ENCODED_0 || img->data == nullptr) {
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
            if (dataSize < 2u * h) {
              return LV_RES_INV;
            }
            const uint32_t rowIndex = static_cast<uint32_t>(y);
            const uint32_t offset = static_cast<uint32_t>(data[2u * rowIndex]) |
                                    (static_cast<uint32_t>(data[2u * rowIndex + 1u]) << 8);
            if (offset < 2u * h || offset >= dataSize) {
              return LV_RES_INV;
            }

            const uint8_t* p = data + offset;
            const uint8_t* end = data + dataSize;
            const uint32_t startX = static_cast<uint32_t>(x);
            const uint32_t endX = startX + static_cast<uint32_t>(len);
            uint32_t col = 0;

            while (col < w) {
              if (p >= end) {
                return LV_RES_INV;
              }
              const uint8_t ctrl = *p++;
              if ((ctrl & 0x80u) != 0) {
                const uint32_t run = (ctrl & 0x7Fu) + 1u;
                if (p + 3 > end || col + run > w) {
                  return LV_RES_INV;
                }
                const uint8_t b0 = p[0];
                const uint8_t b1 = p[1];
                const uint8_t b2 = p[2];
                p += 3;
                if (col + run > startX && col < endX) {
                  const uint32_t from = col > startX ? col : startX;
                  const uint32_t to = col + run < endX ? col + run : endX;
                  uint8_t* out = buf + (from - startX) * 3u;
                  for (uint32_t k = from; k < to; ++k) {
                    *out++ = b0;
                    *out++ = b1;
                    *out++ = b2;
                  }
                }
                col += run;
              } else {
                const uint32_t count = static_cast<uint32_t>(ctrl) + 1u;
                if (p + count * 3u > end || col + count > w) {
                  return LV_RES_INV;
                }
                if (col + count > startX && col < endX) {
                  const uint32_t from = col > startX ? col : startX;
                  const uint32_t to = col + count < endX ? col + count : endX;
                  std::memcpy(buf + (from - startX) * 3u, p + (from - col) * 3u, (to - from) * 3u);
                }
                p += count * 3u;
                col += count;
              }
            }
            return LV_RES_OK;
          }

          void CloseCb(lv_img_decoder_t* decoder, lv_img_decoder_dsc_t* dsc) {
            (void)decoder;
            (void)dsc;
          }
        } // namespace

        void RegisterDecoder() {
          static bool registered = false;
          if (registered) {
            return;
          }
          lv_img_decoder_t* decoder = lv_img_decoder_create();
          if (decoder == nullptr) {
            return;
          }
          lv_img_decoder_set_info_cb(decoder, InfoCb);
          lv_img_decoder_set_open_cb(decoder, OpenCb);
          lv_img_decoder_set_read_line_cb(decoder, ReadLineCb);
          lv_img_decoder_set_close_cb(decoder, CloseCb);
          registered = true;
        }
      }
    }
  }
}

#endif
