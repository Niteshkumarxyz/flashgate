"""ESP32 experiment runner.

What it does, and nothing else:
  * finds ESP32 boards on the USB serial ports,
  * saves a copy of a board's old flash content before its first upload,
  * uploads test firmware from the folder runner/images,
  * sends short text commands to the boards and saves what they print in the folder results,
  * for one test, restarts a board through its reset line at random moments.
Jobs are small text files in runner/queue. Close this window to stop everything.
"""
import os, sys, re, json, time, glob, threading, subprocess, datetime, random
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "lib"))
import serial
from serial.tools import list_ports

QUEUE, DONE, IMAGES = (os.path.join(HERE, d) for d in ("queue", "done", "images"))
RESULTS, BACKUP = os.path.join(ROOT, "results"), os.path.join(ROOT, "backup")
for d in (QUEUE, DONE, IMAGES, RESULTS, BACKUP): os.makedirs(d, exist_ok=True)
NAME = re.compile(r"^[A-Za-z0-9_\-]{1,60}$")
CMD = re.compile(r"^[ -~]{1,120}$")
USB = {0x303A: "Espressif USB", 0x10C4: "CP210x", 0x1A86: "CH34x", 0x0403: "FTDI"}
LIMIT = 0x290000                                   # nothing is ever written at or above this flash address
boards, state, lock = {}, {}, threading.Lock()     # boards: chip name -> port

def say(*a):
    t = datetime.datetime.now().strftime("%H:%M:%S ") + " ".join(str(x) for x in a)
    with lock:
        print(t, flush=True)
        with open(os.path.join(HERE, "runner_log.txt"), "a", encoding="utf-8") as f: f.write(t + "\n")

def put(key, val):
    with lock: state[key] = val

def status():
    with lock: s = dict(state, time=datetime.datetime.now().isoformat(timespec="seconds"), boards=dict(boards))
    tmp = os.path.join(HERE, "status.tmp")
    with open(tmp, "w", encoding="utf-8") as f: json.dump(s, f, indent=1)
    try: os.replace(tmp, os.path.join(HERE, "status.json"))
    except OSError: pass

def esptool(*args, timeout=1200):
    base = os.environ.get("LOCALAPPDATA", "")
    exe = sorted(glob.glob(os.path.join(base, "Arduino15", "packages", "esp32", "tools", "esptool_py", "*", "esptool.exe")))
    if not exe: raise RuntimeError("esptool.exe of the Arduino ESP32 package was not found")
    r = subprocess.run([exe[-1], *args], capture_output=True, text=True, errors="replace", timeout=timeout)
    return r.returncode, (r.stdout or "") + (r.stderr or "")

def identify(skip=()):
    found = {n: p for n, p in boards.items() if p in skip}
    for p in list_ports.comports():
        if (p.vid or 0) not in USB or p.device in skip: continue
        rc, out = esptool("--port", p.device, "--connect-attempts", "3", "flash-id", timeout=60)
        chip = re.search(r"Chip type:\s*(ESP32[\w\-]*)", out) or re.search(r"Chip is (ESP32[\w\-]*)", out) or re.search(r"Detecting chip type\.*\s*(ESP32[\w\-]*)", out) or re.search(r"Connected to (ESP32[\w\-]*)", out)
        size = re.search(r"flash size:\s*(\w+)", out, re.I); man = re.search(r"Manufacturer:\s*(\w+)", out); dev = re.search(r"Device:\s*(\w+)", out)
        name = None
        if chip: name = "s3" if chip.group(1).upper().startswith("ESP32-S3") else ("esp32" if not re.match(r"ESP32-[SCHP]\d", chip.group(1).upper()) else chip.group(1).lower())
        info = dict(port=p.device, usb=USB[p.vid], chip=chip and chip.group(1), flash=size and size.group(1), manufacturer=man and man.group(1), device=dev and dev.group(1))
        if not chip: info["output"] = out[-600:]
        say("port", info)
        if name: found[name] = p.device
        put("info_" + p.device, info)
    with lock: boards.clear(); boards.update(found)
    return found

scan = threading.Lock()
def port_of(b):
    if b not in boards:
        with scan:
            if b not in boards: identify(skip=[p for n, p in boards.items() if n != b])
    if b not in boards: raise RuntimeError("board " + b + " is not connected")
    return boards[b]

def backup(b, size):
    marker = os.path.join(BACKUP, b + "_flash_before_tests.bin")
    if os.path.exists(marker) and os.path.getsize(marker) == size: say(b, "old flash content is already saved"); return
    say(b, "saving the old flash content,", size // 1024, "KB ...")
    rc, out = esptool("--port", port_of(b), "--baud", "921600", "read-flash", "0", hex(size), marker + ".part", timeout=3600)
    if rc: rc, out = esptool("--port", port_of(b), "--baud", "230400", "read-flash", "0", hex(size), marker + ".part", timeout=3600)
    if rc: raise RuntimeError("saving the old flash content failed: " + out[-400:])
    os.replace(marker + ".part", marker); say(b, "old flash content saved in", marker)

def upload(b, image):
    if not NAME.match(image): raise ValueError("bad image name")
    if b == "esp32" and not os.path.exists(os.path.join(BACKUP, "esp32_flash_before_tests.bin")): raise RuntimeError("the old flash content of this board has not been saved yet")
    d = os.path.join(IMAGES, image); parts = json.load(open(os.path.join(d, "parts.json")))
    if parts["board"] != b: raise ValueError("image is for " + parts["board"])
    args = []
    for off, fn in parts["files"]:
        if not re.match(r"^[A-Za-z0-9_\-]{1,60}\.bin$", fn): raise ValueError("bad file name")
        p = os.path.join(d, fn); o = int(off, 16)
        if o + os.path.getsize(p) > LIMIT: raise ValueError(fn + " would reach a flash area that must stay as it is")
        args += [hex(o), p]
    chip = {"s3": "esp32s3", "esp32": "esp32"}[b]
    for baud in ("921600", "460800", "115200"):
        rc, out = esptool("--chip", chip, "--port", port_of(b), "--baud", baud, "write-flash", "--flash-size", "keep", *args)
        if rc == 0: say(b, "uploaded", image); return
    raise RuntimeError("upload failed: " + out[-600:])

def run(b, job, tag):
    cmd, name = job["cmd"], job["save"]
    if not CMD.match(cmd): raise ValueError("bad command")
    sub = job.get("dir", "v30")
    if not NAME.match(name) or not NAME.match(sub): raise ValueError("bad result name")
    out_dir = os.path.join(RESULTS, sub); os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, name + ".csv"); k = 1
    while os.path.exists(path): k += 1; path = os.path.join(out_dir, f"{name}_{k}.csv")
    end, ready, limit = job.get("end", "END"), job.get("ready", "READY"), float(job.get("limit_s", 3600))
    s = serial.Serial(); s.port, s.baudrate, s.timeout = port_of(b), int(job.get("baud", 115200)), 1
    s.dtr = False; s.rts = False; s.open()
    try: s.set_buffer_size(rx_size=1 << 20)
    except Exception: pass
    t0, sent, n, last, ok = time.time(), False, 0, 0, False; again = 0
    if job.get("reset", True): s.dtr = False; s.rts = True; time.sleep(0.2); s.rts = False
    with open(path + ".part", "w", encoding="utf-8", newline="\n") as f:
        while time.time() - t0 < limit:
            raw = s.readline()
            if os.path.exists(os.path.join(HERE, "ABORT_" + b)):       # stops the running job of this board
                os.replace(os.path.join(HERE, "ABORT_" + b), os.path.join(HERE, "aborted_" + b)); break
            if not raw: continue
            t = raw.decode("utf-8", "replace").rstrip("\r\n")
            if sent and t == ready:                                    # the board has restarted by itself
                again += 1
                if again >= 3: break
            if not sent:
                f.write("# " + t + "\n")
                if t.startswith(ready): s.write((cmd + "\n").encode()); sent = True; say(b, "sent", repr(cmd), "->", os.path.basename(path))
                continue
            f.write(t + "\n"); n += 1
            if time.time() - last > 5: last = time.time(); f.flush(); put(tag, f"{os.path.basename(path)}: {n} lines, {int(last - t0)} s, {t[:70]}")
            if t == end: ok = True; break
    s.close(); final = path if ok else path.replace(".csv", "_INCOMPLETE.csv"); os.replace(path + ".part", final)
    say(b, "saved" if ok else "STOPPED WITHOUT END", n, "lines in", os.path.basename(final))
    if not ok: raise RuntimeError("no END within the time limit")

def resets(b, job, tag):
    """Restarts the board through its reset line at random moments while a command is running, and saves what the board prints."""
    cmds, name, n = job["cmds"], job["save"], int(job["n"])
    sub = job.get("dir", "v60")
    if not NAME.match(name) or not NAME.match(sub) or not all(CMD.match(c) for c in cmds + job.get("after", [])): raise ValueError("bad job")
    lo, hi, go, ready = float(job.get("min_ms", 0)), float(job.get("max_ms", 500)), job.get("go", "GO"), job.get("ready", "READY")
    boot_s, start_s, keep, limit = float(job.get("boot_s", 40)), float(job.get("start_s", 60)), int(job.get("keep_boot", 14)), float(job.get("limit_s", 7200))
    rnd = random.Random(int(job.get("seed", 1)))
    out_dir = os.path.join(RESULTS, sub); os.makedirs(out_dir, exist_ok=True)
    path = os.path.join(out_dir, name + ".csv"); k = 1
    while os.path.exists(path): k += 1; path = os.path.join(out_dir, f"{name}_{k}.csv")
    s = serial.Serial(); s.port, s.baudrate, s.timeout = port_of(b), int(job.get("baud", 115200)), 0.5
    s.dtr = False; s.rts = False; s.open()
    try: s.set_buffer_size(rx_size=1 << 20)
    except Exception: pass
    stop = os.path.join(HERE, "ABORT_" + b); nob = done = 0; begin = time.time()
    def pulse(): s.dtr = False; s.rts = True; time.sleep(0.05); s.rts = False; return time.perf_counter()
    def until(word, limit, t0, mark, cap):                                 # reads lines up to one that begins with word; returns ms since t0 or None
        seen = 0
        while time.perf_counter() - t0 < limit:
            raw = s.readline()
            if not raw: continue
            t = raw.decode("utf-8", "replace").rstrip("\r\n"); ms = int((time.perf_counter() - t0) * 1000); hit = t.startswith(word)
            if t and (seen < cap or hit or t.startswith(("H,", "N,", "ERROR", "NOTE"))): f.write(f"{mark},{done},{ms},{t[:220]}\n"); seen += 1
            if hit: return ms
        return None
    with open(path + ".part", "w", encoding="utf-8", newline="\n") as f:
        f.write("HEAD,B,reset number,ms since the reset,text\nHEAD,C,reset number,ms since the command,text\nHEAD,D,reset number,last lines before the reset\nHEAD,R,reset number,wait_ms,ms since the command\n")
        t0 = pulse()
        while True:
            if until(ready, boot_s, t0, "B", keep) is None:                # the board did not start: one more reset
                nob += 1; f.write(f"NOBOOT,{done},{int((time.perf_counter() - t0) * 1000)}\n"); f.flush(); say(b, "no start after reset", done)
                if nob > 20: break
                t0 = pulse(); continue
            if done >= n or os.path.exists(stop) or time.time() - begin > limit: break
            tc = time.perf_counter()
            for c in cmds: s.write((c + "\n").encode()); time.sleep(0.05)
            if until(go, start_s, tc, "C", 4) is None: f.write(f"NOSTART,{done}\n"); done += 1; t0 = pulse(); continue
            w = rnd.uniform(lo, hi); e = time.perf_counter() + w / 1000; buf = b""; s.timeout = 0
            while time.perf_counter() < e: buf += s.read(4096); time.sleep(0.0005)
            passed = int((time.perf_counter() - tc) * 1000); t0 = pulse(); s.timeout = 0.5
            lines = [x for x in buf.decode("utf-8", "replace").split("\n")[:-1] if x.strip()]
            for x in [y for y in lines[:-3] if y.startswith(("ERROR", "MISS"))][:5] + lines[-3:]: f.write(f"D,{done},{x.strip()[:220]}\n")
            f.write(f"R,{done},{w:.1f},{passed}\n"); done += 1
            if done % 10 == 0: f.flush(); put(tag, f"{os.path.basename(path)}: {done} of {n} resets, {nob} without a start")
        if os.path.exists(stop): os.replace(stop, os.path.join(HERE, "aborted_" + b))
        for c in job.get("after", []): s.write((c + "\n").encode()); until("END", float(job.get("after_s", 600)), time.perf_counter(), "A", 100000)
        f.write(f"TOTAL,{done},{nob}\n")
    s.close(); os.replace(path + ".part", path); say(b, "saved", done, "resets,", nob, "without a start, in", os.path.basename(path))

def work(b):
    tag = "now_" + b
    while True:
        files = sorted(glob.glob(os.path.join(QUEUE, b + "_*.json")))
        if not files or os.path.exists(os.path.join(HERE, "PAUSE")): put(tag, "waiting"); time.sleep(2); continue
        p = files[0]; res = "ok"
        try:
            time.sleep(0.5); job = json.load(open(p, encoding="utf-8")); put(tag, "job " + os.path.basename(p)); a = job["do"]
            if a == "run": run(b, job, tag)
            elif a == "resets": resets(b, job, tag)
            elif a == "upload": upload(b, job["image"])
            elif a == "backup": backup(b, {"4MB": 4 << 20, "8MB": 8 << 20, "16MB": 16 << 20}[job["size"]])
            elif a == "wait": time.sleep(min(float(job["s"]), 3600))
            else: raise ValueError("unknown job")
        except Exception as e:
            res = "failed: " + str(e)[:600]; say(b, os.path.basename(p), res)
            if isinstance(e, serial.SerialException) or "not connected" in res or "could not open" in res.lower() or "port is busy" in res.lower():
                say(b, "The port is not free or the board is not connected. Close the Arduino IDE and check the cable. Trying again in 20 s."); put("last_" + b, res)
                time.sleep(20)
                with lock: boards.pop(b, None)
                continue
        put("last_" + b, os.path.basename(p) + " " + res)
        try: os.replace(p, os.path.join(DONE, os.path.basename(p)[:-5] + ("" if res == "ok" else "_FAILED") + datetime.datetime.now().strftime("_%m%d_%H%M%S") + ".json"))
        except OSError as e: say("cannot move the job file:", e); time.sleep(5)

def main():
    print(__doc__)
    try:                                            # keep the computer awake while this window is open
        import ctypes; ctypes.windll.kernel32.SetThreadExecutionState(0x80000001)
    except Exception: pass
    try: identify()
    except Exception as e: say("looking for boards failed:", e)
    say("boards:", boards or "none found")
    for b in ("s3", "esp32"): threading.Thread(target=work, args=(b,), daemon=True).start()
    while True:
        if os.path.exists(os.path.join(QUEUE, "identify.txt")) and all(str(state.get("now_" + b)) == "waiting" for b in ("s3", "esp32")):
            try: os.replace(os.path.join(QUEUE, "identify.txt"), os.path.join(DONE, "identify.txt")); identify()
            except Exception as e: say("looking for boards failed:", e)
        status(); time.sleep(3)

if __name__ == "__main__":
    try: main()
    except KeyboardInterrupt: pass
