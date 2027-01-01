# Tests of the API with a simulated driver, see run.sh. The real hardware is covered by ../esp32_test.py
import asyncio
import errno
import io
import os
import struct
import sys
import time
import _thread
import camera_mock as mock
import acamera
import mp4
from camera import Camera, DMABuffer, FrameSize, GainCeiling, GrabMode, PixelFormat


EBUSY = 16  # Not available in errno of all ports
ENOSPC = 28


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
    cam.frame_size = FrameSize.HD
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


def test_ov5640_clock():
    def clock():
        return mock.state()["pll_multiplier"], mock.reg(0x460B) >> 8

    cam = Camera(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.VGA)
    assert clock() == (60, 0x35)
    cam.frame_size = FrameSize.QVGA  # Without a restart
    assert clock() == (60, 0x35)
    cam.frame_size = FrameSize.UXGA  # With a restart
    assert clock() == (84, 0x35)
    cam.reconfigure(pixel_format=PixelFormat.RGB565, frame_size=FrameSize.QVGA)
    assert clock() == (200, 0x37)
    # The real clock is 160 MHz divided by an integer. The PLL must stay in its valid range
    for xclk, real in ((10, 10), (16, 16), (22, 160 / 7), (24, 160 / 6), (26, 160 / 6)):
        for size, sysclk in ((FrameSize.HD, 60), (FrameSize.UXGA, 84)):
            Camera(pixel_format=PixelFormat.JPEG, xclk_freq=xclk, frame_size=size)
            pll = real / 2 * clock()[0]
            assert 500 <= pll <= 10 * sysclk + 0.1, (xclk, pll)
        assert mock.reg(0x4005) >> 8 == 0x1A and mock.reg(0x302C) >> 8 == 0x02
    # The exposure can use the whole frame, in steps of 1/100 s (295 lines)
    cam = Camera(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.UXGA)
    assert mock.reg(0x3A02) == mock.reg(0x3A14) == 1964
    assert mock.reg(0x3A08) == 295 and mock.reg(0x3A0E) >> 8 == 6
    assert mock.reg(0x3A0A) == 246 and mock.reg(0x3A0D) >> 8 == 7
    # The analog settings are only used without binning, so they have to be reset
    assert mock.reg(0x3630) == 0x360E
    inits = mock.state()["inits"]
    cam.frame_size = FrameSize.FHD
    cam.frame_size = FrameSize.UXGA
    assert mock.state()["inits"] == inits + 1  # FHD needs a larger buffer
    cam.vflip = True
    cam.frame_size = FrameSize.VGA
    assert mock.state()["inits"] == inits + 2 and mock.reg(0x3630) == 0 and clock() == (60, 0x35) and cam.vflip
    cam.frame_size = FrameSize.HD
    assert mock.state()["inits"] in (inits + 2, inits + 3) and clock() == (60, 0x35)
    Camera(pixel_format=PixelFormat.JPEG, xclk_freq=6, frame_size=FrameSize.UXGA)
    assert clock() == (200, 0x37)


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


JPEG = b"\xff\xd8\xff\xd9"
VIDEO = "test_video.mp4"


def boxes(data):
    # Returns the content of all boxes and checks, that their sizes are consistent
    result = {}
    pos = 0
    while pos < len(data):
        size, name = struct.unpack_from(">I4s", data, pos)
        assert 8 <= size <= len(data) - pos, name
        content = data[pos + 8 : pos + size]
        result[name] = content
        if name in (b"moov", b"trak", b"mdia", b"minf", b"stbl"):
            result.update(boxes(content))
        pos += size
    return result


def table(content, skip=2):
    return struct.unpack(">%dI" % (len(content) // 4), content)[skip:]


def read_video(name=VIDEO):
    # Returns a list with (duration, frame)
    with open(name, "rb") as f:
        data = f.read()
    os.remove(name)
    content = boxes(data)
    offsets = table(content[b"stco"])
    sizes = table(content[b"stsz"], 3)
    stsc = table(content[b"stsc"])
    stts = table(content[b"stts"])
    durations = [stts[i + 1] for i in range(0, len(stts), 2) for _ in range(stts[i])]
    assert len(durations) == len(sizes)
    assert table(content[b"mdhd"], 0)[4] == sum(durations)
    frames = []
    for chunk, offset in enumerate(offsets, 1):
        count = [stsc[i + 1] for i in range(0, len(stsc), 3) if stsc[i] <= chunk][-1]
        for _ in range(count):
            size = sizes[len(frames)]
            frames.append((durations[len(frames)], data[offset : offset + size]))
            offset += size
    assert len(frames) == len(sizes)
    return frames


def test_dma_buffer():
    buffer = DMABuffer(1000)
    view = memoryview(buffer)
    view[10:13] = b"abc"
    assert len(view) == 1000 and bytes(view[9:14])[1:4] == b"abc"
    for size in (0, -1):
        raises(ValueError, DMABuffer, size)
    raises(MemoryError, DMABuffer, 1 << 20)


def test_mp4_buffer():
    # The result must not depend on the buffer: none (older firmware), small, default, not enough memory
    frames = [JPEG + bytes([i]) * (i * 97) for i in range(30)] + [JPEG + bytes(20000)]
    default = mp4.DMABuffer, mp4._BUFFER_SIZE
    results = []
    try:
        for dma, size in ((None, 512), (DMABuffer, 512), default, (DMABuffer, 1 << 20)):
            mp4.DMABuffer, mp4._BUFFER_SIZE = dma, size
            with mp4.MP4Writer(VIDEO, 640, 480) as video:
                assert (video._buffer is None) == (dma is None or size > 100000)
                for i, frame in enumerate(frames):
                    video.write(frame, i * 40)
            with open(VIDEO, "rb") as f:
                results.append(f.read())
            assert [frame for _, frame in read_video()] == frames
    finally:
        mp4.DMABuffer, mp4._BUFFER_SIZE = default
    assert results[1:] == results[:-1]


def test_mp4_writer():
    # 16 frames are one chunk and 1024 frames one block of the index
    for count in (0, 1, 2, 16, 17, 1024, 1025):
        frames = [JPEG + bytes([i & 0xFF]) * (i % 7) for i in range(count)]
        ticks = time.ticks_add(0, -500)  # ticks_ms overflows during the recording
        durations = []
        with mp4.MP4Writer(VIDEO, 640, 480) as video:
            for i, frame in enumerate(frames):
                assert video.write(memoryview(frame), ticks)
                durations.append(40 + i % 3)
                ticks = time.ticks_add(ticks, durations[-1])
        if count > 1:
            durations[-1] = durations[-2]
        assert video.frames == count
        assert read_video() == list(zip(durations, frames)), count
    raises(ValueError, video.write, JPEG)
    video.close()


def test_mp4_invalid_values():
    raises(ValueError, mp4.MP4Writer, VIDEO, 640, 480, 0)
    file = io.BytesIO()
    with mp4.MP4Writer(file, 640, 480) as video:
        for frame in (b"", b"\xff", b"\x00" * 100):
            raises(ValueError, video.write, frame)
        video.write(JPEG)
    assert video.frames == 1 and JPEG in file.getvalue()
    # An existing file must not be overwritten, if the camera cannot record
    raises(ValueError, mp4.record, Camera(pixel_format=PixelFormat.RGB565), VIDEO, 100)
    raises(OSError, os.stat, VIDEO)


def test_mp4_fps():
    # Limit the frame rate of a camera with 25 FPS and some jitter
    for fps, expected in ((10, 100), (12.5, 125), (25, 250), (50, 250)):
        with mp4.MP4Writer(io.BytesIO(), 640, 480, fps) as video:
            for i in range(250):
                video.write(JPEG, i * 40 + (i * 7) % 5)
        assert abs(video.frames - expected) <= 1, (fps, video.frames)


def test_mp4_write_error():
    class Disk(io.IOBase):
        # Disk that is full after some bytes
        def __init__(self, size):
            self.file = open(VIDEO, "wb")
            self.free = size

        def write(self, data):
            if len(data) > self.free:
                self.file.write(bytes(data)[: self.free])
                raise OSError(ENOSPC)
            return self.file.write(data)

        def seek(self, *args):
            return self.file.seek(*args)

        def flush(self):
            self.file.flush()

    file = io.BytesIO()
    with mp4.MP4Writer(file, 640, 480) as video:
        video.write(JPEG, 0)
    index_size = len(file.getvalue()) - 40  # Without ftyp, the header of mdat and the frame

    # The index overwrites the incomplete frame. The rest of it can be longer or shorter than a box header
    for rest in (-10, 0, 1, 7, 8, 1000):
        size = index_size + rest
        disk = Disk(1000)
        dma, mp4.DMABuffer = mp4.DMABuffer, None  # Write everything immediately
        video = mp4.MP4Writer(disk, 640, 480)
        mp4.DMABuffer = dma
        video.write(JPEG, 0)
        disk.free = size
        assert raises(OSError, video.write, JPEG + bytes(3000), 40).errno == ENOSPC
        disk.free = 10000
        video.close()
        disk.file.close()
        assert read_video() == [(40, JPEG)], rest


def test_mp4_disk_full():
    # There is always space for the index, because it replaces the last frames if necessary
    default = mp4.DMABuffer, mp4._BUFFER_SIZE
    try:
        for dma, size in ((None, 512), (DMABuffer, 512), default):
            mp4.DMABuffer, mp4._BUFFER_SIZE = dma, size
            for free in (1500, 40000, 50001, 65536, 100000):
                for length in (50, 3000, 20000):
                    count = min(300, free // length + 2)
                    frames = [JPEG + bytes([i & 0xFF]) * (length + i % 5) for i in range(count)]

                    class Disk(io.IOBase):
                        # The size of the file is limited, but data can be replaced
                        def __init__(self):
                            self.file = open(VIDEO, "wb")
                            self.pos = 0

                        def write(self, data):
                            count = min(len(data), free - self.pos)
                            self.file.write(bytes(data)[:count])
                            self.pos += count
                            if count < len(data):
                                raise OSError(ENOSPC)
                            return count

                        def seek(self, *args):
                            self.pos = self.file.seek(*args)
                            return self.pos

                        def flush(self):
                            self.file.flush()

                    disk = Disk()
                    video = mp4.MP4Writer(disk, 640, 480)
                    try:
                        for i, frame in enumerate(frames):
                            video.write(frame, 40 * i)
                    except OSError as e:
                        assert e.errno == ENOSPC
                    video.close()
                    disk.file.close()
                    result = read_video()
                    assert len(result) == video.frames
                    assert result == [(40, frame) for frame in frames[: len(result)]], (size, free, length)
                    # Not more than necessary is lost
                    assert len(result) >= min(count, (free - 20000 - 12 * count - 1100) // (length + 8) - 1)
    finally:
        mp4.DMABuffer, mp4._BUFFER_SIZE = default


def test_mp4_record():
    cam = Camera(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.VGA)
    mock.control(10, False, -1)
    count = mp4.record(cam, VIDEO, duration_ms=200)
    frames = read_video()
    assert 5 < len(frames) == count <= 21
    assert all(frame == JPEG and duration >= 10 for duration, frame in frames)
    # The video is also complete, if the camera stops
    with mp4.open_camera(cam, VIDEO) as video:
        mp4.write_frame(video, cam.capture())
        mock.control(0, True, -1)
        assert raises(OSError, mp4.write_frame, video, cam.capture()).errno == errno.ETIMEDOUT
    assert len(read_video()) == 1


def test_mp4_arecord():
    async def main():
        with acamera.Camera(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.VGA) as cam:
            count = await cam.arecord(VIDEO, duration_ms=100, fps=50)
            assert 4 <= count == len(read_video()) <= 6
            # Stop the recording by cancelling the task
            task = asyncio.create_task(cam.arecord(VIDEO))
            await asyncio.sleep_ms(50)
            task.cancel()
            try:
                await task
            except asyncio.CancelledError:
                pass
            assert len(read_video()) > 1

    asyncio.run(main())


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
