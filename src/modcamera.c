/*
 * The MIT License (MIT)
 *
 * Code based on circuitpython camera API by Jeff Epler
 * Copyright (c) 2022 Jeff Epler for Adafruit Industries
 * Adaptation to MicroPython by Christopher Nadler
 * Copyright (c) 2024 Christopher Nadler
 * 
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#include "modcamera.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "py/mpthread.h"

#if CONFIG_CAMERA_AF_SUPPORT
#include "esp_camera_af.h"
#endif

#define TAG "MPY_CAMERA"

#if !CONFIG_SPIRAM
#error Camera only works on boards configured with spiram
#endif

// The driver sizes JPEG buffers as width * height / 5. That is too small for tiny frames (e.g. 1.8 kB for
// 96x96), so every frame gets dropped. Never go below this value unless the user asks for it.
#define JPEG_BUFFER_MIN_SIZE (16 * 1024)

// Sensor settings that can be changed by the user: X(type, name, field in camera_status_t, setter in sensor_t)
// The order matters when the settings are restored: automatic controls come before their manual values.
#define SENSOR_SETTINGS(X) \
    X(bool, exposure_ctrl, aec, set_exposure_ctrl) \
    X(bool, aec2, aec2, set_aec2) \
    X(int, ae_level, ae_level, set_ae_level) \
    X(int, aec_value, aec_value, set_aec_value) \
    X(bool, gain_ctrl, agc, set_gain_ctrl) \
    X(int, agc_gain, agc_gain, set_agc_gain) \
    X(mp_camera_gainceiling_t, gainceiling, gainceiling, set_gainceiling) \
    X(bool, whitebal, awb, set_whitebal) \
    X(bool, awb_gain, awb_gain, set_awb_gain) \
    X(int, wb_mode, wb_mode, set_wb_mode) \
    X(int, contrast, contrast, set_contrast) \
    X(int, brightness, brightness, set_brightness) \
    X(int, saturation, saturation, set_saturation) \
    X(int, sharpness, sharpness, set_sharpness) \
    X(int, denoise, denoise, set_denoise) \
    X(int, special_effect, special_effect, set_special_effect) \
    X(bool, colorbar, colorbar, set_colorbar) \
    X(bool, hmirror, hmirror, set_hmirror) \
    X(bool, vflip, vflip, set_vflip) \
    X(bool, dcw, dcw, set_dcw) \
    X(bool, bpc, bpc, set_bpc) \
    X(bool, wpc, wpc, set_wpc) \
    X(bool, raw_gma, raw_gma, set_raw_gma) \
    X(bool, lenc, lenc, set_lenc)

#define SETTING_ENUM(type, name, field, setter) SETTING_##name,
enum { SENSOR_SETTINGS(SETTING_ENUM) SETTING_COUNT };
MP_STATIC_ASSERT(SETTING_COUNT <= 32); // user_settings is a 32 bit mask

// Helper functions
static inline int get_mapped_jpeg_quality(int quality) {
    // API: 0 (worst) - 100 (best), driver: 63 (worst) - 0 (best)
    return 63 - quality * 63 / 100;
}

static void raise_os_error(int code, const char *msg) {
    mp_obj_t args[2] = { MP_OBJ_NEW_SMALL_INT(code), mp_obj_new_str_from_cstr(msg) };
    nlr_raise(mp_obj_new_exception_args(&mp_type_OSError, 2, args));
}

static void check_init(mp_camera_obj_t *self) {
    if (!self->initialized) {
        raise_os_error(MP_ENOENT, "Camera not initialized");
    }
}

// capture() releases the GIL while waiting for a frame. The driver must not be torn down meanwhile.
static void check_not_capturing(mp_camera_obj_t *self) {
    if (self->capturing) {
        raise_os_error(MP_EBUSY, "Capture in progress");
    }
}

static void check_quality(mp_int_t quality) {
    if (quality < 0 || quality > 100) {
        mp_raise_ValueError(MP_ERROR_TEXT("jpeg quality must be in range 0-100"));
    }
}

static void check_frame_size(mp_int_t frame_size) {
    if (frame_size < 0 || frame_size >= FRAMESIZE_INVALID) {
        mp_raise_ValueError(MP_ERROR_TEXT("Invalid frame_size"));
    }
}

static void check_pixel_format(mp_int_t pixel_format) {
    if (pixel_format < 0 || pixel_format > PIXFORMAT_RGB555) {
        mp_raise_ValueError(MP_ERROR_TEXT("Invalid pixel_format"));
    }
}

static void check_grab_mode(mp_int_t grab_mode) {
    if (grab_mode != CAMERA_GRAB_WHEN_EMPTY && grab_mode != CAMERA_GRAB_LATEST) {
        mp_raise_ValueError(MP_ERROR_TEXT("Invalid grab_mode"));
    }
}

static mp_int_t limit_fb_count(mp_int_t fb_count) {
    if (fb_count > 2) {
        mp_warning(NULL, "Frame buffer count limited to 2");
        return 2;
    } else if (fb_count < 1) {
        mp_warning(NULL, "Frame buffer count must be >0. Setting it to 1");
        return 1;
    }
    return fb_count;
}

static camera_sensor_info_t *get_sensor_info(mp_camera_obj_t *self) {
    check_init(self);
    camera_sensor_info_t *sensor_info = esp_camera_sensor_get_info(&esp_camera_sensor_get()->id);
    if (!sensor_info) {
        mp_raise_msg(&mp_type_RuntimeError, MP_ERROR_TEXT("Unknown camera sensor"));
    }
    return sensor_info;
}

static mp_camera_framesize_t limit_frame_size(mp_camera_obj_t *self, mp_int_t frame_size) {
    check_frame_size(frame_size);
    mp_camera_framesize_t max_size = get_sensor_info(self)->max_size;
    if ((mp_camera_framesize_t)frame_size > max_size) {
        mp_warning(NULL, "Frame size will be scaled down to maximal frame size supported by the camera sensor");
        return max_size;
    }
    return frame_size;
}

static size_t get_jpeg_buffer_size(mp_camera_obj_t *self, mp_camera_framesize_t frame_size) {
    if (self->jpeg_buffer_size > 0) {
        return self->jpeg_buffer_size;
    }
    size_t size = resolution[frame_size].width * resolution[frame_size].height / 5;
    return MAX(size, JPEG_BUFFER_MIN_SIZE);
}

#if CONFIG_IDF_TARGET_ESP32S3 && MICROPY_CAMERA_OV5640_SYSCLK
MP_STATIC_ASSERT(MICROPY_CAMERA_OV5640_SYSCLK >= 50 && MICROPY_CAMERA_OV5640_SYSCLK <= 84);
MP_STATIC_ASSERT(MICROPY_CAMERA_OV5640_SYSCLK_BINNING >= 50 && MICROPY_CAMERA_OV5640_SYSCLK_BINNING <= 84);

// Analog settings of the OV5640 for the readout without binning, from the driver of Linux. The esp32-camera driver
// keeps the default values, which give a purple and green tint at a high gain.
static const struct { uint16_t reg; uint8_t value; } ov5640_analog_regs[] = {
    { 0x3630, 0x36 }, { 0x3631, 0x0E }, { 0x3632, 0xE2 }, { 0x3633, 0x12 }, { 0x3634, 0x40 }, { 0x3635, 0x13 },
    { 0x3636, 0x03 }, { 0x3620, 0x52 }, { 0x3621, 0xE0 }, { 0x3622, 0x01 }, { 0x3703, 0x5A }, { 0x3704, 0xA0 },
    { 0x3705, 0x1A }, { 0x370B, 0x60 }, { 0x3715, 0x78 }, { 0x3717, 0x01 }, { 0x371B, 0x20 }, { 0x3731, 0x12 },
    { 0x3901, 0x0A }, { 0x3905, 0x02 }, { 0x3906, 0x10 }, { 0x3618, 0x04 }, { 0x3612, 0x29 }, { 0x3708, 0x21 },
    { 0x3709, 0x12 }, { 0x370C, 0x00 },
};

static int ov5640_write(sensor_t *sensor, int reg, int value) {
    return sensor->set_reg(sensor, reg, 0xFF, value);
}

static int ov5640_write16(sensor_t *sensor, int reg, int value) {
    return ov5640_write(sensor, reg, value >> 8) | ov5640_write(sensor, reg + 1, value & 0xFF);
}

// The driver limits the automatic exposure to 984 lines for every frame size. That is only half of the light
// for the full sensor. The steps of the exposure must match the flicker of lamps (100 or 120 Hz).
static int ov5640_set_exposure_limits(sensor_t *sensor, int sysclk_mhz) {
    const int line_length = sensor->get_reg(sensor, 0x380C, 0xFFFF);
    const int max_lines = sensor->get_reg(sensor, 0x380E, 0xFFFF) - 4;
    if (line_length <= 0 || max_lines <= 0) {
        return -1;
    }
    const int step_50hz = sysclk_mhz * 1000000 / (line_length * 100);
    const int step_60hz = sysclk_mhz * 1000000 / (line_length * 120);
    return ov5640_write16(sensor, 0x3A02, max_lines) | ov5640_write16(sensor, 0x3A14, max_lines)
        | ov5640_write16(sensor, 0x3A08, step_50hz) | ov5640_write(sensor, 0x3A0E, max_lines / step_50hz)
        | ov5640_write16(sensor, 0x3A0A, step_60hz) | ov5640_write(sensor, 0x3A0D, max_lines / step_60hz);
}

static bool is_ov5640_jpeg(mp_camera_obj_t *self) {
    sensor_t *sensor = esp_camera_sensor_get();
    return sensor->id.PID == OV5640_PID && self->camera_config.pixel_format == PIXFORMAT_JPEG
        && sensor->set_pll && sensor->set_reg && sensor->get_reg;
}

// The driver runs the PLL of the OV5640 with 1800-2000 MHz (valid are 500-1000 MHz), but the sensor only with
// 45-50 MHz. In addition, the sensor skips every second frame without binning or with a vertical flip.
// This has to be called after every change of the frame size, because the driver sets the PLL there.
static void tune_ov5640(mp_camera_obj_t *self) {
    if (!is_ov5640_jpeg(self)) {
        return;
    }
    sensor_t *sensor = esp_camera_sensor_get();
    int xclk = self->camera_config.xclk_freq_hz;
    if (self->camera_config.pin_xclk >= 0) {
        xclk = 160000000 / (160000000 / xclk); // XCLK is divided from 160 MHz by an integer
    }
    // SYSCLK = XCLK / 2 (pre divider) * multiplier / 1 (system divider) * 2 / 5 (10 bit mode) / 4
    const int sysclk = sensor->status.binning ? MICROPY_CAMERA_OV5640_SYSCLK_BINNING : MICROPY_CAMERA_OV5640_SYSCLK;
    const int multiplier = sysclk * 20000000LL / xclk;
    if (multiplier > 252) {
        ESP_LOGW(TAG, "XCLK is too slow for the full frame rate of the OV5640");
        return;
    }
    // PCLK = SYSCLK / 4. The value of register 0x460B is from the driver of Linux (JPEG FIFO)
    int err = sensor->set_pll(sensor, 0, multiplier, 1, 0, 2, 2, 1, 4);
    err |= ov5640_write(sensor, 0x460B, 0x35);
    err |= ov5640_set_exposure_limits(sensor, sysclk);
    // The sensor gets warm, which makes dark areas brighter. Measure the black level for every frame (the default is
    // only after a change of the gain) and use the lowest drive strength of the outputs, which produces less heat.
    err |= ov5640_write(sensor, 0x4005, 0x1A);
    err |= ov5640_write(sensor, 0x302C, 0x02);
    if (!sensor->status.binning) {
        for (size_t i = 0; i < MP_ARRAY_SIZE(ov5640_analog_regs); i++) {
            err |= ov5640_write(sensor, ov5640_analog_regs[i].reg, ov5640_analog_regs[i].value);
        }
    }
    if (err != 0) {
        ESP_LOGW(TAG, "Failed to configure the OV5640");
    }
    // Frames that were started before the change can be damaged
    for (size_t i = 0; i <= self->camera_config.fb_count; i++) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            break;
        }
        esp_camera_fb_return(fb);
    }
}
#else
#define is_ov5640_jpeg(self) (false)
#define tune_ov5640(self)
#endif

static esp_err_t init_camera(mp_camera_obj_t *self) {
    // The config keeps the values of the API, so translate them for the driver
    camera_config_t config = self->camera_config;
    config.jpeg_quality = get_mapped_jpeg_quality(config.jpeg_quality);
    config.jpeg_buffer_size = get_jpeg_buffer_size(self, config.frame_size);
    esp_err_t err = esp_camera_init(&config);
    if (err == ESP_OK) {
        self->initialized = true;
        self->user_settings = 0;
        self->allocated_jpeg_size = config.jpeg_buffer_size;
        // The driver limits the frame size to the maximum of the sensor
        self->camera_config.frame_size = esp_camera_sensor_get()->status.framesize;
        tune_ov5640(self);
    }
    return err;
}

// Restore everything the user has changed since the initialization of the camera
static void restore_settings(mp_camera_obj_t *self, uint32_t settings, const camera_status_t *status) {
    sensor_t *sensor = esp_camera_sensor_get();
    #define RESTORE_SETTING(type, name, field, setter) \
    if ((settings & (1UL << SETTING_##name)) && sensor->setter && sensor->setter(sensor, status->field) < 0) { \
        ESP_LOGW(TAG, "Failed to restore " #name); \
    }
    SENSOR_SETTINGS(RESTORE_SETTING)
    self->user_settings = settings;
}

#if CONFIG_CAMERA_AF_SUPPORT
static esp_err_t start_autofocus(mp_camera_obj_t *self) {
    esp_camera_af_config_t config = {
        .mode = self->af_continuous ? ESP_CAMERA_AF_MODE_AUTO : ESP_CAMERA_AF_MODE_MANUAL,
        .timeout_ms = self->af_timeout_ms,
    };
    return esp_camera_af_init(esp_camera_sensor_get(), &config);
}
#endif

// Restart the driver with a new configuration, but keep the sensor settings of the user.
// If the new configuration does not work, continue with the old one.
static void restart_camera(mp_camera_obj_t *self, const camera_config_t *config) {
    const camera_config_t old_config = self->camera_config;
    const camera_status_t status = esp_camera_sensor_get()->status;
    const uint32_t settings = self->user_settings;

    self->captured_buffer = NULL;
    self->initialized = false;
    check_esp_err(esp_camera_deinit());

    self->camera_config = *config;
    const esp_err_t err = init_camera(self);
    if (err != ESP_OK) {
        self->camera_config = old_config;
        if (init_camera(self) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to restore the previous configuration");
            check_esp_err(err);
        }
    }
    restore_settings(self, settings, &status);
    #if CONFIG_CAMERA_AF_SUPPORT
    const esp_err_t af_err = self->af_enabled ? start_autofocus(self) : ESP_OK;
    #endif
    check_esp_err(err);
    #if CONFIG_CAMERA_AF_SUPPORT
    check_esp_err(af_err);
    #endif
}

// Camera HAL Functions
void mp_camera_hal_construct(
    mp_camera_obj_t *self,
    int8_t data_pins[8],
    int8_t external_clock_pin,
    int8_t pixel_clock_pin,
    int8_t vsync_pin,
    int8_t href_pin,
    int8_t powerdown_pin,
    int8_t reset_pin,
    int8_t sccb_sda_pin,
    int8_t sccb_scl_pin,
    int8_t sccb_i2c_port,
    int32_t xclk_freq_hz,
    mp_int_t pixel_format,
    mp_int_t frame_size,
    mp_int_t jpeg_quality,
    mp_int_t fb_count,
    mp_int_t grab_mode,
    mp_int_t jpeg_buffer_size) {
        // validate before anything is changed
        check_pixel_format(pixel_format);
        check_frame_size(frame_size);
        check_quality(jpeg_quality);
        check_grab_mode(grab_mode);
        fb_count = limit_fb_count(fb_count);
        if (xclk_freq_hz <= 0 || xclk_freq_hz > 40000000) {
            mp_raise_ValueError(MP_ERROR_TEXT("xclk frequency must be >0 and cannot be greater than 40MHz"));
        }
        if (jpeg_buffer_size < 0) {
            mp_raise_ValueError(MP_ERROR_TEXT("jpeg_buffer_size must be >=0"));
        }

        // there is only one camera, so a running one has to be stopped
        mp_camera_hal_deinit(self);

        // configure camera based on arguments
        self->camera_config.pin_d0 = data_pins[0];
        self->camera_config.pin_d1 = data_pins[1];
        self->camera_config.pin_d2 = data_pins[2];
        self->camera_config.pin_d3 = data_pins[3];
        self->camera_config.pin_d4 = data_pins[4];
        self->camera_config.pin_d5 = data_pins[5];
        self->camera_config.pin_d6 = data_pins[6];
        self->camera_config.pin_d7 = data_pins[7];
        self->camera_config.pin_vsync = vsync_pin;
        self->camera_config.pin_href = href_pin;
        self->camera_config.pin_pclk = pixel_clock_pin;
        self->camera_config.pin_pwdn = powerdown_pin;
        self->camera_config.pin_reset = reset_pin;
        self->camera_config.pin_xclk = external_clock_pin;
        if (sccb_i2c_port != -1) {
            self->camera_config.sccb_i2c_port = sccb_i2c_port;
            self->camera_config.pin_sccb_sda = -1;  // Set sda_pin = -1 to signal esp_camera_init to use SCCB_Use_Port()
            self->camera_config.pin_sccb_scl = -1;
        } else {
            self->camera_config.pin_sccb_sda = sccb_sda_pin;
            self->camera_config.pin_sccb_scl = sccb_scl_pin;
            self->camera_config.sccb_i2c_port = sccb_i2c_port;
        }
        self->camera_config.frame_size = frame_size;
        self->camera_config.jpeg_quality = jpeg_quality;    // API value (0-100), it is translated before passing it to the driver
        self->camera_config.pixel_format = pixel_format;
        self->camera_config.xclk_freq_hz = xclk_freq_hz;
        self->camera_config.fb_count = fb_count;
        self->camera_config.grab_mode = grab_mode;

        // default parameters
        self->camera_config.fb_location = CAMERA_FB_IN_PSRAM;
        // machine.PWM allocates timers and channels in ascending order, so use the last ones for XCLK
        self->camera_config.ledc_timer = LEDC_TIMER_3;
        self->camera_config.ledc_channel = LEDC_CHANNEL_MAX - 1;

        self->jpeg_buffer_size = jpeg_buffer_size;
        self->initialized = false;
        self->capturing = false;
        self->captured_buffer = NULL;
        self->user_settings = 0;
        #if CONFIG_CAMERA_AF_SUPPORT
        self->af_enabled = false;
        #endif
    }

void mp_camera_hal_init(mp_camera_obj_t *self) {
    if (self->initialized) {
        return;
    }
    #ifndef CONFIG_IDF_TARGET_ESP32S3
        if (self->camera_config.fb_count > 1 && self->camera_config.pixel_format != PIXFORMAT_JPEG) {
            mp_warning(NULL, "It is recommended to use a frame buffer count of 1 for non-JPEG pixel format");
        }
    #endif
    ESP_LOGI(TAG, "Initializing camera");
    check_esp_err(init_camera(self));
    ESP_LOGI(TAG, "Camera initialized successfully");
}

void mp_camera_hal_deinit(mp_camera_obj_t *self) {
    if (self->initialized) {
        check_not_capturing(self);
        self->captured_buffer = NULL;
        // Whatever happens, the driver is not usable afterwards
        self->initialized = false;
        #if CONFIG_CAMERA_AF_SUPPORT
        self->af_enabled = false;
        #endif
        check_esp_err(esp_camera_deinit());
        ESP_LOGI(TAG, "Camera deinitialized");
    }
}

void mp_camera_hal_soft_reset(mp_camera_obj_t *self) {
    // Threads are already gone at this point, so a pending capture will never finish
    self->capturing = false;
    self->captured_buffer = NULL;
    if (self->initialized) {
        self->initialized = false;
        esp_camera_deinit();
    }
}

void mp_camera_hal_reconfigure(mp_camera_obj_t *self, mp_int_t frame_size, mp_int_t pixel_format, mp_int_t grab_mode, mp_int_t fb_count) {
    check_init(self);
    check_not_capturing(self);
    check_pixel_format(pixel_format);
    check_grab_mode(grab_mode);

    camera_config_t config = self->camera_config;
    config.frame_size = limit_frame_size(self, frame_size);
    config.pixel_format = pixel_format;
    config.grab_mode = grab_mode;
    config.fb_count = limit_fb_count(fb_count);
    ESP_LOGI(TAG, "Reconfiguring camera with frame size: %d, pixel format: %d, grab mode: %d, fb count: %d",
        (int)config.frame_size, (int)config.pixel_format, (int)config.grab_mode, (int)config.fb_count);

    restart_camera(self, &config);
    ESP_LOGI(TAG, "Camera reconfigured successfully");
}

mp_obj_t mp_camera_hal_capture(mp_camera_obj_t *self) {
    check_init(self);
    check_not_capturing(self);
    mp_camera_hal_free_buffer(self);

    ESP_LOGD(TAG, "Capturing image");
    // This blocks until a frame arrives (up to 4s), so let other threads run
    self->capturing = true;
    MP_THREAD_GIL_EXIT();
    camera_fb_t *fb = esp_camera_fb_get();
    MP_THREAD_GIL_ENTER();
    self->capturing = false;

    self->captured_buffer = fb;
    if (!fb) {
        ESP_LOGE(TAG, "Failed to capture image");
        return mp_const_none;
    }
    return mp_obj_new_memoryview('B', fb->len, fb->buf);
}

mp_obj_t mp_camera_hal_frame_available(mp_camera_obj_t *self) {
    check_init(self);
    return mp_obj_new_bool(esp_camera_available_frames());
}

bool mp_camera_hal_initialized(mp_camera_obj_t *self){
    return self->initialized;
}

void mp_camera_hal_free_buffer(mp_camera_obj_t *self) {
    if (self->captured_buffer) {
        esp_camera_fb_return(self->captured_buffer);
        self->captured_buffer = NULL;
    }
}

void *mp_camera_hal_dma_alloc(size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
}

void mp_camera_hal_dma_free(void *ptr) {
    heap_caps_free(ptr);
}

const mp_rom_map_elem_t mp_camera_hal_pixel_format_table[] = {
    { MP_ROM_QSTR(MP_QSTR_JPEG),            MP_ROM_INT((mp_uint_t)PIXFORMAT_JPEG) },
    { MP_ROM_QSTR(MP_QSTR_YUV422),          MP_ROM_INT((mp_uint_t)PIXFORMAT_YUV422) },
    { MP_ROM_QSTR(MP_QSTR_YUV420),          MP_ROM_INT((mp_uint_t)PIXFORMAT_YUV420) },
    { MP_ROM_QSTR(MP_QSTR_GRAYSCALE),       MP_ROM_INT((mp_uint_t)PIXFORMAT_GRAYSCALE) },
    { MP_ROM_QSTR(MP_QSTR_RGB565),          MP_ROM_INT((mp_uint_t)PIXFORMAT_RGB565) },
    { MP_ROM_QSTR(MP_QSTR_RGB888),          MP_ROM_INT((mp_uint_t)PIXFORMAT_RGB888) },
    { MP_ROM_QSTR(MP_QSTR_RAW),             MP_ROM_INT((mp_uint_t)PIXFORMAT_RAW) },
    { MP_ROM_QSTR(MP_QSTR_RGB444),          MP_ROM_INT((mp_uint_t)PIXFORMAT_RGB444) },
    { MP_ROM_QSTR(MP_QSTR_RGB555),          MP_ROM_INT((mp_uint_t)PIXFORMAT_RGB555) },
};

const mp_rom_map_elem_t mp_camera_hal_frame_size_table[] = {
    { MP_ROM_QSTR(MP_QSTR_R96X96),    MP_ROM_INT((mp_uint_t)FRAMESIZE_96X96) },
    { MP_ROM_QSTR(MP_QSTR_QQVGA),     MP_ROM_INT((mp_uint_t)FRAMESIZE_QQVGA) },
    { MP_ROM_QSTR(MP_QSTR_R128x128),  MP_ROM_INT((mp_uint_t)FRAMESIZE_128X128) },
    { MP_ROM_QSTR(MP_QSTR_QCIF),      MP_ROM_INT((mp_uint_t)FRAMESIZE_QCIF) },
    { MP_ROM_QSTR(MP_QSTR_HQVGA),     MP_ROM_INT((mp_uint_t)FRAMESIZE_HQVGA) },
    { MP_ROM_QSTR(MP_QSTR_R240X240),  MP_ROM_INT((mp_uint_t)FRAMESIZE_240X240) },
    { MP_ROM_QSTR(MP_QSTR_QVGA),      MP_ROM_INT((mp_uint_t)FRAMESIZE_QVGA) },
    { MP_ROM_QSTR(MP_QSTR_R320X320),  MP_ROM_INT((mp_uint_t)FRAMESIZE_320X320) },
    { MP_ROM_QSTR(MP_QSTR_CIF),       MP_ROM_INT((mp_uint_t)FRAMESIZE_CIF) },
    { MP_ROM_QSTR(MP_QSTR_HVGA),      MP_ROM_INT((mp_uint_t)FRAMESIZE_HVGA) },
    { MP_ROM_QSTR(MP_QSTR_VGA),       MP_ROM_INT((mp_uint_t)FRAMESIZE_VGA) },
    { MP_ROM_QSTR(MP_QSTR_SVGA),      MP_ROM_INT((mp_uint_t)FRAMESIZE_SVGA) },
    { MP_ROM_QSTR(MP_QSTR_XGA),       MP_ROM_INT((mp_uint_t)FRAMESIZE_XGA) },
    { MP_ROM_QSTR(MP_QSTR_HD),        MP_ROM_INT((mp_uint_t)FRAMESIZE_HD) },
    { MP_ROM_QSTR(MP_QSTR_SXGA),      MP_ROM_INT((mp_uint_t)FRAMESIZE_SXGA) },
    { MP_ROM_QSTR(MP_QSTR_UXGA),      MP_ROM_INT((mp_uint_t)FRAMESIZE_UXGA) },
    { MP_ROM_QSTR(MP_QSTR_FHD),       MP_ROM_INT((mp_uint_t)FRAMESIZE_FHD) },
    { MP_ROM_QSTR(MP_QSTR_P_HD),      MP_ROM_INT((mp_uint_t)FRAMESIZE_P_HD) },
    { MP_ROM_QSTR(MP_QSTR_P_3MP),     MP_ROM_INT((mp_uint_t)FRAMESIZE_P_3MP) },
    { MP_ROM_QSTR(MP_QSTR_QXGA),      MP_ROM_INT((mp_uint_t)FRAMESIZE_QXGA) },
    { MP_ROM_QSTR(MP_QSTR_QHD),       MP_ROM_INT((mp_uint_t)FRAMESIZE_QHD) },
    { MP_ROM_QSTR(MP_QSTR_WQXGA),     MP_ROM_INT((mp_uint_t)FRAMESIZE_WQXGA) },
    { MP_ROM_QSTR(MP_QSTR_P_FHD),     MP_ROM_INT((mp_uint_t)FRAMESIZE_P_FHD) },
    { MP_ROM_QSTR(MP_QSTR_QSXGA),     MP_ROM_INT((mp_uint_t)FRAMESIZE_QSXGA) },
    { MP_ROM_QSTR(MP_QSTR_R2592X1944), MP_ROM_INT((mp_uint_t)FRAMESIZE_5MP) },
};

const mp_rom_map_elem_t mp_camera_hal_grab_mode_table[] = {
    { MP_ROM_QSTR(MP_QSTR_WHEN_EMPTY), MP_ROM_INT((mp_uint_t)CAMERA_GRAB_WHEN_EMPTY) },
    { MP_ROM_QSTR(MP_QSTR_LATEST),     MP_ROM_INT((mp_uint_t)CAMERA_GRAB_LATEST) },
};

const mp_rom_map_elem_t mp_camera_hal_gainceiling_table[] = {
    { MP_ROM_QSTR(MP_QSTR_X2),      MP_ROM_INT((mp_uint_t)GAINCEILING_2X) },
    { MP_ROM_QSTR(MP_QSTR_X4),      MP_ROM_INT((mp_uint_t)GAINCEILING_4X) },
    { MP_ROM_QSTR(MP_QSTR_X8),      MP_ROM_INT((mp_uint_t)GAINCEILING_8X) },
    { MP_ROM_QSTR(MP_QSTR_X16),     MP_ROM_INT((mp_uint_t)GAINCEILING_16X) },
    { MP_ROM_QSTR(MP_QSTR_X32),     MP_ROM_INT((mp_uint_t)GAINCEILING_32X) },
    { MP_ROM_QSTR(MP_QSTR_X64),     MP_ROM_INT((mp_uint_t)GAINCEILING_64X) },
    { MP_ROM_QSTR(MP_QSTR_X128),    MP_ROM_INT((mp_uint_t)GAINCEILING_128X) },
};

// Functions to get and set the sensor settings
#define SENSOR_GETSET(type, name, field, setter) \
    type mp_camera_hal_get_##name(mp_camera_obj_t *self) { \
        check_init(self); \
        return esp_camera_sensor_get()->status.field; \
    } \
    void mp_camera_hal_set_##name(mp_camera_obj_t *self, type value) { \
        check_init(self); \
        sensor_t *sensor = esp_camera_sensor_get(); \
        if (!sensor->setter) { \
            mp_raise_ValueError(MP_ERROR_TEXT("No attribute " #name)); \
        } \
        if (sensor->setter(sensor, value) < 0) { \
            mp_raise_ValueError(MP_ERROR_TEXT("Invalid setting for " #name)); \
        } \
        self->user_settings |= 1UL << SETTING_##name; \
    }

SENSOR_SETTINGS(SENSOR_GETSET)

mp_camera_framesize_t mp_camera_hal_get_frame_size(mp_camera_obj_t *self) {
    check_init(self);
    return esp_camera_sensor_get()->status.framesize;
}

void mp_camera_hal_set_frame_size(mp_camera_obj_t *self, mp_int_t frame_size) {
    check_init(self);
    check_not_capturing(self);
    sensor_t *sensor = esp_camera_sensor_get();
    if (!sensor->set_framesize) {
        mp_raise_ValueError(MP_ERROR_TEXT("No attribute frame_size"));
    }

    camera_config_t config = self->camera_config;
    config.frame_size = limit_frame_size(self, frame_size);
    if (config.frame_size == sensor->status.framesize) {
        return;
    }

    // The driver allocates the frame buffers and DMA descriptors for the frame size used at initialization.
    // Only JPEG frames can change their size afterwards, as long as they fit into the buffer.
    if (config.pixel_format != PIXFORMAT_JPEG
        || get_jpeg_buffer_size(self, config.frame_size) > self->allocated_jpeg_size) {
        restart_camera(self, &config);
        return;
    }

    if (self->captured_buffer) {
        esp_camera_return_all();
        self->captured_buffer = NULL;
    }
    const bool binning = sensor->status.binning;
    if (sensor->set_framesize(sensor, config.frame_size) < 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("Invalid setting for frame_size"));
    }
    if (is_ov5640_jpeg(self) && sensor->status.binning != binning) {
        // The analog settings are different, so start again with the default values
        restart_camera(self, &config);
        return;
    }
    self->camera_config.frame_size = config.frame_size;
    tune_ov5640(self);
}

int mp_camera_hal_get_quality(mp_camera_obj_t * self) {
    check_init(self);
    return self->camera_config.jpeg_quality;
}

void mp_camera_hal_set_quality(mp_camera_obj_t * self, int value) {
    check_init(self);
    check_quality(value);
    sensor_t *sensor = esp_camera_sensor_get();
    if (!sensor->set_quality) {
        mp_raise_ValueError(MP_ERROR_TEXT("No attribute quality"));
    }
    if (sensor->set_quality(sensor, get_mapped_jpeg_quality(value)) < 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("Invalid setting for quality"));
    } else {
        self->camera_config.jpeg_quality = value;
    }
}

mp_camera_pixformat_t mp_camera_hal_get_pixel_format(mp_camera_obj_t *self) {
    return self->camera_config.pixel_format;
}

camera_grab_mode_t mp_camera_hal_get_grab_mode(mp_camera_obj_t *self) {
    return self->camera_config.grab_mode;
}

int mp_camera_hal_get_fb_count(mp_camera_obj_t *self) {
    return self->camera_config.fb_count;
}

const char *mp_camera_hal_get_sensor_name(mp_camera_obj_t *self) {
    return get_sensor_info(self)->name;
}

bool mp_camera_hal_get_supports_jpeg(mp_camera_obj_t *self) {
    return get_sensor_info(self)->support_jpeg;
}

mp_camera_framesize_t mp_camera_hal_get_max_frame_size(mp_camera_obj_t *self) {
    return get_sensor_info(self)->max_size;
}

int mp_camera_hal_get_address(mp_camera_obj_t *self) {
    return get_sensor_info(self)->sccb_addr;
}

int mp_camera_hal_get_pixel_width(mp_camera_obj_t *self) {
    check_init(self);
    sensor_t *sensor = esp_camera_sensor_get();
    framesize_t framesize = sensor->status.framesize;
    return resolution[framesize].width;
}

int mp_camera_hal_get_pixel_height(mp_camera_obj_t *self) {
    check_init(self);
    sensor_t *sensor = esp_camera_sensor_get();
    framesize_t framesize = sensor->status.framesize;
    return resolution[framesize].height;
}

#if CONFIG_CAMERA_AF_SUPPORT
void mp_camera_hal_af_init(mp_camera_obj_t *self, bool continuous, mp_int_t timeout_ms) {
    check_init(self);
    self->af_continuous = continuous;
    self->af_timeout_ms = timeout_ms;
    check_esp_err(start_autofocus(self));
    self->af_enabled = true;
}

static void check_af(mp_camera_obj_t *self) {
    check_init(self);
    if (!self->af_enabled) {
        raise_os_error(MP_ENOENT, "Autofocus not initialized");
    }
}

void mp_camera_hal_af_trigger(mp_camera_obj_t *self) {
    check_af(self);
    check_esp_err(esp_camera_af_trigger(esp_camera_sensor_get()));
}

void mp_camera_hal_af_status(mp_camera_obj_t *self, bool *focused, bool *busy) {
    check_af(self);
    esp_camera_af_status_t status;
    check_esp_err(esp_camera_af_get_status(esp_camera_sensor_get(), &status));
    *focused = status.focused;
    *busy = status.busy;
}
#endif
