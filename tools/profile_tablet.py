"""Repeat a non-playing scroll workload on a connected landscape Android tablet.

Usage: python tools/profile_tablet.py --output build/tablet-profile/aligned
Requires the app's debug.aino.profile property enabled before app launch.
Captures only the app's timing tag, plus screenshots; no account data is read.
"""
import argparse
import json
from pathlib import Path
import re
import statistics
import subprocess
import time


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--adb', default='C:/Android/Sdk/platform-tools/adb.exe')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--repeats', type=int, default=4)
    args = parser.parse_args()
    out = args.output
    out.mkdir(parents=True, exist_ok=True)

    def adb(*command):
        return subprocess.check_output([args.adb, *command])

    raw_size = adb('shell', 'wm', 'size').decode()
    dims = re.search(r'Physical size: (\d+)x(\d+)', raw_size)
    width, height = sorted(map(int, dims.groups()), reverse=True)
    pid = adb('shell', 'pidof', 'dev.juying.app').decode().strip()
    marks = []

    def mark(name):
        stamp = float(adb('shell', 'date', '+%s.%N').decode().strip())
        marks.append({'label': name, 'timestamp': stamp})
        print(name, flush=True)

    def shot(name):
        (out / (name + '.png')).write_bytes(adb('exec-out', 'screencap', '-p'))

    def scroll():
        for up in [True] * args.repeats + [False] * args.repeats:
            y1, y2 = (0.8, 0.3) if up else (0.3, 0.8)
            adb('shell', 'input', 'swipe', str(int(width * .5)), str(int(height * y1)),
                str(int(width * .5)), str(int(height * y2)), '420')
            time.sleep(.3)

    with (out / 'frames.log').open('wb') as log:
        collector = subprocess.Popen([args.adb, 'logcat', '-v', 'epoch', '-T', '1', '--pid=' + pid,
                                      '-s', 'aino-perf:I', '*:S'], stdout=log)
        try:
            # Positions from the actual 1200 logical-pixel navigation layout.
            adb('shell', 'input', 'swipe', str(int(width * .35)), str(int(height * .054)),
                str(int(width * .35)), str(int(height * .054)), '150')
            time.sleep(2)
            mark('home_idle')
            time.sleep(3)
            shot('home')
            mark('home_scroll')
            scroll()
            mark('charts_load')
            adb('shell', 'input', 'swipe', str(int(width * .649)), str(int(height * .054)),
                str(int(width * .649)), str(int(height * .054)), '150')
            time.sleep(3)
            shot('charts')
            mark('charts_scroll')
            scroll()
            mark('end')
        finally:
            collector.terminate()
            collector.wait()
    (out / 'markers.json').write_text(json.dumps(marks, indent=2) + '\n')
    rows = []
    for line in (out / 'frames.log').read_text(errors='replace').splitlines():
        if 'total_us=' not in line:
            continue
        row = {key: int(value) for key, value in re.findall(r'(\w+)=(\d+)', line)}
        row['timestamp'] = float(line.split()[0])
        rows.append(row)
    summary = {}
    for a, b in zip(marks, marks[1:]):
        selected = [row for row in rows if a['timestamp'] <= row['timestamp'] < b['timestamp']]
        result = {'frames': len(selected)}
        for key in ('total_us', 'ui_us', 'image_us', 'blur_us', 'fill_us', 'text_us',
                    'shadow_us', 'copy_us', 'lock_us', 'post_us', 'rows_px', 'scaled_px'):
            samples = sorted(row[key] for row in selected if key in row)
            if samples:
                result[key] = {'median': statistics.median(samples),
                               'p95': samples[int(.95 * (len(samples) - 1))]}
        if selected and 'scaled_px' in selected[0]:
            total = sum(row['scaled_px'] + row['rows_px'] for row in selected)
            result['scaled_pixel_fraction'] = sum(row['scaled_px'] for row in selected) / max(1, total)
        summary[a['label']] = result
    (out / 'summary.json').write_text(json.dumps(summary, indent=2) + '\n')
    print(json.dumps(summary, indent=2))


if __name__ == '__main__':
    main()
