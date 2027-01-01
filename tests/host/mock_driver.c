// Simulated esp32-camera driver with an OV5640, controlled by the Python module "camera_mock".
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "py/gc.h"
#include "py/objstr.h"
#include "py/runtime.h"
#include "esp_camera.h"
#include "esp_camera_af.h"
#include "esp_err.h"

const mp_obj_type_t machine_i2c_type;

static struct {
    bool running;
    camera_config_t config;
    sensor_t sensor;
    camera_fb_t fb;
    int pll_multiplier;
    uint8_t regs[0x10000];
    int inits, deinits, restarts_until_failure, failures, delay_ms, af_inits;
    bool no_frame;
} mock = { .restarts_until_failure = -1 };

void check_esp_err(esp_err_t code) {
    if (code != ESP_OK) {
        mp_raise_OSError(code);
    }
}

#define SETTER(name, field) \
    static int mock_set_##name(sensor_t *sensor, int value) { \
        if (value > 100) { return -1; } \
        sensor->status.field = value; \
        return 0; \
    }
SETTER(contrast, contrast)
SETTER(brightness, brightness)
SETTER(exposure_ctrl, aec)
SETTER(aec_value, aec_value)
SETTER(vflip, vflip)

static int mock_set_pll(sensor_t *sensor, int bypass, int mul, int sys, int root, int pre, int seld5, int pclken, int pclk) {
    mock.pll_multiplier = mul;
    return 0;
}

static int mock_set_reg(sensor_t *sensor, int reg, int mask, int value) {
    mock.regs[reg] = (mock.regs[reg] & ~mask) | (value & mask);
    return 0;
}

static int mock_get_reg(sensor_t *sensor, int reg, int mask) {
    return (mask > 0xFF ? mock.regs[reg] << 8 | mock.regs[reg + 1] : mock.regs[reg]) & mask;
}

static void mock_set_timing(sensor_t *sensor) {
    const resolution_info_t *size = &resolution[sensor->status.framesize];
    sensor->status.binning = size->width <= 1280;
    const int line = sensor->status.binning ? 2060 : 2844;
    const int lines = sensor->status.binning ? 984 : 1968;
    mock.pll_multiplier = 200;
    mock.regs[0x380C] = line >> 8;
    mock.regs[0x380D] = line & 0xFF;
    mock.regs[0x380E] = lines >> 8;
    mock.regs[0x380F] = lines & 0xFF;
}

static int mock_set_framesize(sensor_t *sensor, framesize_t framesize) {
    sensor->status.framesize = framesize;
    mock_set_timing(sensor);
    return 0;
}

static int mock_set_quality(sensor_t *sensor, int quality) {
    sensor->status.quality = quality;
    return 0;
}

esp_err_t esp_camera_init(const camera_config_t *config) {
    if (mock.running) {
        return ESP_ERR_INVALID_STATE;
    }
    mock.inits++;
    if (mock.restarts_until_failure > 0) {
        mock.restarts_until_failure--;
    } else if (mock.restarts_until_failure == 0) {
        if (--mock.failures <= 0) {
            mock.restarts_until_failure = -1;
        }
        return ESP_ERR_NO_MEM;
    }
    mock.running = true;
    memset(mock.regs, 0, sizeof(mock.regs));
    mock.regs[0x460B] = 0x37;
    mock.config = *config;
    memset(&mock.sensor, 0, sizeof(mock.sensor));
    mock.sensor.id.PID = OV5640_PID;
    mock.sensor.status.framesize = MIN(config->frame_size, FRAMESIZE_QSXGA);
    mock_set_timing(&mock.sensor);
    mock.sensor.status.quality = config->jpeg_quality;
    mock.sensor.status.aec = 1;
    mock.sensor.status.aec_value = 42;
    mock.sensor.set_framesize = mock_set_framesize;
    mock.sensor.set_quality = mock_set_quality;
    mock.sensor.set_pll = mock_set_pll;
    mock.sensor.set_reg = mock_set_reg;
    mock.sensor.get_reg = mock_get_reg;
    mock.sensor.set_contrast = mock_set_contrast;
    mock.sensor.set_brightness = mock_set_brightness;
    mock.sensor.set_exposure_ctrl = mock_set_exposure_ctrl;
    mock.sensor.set_aec_value = mock_set_aec_value;
    mock.sensor.set_vflip = mock_set_vflip;
    return ESP_OK;
}

esp_err_t esp_camera_deinit(void) {
    mock.deinits++;
    if (!mock.running) {
        return ESP_ERR_INVALID_STATE;
    }
    mock.running = false;
    return ESP_OK;
}

camera_fb_t *esp_camera_fb_get(void) {
    static uint8_t data[4] = { 0xff, 0xd8, 0xff, 0xd9 };
    usleep(mock.delay_ms * 1000);
    if (mock.no_frame || !mock.running) {
        return NULL;
    }
    mock.fb.buf = data;
    mock.fb.len = sizeof(data);
    return &mock.fb;
}

void esp_camera_fb_return(camera_fb_t *fb) {
}

void esp_camera_return_all(void) {
}

bool esp_camera_available_frames(void) {
    return mock.running && !mock.no_frame;
}

sensor_t *esp_camera_sensor_get(void) {
    return mock.running ? &mock.sensor : NULL;
}

esp_err_t esp_camera_af_init(sensor_t *sensor, const esp_camera_af_config_t *config) {
    mock.af_inits++;
    return ESP_OK;
}

esp_err_t esp_camera_af_trigger(sensor_t *sensor) {
    return ESP_OK;
}

esp_err_t esp_camera_af_get_status(sensor_t *sensor, esp_camera_af_status_t *status) {
    *status = (esp_camera_af_status_t) { .raw = 0x10, .focused = true, .busy = false };
    return ESP_OK;
}

// Python module to inspect and control the simulation
static mp_obj_t mock_state(void) {
    mp_obj_t dict = mp_obj_new_dict(0);
    #define STORE(name, value) mp_obj_dict_store(dict, MP_OBJ_NEW_QSTR(MP_QSTR_##name), mp_obj_new_int(value))
    STORE(running, mock.running);
    STORE(inits, mock.inits);
    STORE(deinits, mock.deinits);
    STORE(af_inits, mock.af_inits);
    STORE(frame_size, mock.config.frame_size);
    STORE(pixel_format, mock.config.pixel_format);
    STORE(quality, mock.sensor.status.quality);
    STORE(jpeg_buffer_size, mock.config.jpeg_buffer_size);
    STORE(d0, mock.config.pin_d0);
    STORE(pll_multiplier, mock.pll_multiplier);
    return dict;
}
static MP_DEFINE_CONST_FUN_OBJ_0(mock_state_obj, mock_state);

// control(delay_ms, no_frame, restarts_until_failure, failures=1)
static mp_obj_t mock_control(size_t n_args, const mp_obj_t *args) {
    mock.delay_ms = mp_obj_get_int(args[0]);
    mock.no_frame = mp_obj_is_true(args[1]);
    mock.restarts_until_failure = mp_obj_get_int(args[2]);
    mock.failures = n_args > 3 ? mp_obj_get_int(args[3]) : 1;
    return mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(mock_control_obj, 3, 4, mock_control);

// reg(address) returns the 16 bit value of two registers of the sensor
static mp_obj_t mock_reg(mp_obj_t reg) {
    return mp_obj_new_int(mock_get_reg(NULL, mp_obj_get_int(reg), 0xFFFF));
}
static MP_DEFINE_CONST_FUN_OBJ_1(mock_reg_obj, mock_reg);

// Does the same as the esp32 port on a soft reset. The heap is not usable afterwards, so it exits.
static mp_obj_t mock_soft_reset(void) {
    gc_sweep_all();
    exit(mock.running ? 1 : 0);
}
static MP_DEFINE_CONST_FUN_OBJ_0(mock_soft_reset_obj, mock_soft_reset);

static const mp_rom_map_elem_t mock_globals_table[] = {
    { MP_ROM_QSTR(MP_QSTR___name__), MP_ROM_QSTR(MP_QSTR_camera_mock) },
    { MP_ROM_QSTR(MP_QSTR_state), MP_ROM_PTR(&mock_state_obj) },
    { MP_ROM_QSTR(MP_QSTR_control), MP_ROM_PTR(&mock_control_obj) },
    { MP_ROM_QSTR(MP_QSTR_reg), MP_ROM_PTR(&mock_reg_obj) },
    { MP_ROM_QSTR(MP_QSTR_soft_reset), MP_ROM_PTR(&mock_soft_reset_obj) },
};
static MP_DEFINE_CONST_DICT(mock_globals, mock_globals_table);

const mp_obj_module_t camera_mock_module = {
    .base = { &mp_type_module },
    .globals = (mp_obj_dict_t *)&mock_globals,
};
MP_REGISTER_MODULE(MP_QSTR_camera_mock, camera_mock_module);
