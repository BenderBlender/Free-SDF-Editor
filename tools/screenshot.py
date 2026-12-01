#!/usr/bin/env python3
"""Screenshot tool for capturing application windows on Windows.

Usage:
    python tools/screenshot.py                     # Find "SDF Bench" window and save screenshot
    python tools/screenshot.py --process sdfbench  # Find window by process name (more reliable)
    python tools/screenshot.py --title "My App"    # Find window by title
    python tools/screenshot.py --out out.png       # Custom output path
"""
import sys
import argparse
from pathlib import Path
import ctypes
from ctypes import wintypes
import struct

# Win32 API bindings
user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
kernel32 = ctypes.windll.kernel32

# Constants
SRCCOPY = 0x00CC0020
DIB_RGB_COLORS = 0
BI_RGB = 0

class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [
        ('biSize', wintypes.DWORD),
        ('biWidth', wintypes.LONG),
        ('biHeight', wintypes.LONG),
        ('biPlanes', wintypes.WORD),
        ('biBitCount', wintypes.WORD),
        ('biCompression', wintypes.DWORD),
        ('biSizeImage', wintypes.DWORD),
        ('biXPelsPerMeter', wintypes.LONG),
        ('biYPelsPerMeter', wintypes.LONG),
        ('biClrUsed', wintypes.DWORD),
        ('biClrImportant', wintypes.DWORD)
    ]

class BITMAPINFO(ctypes.Structure):
    _fields_ = [
        ('bmiHeader', BITMAPINFOHEADER),
        ('bmiColors', wintypes.DWORD * 3)
    ]

def list_all_windows():
    """List all visible windows with titles."""
    windows = []
    hwnd = user32.FindWindowW(None, None)
    while hwnd:
        if user32.IsWindowVisible(hwnd):
            length = user32.GetWindowTextLengthW(hwnd)
            if length > 0:
                buff = ctypes.create_unicode_buffer(length + 1)
                user32.GetWindowTextW(hwnd, buff, length + 1)

                # Get window rect
                rect = wintypes.RECT()
                user32.GetClientRect(hwnd, ctypes.byref(rect))
                w = rect.right - rect.left
                h = rect.bottom - rect.top

                windows.append((hwnd, buff.value, w, h))
        hwnd = user32.GetWindow(hwnd, 2)  # GW_HWNDNEXT
    return windows

def find_window(title_part: str) -> int:
    """Find window handle by partial title match."""
    hwnd = user32.FindWindowW(None, None)
    while hwnd:
        if user32.IsWindowVisible(hwnd):
            length = user32.GetWindowTextLengthW(hwnd)
            if length > 0:
                buff = ctypes.create_unicode_buffer(length + 1)
                user32.GetWindowTextW(hwnd, buff, length + 1)
                if title_part.lower() in buff.value.lower():
                    return hwnd
        hwnd = user32.GetWindow(hwnd, 2)  # GW_HWNDNEXT
    return 0

def find_window_by_process(process_name: str) -> int:
    """Find main window of a process by executable name (e.g., 'sdfbench.exe' or 'sdfbench')."""
    if not process_name.endswith('.exe'):
        process_name += '.exe'

    process_name_lower = process_name.lower()

    # Enumerate all windows and check their process
    hwnd = user32.FindWindowW(None, None)
    while hwnd:
        if user32.IsWindowVisible(hwnd):
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))

            # Get process name
            hProcess = kernel32.OpenProcess(0x0400 | 0x0010, False, pid.value)  # QUERY_INFORMATION | VM_READ
            if hProcess:
                exe_path = ctypes.create_unicode_buffer(260)
                size = wintypes.DWORD(260)
                if kernel32.QueryFullProcessImageNameW(hProcess, 0, exe_path, ctypes.byref(size)):
                    exe_name = Path(exe_path.value).name.lower()
                    if exe_name == process_name_lower:
                        kernel32.CloseHandle(hProcess)
                        return hwnd
                kernel32.CloseHandle(hProcess)

        hwnd = user32.GetWindow(hwnd, 2)  # GW_HWNDNEXT
    return 0

def capture_window(hwnd: int, out_path: Path) -> bool:
    """Capture window to PNG file."""
    # First check if window is visible and not minimized
    if not user32.IsWindowVisible(hwnd):
        print(f"ERROR: Window is not visible")
        return False

    if user32.IsIconic(hwnd):
        print(f"ERROR: Window is minimized")
        return False

    # Get client rect (internal area without borders)
    client_rect = wintypes.RECT()
    if not user32.GetClientRect(hwnd, ctypes.byref(client_rect)):
        print(f"ERROR: GetClientRect failed")
        return False

    width = client_rect.right - client_rect.left
    height = client_rect.bottom - client_rect.top

    if width <= 0 or height <= 0:
        print(f"ERROR: Invalid client area size {width}x{height}")
        return False

    # Get DCs
    hdc_window = user32.GetDC(hwnd)
    hdc_mem = gdi32.CreateCompatibleDC(hdc_window)
    hbitmap = gdi32.CreateCompatibleBitmap(hdc_window, width, height)
    gdi32.SelectObject(hdc_mem, hbitmap)

    # BitBlt
    if not gdi32.BitBlt(hdc_mem, 0, 0, width, height, hdc_window, 0, 0, SRCCOPY):
        print(f"ERROR: BitBlt failed")
        gdi32.DeleteObject(hbitmap)
        gdi32.DeleteDC(hdc_mem)
        user32.ReleaseDC(hwnd, hdc_window)
        return False

    # Get bitmap bits
    bmi = BITMAPINFO()
    bmi.bmiHeader.biSize = ctypes.sizeof(BITMAPINFOHEADER)
    bmi.bmiHeader.biWidth = width
    bmi.bmiHeader.biHeight = -height  # top-down
    bmi.bmiHeader.biPlanes = 1
    bmi.bmiHeader.biBitCount = 32
    bmi.bmiHeader.biCompression = BI_RGB

    buffer_size = width * height * 4
    buffer = ctypes.create_string_buffer(buffer_size)

    if not gdi32.GetDIBits(hdc_mem, hbitmap, 0, height, buffer, ctypes.byref(bmi), DIB_RGB_COLORS):
        print(f"ERROR: GetDIBits failed")
        gdi32.DeleteObject(hbitmap)
        gdi32.DeleteDC(hdc_mem)
        user32.ReleaseDC(hwnd, hdc_window)
        return False

    # Cleanup GDI
    gdi32.DeleteObject(hbitmap)
    gdi32.DeleteDC(hdc_mem)
    user32.ReleaseDC(hwnd, hdc_window)

    # Convert BGRA to RGB and write PNG
    try:
        # Convert BGRA → RGB
        rgb = bytearray(width * height * 3)
        for i in range(width * height):
            b, g, r, a = buffer[i*4:i*4+4]
            rgb[i*3:i*3+3] = bytes([r, g, b])

        # Write PNG manually (simple uncompressed)
        write_png(out_path, width, height, rgb)
        print(f"OK: Screenshot saved to {out_path} ({width}x{height})")
        return True
    except Exception as e:
        print(f"ERROR: PNG write failed: {e}")
        return False

def write_png(path: Path, width: int, height: int, rgb: bytes):
    """Write simple PNG file (uncompressed for simplicity)."""
    import zlib

    # PNG signature
    sig = b'\x89PNG\r\n\x1a\n'

    # IHDR chunk
    ihdr_data = struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0)
    ihdr = b'IHDR' + ihdr_data
    ihdr_crc = struct.pack('>I', zlib.crc32(ihdr))
    ihdr_chunk = struct.pack('>I', len(ihdr_data)) + ihdr + ihdr_crc

    # IDAT chunk (scanlines with filter byte 0)
    scanlines = bytearray()
    for y in range(height):
        scanlines.append(0)  # filter type 0 (None)
        scanlines.extend(rgb[y*width*3:(y+1)*width*3])

    idat_data = zlib.compress(scanlines, 9)
    idat = b'IDAT' + idat_data
    idat_crc = struct.pack('>I', zlib.crc32(idat))
    idat_chunk = struct.pack('>I', len(idat_data)) + idat + idat_crc

    # IEND chunk
    iend = struct.pack('>I', 0) + b'IEND' + struct.pack('>I', zlib.crc32(b'IEND'))

    # Write file
    with open(path, 'wb') as f:
        f.write(sig + ihdr_chunk + idat_chunk + iend)

def main():
    parser = argparse.ArgumentParser(description='Capture window screenshot to PNG')
    parser.add_argument('--title', default=None, help='Window title (partial match)')
    parser.add_argument('--process', default=None, help='Process name (e.g., sdfbench or sdfbench.exe) — more reliable than --title')
    parser.add_argument('--out', default=None, help='Output PNG path (default: screenshots/<timestamp>.png)')
    parser.add_argument('--list-windows', action='store_true', help='List all visible windows and exit')
    parser.add_argument('--close', action='store_true', help='Close window after screenshot')
    args = parser.parse_args()

    # List windows mode
    if args.list_windows:
        windows = list_all_windows()
        print(f"Found {len(windows)} visible windows:")
        for hwnd, title, w, h in windows:
            print(f"  [{hwnd:08x}] {title:60s} ({w}x{h})")
        return 0

    # Find window
    if args.process:
        hwnd = find_window_by_process(args.process)
        if not hwnd:
            print(f"ERROR: Window of process '{args.process}' not found")
            return 1
    elif args.title:
        hwnd = find_window(args.title)
        if not hwnd:
            print(f"ERROR: Window with title '{args.title}' not found")
            return 1
    else:
        # Default: search by process name (most reliable)
        hwnd = find_window_by_process('sdfbench')
        if not hwnd:
            print(f"ERROR: sdfbench.exe window not found (use --process or --title to specify)")
            return 1

    # Determine output path
    if args.out:
        out_path = Path(args.out)
    else:
        from datetime import datetime
        screenshots_dir = Path('screenshots')
        screenshots_dir.mkdir(exist_ok=True)
        timestamp = datetime.now().strftime('%Y%m%d_%H%M%S')
        out_path = screenshots_dir / f'{timestamp}.png'

    # Capture
    if not capture_window(hwnd, out_path):
        return 1

    # Close window if requested
    if args.close:
        WM_CLOSE = 0x0010
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        print(f"OK: Sent WM_CLOSE to window")

    return 0

if __name__ == '__main__':
    sys.exit(main())
