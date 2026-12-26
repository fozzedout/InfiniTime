// Custom LVGL v7 image decoder for the compact 4-bit nibble-RLE Sport watch-face images.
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
          // Outline RGB565 (0xEF5D) components for fmt=3 hour digits.
          constexpr int kOutR = (0xEF5D >> 11) & 0x1F;
          constexpr int kOutG = (0xEF5D >> 5) & 0x3F;
          constexpr int kOutB = 0xEF5D & 0x1F;
          constexpr uint8_t kOutHi = 0xEF;
          constexpr uint8_t kOutLo = 0x5D;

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

          inline void FillRun(uint8_t* buf, uint32_t startX, uint32_t endX, uint32_t col, uint32_t run,
                              uint8_t b0, uint8_t b1, uint8_t b2) {
            if (col + run > startX) {
              const uint32_t from = col > startX ? col : startX;
              const uint32_t to = col + run < endX ? col + run : endX;
              uint8_t* out = buf + (from - startX) * 3u;
              for (uint32_t k = from; k < to; ++k) {
                out[0] = b0;
                out[1] = b1;
                out[2] = b2;
                out += 3;
              }
            }
          }

          inline void DecodeAlphaNibbleRow(const uint8_t* p,
                                           const uint8_t* end,
                                           uint32_t w,
                                           uint32_t startX,
                                           uint32_t endX,
                                           uint8_t cHi,
                                           uint8_t cLo,
                                           uint8_t* buf) {
            uint32_t col = 0;
            while (col < endX && p < end) {
              const uint8_t ctrl = *p++;
              if (ctrl < 0x40u) {
                const uint32_t run = static_cast<uint32_t>(ctrl) + 1u;
                if (col + run > w) {
                  return;
                }
                FillRun(buf, startX, endX, col, run, 0u, 0u, 0u);
                col += run;
              } else if (ctrl < 0x80u) {
                const uint32_t run = static_cast<uint32_t>(ctrl - 0x40u) + 1u;
                if (col + run > w) {
                  return;
                }
                FillRun(buf, startX, endX, col, run, cHi, cLo, 255u);
                col += run;
              } else {
                const uint32_t count = static_cast<uint32_t>(ctrl & 0x7Fu) + 1u;
                const uint32_t nBytes = (count + 1u) >> 1;
                if (p + nBytes > end || col + count > w) {
                  return;
                }
                if (col + count > startX) {
                  const uint32_t from = col > startX ? col : startX;
                  const uint32_t to = col + count < endX ? col + count : endX;
                  uint8_t* out = buf + (from - startX) * 3u;
                  for (uint32_t k = from; k < to; ++k) {
                    const uint32_t idx = k - col;
                    const uint8_t packed = p[idx >> 1];
                    const uint8_t q = (idx & 1u) ? (packed & 0x0Fu) : (packed >> 4);
                    out[0] = cHi;
                    out[1] = cLo;
                    out[2] = static_cast<uint8_t>(q * 17u);
                    out += 3;
                  }
                }
                p += nBytes;
                col += count;
              }
            }
          }

          inline void EmitHourNibble(uint8_t q,
                                     uint8_t intHi,
                                     uint8_t intLo,
                                     int ir,
                                     int ig,
                                     int ib,
                                     uint8_t& b0,
                                     uint8_t& b1,
                                     uint8_t& b2) {
            if (q == 0u) {
              b0 = 0;
              b1 = 0;
              b2 = 0;
            } else if (q < 8u) {
              b0 = kOutHi;
              b1 = kOutLo;
              b2 = static_cast<uint8_t>((q * 255u) / 7u);
            } else if (q == 8u) {
              b0 = intHi;
              b1 = intLo;
              b2 = 255u;
            } else {
              const int t = static_cast<int>(q - 8u);
              const int rr = ir + ((kOutR - ir) * t + 3) / 7;
              const int rg = ig + ((kOutG - ig) * t + 3) / 7;
              const int rb = ib + ((kOutB - ib) * t + 3) / 7;
              const uint16_t c16 = static_cast<uint16_t>((rr << 11) | (rg << 5) | rb);
              b0 = static_cast<uint8_t>(c16 >> 8);
              b1 = static_cast<uint8_t>(c16 & 0xFFu);
              b2 = 255u;
            }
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
            const uint8_t fmt = data[0];
            const uint32_t rowIndex = static_cast<uint32_t>(y);
            const uint32_t startX = static_cast<uint32_t>(x);
            const uint32_t endX = startX + static_cast<uint32_t>(len);
            const uint8_t* end = data + dataSize;

            if (fmt == 1u) {
              const uint32_t offTable = 4u;
              if (dataSize < offTable + 2u * h) {
                return LV_RES_INV;
              }
              const uint32_t offset = static_cast<uint32_t>(data[offTable + 2u * rowIndex]) |
                                      (static_cast<uint32_t>(data[offTable + 2u * rowIndex + 1u]) << 8);
              if (offset >= dataSize) {
                return LV_RES_INV;
              }
              DecodeAlphaNibbleRow(data + offset, end, w, startX, endX, data[1], data[2], buf);
              return LV_RES_OK;
            }

            if (fmt == 2u) {
              const uint32_t offTable = 2u;
              if (dataSize < offTable + 2u * h || rowIndex >= SportDigits::kMinuteRows) {
                return LV_RES_INV;
              }
              const uint32_t offset = static_cast<uint32_t>(data[offTable + 2u * rowIndex]) |
                                      (static_cast<uint32_t>(data[offTable + 2u * rowIndex + 1u]) << 8);
              if (offset >= dataSize) {
                return LV_RES_INV;
              }
              const uint16_t c16 = SportDigits::minuteRowColors[rowIndex];
              DecodeAlphaNibbleRow(data + offset,
                                   end,
                                   w,
                                   startX,
                                   endX,
                                   static_cast<uint8_t>(c16 >> 8),
                                   static_cast<uint8_t>(c16 & 0xFFu),
                                   buf);
              return LV_RES_OK;
            }

            if (fmt == 3u) {
              const uint32_t offTable = 2u;
              if (dataSize < offTable + 2u * h || rowIndex >= SportDigits::kHourRows) {
                return LV_RES_INV;
              }
              const uint32_t offset = static_cast<uint32_t>(data[offTable + 2u * rowIndex]) |
                                      (static_cast<uint32_t>(data[offTable + 2u * rowIndex + 1u]) << 8);
              if (offset >= dataSize) {
                return LV_RES_INV;
              }
              const uint16_t intC = SportDigits::hourRowColors[rowIndex];
              const uint8_t intHi = static_cast<uint8_t>(intC >> 8);
              const uint8_t intLo = static_cast<uint8_t>(intC & 0xFFu);
              const int ir = (intC >> 11) & 0x1F;
              const int ig = (intC >> 5) & 0x3F;
              const int ib = intC & 0x1F;

              const uint8_t* p = data + offset;
              uint32_t col = 0;
              while (col < endX && p < end) {
                const uint8_t ctrl = *p++;
                if (ctrl < 0x40u) {
                  const uint32_t run = static_cast<uint32_t>(ctrl) + 1u;
                  if (col + run > w) {
                    return LV_RES_INV;
                  }
                  FillRun(buf, startX, endX, col, run, 0u, 0u, 0u);
                  col += run;
                } else if (ctrl < 0x80u) {
                  const uint32_t run = static_cast<uint32_t>(ctrl - 0x40u) + 1u;
                  if (col + run > w) {
                    return LV_RES_INV;
                  }
                  FillRun(buf, startX, endX, col, run, intHi, intLo, 255u);
                  col += run;
                } else {
                  const uint32_t count = static_cast<uint32_t>(ctrl & 0x7Fu) + 1u;
                  const uint32_t nBytes = (count + 1u) >> 1;
                  if (p + nBytes > end || col + count > w) {
                    return LV_RES_INV;
                  }
                  if (col + count > startX) {
                    const uint32_t from = col > startX ? col : startX;
                    const uint32_t to = col + count < endX ? col + count : endX;
                    uint8_t* out = buf + (from - startX) * 3u;
                    for (uint32_t k = from; k < to; ++k) {
                      const uint32_t idx = k - col;
                      const uint8_t packed = p[idx >> 1];
                      const uint8_t q = (idx & 1u) ? (packed & 0x0Fu) : (packed >> 4);
                      EmitHourNibble(q, intHi, intLo, ir, ig, ib, out[0], out[1], out[2]);
                      out += 3;
                    }
                  }
                  p += nBytes;
                  col += count;
                }
              }
              return LV_RES_OK;
            }

            return LV_RES_INV;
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
