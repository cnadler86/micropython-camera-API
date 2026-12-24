# Builds the camera module with a simulated driver for the unix port of MicroPython.
# run.sh links src, esp32-camera and host into the directory of this module.
SRC_USERMOD_C += $(USERMOD_DIR)/src/modcamera.c
SRC_USERMOD_C += $(USERMOD_DIR)/src/modcamera_api.c
SRC_USERMOD_C += $(USERMOD_DIR)/host/mock_driver.c
SRC_USERMOD_LIB_C += $(USERMOD_DIR)/esp32-camera/driver/sensor.c

CFLAGS_USERMOD += -I$(USERMOD_DIR)/src -I$(USERMOD_DIR)/host/stubs
CFLAGS_USERMOD += -I$(USERMOD_DIR)/esp32-camera/driver/include
CFLAGS_USERMOD += -include $(USERMOD_DIR)/host/stubs/sdkconfig.h
CFLAGS_USERMOD += -DMICROPY_HW_ESP_NEW_I2C_DRIVER=1 -DMICROPY_CAMERA_MODEL_ESP32S3_EYE=1
