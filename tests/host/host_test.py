# Tests of the API with a simulated driver, see run.sh. The real hardware is covered by ../esp32_test.py
import asyncio
import errno
import sys
import time
import _thread
import camera_mock as mock
import acamera
from camera import Camera, FrameSize, GainCeiling, GrabMode, PixelFormat


EBUSY = 16  # Not available in errno of all ports


def raises(exc, func, *args, **kwargs):
    try:
        func(*args, **kwargs)
    except exc as e:
        return e
    raise AssertionError("%s not raised" % exc.__name__)


def test_reconfigure_all_values():
    cam = Camera()
    for name in dir(FrameSize):
        if not name.startswith("_") and getattr(FrameSize, name) <= cam.max_frame_size:
            cam.reconfigure(frame_size=getattr(FrameSize, name))
            assert cam.frame_size == getattr(FrameSize, name), name
    for name in dir(PixelFormat):
        if not name.startswith("_"):
            cam.reconfigure(pixel_format=getattr(PixelFormat, name))
            assert cam.pixel_format == getattr(PixelFormat, name), name


def test_reconfigure_keeps_settings():
    cam = Camera(pixel_format=PixelFormat.JPEG, jpeg_quality=70)
    cam.vflip = True
    cam.contrast = -2
    cam.reconfigure(frame_size=FrameSize.VGA)
    assert (cam.vflip, cam.contrast, cam.quality) == (True, -2, 70)
    cam.deinit()
    cam.init()
    assert (cam.vflip, cam.contrast, cam.quality) == (False, 0, 70)


def test_reconfigure_invalid_values():
    cam = Camera(frame_size=FrameSize.VGA)
    inits = mock.state()["inits"]
    raises(ValueError, cam.reconfigure, frame_size=FrameSize.QVGA, pixel_format=99)
    raises(ValueError, cam.reconfigure, frame_size=FrameSize.QVGA, grab_mode=99)
    raises(ValueError, cam.reconfigure, frame_size=99)
    raises(TypeError, cam.reconfigure, frame_size="VGA")
    assert cam.frame_size == FrameSize.VGA
    assert mock.state()["inits"] == inits


def test_recover_from_failed_reconfigure():
    cam = Camera(frame_size=FrameSize.VGA)
    cam.vflip = True
    # The camera continues with the previous configuration
    mock.control(0, False, 0)
    raises(OSError, cam.reconfigure, frame_size=FrameSize.UXGA)
    assert cam.frame_size == FrameSize.VGA and cam.vflip
    assert cam.capture()
    # The previous configuration does not work anymore either
    mock.control(0, False, 0, 2)
    raises(OSError, cam.reconfigure, frame_size=FrameSize.UXGA)
    assert raises(OSError, cam.capture).errno == errno.ENOENT
    cam.init()
    assert cam.frame_size == FrameSize.VGA
    assert cam.capture()


def test_frame_size_property():
    # The buffers of raw formats have a fixed size, so the driver has to be restarted
    cam = Camera(frame_size=FrameSize.QQVGA, pixel_format=PixelFormat.RGB565)
    cam.vflip = True
    cam.frame_size = FrameSize.QVGA
    assert mock.state()["frame_size"] == FrameSize.QVGA
    assert cam.vflip and cam.pixel_width == 320 and cam.pixel_height == 240
    # JPEG only needs a restart, if the buffer is too small
    cam.reconfigure(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.VGA)
    inits = mock.state()["inits"]
    cam.frame_size = FrameSize.QVGA
    cam.frame_size = FrameSize.VGA
    assert mock.state()["inits"] == inits
    cam.frame_size = FrameSize.UXGA
    assert mock.state()["inits"] == inits + 1
    assert mock.state()["jpeg_buffer_size"] == 1600 * 1200 // 5
    cam.frame_size = FrameSize.SVGA
    cam.deinit()
    cam.init()
    assert cam.frame_size == FrameSize.SVGA


def test_jpeg_buffer_size():
    Camera(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.R96X96)
    assert mock.state()["jpeg_buffer_size"] == 16 * 1024
    cam = Camera(pixel_format=PixelFormat.JPEG, jpeg_buffer_size=50000)
    inits = mock.state()["inits"]
    cam.frame_size = FrameSize.UXGA
    assert mock.state()["jpeg_buffer_size"] == 50000
    assert mock.state()["inits"] == inits


def test_quality():
    cam = Camera(pixel_format=PixelFormat.JPEG, jpeg_quality=100)
    assert mock.state()["quality"] == 0
    cam.quality = 0
    assert mock.state()["quality"] == 63 and cam.quality == 0
    for value in (-1, 101, 256):
        raises(ValueError, setattr, cam, "quality", value)
        raises(ValueError, Camera, jpeg_quality=value)


def test_constructor_arguments():
    for pins in ([1, 2, 3, 4, 5, 6, 7, 8], (1, 2, 3, 4, 5, 6, 7, 8), bytes(range(1, 9)), bytearray(range(1, 9))):
        Camera(data_pins=pins)
        assert mock.state()["d0"] == 1
    raises(ValueError, Camera, data_pins=[1, 2, 3])
    raises(ValueError, Camera, data_pins=[1, 2, 3, 4, 5, 6, 7, 257])
    raises(TypeError, Camera, data_pins=5)
    raises(ValueError, Camera, vsync_pin=-1)
    raises(ValueError, Camera, reset_pin=300)
    for freq in (0, -1, 41, 40000001):
        raises(ValueError, Camera, xclk_freq=freq)
    raises(ValueError, Camera, frame_size=99)
    raises(ValueError, Camera, pixel_format=-1)
    raises(ValueError, Camera, grab_mode=3)


def test_uninitialized():
    cam = Camera(init=False, pixel_format=PixelFormat.JPEG)
    assert cam.pixel_format == PixelFormat.JPEG
    assert not hasattr(cam, "vflip")
    assert "capture" in dir(cam)
    assert raises(OSError, setattr, cam, "vflip", True).errno == errno.ENOENT
    raises(AttributeError, setattr, cam, "unknown", True)
    assert raises(OSError, cam.capture).errno == errno.ENOENT
    cam.init()
    assert cam.capture()


def test_subclass():
    class Sub(Camera):
        def __init__(self):
            super().__init__(init=False)
            self.name = "sub"

    cam = Sub()
    assert cam.name == "sub"
    cam.init()
    cam.set_vflip(True)
    assert cam.vflip is True and cam.capture()


def test_capture():
    cam = Camera()
    img = cam.capture()
    assert img[0] == 0xFF and bytes(img) == b"\xff\xd8\xff\xd9"
    mock.control(0, True, -1)
    assert cam.capture() is None
    raises(OSError, Camera)
    assert not mock.state()["running"]


def test_capture_in_thread():
    cam = Camera()
    result = []
    mock.control(200, False, -1)
    _thread.start_new_thread(lambda: result.append(bytes(cam.capture())), ())
    time.sleep_ms(50)
    for func in (cam.capture, cam.deinit, cam.reconfigure, Camera):
        assert raises(OSError, func).errno == EBUSY
    time.sleep_ms(300)
    assert len(result) == 1
    cam.deinit()


def test_new_attributes():
    cam = Camera()
    assert cam.supports_jpeg is True
    raises(ValueError, setattr, cam, "supports_jpeg", False)
    assert GainCeiling.X128 == 6 and FrameSize.R2592X1944 == 24


def test_autofocus():
    cam = Camera()
    assert raises(OSError, cam.af_trigger).errno == errno.ENOENT
    cam.af_init(continuous=True)
    cam.af_trigger()
    assert cam.af_status() == (True, False)
    af_inits = mock.state()["af_inits"]
    cam.reconfigure(fb_count=1)
    assert mock.state()["af_inits"] == af_inits + 1


def test_acamera():
    cam = acamera.Camera(frame_size=FrameSize.QQVGA)
    cam.frame_size = FrameSize.QVGA
    cam.vflip = True
    assert cam.pixel_width == 320 and cam.get_vflip() is True
    assert bytes(asyncio.run(cam.acapture())) == b"\xff\xd8\xff\xd9"
    mock.control(0, True, -1)
    assert asyncio.run(cam.acapture(timeout_ms=20)) is None
    mock.control(0, False, -1)
    with acamera.Camera() as cam:
        assert asyncio.run(cam.acapture())
    assert not mock.state()["running"]


failed = 0
for name, func in sorted(globals().items()):
    if name.startswith("test_"):
        mock.control(0, False, -1)
        try:
            func()
            print("ok    ", name)
        except Exception as e:
            failed += 1
            print("FAILED", name)
            sys.print_exception(e)
if failed:
    print(failed, "tests failed")
    sys.exit(1)

# The camera must be released on a soft reset
mock.control(0, False, -1)
Camera()
print("ok     all tests, now checking the soft reset")
mock.soft_reset()
