#ifndef MICROPIXEL_TEST_STUB_ESP_ROM_SYS_H
#define MICROPIXEL_TEST_STUB_ESP_ROM_SYS_H

static inline int esp_rom_printf(const char* format, ...) {
    (void)format;
    return 0;
}

#endif
