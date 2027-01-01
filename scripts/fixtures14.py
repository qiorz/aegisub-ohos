"""Build self-contained timing regression inputs, never touching an existing file.
python scripts/fixtures14.py OUT --ffmpeg /path/to/ffmpeg --long
Requires FFmpeg with libx264 and AAC, plus ffprobe alongside it. No fonts or network.
"""
from argparse import ArgumentParser
from pathlib import Path
from subprocess import run
import json

args = ArgumentParser(description=__doc__)
args.add_argument("out", type=Path)
args.add_argument("--ffmpeg", default="ffmpeg", type=Path)
args.add_argument("--long", action="store_true")
opt = args.parse_args()
dest = opt.out.resolve()
dest.mkdir(parents=True, exist_ok=True)
ff = opt.ffmpeg
probe = ff.with_name("ffprobe" + ff.suffix)
quiet = [ff, "-nostdin", "-v", "error", "-n"]
video = ["-c:v", "libx264", "-pix_fmt", "yuv420p", "-preset", "veryfast", "-g", "24", "-sc_threshold", "0"]
digits = ["75557", "26227", "71747", "71717", "55711", "74717", "74757", "71111", "75757", "75717"]


def picture(n):
    frame = bytearray([28] * (256 * 144))
    for j, digit in enumerate(f"{n:03}"):
        for y, row in enumerate(digits[int(digit)]):
            for x in range(3):
                if int(row) & (4 >> x):
                    for dy in range(12):
                        a = (30 + 12 * y + dy) * 256 + 49 + j * 56 + 12 * x
                        frame[a:a + 12] = bytes([235] * 12)
    a = 120 * 256 + 8 + n * 2
    frame[a:a + 6] = bytes([235] * 6)
    return frame


def generate_clip(name, rate):
    path = dest / (name + ".mp4")
    pts = ["-vf", "settb=1/1000,setpts=40*N+40*floor(N/3)", "-enc_time_base", "1/1000"] if name == "vfr" else []
    cmd = quiet + ["-f", "rawvideo", "-pix_fmt", "gray", "-s", "256x144", "-r", rate, "-i", "pipe:0",
                   "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=6",
                   "-f", "lavfi", "-i", "sine=frequency=3130:sample_rate=48000:duration=6",
                   "-map", "0:v", "-map", "1:a", "-map", "2:a"] + pts + video + [
                   "-bf", "2", "-fps_mode", "passthrough", "-c:a", "aac", "-af",
                   "volume=0:enable='between(t,1,1.6)'", "-shortest", "-movflags", "+faststart", path]
    run(cmd, input=b"".join(picture(i) for i in range(96)), check=True)
    meta = run([probe, "-v", "error", "-select_streams", "v:0", "-show_frames", "-show_entries",
                "frame=best_effort_timestamp_time,key_frame", "-of", "json", path], capture_output=True, check=True)
    frames = json.loads(meta.stdout)["frames"]
    times = [int(float(f["best_effort_timestamp_time"]) * 1000 + 0.5) for f in frames]
    assert len(times) == 96 and times == sorted(set(times)) and times[0] == 0
    if name == "vfr":
        assert len(set(b - a for a, b in zip(times, times[1:]))) > 1
    return {"file": path.name, "ms": times, "keys": [t for t, f in zip(times, frames) if f["key_frame"]]}


def stamp(cs):
    return f"{cs // 360000}:{cs // 6000 % 60:02}:{cs // 100 % 60:02}.{cs % 100:02}"


template = (Path(__file__).resolve().parents[1] / "entry/src/main/resources/rawfile/edit-sample.ass").read_text(encoding="utf-8")
header = template.split("Dialogue:", 1)[0].replace("HarmonyOS Sans", "Muke Missing QA14").replace("Video File: /private/media.mp4", "")
with (dest / "long.ass").open("x", encoding="utf-8") as out:
    out.write(header)
    for i in range(10000):
        tag = r"{\an8\pos(640,72)\t(0,400,\frz15)\clip(0,0,1280,720)}" if i % 101 == 0 else ""
        out.write(f"Dialogue: 0,{stamp(i*72)},{stamp(i*72+62)},Default,,0,0,0,,{tag}第 {i+1} 句 / QA\n")
cases = [generate_clip(n, r) for n, r in [("p23976", "24000/1001"), ("p25", "25"), ("p2997", "30000/1001"), ("vfr", "25")]]
with (dest / "frames.json").open("x", encoding="utf-8") as out:
    json.dump(cases, out)
if opt.long:
    run(quiet + ["-f", "lavfi", "-i", "color=c=black:s=160x90:r=1:d=7200",
                 "-f", "lavfi", "-i", "sine=frequency=660:sample_rate=16000:duration=7200",
                 "-af", "volume=0:enable='gt(mod(t,60),0.25)'", "-c:a", "aac", "-b:a", "32k"] + video +
        ["-movflags", "+faststart", dest / "two-hours.mp4"], check=True)
print("10000 lines; 4 x 96 indexed frames; 2 audio tracks; 2h:", opt.long)
