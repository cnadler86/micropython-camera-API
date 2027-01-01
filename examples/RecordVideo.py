# Record a video to an SD card
import os
import time
from machine import SDCard

import mp4
from camera import Camera, FrameSize, PixelFormat

# Adapt the arguments to your board, see https://docs.micropython.org/en/latest/library/machine.SDCard.html
# e.g. Freenove ESP32-S3 CAM: SDCard(slot=1, width=1, sck=39, cmd=38, data=(40,), freq=40000000)
os.mount(SDCard(), "/sd")

with Camera(pixel_format=PixelFormat.JPEG, frame_size=FrameSize.VGA, fb_count=2) as cam:
    # Give the automatic exposure and white balance some time
    end = time.ticks_add(time.ticks_ms(), 1000)
    while time.ticks_diff(end, time.ticks_ms()) > 0:
        cam.capture()

    print("Recording 10 seconds...")
    start = time.ticks_ms()
    frames = mp4.record(cam, "/sd/video.mp4", duration_ms=10000)
    print("Average FPS:", 1000 * frames / time.ticks_diff(time.ticks_ms(), start))

os.umount("/sd")
