#!/usr/bin/env python3
"""Records the tool changes of the Bill Mill for billmill.html, from the simulator in real time.

    python3 flexihal/machine/preview/record.py          writes billmill.json, takes about 3 minutes

Needs a built simulator, see --simulator. Runs the macros of flexihal_atc as they are.
"""
import argparse, json, os, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import test  # noqa: E402  the automatic tests next door know how to start and drive the machine

test.SPEED = 1

# Chapter, camera, lines. G54 is the front left top corner of the plate
JOB = [
    ('Fetch T1', 'rack', ['T1 M6']),
    ('Mill', 'work', ['G54 G90 G21', 'G0 X145 Y42', 'G0 Z5', 'M3 S18000', 'G1 Z-5 F600', 'G1 X152 Y49 F1500', 'G1 X138', 'G1 Y35', 'G1 X152',
                      'G1 Y49', 'G1 X166 Y63', 'G1 X124', 'G1 Y21', 'G1 X166', 'G1 Y63', 'G0 Z15', 'M5']),
    ('Swap T1 for T5', 'rack', ['T5 M6']),
    ('Drill', 'work', ['G0 X50 Y42', 'G0 Z2', 'M3 S6000', 'G1 Z-6 F300', 'G0 Z15', 'M5']),
    ('Swap T5 for the probe', 'rack', ['T99 M6']),
    ('Probe', 'work', ['G0 X100 Y80', 'G0 Z10', 'G38.2 Z-5 F300', 'G0 Z15']),
    ('Return the probe', 'rack', ['T0 M6']),
]


class Recorder(test.Machine):
    """Keeps every report with the time it came"""
    def _read_page(self):
        self.reports = []
        try:
            while True:
                m = json.loads(self.page.receive() or '{}')
                if 'machine' in m:
                    self.sizes = m['machine']
                elif 'event' in m:
                    (self.crashes if m['crash'] else self.events).append(m['event'])
                elif 'p' in m:
                    self.reports.append((time.monotonic(), m))
                    self.state = m
        except (ConnectionError, OSError):
            pass


def steps(reports, sizes):
    """What happens in a tool change, in words, from what the machine did"""
    out = []
    tools, setter, pockets = [t['id'] for t in sizes['tools']], sizes['setter']['x'], sizes['rack']['pockets']
    pocket = lambda angle: round(angle / 360 * pockets) % pockets + 1
    measured = None
    for i in range(1, len(reports)):
        (_, a), (t, b) = reports[i - 1], reports[i]
        ca, cb = a['carousel'], b['carousel']
        name = lambda m: f'T{m["tool"]}'
        if ca['slide'] <= 0 < cb['slide']:
            out.append((t, 'The carousel slides forward, under the spindle'))
        if ca['slide'] >= 1 > cb['slide']:
            out.append((t, 'The carousel slides back, out of the way'))
        if ca['angle'] != cb['angle'] and cb['slide'] == 1 and reports[i - 2][1]['carousel']['angle'] == ca['angle']:
            j = i
            while j + 1 < len(reports) and (reports[j + 1][1]['carousel']['angle'] != reports[j][1]['carousel']['angle']):
                j += 1
            out.append((t, f'The wheel turns to pocket {pocket(reports[j][1]["carousel"]["angle"])}'))
        if a['drawbar'] == 0 < b['drawbar'] and not b['tool']:
            out.append((t, 'The drawbar opens, the spindle is empty'))
        if a['tool'] and not b['tool']:
            out.append((t, f'The drawbar opens, {name(a)} stays in pocket {b["at"][tools.index(a["tool"])]}'))
        if b['tool'] and not a['tool']:
            out.append((t, f'The spindle is down on {name(b)}, the drawbar closes'))
        if b['tool'] and abs(b['p'][0] - setter) < 0.1 and b['tool'] != measured:
            measured = b['tool']
            out.append((t, f'The toolsetter measures the length of {name(b)}'))
    return out


def pack(reports, start, end):
    """Frames [ms, x, y, z, drawbar, rpm, index in states, slide, angle], and the states"""
    states, frames = [], []
    for t, m in reports:
        state = {k: m[k] for k in ('state', 'tool', 'loose', 'ctool', 'link', 'at', 'sensors')}
        state['idle'] = m['carousel']['idle']
        if state not in states:
            states.append(state)
        frame = [round((t - start) * 1000), *(round(v, 2) for v in m['p']), m['drawbar'], round(m['rpm']), states.index(state),
                 round(m['carousel']['slide'], 4), m['carousel']['angle']]
        if frames and frame[0] - frames[-1][0] > 60:   # nothing changed until now
            frames.append([frame[0] - 16, *frames[-1][1:]])
        if frames and frame[0] <= frames[-1][0]:
            frames[-1] = frame
        else:
            frames.append(frame)
    frames.append([end, *frames[-1][1:]])

    limits = (0, .03, .03, .03, .02, 100, 0, .001, .15)
    kept, first = [frames[0]], 0
    for i in range(2, len(frames)):
        a, b = frames[first], frames[i]
        def off(f):
            k = (f[0] - a[0]) / (b[0] - a[0])
            return f[6] != a[6] or any(abs(a[n] + (b[n] - a[n]) * k - f[n]) > limits[n] for n in (1, 2, 3, 4, 5, 7, 8))
        if any(off(f) for f in frames[first + 1:i]):
            first = i - 1
            kept.append(frames[first])
    return states, kept + [frames[-1]]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--simulator', default=os.path.join(HERE, '../../../build-flexihal/grblHAL_sim'))
    options = parser.parse_args()
    options.simulator, options.macros = os.path.abspath(options.simulator), None

    with tempfile.TemporaryDirectory(prefix='sim') as folder:
        m = Recorder(options, test.new_machine(options, folder, 'billmill'), 'billmill')
        try:
            m.ready()
            m.ok('G53 G0 X-300 Y-155', 'G4 P0')
            m.wait(lambda s: s['state'] == 'Idle' and s['carousel']['slide'] == 0)
            begin, marks = len(m.reports) - 1, []
            start = time.monotonic()
            for name, camera, lines in JOB:
                time.sleep(0.8)
                marks.append((time.monotonic(), name, camera, lines[0]))
                print(name, flush=True)
                m.ok(*lines, 'G4 P0')
                m.wait(lambda s: s['state'] == 'Idle' and s['carousel']['idle'])
            time.sleep(1.5)
            end = round((time.monotonic() - start) * 1000)
            reports = [(max(t, start), r) for t, r in m.reports[begin:]]
        finally:
            m.close()
    m.no_crash()

    ms = lambda t: round((t - start) * 1000)
    states, frames = pack(reports, start, end)
    result = {
        'machine': m.sizes, 'fixture': reports[0][1]['fixture'], 'end': end,
        'chapters': [[ms(t) if i else 0, name, camera, line if 'M6' in line else ''] for i, (t, name, camera, line) in enumerate(marks)],
        'events': [[ms(t), text] for t, text in steps(reports, m.sizes)],
        'states': states, 'frames': frames
    }
    with open(os.path.join(HERE, 'billmill.json'), 'w') as f:
        json.dump(result, f, separators=(',', ':'))
    print(f'{end / 1000:.0f} s, {len(frames)} frames of {len(reports)}')
    for t, text in result['events']:
        print(f'{t / 1000:7.1f} {text}')


if __name__ == '__main__':
    main()
