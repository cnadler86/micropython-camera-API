# Camera API for micropython

[![ESP32 Port](https://github.com/cnadler86/micropython-camera-API/actions/workflows/ESP32.yml/badge.svg)](https://github.com/cnadler86/micropython-camera-API/actions/workflows/ESP32.yml)

This project aims to support various cameras (e.g. OV2640, OV5640) on different MicroPython ports, starting with the ESP32 port. The project implements a general API, has precompiled firmware images and supports a lot of cameras out of the box. Defaults are set to work with the OV2640.

The API is stable, but it might change. Please look into the release section for the latest changes.

I tied to make things as easy as possible. If you find this project useful, please consider donating to support my work. Thanks!
[![Donate](https://img.shields.io/badge/Donate-PayPal-blue.svg)](https://www.paypal.me/cnadler)

If you want to play arround with AI, take a look at the [micropython binding for esp-dl](https://github.com/cnadler86/mp_esp_dl_models).

## Content

- [Precompiled firmware (the easy way)](#precompiled-firmware-the-easy-way)
- [Using the API](#using-the-api)
  - [Importing the camera module](#importing-the-camera-module)
  - [Creating a camera object](#creating-a-camera-object)
  - [Initializing the camera](#initializing-the-camera)
  - [Capture image](#capture-image)
  - [Record video](#record-video)
  - [Camera reconfiguration](#camera-reconfiguration)
  - [Freeing the buffer](#freeing-the-buffer)
  - [Is a frame available](#is-frame-available)
  - [Additional methods and examples](#additional-methods-and-examples)
  - [Autofocus](#autofocus)
  - [I2C Integration](#i2c-integration)
  - [Additional information](#additional-information)
- [Build your custom firmware](#build-your-custom-firmware)
  - [Setting up the build environment (DIY method)](#setting-up-the-build-environment-diy-method)
  - [Add camera configurations to your board (optional, but recommended)](#add-camera-configurations-to-your-board-optional-but-recommended)
  - [Build the API](#build-the-api)
- [Notes](#notes)
- [Benchmark](#benchmark)
- [Troubleshooting](#troubleshooting)
- [Donate](#donate)

## Precompiled firmware (the easy way)

If you are not familiar with building custom firmware, visit the [releases](https://github.com/cnadler86/micropython-camera-API/releases) page to download firmware that suits your board. **There are over 20 precompiled board images with the latest micropython!**
To flash the firmware, you can use for example [https://esp.huhn.me/](https://esp.huhn.me/).

These firmware binaries also include the [mp_jpeg modul](https://github.com/cnadler86/mp_jpeg) to encode/decode JPEGs.
Pushing a version tag matching `v*` starts the firmware build matrix and publishes all board binaries as a GitHub release after the builds succeed. Existing tags can be published by manually running the `ESP32` workflow with the tag in its `release_tag` input.

## Using the API

### Importing the camera module

There general way of using the api is as follow:

```python
from camera import Camera, GrabMode, PixelFormat, FrameSize, GainCeiling
```

There is also a camera class with asyncio support! To use it, you need to import from the acamera package:

```python
from acamera import Camera, GrabMode, PixelFormat, FrameSize, GainCeiling
```

### Creating a camera object

Camera construction using defaults. This is the case if you are using a **non-generic** precompiled firmware or if you specified the camera model or pins in mpconfigboard.h during your build. Then you can just call the construction without any keyword arguments.

```python
cam = Camera()
```

or with relevant keyword arguments:

```python
cam = Camera(pixel_format=PixelFormat.JPEG,
    frame_size=FrameSize.QVGA,
    jpeg_quality=90,
    fb_count=2,
    grab_mode=GrabMode.WHEN_EMPTY)
```

When using a **generic** precompiled firmware, the camera constructor requires specific keyword arguments (namely the camera pins to be used).
These pins are just examples and if used as-is, a error will occur. Adapt them to your board!

```python
cam = Camera(
    data_pins=[1,2,3,4,5,6,7,8],
    vsync_pin=9,
    href_pin=10,
    sda_pin=11,
    scl_pin=12,
    pclk_pin=13,
    xclk_pin=14,
    xclk_freq=20000000,
    powerdown_pin=-1,
    reset_pin=-1,
)
```

**Keyword arguments for construction:**

- data_pins: Sequence with the 8 data pins (D0-D7)
- pclk_pin: Pixel clock pin
- vsync_pin: VSYNC pin
- href_pin: HREF pin
- sda_pin: SDA pin
- scl_pin: SCL pin
- xclk_pin: XCLK pin ( set to -1, if you have an external clock source)
- xclk_freq: XCLK frequency in Hz (consult the camera sensor specification)
- powerdown_pin: Powerdown pin (set to -1 if not used)
- reset_pin: Reset pin (set to -1 if not used)
- pixel_format: Pixel format as PixelFormat
- frame_size: Frame size as FrameSize
- jpeg_quality: JPEG quality
- fb_count: Frame buffer count
- grab_mode: Grab mode as GrabMode
- init: Initialize camera at construction time (default: True)
- jpeg_buffer_size: Size of a JPEG frame buffer in bytes. The default (0) selects it automatically: width * height / 5, but at least 16 kB. Increase it, if you get `FB-OVF` messages or no image with a high JPEG quality.

There is only one camera, so creating a new camera object stops the previous one. The camera is also stopped on a soft reset.

**Default values:**

The following keyword arguments have default values:

- xclk_freq: 20MHz    // Default for OV2640 (normally either 10 MHz or 20 MHz). Plase adapt it to your camera sensor.
- frame_size: QQVGA
- pixel_format: RGB565
- jpeg_quality: 85    // Quality of JPEG output in percent. Higher means higher quality.
- powerdown_pin and reset_pin: -1 ( = not used/available/needed)
- fb_count:
  - 2 for ESP32S3 boards
  - 1 for all other
- grab_mode:
  - LATEST for ESP32S3 boards
  - WHEN_EMPTY for all other

### Initializing the camera

The camera initializes when constructing the camera object per default. If you set init=False during construction, you need to call the init method manually:

```python
cam.init()
```

Note that most of the camera settings can only be set or acquired after initialization. Calling `deinit` and `init` restores the default settings of the sensor.

### Capture image

The general way of capturing an image is calling the `capture` method:

```python
img = cam.capture()
```

Each time you call the method, you will receive a new frame as memoryview or `None`, if there is no frame within 4 seconds.
The memoryview points to the frame buffer of the driver. Do not use it anymore after the next capture, `free_buffer`, `reconfigure` or `deinit`. Make a copy with `bytes(img)`, if you need it longer.
Other threads keep running while `capture` waits for a frame. Stopping or reconfiguring the camera from another thread meanwhile raises an `OSError` (EBUSY).
You can convert it to bytes and free the memoryview buffer, so a new frame can be pushed to it. This will reduce the image latency but need more RAM. (see [freeing the buffer](#freeing-the-buffer))

The probably better way of capturing an image would be in an asyncio-loop:

```python
img = await cam.acapture() #To access this method, you need to import from acamera
```

It returns `None`, if there is no frame within `timeout_ms` (default: 4000).
Please consult the [asyncio documentation](https://docs.micropython.org/en/latest/library/asyncio.html), if you have questions on this.

### Record video

The `mp4` module records the JPEG frames of the camera to an MP4 file:

```python
import mp4
from camera import Camera, FrameSize, PixelFormat

cam = Camera(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.VGA)
frames = mp4.record(cam, "/sd/video.mp4", duration_ms=10000)
```

- duration_ms: Length of the recording (default: record until Ctrl-C)
- fps: Limit the frame rate, e.g. to save space (default: as fast as the camera and the storage allow)

With asyncio, other tasks run between the frames. Without `duration_ms` it records until the task is cancelled:

```python
task = asyncio.create_task(cam.arecord("/sd/video.mp4")) # To access this method, you need to import from acamera
...
task.cancel()
```

If you need more control, e.g. to stop with a button, write the frames on your own:

```python
with mp4.MP4Writer("/sd/video.mp4", cam.pixel_width, cam.pixel_height) as video:
    while button.value(): # Until the button is pressed
        video.write(cam.capture())
```

Please note:

- The video is Motion JPEG without audio, because most ESP32 chips have no hardware to encode H.264. VLC and ffmpeg can play it, but QuickTime and web browsers usually cannot. Convert it for them on your computer, which also makes it much smaller: `ffmpeg -i video.mp4 -c:v libx264 -pix_fmt yuv420p converted.mp4`
- Do not change the frame size or pixel format during a recording.
- Every frame is stored with its real capture time, so the video has the correct speed even if the storage is too slow for all frames. Use an SD card for anything longer than a few seconds.
- The SD card must be formatted as FAT32. Cards with more than 32 GB usually come with exFAT, which MicroPython does not support.
- The index of the video is written at the end. If the power fails before that, the video cannot be played, but the frames can be recovered except for about the last 5 seconds: `ffmpeg -f mjpeg -framerate 25 -i video.mp4 -c copy recovered.mp4`
- A video cannot be larger than 4 GB.
- During a recording, 16 kB of the internal RAM are used as buffer for the SD card. If they are not available (or with a firmware older than this module), it still works, but the SD card is much slower.
- For frame sizes from HD, use the SD card with a clock of 40 MHz, e.g. `SDCard(..., freq=40000000)`. A lower `jpeg_quality` also helps, if the card is too slow.

Frame rates measured with an ESP32-S3, an OV5640 (xclk_freq = 20MHz, fb_count = 2, jpeg_quality = 85%) and an SD card in 1-bit mode at 40 MHz:

| Frame Size | Camera | Recording in good light | Recording in low light |
|------------|--------|-------------------------|------------------------|
| VGA        | 29.6   | 29.2                    | 28.7                   |
| SVGA       | 29.6   | 29.2                    | 29.2                   |
| HD         | 30.5   | 30.4                    | 29.9                   |
| UXGA       | 15.0   | 14.7                    | 12.6                   |
| FHD        | 19.8   | 19.5                    | 11.5                   |

Images with a lot of noise are up to three times larger, so the SD card can be too slow for UXGA and FHD in low light.

The OV5640 gets warm while it is running. In low light, this adds noise and a yellow tint to UXGA within about 30 seconds (the larger frame sizes probably behave the same). HD stays stable. Use a heat sink or call `cam.deinit()` between the recordings, if you need the larger frame sizes in low light.

For JPEG with the OV5640 on an ESP32-S3, this module changes the clock of the sensor, because the frame rate is much lower with the settings of the esp32-camera driver (e.g. 4.5 FPS for UXGA). Define `MICROPY_CAMERA_OV5640_SYSCLK_BINNING` in your mpconfigboard.h to change it for the frame sizes up to HD: 84 gives about 40 FPS, but the colors are wrong (e.g. a red tint in dark areas). With `MICROPY_CAMERA_OV5640_SYSCLK` = 0, the settings of the driver are used.

### Camera reconfiguration

```python
cam.reconfigure(pixel_format=PixelFormat.JPEG,frame_size=FrameSize.QVGA,grab_mode=GrabMode.LATEST, fb_count=2)
```

Keyword arguments for reconfigure

- frame_size: Frame size as FrameSize (optional)
- pixel_format: Pixel format as PixelFormat(optional)
- grab_mode: Grab mode as GrabMode (optional)
- fb_count: Frame buffer count (optional)

Values that you don't specify and the sensor settings you have changed (e.g. `vflip` or `brightness`) are kept. If the reconfiguration fails (e.g. because the sensor does not support the pixel format), an `OSError` is raised and the camera continues with the previous configuration.

If you only want to change the frame size, you can also use `cam.frame_size = FrameSize.VGA`. The camera restarts automatically, if the frame buffer needs another size.

### Freeing the buffer

This is optional, but can reduce the latency of capturing an image in some cases (especially with fb_count = 1)..

```python
Img = bytes(cam.capture())  #Create a new bytes object from the memoryview (because we want to free it afterwards)
cam.free_buffer() # This will free the captured image or in other words "deleting"" the memoryview 
```

### Is frame available

```python
Img = bytes(cam.capture())
cam.free_buffer()
while not cam.frame_available():
  <do some other stuff>
print('The frame is available now. You can grab the image by the capture method =)')
```

This gives you the possibility of creating an asynchronous application without using asyncio.

### Additional methods and examples

Here are just a few examples:

```python
cam.quality = 90  # The quality goes from 0% to 100%, meaning 100% is the highest but has probably no compression
print("cam.brightness =", cam.brightness)
cam.vflip = True # Enable vertical flip
print(cam.sensor_name, cam.max_frame_size, cam.supports_jpeg) # Information about the sensor
```

See autocompletions in Thonny in order to see the list of methods.
If you want more insights in the methods and what they actually do, you can find a very good documentation [in circuitpython](https://docs.circuitpython.org/en/latest/shared-bindings/espcamera/index.html).
Note: "get_" and "set_" prefixed methods are deprecated and will be removed in a future release.

Take also a look in the examples folder.

To get the version of the camera driver used:

```python
import camera
vers = camera.Version()
```

### Autofocus

The OV5640 modules with autofocus are supported, if the firmware was built with `CONFIG_CAMERA_AF_SUPPORT=y` (see [customize additional camera settings](#customize-additional-camera-settings)). It is not part of the precompiled firmware images.

```python
cam.af_init()     # Loads the autofocus firmware into the sensor. Use continuous=True to focus all the time
cam.af_trigger()  # Focus once
focused, busy = cam.af_status()
```

### I2C Integration

The camera uses I2C (SCCB protocol) to communicate with the camera sensor. You can share this I2C bus with other devices by passing an external I2C object (SoftI2C not supported) to the camera:

#### Sharing I2C with Camera

```python
import machine

# Create your own I2C object first
i2c = machine.I2C(0, scl=22, sda=21, freq=400000)

# Pass it to the camera (no need for sda_pin/scl_pin)
cam = camera.Camera(i2c=i2c, data_pins=..., pclk_pin=..., ...)

# The same I2C object can be used for other devices on the same bus!
devices = i2c.scan()
print(f"I2C devices found: {devices}")

# You can communicate with other I2C devices while camera is running
i2c.writeto(0x42, b'\x00\x01')  # Write to another device

# Camera sensor communication works too
cam.saturation = 1  # Uses the shared I2C bus
```

#### Alternative: Camera Creates Its Own I2C (Default)

```python
# Camera creates and manages its own I2C internally
cam = camera.Camera(sda_pin=21, scl_pin=22, ...)

# In this mode, you cannot share I2C with other devices
# Use the first method if you need to share I2C
```

Please note:

- In this mode the camera uses the I2C port 1. Do not create `machine.I2C(1)` meanwhile, use port 0 for other devices.
- When sharing the bus, do not create the same `machine.I2C` object again while the camera is running. Call `cam.deinit()` first, otherwise MicroPython reboots the board.
- Sharing the bus requires that MicroPython and the camera driver use the same I2C driver of the ESP-IDF. This is the case for MicroPython v1.29.0 with ESP-IDF v5.5.2 or newer.

### Additional information

The firmware images support the following cameras out of the box, but is therefore big: OV7670, OV7725, OV2640, OV3640, OV3660, OV5640, NT99141, GC2145, GC032A, GC0308, BF3005, BF20A6, SC030IOT, HM1055, HM0360, MEGA_CCM

## Build your custom firmware

### Setting up the build environment (DIY method)

To build the project, follow these instructions:

- [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32/get-started/index.html): MicroPython v1.29.0 supports ESP-IDF v5.3 and selected v5.4/v5.5 releases; v5.5.4 is the newest supported release.
- Clone the MicroPython repo and this repo in a folder, e.g. "MyESPCam". MicroPython v1.29.0 is the latest release supported by this project.
- The ESP32-Camera driver is included as a submodule and pinned to upstream v2.2.0. Its JPEG dependency is resolved by the component manager; no additional driver entry in the MicroPython manifest is needed.

### Add camera configurations to your board (optional, but recommended)

#### Supported camera models

This project supports various boards with camera interface out of the box. You typically only need to add a single line to your board config file ("mpconfigboard.h).
Example:

```c
#define MICROPY_CAMERA_MODEL_WROVER_KIT       1

```

Below is a list of supported `MICROPY_CAMERA_MODEL_xxx` definitions:

- MICROPY_CAMERA_MODEL_WROVER_KIT - [ESP32-WROVER-KIT](https://www.espressif.com/en/products/devkits/esp32-wrover-kit/overview)
- MICROPY_CAMERA_MODEL_ESP_EYE - [ESP-EYE](https://www.espressif.com/en/products/devkits/esp-eye/overview)
- MICROPY_CAMERA_MODEL_M5STACK_PSRAM - [M5Stack PSRAM](https://shop.m5stack.com/collections/m5-cameras)
- MICROPY_CAMERA_MODEL_M5STACK_UNITCAM - [M5Stack UnitCam](https://shop.m5stack.com/collections/m5-cameras)
- MICROPY_CAMERA_MODEL_M5STACK_V2_PSRAM - [M5Stack V2 PSRAM](https://shop.m5stack.com/collections/m5-cameras)
- MICROPY_CAMERA_MODEL_M5STACK_WIDE - [M5Stack Wide](https://shop.m5stack.com/collections/m5-cameras)
- MICROPY_CAMERA_MODEL_M5STACK_ESP32CAM - [M5Stack ESP32CAM](https://shop.m5stack.com/collections/m5-cameras)
- MICROPY_CAMERA_MODEL_M5STACK_CAMS3_UNIT - [M5Stack CAMS3 Unit](https://shop.m5stack.com/collections/m5-cameras)
- MICROPY_CAMERA_MODEL_M5STACK_ATOM_S3R - [M5Stack Atom S3R](https://docs.m5stack.com/en/core/AtomS3R-M12)
- MICROPY_CAMERA_MODEL_AI_THINKER - [AI-Thinker ESP32-CAM]
- MICROPY_CAMERA_MODEL_XIAO_ESP32S3 - [XIAO ESP32S3](https://www.seeedstudio.com/xiao-series-page)
- MICROPY_CAMERA_MODEL_ESP32_MP_CAMERA_BOARD - [ESP32 MP Camera Board]
- MICROPY_CAMERA_MODEL_ESP32S3_CAM_LCD - [ESP32-S3 CAM LCD]
- MICROPY_CAMERA_MODEL_ESP32S3_EYE - [ESP32-S3 EYE](https://www.espressif.com/en/products/devkits/esp32-s3-eye/overview)
- MICROPY_CAMERA_MODEL_FREENOVE_ESP32S3_CAM - [Freenove ESP32-S3 CAM](https://store.freenove.com/products/fnk0085)
- MICROPY_CAMERA_MODEL_DFRobot_ESP32S3 - [DFRobot ESP32-S3](https://www.dfrobot.com/)
- MICROPY_CAMERA_MODEL_TTGO_T_JOURNAL - [TTGO T-Journal](https://www.lilygo.cc/products/)
- MICROPY_CAMERA_MODEL_TTGO_T_CAMERA_PLUS - [TTGO T-Camera Plus](https://www.lilygo.cc/products/)
- MICROPY_CAMERA_MODEL_NEW_ESPS3_RE1_0 - [New ESP32-S3 RE:1.0]
- MICROPY_CAMERA_MODEL_XENOIONEX - [Xenoionex]

#### For unsupported camera models

If your board is not yet supported, add the following lines to your board config-file "mpconfigboard.h" with the respective pins and camera parameters. Otherwise, you will need to pass all parameters during construction.
Example for Xiao sense:

```c
#define MICROPY_CAMERA_PIN_D0       (15)
#define MICROPY_CAMERA_PIN_D1       (17)
#define MICROPY_CAMERA_PIN_D2       (18)
#define MICROPY_CAMERA_PIN_D3       (16)
#define MICROPY_CAMERA_PIN_D4       (14)
#define MICROPY_CAMERA_PIN_D5       (12)
#define MICROPY_CAMERA_PIN_D6       (11)
#define MICROPY_CAMERA_PIN_D7       (48)
#define MICROPY_CAMERA_PIN_PCLK     (13)
#define MICROPY_CAMERA_PIN_VSYNC    (38)
#define MICROPY_CAMERA_PIN_HREF     (47)
#define MICROPY_CAMERA_PIN_XCLK     (10)
#define MICROPY_CAMERA_PIN_PWDN     (-1)
#define MICROPY_CAMERA_PIN_RESET    (-1)
#define MICROPY_CAMERA_PIN_SIOD     (40)        // SDA
#define MICROPY_CAMERA_PIN_SIOC     (39)        // SCL
#define MICROPY_CAMERA_XCLK_FREQ    (20000000)  // Frequencies are normally either 10 MHz or 20 MHz
#define MICROPY_CAMERA_FB_COUNT     (2)         // The value is between 1 (slow) and 2 (fast, but more load on CPU and more ram usage)
#define MICROPY_CAMERA_JPEG_QUALITY (85)        // Quality of JPEG output in percent. Higher means higher quality.
#define MICROPY_CAMERA_GRAB_MODE    (1)         // 0=WHEN_EMPTY (might have old data, but less resources), 1=LATEST (best, but more resources)

```

#### Customize additional camera settings

If you want to customize additional camera setting or reduce the firmware size by removing support for unused camera sensors, then take a look at the kconfig file of the esp32-camera driver and specify these on the sdkconfig file of your board. You can also write them to a separate file and pass it to the build script:

```bash
echo "CONFIG_CAMERA_AF_SUPPORT=y" > camera.conf && ./build.sh path/to/micropython -k camera.conf
```

#### (Optional) Add the mp_jpeg module

If you also want to include the [mp_jpeg module](https://github.com/cnadler86/mp_jpeg) in your build, clone the mp_jpeg repo at the same level and folder as the mp_camera_api repo and meet the requirements from the mp_jpeg repo.

### Build the API

To build the project, just use the build script with the path to your micropython folder:

```bash
./build.sh path/to/micropython -i path/to/esp-idf-v5.5.4 -b ESP32_GENERIC_S3 -v SPIRAM_OCT
```

Use `./build.sh -h` to see all available options.
If you experience problems, visit [MicroPython external C modules](https://docs.micropython.org/en/latest/develop/cmodules.html).

### Test the API without hardware

The API can be tested on Linux with the unix port of MicroPython and a simulated camera driver:

```bash
tests/host/run.sh path/to/micropython
```

If you have a board with a camera, run `tests/esp32_test.py` on it.

## Notes

- For ESP32, do not use sizes above QVGA when not JPEG. The performance of the ESP32-S series has significantly improved, but JPEG mode always gives better frame rates.
- If you get no image with big frame sizes and a non-JPEG format, reduce the clock to `xclk_freq=10000000`. An OV2640 on an ESP32-S3 needs this for RGB565 with XGA, HD and UXGA.
- `FrameSize.R320X320` does not work with the OV2640 (limitation of the esp32-camera driver v2.2.0).
- The OV5640 pinout is compatible with boards designed for the OV2640 but the voltage supply is too high for the internal 1.5V regulator, so the camera overheats unless a heat sink is applied. For recording purposes the OV5640 should only be used with an ESP32S3 board. Frame sizes above FHD framesize should only be used for still images due to memory limitations.
- If your target board is a ESP32, I recommend using IDF >= 5.2, since older versions may lead to IRAM overflow during build. Alternatively you can modify your sdkconfig-file (see [issue #1](https://github.com/cnadler86/micropython-camera-API/issues/1)).
- The driver requires PSRAM to be installed and activated.
- Most of the precompiled firmware images are untested, but the only difference between them are the target architecture and pin definitions, so they should work out of the box. If not, please raise an issue.
- Every sensor has its own ranges and settings, please consult the respective specifications.

## Benchmark

I didn't use a calibrated oscilloscope, but here is a FPS benchmark with my ESP32S3 (xclk_freq = 20MHz, GrabMode=LATEST, fb_count = 1, jpeg_quality=85%) and OV2640.
Using fb_count=2 theoretically can double the FPS (see JPEG with fb_count=2). This might also apply for other PixelFormats.

| Frame Size | GRAYSCALE | RGB565 | YUV422 | JPEG   | JPEG (fb=2) |
|------------|-----------|--------|--------|--------|-------------|
| R96X96     | 12.5      | 12.5   | 12.5   | No img | No img      |
| QQVGA      | 12.5      | 12.5   | 12.5   | 25     | 50          |
| QCIF       | 11        | 11     | 11.5   | 25     | 50          |
| HQVGA      | 12.5      | 12.5   | 12.5   | 25     | 50          |
| R240X240   | 12.5      | 12.5   | 11.5   | 25     | 50          |
| QVGA       | 12        | 11     | 12     | 25     | 50          |
| CIF        | 12.5      | No img | No img | 6.3    | 12.5        |
| HVGA       | 3         | 3      | 2.5    | 12.5   | 25          |
| VGA        | 3         | 3      | 3      | 12.5   | 25          |
| SVGA       | 3         | 3      | 3      | 12.5   | 25          |
| XGA        | No img    | No img | No img | 6.3    | 12.5        |
| HD         | No img    | No img | No img | 6.3    | 12.5        |
| SXGA       | 2         | 2      | 2      | 6.3    | 12.5        |
| UXGA       | No img    | No img | No img | 6.3    | 12.5        |

## Troubleshooting

You can find information on the following sites:

- [ESP-FAQ](https://docs.espressif.com/projects/esp-faq/en/latest/application-solution/camera-application.html)
- [ChatGPT](https://chatgpt.com/)
- [Issues in here](https://github.com/cnadler86/micropython-camera-API/issues?q=is%3Aissue)

## Donate

If you enjoy this work and would like to share your enjoyment, please feel free to [donate](https://github.com/sponsors/cnadler86?frequency=one-time) and contribute to the project. Thanks! :blush:
