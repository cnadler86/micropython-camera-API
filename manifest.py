# Include the board's default manifest.
include("$(PORT_DIR)/boards/manifest.py")
# Add custom driver
module("acamera.py", base_path="src")
module("mp4.py", base_path="src")
