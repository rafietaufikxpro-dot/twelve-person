"""Real-time WebM/MP4 -> raw RGBA frame streamer for 1-2-Switch recompilation.

Usage:
    python tools/movie_decode.py <video_path> <width> <height> [loop=1]
Streams width*height*4 raw RGBA bytes per frame to stdout at the video's native FPS.
"""
import ctypes
import queue
import sys
import threading
import time
import cv2


def producer(cap, w, h, loop, q, stop_ev):
    while not stop_ev.is_set():
        ok, frame = cap.read()
        if not ok:
            if loop:
                cap.set(cv2.CAP_PROP_POS_FRAMES, 0)
                ok, frame = cap.read()
                if not ok:
                    break
            else:
                break
        if frame.shape[1] != w or frame.shape[0] != h:
            frame = cv2.resize(frame, (w, h), interpolation=cv2.INTER_LINEAR)
        data = cv2.cvtColor(frame, cv2.COLOR_BGR2RGBA).tobytes()
        while not stop_ev.is_set():
            try:
                q.put(data, timeout=0.05)
                break
            except queue.Full:
                continue
    q.put(None)


def main():
    if len(sys.argv) < 4:
        sys.exit(1)
    path = sys.argv[1]
    w = int(sys.argv[2])
    h = int(sys.argv[3])
    loop = int(sys.argv[4]) if len(sys.argv) > 4 else 1

    winmm = None
    if sys.platform == "win32":
        try:
            winmm = ctypes.windll.winmm
            winmm.timeBeginPeriod(1)
        except Exception:
            winmm = None

    cap = cv2.VideoCapture(path)
    if not cap.isOpened():
        if winmm is not None:
            winmm.timeEndPeriod(1)
        sys.exit(2)

    fps = cap.get(cv2.CAP_PROP_FPS)
    if not fps or fps < 5.0 or fps > 120.0:
        fps = 30.0
    frame_dt = 1.0 / fps
    out = sys.stdout.buffer

    q = queue.Queue(maxsize=4)
    stop_ev = threading.Event()
    t = threading.Thread(target=producer, args=(cap, w, h, loop, q, stop_ev), daemon=True)
    t.start()

    try:
        next_t = time.perf_counter()
        while True:
            data = q.get()
            if data is None:
                break
            out.write(data)
            out.flush()
            next_t += frame_dt
            now = time.perf_counter()
            if now < next_t:
                rem = next_t - now
                if rem > 0.0025:
                    time.sleep(rem - 0.002)
                while time.perf_counter() < next_t:
                    pass
            elif now - next_t > 0.2:
                next_t = now
    except (BrokenPipeError, OSError):
        pass
    finally:
        stop_ev.set()
        t.join(timeout=0.3)
        cap.release()
        if winmm is not None:
            try:
                winmm.timeEndPeriod(1)
            except Exception:
                pass


if __name__ == "__main__":
    main()
