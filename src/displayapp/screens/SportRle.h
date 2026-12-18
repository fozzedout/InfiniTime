#pragma once
// Hand-written RLE decoder for the generated Sport watch-face images.
// Son-build Sport watch face only.

#ifdef INFINITIME_SON_BUILD

namespace Pinetime {
  namespace Applications {
    namespace Screens {
      namespace SportRle {
        // Register the custom LVGL image decoder once (idempotent).
        void RegisterDecoder();
      }
    }
  }
}

#endif
