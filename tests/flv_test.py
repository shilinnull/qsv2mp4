"""Run from the project root with Python 3.10+, ffmpeg/ffprobe on PATH.

    python tests/flv_test.py build/LightQSV.exe

No external media. Make an H.264/AAC segment with a malformed AMF terminator
and a stale duration. Old concat produces two distinct presentation times
13 ms apart, which round into one tick on a 25 fps null encoder clock.
"""
import json
import struct
import subprocess
import sys
import tempfile
from pathlib import Path


def run(*args, check=True):
    return subprocess.run(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          check=check, timeout=90)


def flv_segment(data, start):
    data = bytearray(data)
    length = int.from_bytes(data[14:17], "big")
    assert data[13] == 18 and data[24 + length - 1] == 9
    data[24 + length - 1] = 0  # Missing AMF_END_OF_OBJECT
    struct.pack_into(">d", data, data.index(b"duration") + 9, 4.973)
    pos = 13
    while pos < len(data):
        size = int.from_bytes(data[pos + 1:pos + 4], "big")
        if data[pos] in (8, 9) and data[pos + 12] == 1:
            tick = int.from_bytes(data[pos + 4:pos + 7], "big") + start
            data[pos + 4:pos + 7] = tick.to_bytes(3, "big")
        pos += 15 + size
    return data


def fixture(parts):
    # Minimal unprotected version 1 QSV. No metadata, one bitmap byte.
    result = bytearray(91 + 28 * len(parts))
    result[:10] = b"QIYI VIDEO"
    struct.pack_into("<I", result, 10, 1)
    struct.pack_into("<I", result, 86, len(parts))
    for i, part in enumerate(parts):
        struct.pack_into("<QI", result, 91 + 28 * i + 16, len(result), len(part))
        result.extend(b ^ b"ypgb"[j % 4] for j, b in enumerate(part[:1024]))
        result.extend(part[1024:])
    return result


def packet_times(mp4):
    out = run("ffprobe", "-v", "error", "-show_entries", "packet=pts_time,dts_time",
              "-of", "json", "-select_streams", "v:0", mp4)
    packets = json.loads(out.stdout)["packets"]
    dts = [float(p["dts_time"]) for p in packets]
    pts = sorted(float(p["pts_time"]) for p in packets)
    assert len(pts) == 250 and len(set(pts)) == len(pts)
    assert all(y > x for x, y in zip(dts, dts[1:]))
    return pts


def test(exe, temp):
    ff = ["ffmpeg", "-nostdin", "-v", "error", "-threads", "1"]
    run(*ff, "-f", "lavfi", "-i", "testsrc2=d=5:s=224x126:r=25",
        "-f", "lavfi", "-i", "sine=d=5", "-c:v", "libx264", "-bf", "0",
        "-g", "25", "-threads:v", "1", "-c:a", "aac", "-f", "flv",
        temp / "base.flv")
    original = (temp / "base.flv").read_bytes()
    first, second = (flv_segment(original, t) for t in (0, 5100))
    (temp / "a.flv").write_bytes(first)
    (temp / "b.flv").write_bytes(second)
    concat = temp / "segments.ffconcat"
    concat.write_bytes(b"ffconcat version 1.0\nfile a.flv\nfile b.flv\n")
    old = temp / "rounded.qsv"
    log = run(*ff, "-fflags", "+genpts", "-f", "concat", "-safe", "1",
              "-i", concat, "-c", "copy", "-f", "mp4", old)
    assert b"Missing AMF_END_OF_OBJECT" in log.stderr
    pts = packet_times(old)
    assert abs(pts[125] - pts[124] - .013) < .0001
    verify = ff + ["-xerror", "-err_detect", "explode", "-i", old, "-map",
                   "0:V:0", "-map", "0:a?", "-fps_mode", "passthrough"]
    assert b"non monotonically increasing dts" in run(*verify, "-f", "null", "-").stderr
    assert not run(*verify, "-enc_time_base:v", "demux", "-f", "null", "-").stderr
    print("PASS replicated a false failure of the 25 fps verification clock")
    continuous = temp / "continuous.qsv"
    continuous.write_bytes(fixture([first, second]))
    restarted = temp / "restart.qsv"
    restarted.write_bytes(fixture([first, first]))
    broken = temp / "broken.qsv"
    broken.write_bytes(continuous.read_bytes()[:-4096])
    out = temp / "out"
    p = run(exe, "--batch-test", out, "0", old, continuous, restarted, broken, check=False)
    results = json.loads(next(out.glob("result-*.json")).read_bytes())
    assert p.returncode == 5  # only the truncated file should fail
    assert len(results) == 4 and not (out / "broken.mp4").exists()
    for item in results:
        name = Path(item["source"]).stem
        if name == "broken":
            assert item["status"] == "失败", item
            continue
        assert item["status"] == "已完成", item
        mp4 = Path(item["output"])
        times = packet_times(mp4)
        assert not run(*ff, "-xerror", "-err_detect", "explode", "-i", mp4,
                       "-map", "0:v", "-map", "0:a", "-fps_mode", "passthrough",
                       "-enc_time_base:v", "demux", "-f", "null", "-").stderr
        if name == "continuous":
            assert abs(times[125] - times[0] - 5.100) < .0001, times[125]
        if name == "rounded":
            assert times == pts
        print("PASS", name, len(times), "unique video timestamps")
    print("PASS rejected a truncated input")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="lightqsv-flv-") as folder:
        test(Path(sys.argv[1]).resolve(), Path(folder))
