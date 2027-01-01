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

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#include "py/mperrno.h"
#include "py/mphal.h"
#include "py/runtime.h"

#include "modcamera.h"

#if MICROPY_HW_ESP_NEW_I2C_DRIVER
#include "driver/i2c_master.h"
#else
#include "driver/i2c.h"
#include "hal/i2c_ll.h"
#endif

// Get the I2C port from the I2C object. This will be deleted in the future
// Structure matches machine_hw_i2c_obj_t from machine_i2c.c
#if MICROPY_HW_ESP_NEW_I2C_DRIVER
    typedef struct _machine_hw_i2c_obj_t {
        mp_obj_base_t base;
        i2c_master_bus_handle_t bus_handle;
        #if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
        i2c_master_dev_handle_t dev_handle;
        #endif
        uint8_t port : 8;
        gpio_num_t scl : 8;
        gpio_num_t sda : 8;
        uint32_t freq;
        uint32_t timeout_us;
    } machine_hw_i2c_obj_t;
#else
    typedef struct _machine_hw_i2c_obj_t {
        mp_obj_base_t base;
        i2c_port_t port : 8;
        gpio_num_t scl : 8;
        gpio_num_t sda : 8;
        uint32_t freq;
        uint32_t timeout_us;
    } machine_hw_i2c_obj_t;
#endif

typedef struct mp_camera_obj_t mp_camera_obj;
const mp_obj_type_t camera_type;

// Static camera object to ensure only one instance exists at a time
static mp_camera_obj_t mp_camera_singleton = { .base = { NULL } };

// The camera must be released on a soft reset. Otherwise it keeps running and blocks the I2C bus and other peripherals.
// The camera object itself is static, so a small object on the heap with a finaliser is used to get notified.
typedef struct _camera_guard_obj_t {
    mp_obj_base_t base;
} camera_guard_obj_t;

static mp_obj_t camera_guard_del(mp_obj_t self_in) {
    (void)self_in;
    MP_STATE_VM(mp_camera_guard) = MP_OBJ_NULL;
    mp_camera_hal_soft_reset(&mp_camera_singleton);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(camera_guard_del_obj, camera_guard_del);

static const mp_rom_map_elem_t camera_guard_locals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&camera_guard_del_obj) },
};
static MP_DEFINE_CONST_DICT(camera_guard_locals_dict, camera_guard_locals_table);

static MP_DEFINE_CONST_OBJ_TYPE(
    camera_guard_type,
    MP_QSTR_Camera,
    MP_TYPE_FLAG_NONE,
    locals_dict, &camera_guard_locals_dict
);

MP_REGISTER_ROOT_POINTER(mp_obj_t mp_camera_guard);

static int8_t check_pin(mp_int_t pin, bool required) {
    if (pin == -1 && !required) {
        return -1;
    }
    if (pin < 0 || !GPIO_IS_VALID_GPIO(pin)) {
        mp_raise_msg_varg(&mp_type_ValueError, MP_ERROR_TEXT("invalid pin: %d"), (int)pin);
    }
    return pin;
}

//Constructor
static mp_obj_t mp_camera_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *all_args) {
    enum { ARG_data_pins, ARG_pixel_clock_pin, ARG_vsync_pin, ARG_href_pin, ARG_sda_pin, ARG_scl_pin, ARG_xclock_pin, ARG_i2c, ARG_xclock_frequency, ARG_powerdown_pin, ARG_reset_pin, ARG_pixel_format, ARG_frame_size, ARG_jpeg_quality, ARG_fb_count, ARG_grab_mode, ARG_init, ARG_jpeg_buffer_size, NUM_ARGS };
    static const mp_arg_t allowed_args[] = {
        #ifdef MICROPY_CAMERA_ALL_REQ_PINS_DEFINED
            { MP_QSTR_data_pins, MP_ARG_OBJ | MP_ARG_KW_ONLY , { .u_obj = MP_ROM_NONE } },
            { MP_QSTR_pclk_pin, MP_ARG_INT | MP_ARG_KW_ONLY , { .u_int = MICROPY_CAMERA_PIN_PCLK } },
            { MP_QSTR_vsync_pin, MP_ARG_INT | MP_ARG_KW_ONLY , { .u_int = MICROPY_CAMERA_PIN_VSYNC } },
            { MP_QSTR_href_pin, MP_ARG_INT | MP_ARG_KW_ONLY , { .u_int = MICROPY_CAMERA_PIN_HREF } },
            { MP_QSTR_sda_pin, MP_ARG_INT | MP_ARG_KW_ONLY , { .u_int = MICROPY_CAMERA_PIN_SIOD } },
            { MP_QSTR_scl_pin, MP_ARG_INT | MP_ARG_KW_ONLY , { .u_int = MICROPY_CAMERA_PIN_SIOC } },
            { MP_QSTR_xclk_pin, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_PIN_XCLK } },
        #else
            { MP_QSTR_data_pins, MP_ARG_OBJ | MP_ARG_KW_ONLY | MP_ARG_REQUIRED },
            { MP_QSTR_pclk_pin, MP_ARG_INT | MP_ARG_KW_ONLY | MP_ARG_REQUIRED },
            { MP_QSTR_vsync_pin, MP_ARG_INT | MP_ARG_KW_ONLY | MP_ARG_REQUIRED },
            { MP_QSTR_href_pin, MP_ARG_INT | MP_ARG_KW_ONLY | MP_ARG_REQUIRED },
            { MP_QSTR_sda_pin, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = -1 } },
            { MP_QSTR_scl_pin, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = -1 } },
            { MP_QSTR_xclk_pin, MP_ARG_INT | MP_ARG_KW_ONLY | MP_ARG_REQUIRED },
        #endif
        { MP_QSTR_i2c, MP_ARG_OBJ | MP_ARG_KW_ONLY, { .u_obj = MP_ROM_NONE } },
        { MP_QSTR_xclk_freq, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_XCLK_FREQ } },
        { MP_QSTR_powerdown_pin, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_PIN_PWDN } },
        { MP_QSTR_reset_pin, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_PIN_RESET } },
        { MP_QSTR_pixel_format, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_DEFAULT_PIXEL_FORMAT } },
        { MP_QSTR_frame_size, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_DEFAULT_FRAME_SIZE } },
        { MP_QSTR_jpeg_quality, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_JPEG_QUALITY } },
        { MP_QSTR_fb_count, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_FB_COUNT } },
        { MP_QSTR_grab_mode, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = MICROPY_CAMERA_GRAB_MODE } },
        { MP_QSTR_init, MP_ARG_BOOL | MP_ARG_KW_ONLY, { .u_bool = true } },
        { MP_QSTR_jpeg_buffer_size, MP_ARG_INT | MP_ARG_KW_ONLY, { .u_int = 0 } },
    };

    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    MP_STATIC_ASSERT(MP_ARRAY_SIZE(allowed_args) == NUM_ARGS);
    mp_arg_parse_all_kw_array(n_args, n_kw, all_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);
    
    int8_t data_pins[8];
    mp_obj_t data_pins_obj = args[ARG_data_pins].u_obj;
    #ifdef MICROPY_CAMERA_ALL_REQ_PINS_DEFINED
    if (data_pins_obj == mp_const_none) {
        static const int8_t default_data_pins[8] = {
            MICROPY_CAMERA_PIN_D0, MICROPY_CAMERA_PIN_D1, MICROPY_CAMERA_PIN_D2, MICROPY_CAMERA_PIN_D3,
            MICROPY_CAMERA_PIN_D4, MICROPY_CAMERA_PIN_D5, MICROPY_CAMERA_PIN_D6, MICROPY_CAMERA_PIN_D7,
        };
        memcpy(data_pins, default_data_pins, sizeof(data_pins));
    } else
    #endif
    {
        // Any sequence of integers is fine (list, tuple, bytes, bytearray...)
        if (mp_obj_get_int(mp_obj_len(data_pins_obj)) != 8) {
            mp_raise_ValueError(MP_ERROR_TEXT("data_pins must have 8 elements"));
        }
        for (size_t i = 0; i < 8; i++) {
            mp_obj_t item = mp_obj_subscr(data_pins_obj, MP_OBJ_NEW_SMALL_INT(i), MP_OBJ_SENTINEL);
            data_pins[i] = check_pin(mp_obj_get_int(item), true);
        }
    }
    int8_t pixel_clock_pin = check_pin(args[ARG_pixel_clock_pin].u_int, true);
    int8_t vsync_pin = check_pin(args[ARG_vsync_pin].u_int, true);
    int8_t href_pin = check_pin(args[ARG_href_pin].u_int, true);
    
    // Handle I2C configuration: either use I2C object or individual pins
    int8_t sda_pin = -1;
    int8_t scl_pin = -1;
    int8_t i2c_port = -1;
    mp_obj_t i2c_obj = args[ARG_i2c].u_obj;
    
    if (i2c_obj != MP_ROM_NONE) {
        // External I2C object provided - extract port number from it
        extern const mp_obj_type_t machine_i2c_type;
        if (!mp_obj_is_type(i2c_obj, &machine_i2c_type)) {
            mp_raise_TypeError(MP_ERROR_TEXT("i2c must be a machine.I2C object"));
        }
        
        machine_hw_i2c_obj_t *i2c = (machine_hw_i2c_obj_t *)MP_OBJ_TO_PTR(i2c_obj);
        i2c_port = (int8_t)i2c->port;
        sda_pin = i2c->sda;
        scl_pin = i2c->scl;
    } else {
        // Use individual pins
        if (args[ARG_sda_pin].u_int == -1 || args[ARG_scl_pin].u_int == -1) {
            mp_raise_ValueError(MP_ERROR_TEXT("Either i2c object or sda_pin/scl_pin must be specified"));
        }
        sda_pin = check_pin(args[ARG_sda_pin].u_int, true);
        scl_pin = check_pin(args[ARG_scl_pin].u_int, true);
    }
    
    int8_t xclock_pin = check_pin(args[ARG_xclock_pin].u_int, false);
    mp_int_t xclock_frequency = args[ARG_xclock_frequency].u_int;
    if (xclock_frequency > 0 && xclock_frequency < 1000) {
        xclock_frequency = xclock_frequency * 1000000;
    }
    int8_t powerdown_pin = check_pin(args[ARG_powerdown_pin].u_int, false);
    int8_t reset_pin = check_pin(args[ARG_reset_pin].u_int, false);
    
    // Get static singleton object
    mp_camera_obj_t *self = &mp_camera_singleton;
    
    self->base.type = &camera_type;
    if (MP_STATE_VM(mp_camera_guard) == MP_OBJ_NULL) {
        MP_STATE_VM(mp_camera_guard) = MP_OBJ_FROM_PTR(mp_obj_malloc_with_finaliser(camera_guard_obj_t, &camera_guard_type));
    }

    mp_camera_hal_construct(self, data_pins, xclock_pin, pixel_clock_pin, vsync_pin, href_pin, powerdown_pin, reset_pin, 
        sda_pin, scl_pin, i2c_port, xclock_frequency, args[ARG_pixel_format].u_int, args[ARG_frame_size].u_int,
        args[ARG_jpeg_quality].u_int, args[ARG_fb_count].u_int, args[ARG_grab_mode].u_int, args[ARG_jpeg_buffer_size].u_int);

    mp_camera_hal_init(self);

    if (mp_camera_hal_capture(self) == mp_const_none){
        mp_camera_hal_deinit(self);
        mp_raise_msg(&mp_type_OSError, MP_ERROR_TEXT("Failed to capture initial frame. Construct a new object with appropriate configuration."));
    } else {
        if ( !args[ARG_init].u_bool ){
            mp_camera_hal_deinit(self);
        } else {
            mp_camera_hal_free_buffer(self);
        }
        return MP_OBJ_FROM_PTR(self);
    }
} // camera_construct

// Main methods
static mp_obj_t camera_capture(mp_obj_t self_in){
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in);
    return mp_camera_hal_capture(self);
}
static MP_DEFINE_CONST_FUN_OBJ_1(camera_capture_obj, camera_capture);

static mp_obj_t camera_frame_available(mp_obj_t self_in){
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in);
    return mp_camera_hal_frame_available(self);
}
static MP_DEFINE_CONST_FUN_OBJ_1(camera_frame_available_obj, camera_frame_available);

static mp_obj_t camera_free_buf(mp_obj_t self_in) {
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_camera_hal_free_buffer(self);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(camera_free_buf_obj, camera_free_buf);

static mp_obj_t camera_reconfigure(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args){
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(pos_args[0]);
    enum { ARG_frame_size, ARG_pixel_format, ARG_grab_mode, ARG_fb_count };
    static const mp_arg_t allowed_args[] = {
        // These must be objects: the integer 6 (e.g. FrameSize.QVGA) has the same representation as None
        { MP_QSTR_frame_size, MP_ARG_OBJ | MP_ARG_KW_ONLY, {.u_rom_obj = MP_ROM_NONE} },
        { MP_QSTR_pixel_format, MP_ARG_OBJ | MP_ARG_KW_ONLY, {.u_rom_obj = MP_ROM_NONE} },
        { MP_QSTR_grab_mode, MP_ARG_OBJ | MP_ARG_KW_ONLY, {.u_rom_obj = MP_ROM_NONE} },
        { MP_QSTR_fb_count, MP_ARG_OBJ | MP_ARG_KW_ONLY, {.u_rom_obj = MP_ROM_NONE} },
    };

    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(n_args - 1, pos_args + 1, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);

    #define ARG_OR_CURRENT(name) \
        (args[ARG_##name].u_obj != mp_const_none ? mp_obj_get_int(args[ARG_##name].u_obj) : (mp_int_t)mp_camera_hal_get_##name(self))
    mp_int_t frame_size = ARG_OR_CURRENT(frame_size);
    mp_int_t pixel_format = ARG_OR_CURRENT(pixel_format);
    mp_int_t grab_mode = ARG_OR_CURRENT(grab_mode);
    mp_int_t fb_count = ARG_OR_CURRENT(fb_count);
    
    mp_camera_hal_reconfigure(self, frame_size, pixel_format, grab_mode, fb_count);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(camera_reconfigure_obj, 1, camera_reconfigure);

static mp_obj_t camera_init(mp_obj_t self_in) {
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_camera_hal_init(self);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(camera_init_obj, camera_init);

static mp_obj_t mp_camera_deinit(mp_obj_t self_in) {
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_camera_hal_deinit(self);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(mp_camera_deinit_obj, mp_camera_deinit);

// Destructor
static mp_obj_t mp_camera_obj___exit__(size_t n_args, const mp_obj_t *args) {
    (void)n_args;
    return mp_camera_deinit(args[0]);
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mp_camera___exit___obj, 4, 4, mp_camera_obj___exit__);

// Property handler
static void camera_obj_property(mp_obj_t self_in, qstr attr, mp_obj_t *dest) {
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (dest[0] == MP_OBJ_NULL && !mp_camera_hal_initialized(self)) {
        // Only the configuration is available, everything else comes from the sensor.
        // The setters check this on their own, so a subclass can still store its own attributes.
        switch (attr) {
            case MP_QSTR_pixel_format:
            case MP_QSTR_grab_mode:
            case MP_QSTR_fb_count:
                break;
            default:
                dest[1] = MP_OBJ_SENTINEL;
                return;
        }
    }

    if (dest[0] == MP_OBJ_NULL) {
        // Load (reading)
        switch (attr) {
            // Read-only properties
            case MP_QSTR_pixel_format:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_pixel_format(self));
                break;
            case MP_QSTR_grab_mode:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_grab_mode(self));
                break;
            case MP_QSTR_fb_count:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_fb_count(self));
                break;
            case MP_QSTR_pixel_width:
                dest[0] = mp_obj_new_int(mp_camera_hal_get_pixel_width(self));
                break;
            case MP_QSTR_pixel_height:
                dest[0] = mp_obj_new_int(mp_camera_hal_get_pixel_height(self));
                break;
            case MP_QSTR_max_frame_size:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_max_frame_size(self));
                break;
            case MP_QSTR_sensor_name:
                dest[0] = mp_obj_new_str_from_cstr(mp_camera_hal_get_sensor_name(self));
                break;
            case MP_QSTR_supports_jpeg:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_supports_jpeg(self));
                break;

            // Read-write properties
            case MP_QSTR_frame_size:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_frame_size(self));
                break;
            case MP_QSTR_contrast:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_contrast(self));
                break;
            case MP_QSTR_brightness:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_brightness(self));
                break;
            case MP_QSTR_saturation:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_saturation(self));
                break;
            case MP_QSTR_sharpness:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_sharpness(self));
                break;
            case MP_QSTR_denoise:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_denoise(self));
                break;
            case MP_QSTR_gainceiling:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_gainceiling(self));
                break;
            case MP_QSTR_quality:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_quality(self));
                break;
            case MP_QSTR_colorbar:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_colorbar(self));
                break;
            case MP_QSTR_whitebal:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_whitebal(self));
                break;
            case MP_QSTR_gain_ctrl:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_gain_ctrl(self));
                break;
            case MP_QSTR_exposure_ctrl:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_exposure_ctrl(self));
                break;
            case MP_QSTR_hmirror:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_hmirror(self));
                break;
            case MP_QSTR_vflip:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_vflip(self));
                break;
            case MP_QSTR_aec2:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_aec2(self));
                break;
            case MP_QSTR_awb_gain:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_awb_gain(self));
                break;
            case MP_QSTR_agc_gain:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_agc_gain(self));
                break;
            case MP_QSTR_aec_value:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_aec_value(self));
                break;
            case MP_QSTR_special_effect:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_special_effect(self));
                break;
            case MP_QSTR_wb_mode:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_wb_mode(self));
                break;
            case MP_QSTR_ae_level:
                dest[0] = MP_OBJ_NEW_SMALL_INT(mp_camera_hal_get_ae_level(self));
                break;
            case MP_QSTR_dcw:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_dcw(self));
                break;
            case MP_QSTR_bpc:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_bpc(self));
                break;
            case MP_QSTR_wpc:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_wpc(self));
                break;
            case MP_QSTR_raw_gma:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_raw_gma(self));
                break;
            case MP_QSTR_lenc:
                dest[0] = mp_obj_new_bool(mp_camera_hal_get_lenc(self));
                break;
            default:
                // Delegate to locals_dict
                dest[1] = MP_OBJ_SENTINEL;
                return;
        }
    } else if (dest[0] == MP_OBJ_SENTINEL && dest[1] != MP_OBJ_NULL) {
        // Store (writing)
        switch (attr) {
            // Read-only properties
            case MP_QSTR_pixel_format:
            case MP_QSTR_grab_mode:
            case MP_QSTR_fb_count:
            case MP_QSTR_pixel_width:
            case MP_QSTR_pixel_height:
            case MP_QSTR_max_frame_size:
            case MP_QSTR_sensor_name:
            case MP_QSTR_supports_jpeg:
                mp_raise_ValueError(MP_ERROR_TEXT("read-only property"));
                break;

            // Read-write properties
            case MP_QSTR_frame_size:
                mp_camera_hal_set_frame_size(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_contrast:
                mp_camera_hal_set_contrast(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_brightness:
                mp_camera_hal_set_brightness(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_saturation:
                mp_camera_hal_set_saturation(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_sharpness:
                mp_camera_hal_set_sharpness(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_denoise:
                mp_camera_hal_set_denoise(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_gainceiling:
                mp_camera_hal_set_gainceiling(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_quality:
                mp_camera_hal_set_quality(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_colorbar:
                mp_camera_hal_set_colorbar(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_whitebal:
                mp_camera_hal_set_whitebal(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_gain_ctrl:
                mp_camera_hal_set_gain_ctrl(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_exposure_ctrl:
                mp_camera_hal_set_exposure_ctrl(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_hmirror:
                mp_camera_hal_set_hmirror(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_vflip:
                mp_camera_hal_set_vflip(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_aec2:
                mp_camera_hal_set_aec2(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_awb_gain:
                mp_camera_hal_set_awb_gain(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_agc_gain:
                mp_camera_hal_set_agc_gain(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_aec_value:
                mp_camera_hal_set_aec_value(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_special_effect:
                mp_camera_hal_set_special_effect(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_wb_mode:
                mp_camera_hal_set_wb_mode(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_ae_level:
                mp_camera_hal_set_ae_level(self, mp_obj_get_int(dest[1]));
                break;
            case MP_QSTR_dcw:
                mp_camera_hal_set_dcw(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_bpc:
                mp_camera_hal_set_bpc(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_wpc:
                mp_camera_hal_set_wpc(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_raw_gma:
                mp_camera_hal_set_raw_gma(self, mp_obj_is_true(dest[1]));
                break;
            case MP_QSTR_lenc:
                mp_camera_hal_set_lenc(self, mp_obj_is_true(dest[1]));
                break;
            default:
                // Delegate to locals_dict for methods not handled here
                return;
        }
        // Success - indicate attribute was stored
        dest[0] = MP_OBJ_NULL;
    }
}

// Camera property functions
// Camera sensor property functions
#define CREATE_GETTER(property, get_function) \
    static mp_obj_t camera_get_##property(const mp_obj_t self_in) { \
        mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in); \
        return get_function(mp_camera_hal_get_##property(self)); \
    } \
    static MP_DEFINE_CONST_FUN_OBJ_1(camera_get_##property##_obj, camera_get_##property);

#define CREATE_SETTER(property, set_conversion) \
    static mp_obj_t camera_set_##property(const mp_obj_t self_in, const mp_obj_t arg) { \
        mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in); \
        mp_camera_hal_set_##property(self, set_conversion(arg)); \
        if (mp_camera_hal_get_##property(self) != set_conversion(arg)) { \
            mp_warning(NULL,"Failed to set " #property); \
        }; \
        return mp_const_none; \
    } \
    static MP_DEFINE_CONST_FUN_OBJ_2(camera_set_##property##_obj, camera_set_##property);

#define CREATE_GETSET_FUNCTIONS(property, get_function, set_conversion) \
    CREATE_GETTER(property, get_function) \
    CREATE_SETTER(property, set_conversion)

// Create table property entry
#define ADD_PROPERTY_TO_TABLE(property) \
    { MP_ROM_QSTR(MP_QSTR_get_##property), MP_ROM_PTR(&camera_get_##property##_obj) }, \
    { MP_ROM_QSTR(MP_QSTR_set_##property), MP_ROM_PTR(&camera_set_##property##_obj) }

CREATE_GETSET_FUNCTIONS(frame_size, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETTER(pixel_format, MP_OBJ_NEW_SMALL_INT);
CREATE_GETTER(grab_mode, MP_OBJ_NEW_SMALL_INT);
CREATE_GETTER(fb_count, MP_OBJ_NEW_SMALL_INT);
CREATE_GETTER(pixel_width, mp_obj_new_int);
CREATE_GETTER(pixel_height, mp_obj_new_int);
CREATE_GETTER(max_frame_size, MP_OBJ_NEW_SMALL_INT);
CREATE_GETTER(sensor_name, mp_obj_new_str_from_cstr);
CREATE_GETSET_FUNCTIONS(contrast, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(brightness, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(saturation, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(sharpness, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(denoise, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(gainceiling, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(quality, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(colorbar, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(whitebal, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(gain_ctrl, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(exposure_ctrl, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(hmirror, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(vflip, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(aec2, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(awb_gain, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(agc_gain, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(aec_value, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(special_effect, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(wb_mode, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(ae_level, MP_OBJ_NEW_SMALL_INT, mp_obj_get_int);
CREATE_GETSET_FUNCTIONS(dcw, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(bpc, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(wpc, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(raw_gma, mp_obj_new_bool, mp_obj_is_true);
CREATE_GETSET_FUNCTIONS(lenc, mp_obj_new_bool, mp_obj_is_true);

// Autofocus
#if CONFIG_CAMERA_AF_SUPPORT
static mp_obj_t camera_af_init(size_t n_args, const mp_obj_t *pos_args, mp_map_t *kw_args) {
    enum { ARG_continuous, ARG_timeout_ms };
    static const mp_arg_t allowed_args[] = {
        { MP_QSTR_continuous, MP_ARG_BOOL | MP_ARG_KW_ONLY, {.u_bool = false} },
        { MP_QSTR_timeout_ms, MP_ARG_INT | MP_ARG_KW_ONLY, {.u_int = 2000} },
    };
    mp_arg_val_t args[MP_ARRAY_SIZE(allowed_args)];
    mp_arg_parse_all(n_args - 1, pos_args + 1, kw_args, MP_ARRAY_SIZE(allowed_args), allowed_args, args);
    if (args[ARG_timeout_ms].u_int <= 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("timeout_ms must be >0"));
    }
    mp_camera_hal_af_init(MP_OBJ_TO_PTR(pos_args[0]), args[ARG_continuous].u_bool, args[ARG_timeout_ms].u_int);
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_KW(camera_af_init_obj, 1, camera_af_init);

static mp_obj_t camera_af_trigger(mp_obj_t self_in) {
    mp_camera_hal_af_trigger(MP_OBJ_TO_PTR(self_in));
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(camera_af_trigger_obj, camera_af_trigger);

static mp_obj_t camera_af_status(mp_obj_t self_in) {
    bool focused, busy;
    mp_camera_hal_af_status(MP_OBJ_TO_PTR(self_in), &focused, &busy);
    mp_obj_t items[2] = { mp_obj_new_bool(focused), mp_obj_new_bool(busy) };
    return mp_obj_new_tuple(2, items);
}
static MP_DEFINE_CONST_FUN_OBJ_1(camera_af_status_obj, camera_af_status);
#endif

//API-Tables
static const mp_rom_map_elem_t camera_camera_locals_table[] = {
    { MP_ROM_QSTR(MP_QSTR_reconfigure), MP_ROM_PTR(&camera_reconfigure_obj) },
    { MP_ROM_QSTR(MP_QSTR_capture), MP_ROM_PTR(&camera_capture_obj) },
    { MP_ROM_QSTR(MP_QSTR_frame_available), MP_ROM_PTR(&camera_frame_available_obj) },
    { MP_ROM_QSTR(MP_QSTR_free_buffer), MP_ROM_PTR(&camera_free_buf_obj) },
    { MP_ROM_QSTR(MP_QSTR_init), MP_ROM_PTR(&camera_init_obj) },
    { MP_ROM_QSTR(MP_QSTR_deinit), MP_ROM_PTR(&mp_camera_deinit_obj) },
    { MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&mp_camera_deinit_obj) },
    { MP_ROM_QSTR(MP_QSTR___enter__), MP_ROM_PTR(&mp_identity_obj) },
    { MP_ROM_QSTR(MP_QSTR___exit__), MP_ROM_PTR(&mp_camera___exit___obj) },
    #if CONFIG_CAMERA_AF_SUPPORT
    { MP_ROM_QSTR(MP_QSTR_af_init), MP_ROM_PTR(&camera_af_init_obj) },
    { MP_ROM_QSTR(MP_QSTR_af_trigger), MP_ROM_PTR(&camera_af_trigger_obj) },
    { MP_ROM_QSTR(MP_QSTR_af_status), MP_ROM_PTR(&camera_af_status_obj) },
    #endif
    { MP_ROM_QSTR(MP_QSTR_get_pixel_format), MP_ROM_PTR(&camera_get_pixel_format_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_grab_mode), MP_ROM_PTR(&camera_get_grab_mode_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_fb_count), MP_ROM_PTR(&camera_get_fb_count_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_pixel_width), MP_ROM_PTR(&camera_get_pixel_width_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_pixel_height), MP_ROM_PTR(&camera_get_pixel_height_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_max_frame_size), MP_ROM_PTR(&camera_get_max_frame_size_obj) },
    { MP_ROM_QSTR(MP_QSTR_get_sensor_name), MP_ROM_PTR(&camera_get_sensor_name_obj) },
    ADD_PROPERTY_TO_TABLE(frame_size),
    ADD_PROPERTY_TO_TABLE(contrast),
    ADD_PROPERTY_TO_TABLE(brightness),
    ADD_PROPERTY_TO_TABLE(saturation),
    ADD_PROPERTY_TO_TABLE(sharpness),
    ADD_PROPERTY_TO_TABLE(denoise),
    ADD_PROPERTY_TO_TABLE(gainceiling),
    ADD_PROPERTY_TO_TABLE(quality),
    ADD_PROPERTY_TO_TABLE(colorbar),
    ADD_PROPERTY_TO_TABLE(whitebal),
    ADD_PROPERTY_TO_TABLE(gain_ctrl),
    ADD_PROPERTY_TO_TABLE(exposure_ctrl),
    ADD_PROPERTY_TO_TABLE(hmirror),
    ADD_PROPERTY_TO_TABLE(vflip),
    ADD_PROPERTY_TO_TABLE(aec2),
    ADD_PROPERTY_TO_TABLE(awb_gain),
    ADD_PROPERTY_TO_TABLE(agc_gain),
    ADD_PROPERTY_TO_TABLE(aec_value),
    ADD_PROPERTY_TO_TABLE(special_effect),
    ADD_PROPERTY_TO_TABLE(wb_mode),
    ADD_PROPERTY_TO_TABLE(ae_level),
    ADD_PROPERTY_TO_TABLE(dcw),
    ADD_PROPERTY_TO_TABLE(bpc),
    ADD_PROPERTY_TO_TABLE(wpc),
    ADD_PROPERTY_TO_TABLE(raw_gma),
    ADD_PROPERTY_TO_TABLE(lenc),
};
static MP_DEFINE_CONST_DICT(camera_camera_locals_dict, camera_camera_locals_table);

//Helper methods
static void mp_camera_hal_print(const mp_print_t *print, mp_obj_t self_in, mp_print_kind_t kind) {
    mp_camera_obj_t *self = MP_OBJ_TO_PTR(self_in);
    if (mp_camera_hal_initialized(self)) {
        mp_printf(print, "Camera with sensor %s", mp_camera_hal_get_sensor_name(self));
    } else {
        mp_printf(print, "Camera unknown");
    }
}

// Buffer in the internal RAM. The heap of MicroPython is in the PSRAM, but the SD card driver writes data
// from there sector by sector, which is very slow.
typedef struct _dma_buffer_obj_t {
    mp_obj_base_t base;
    size_t len;
    void *buf;
} dma_buffer_obj_t;

static mp_obj_t dma_buffer_make_new(const mp_obj_type_t *type, size_t n_args, size_t n_kw, const mp_obj_t *args) {
    mp_arg_check_num(n_args, n_kw, 1, 1, false);
    mp_int_t len = mp_obj_get_int(args[0]);
    if (len <= 0) {
        mp_raise_ValueError(MP_ERROR_TEXT("size must be >0"));
    }
    dma_buffer_obj_t *self = mp_obj_malloc_with_finaliser(dma_buffer_obj_t, type);
    self->len = 0;
    self->buf = mp_camera_hal_dma_alloc(len);
    if (!self->buf) {
        mp_raise_type(&mp_type_MemoryError);
    }
    self->len = len;
    return MP_OBJ_FROM_PTR(self);
}

static mp_int_t dma_buffer_get_buffer(mp_obj_t self_in, mp_buffer_info_t *bufinfo, mp_uint_t flags) {
    (void)flags;
    dma_buffer_obj_t *self = MP_OBJ_TO_PTR(self_in);
    bufinfo->buf = self->buf;
    bufinfo->len = self->len;
    bufinfo->typecode = 'B';
    return 0;
}

static mp_obj_t dma_buffer_del(mp_obj_t self_in) {
    dma_buffer_obj_t *self = MP_OBJ_TO_PTR(self_in);
    mp_camera_hal_dma_free(self->buf);
    self->buf = NULL;
    self->len = 0;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_1(dma_buffer_del_obj, dma_buffer_del);

static const mp_rom_map_elem_t dma_buffer_locals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___del__), MP_ROM_PTR(&dma_buffer_del_obj) },
};
static MP_DEFINE_CONST_DICT(dma_buffer_locals_dict, dma_buffer_locals_table);

static MP_DEFINE_CONST_OBJ_TYPE(
    dma_buffer_type,
    MP_QSTR_DMABuffer,
    MP_TYPE_FLAG_NONE,
    make_new, dma_buffer_make_new,
    buffer, dma_buffer_get_buffer,
    locals_dict, &dma_buffer_locals_dict
);

//API module definition
#define MP_CREATE_CONST_TYPE(type, typename, ...) \
    MP_DEFINE_CONST_OBJ_TYPE(typename##_type, \
    MP_QSTR_##type, \
    MP_TYPE_FLAG_NONE, \
    locals_dict, &typename##_locals_dict, \
    ##__VA_ARGS__ \
    )

static MP_DEFINE_CONST_DICT(mp_camera_frame_size_locals_dict,mp_camera_hal_frame_size_table);
MP_CREATE_CONST_TYPE(FrameSize, mp_camera_frame_size);

static MP_DEFINE_CONST_DICT(mp_camera_pixel_format_locals_dict,mp_camera_hal_pixel_format_table);
MP_CREATE_CONST_TYPE(PixelFormat, mp_camera_pixel_format);

static MP_DEFINE_CONST_DICT(mp_camera_gainceiling_locals_dict,mp_camera_hal_gainceiling_table);
MP_CREATE_CONST_TYPE(GainCeiling, mp_camera_gainceiling);

static MP_DEFINE_CONST_DICT(mp_camera_grab_mode_locals_dict,mp_camera_hal_grab_mode_table);
MP_CREATE_CONST_TYPE(GrabMode, mp_camera_grab_mode);

#ifdef MP_CAMERA_DRIVER_VERSION
    static mp_obj_t mp_camera_driver_version(void) {
        return mp_obj_new_str(MP_CAMERA_DRIVER_VERSION, strlen(MP_CAMERA_DRIVER_VERSION));
    }
    static MP_DEFINE_CONST_FUN_OBJ_0(mp_camera_driver_version_obj, mp_camera_driver_version);
#endif

static const mp_rom_map_elem_t camera_module_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_camera) },
    { MP_ROM_QSTR(MP_QSTR_Camera),    MP_ROM_PTR(&camera_type) },
    { MP_ROM_QSTR(MP_QSTR_PixelFormat), MP_ROM_PTR(&mp_camera_pixel_format_type) },
    { MP_ROM_QSTR(MP_QSTR_FrameSize), MP_ROM_PTR(&mp_camera_frame_size_type) },
    { MP_ROM_QSTR(MP_QSTR_GainCeiling), MP_ROM_PTR(&mp_camera_gainceiling_type) },
    { MP_ROM_QSTR(MP_QSTR_GrabMode), MP_ROM_PTR(&mp_camera_grab_mode_type) },
    { MP_ROM_QSTR(MP_QSTR_DMABuffer), MP_ROM_PTR(&dma_buffer_type) },
    #ifdef MP_CAMERA_DRIVER_VERSION
        { MP_ROM_QSTR(MP_QSTR_Version), MP_ROM_PTR(&mp_camera_driver_version_obj) },
    #endif
};
static MP_DEFINE_CONST_DICT(camera_module_globals, camera_module_globals_table);

MP_DEFINE_CONST_OBJ_TYPE(
    camera_type,
    MP_QSTR_Camera,
    MP_TYPE_FLAG_NONE,
    make_new, mp_camera_make_new,
    print, mp_camera_hal_print,
    attr, camera_obj_property,
    locals_dict, &camera_camera_locals_dict
);

const mp_obj_module_t camera_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&camera_module_globals,
};
MP_REGISTER_MODULE(MP_QSTR_camera, camera_module);