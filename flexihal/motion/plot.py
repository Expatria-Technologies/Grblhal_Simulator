#!/usr/bin/env python3
"""Plots position, velocity, acceleration and jerk of an axis, from the step pulses of the simulator.

    plot.py --sim build-flexihal/grblHAL_sim --set 120=500 --set 800=5000 "G1 X50 F6000"
    plot.py --log steps.log --steps-per-mm 200

See "Plotting the motion" in ../README.md. Needs numpy and matplotlib.
"""
import argparse, os, re, subprocess, sys, tempfile
import numpy as np
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt

SEGMENT = 0.01          # s, differences are taken over this time. Longer than a segment of the core (1 ms), whose steps are too few
JERK_SEGMENTS = 3       # jerk is averaged over these, a single one mostly shows the rounding to whole steps
AXES = 'XYZ'
CURVES = (('Position', 'mm', '#f47230'), ('Velocity', 'mm/s', '#257de0'),
          ('Acceleration', 'mm/s²', '#6a4ce2'), ('Jerk', 'mm/s³', '#00b894'))
INK, MUTED, GRID, OTHER = '#191919', '#666666', '#e6e6e6', '#9c9c9c'


def simulate(sim, settings, gcode, optional=()):
    """Runs the G-code on a controller with new settings. Returns the step log and all settings."""
    lines = ['$X'] + [f'${n}={v}' for n, v in settings] + gcode + ['G4 P0.1']
    with tempfile.TemporaryDirectory() as folder:
        log = os.path.join(folder, 'steps.log')
        try:
            out = subprocess.run([os.path.abspath(sim), '-t', '0', '-n', '-b', '/dev/null', '-e', 'EEPROM.DAT', '--steps', log],
                                 input='\n'.join(lines + ['$$']) + '\n\x06', cwd=folder, capture_output=True, text=True, timeout=600)
        except (OSError, subprocess.TimeoutExpired) as e:
            sys.exit(f'{sim}: {e}')
        if out.returncode or 'GrblHAL' not in out.stdout:
            sys.exit(f'{sim} failed:\n{out.stdout}{out.stderr}')
        # What comes before the greeting is about the new EEPROM
        text = out.stdout.split('GrblHAL', 1)[1]
        replies = re.findall(r'^(ok|error:\d+)', text, re.M)
        for line, reply in zip(lines, replies):
            if reply != 'ok' and line in optional:
                # The controller refuses everything after an error, so start again without them
                return simulate(sim, [s for s in settings if '$' + '='.join(s) not in optional], gcode)
            if reply != 'ok':
                sys.exit(f'{sim}: {line} was refused with {reply}')
        if 'ALARM' in text or len(replies) <= len(lines):
            sys.exit(f'{sim} did not finish:\n{text}')
        values = {int(n): float(v) for n, v in re.findall(r'^\$(\d+)=(-?[\d.]+)\s*$', text, re.M)}
        return read_log(log), values


def read_log(name):
    with open(name) as f:
        head = re.match(r'# (\d+) ticks per second', f.readline())
        if not head:
            sys.exit(f'{name} is not a step log')
        lines = f.read().splitlines()
    if not lines:
        sys.exit('Nothing has moved')
    steps = np.array([line.split() for line in lines], dtype=np.int64)
    return (steps[:, 0] - steps[0, 0]) / int(head[1]), steps[:, 1], steps[:, 2]


def busiest_axis(log):
    return max(range(len(AXES)), key=lambda axis: np.count_nonzero(log[1] & (1 << axis)))


def curves(log, axis, steps_per_mm):
    """(time, value) of position, velocity, acceleration and jerk"""
    time, axes, negative = log
    bit = 1 << axis
    mine = (axes & bit) != 0
    if not mine.any():
        sys.exit(f'{AXES[axis]} has not moved')
    t = time[mine]
    x = np.cumsum(np.where(negative[mine] & bit, -1, 1)) / steps_per_mm
    # Standing still before and after, so that the start and the stop are in the plot
    pad = 8 * SEGMENT
    t = np.concatenate(([-pad - 1, t[0] - 1e-6], t, [t[-1] + 1e-6, time[-1] + pad + 1]))
    x = np.concatenate(([0, 0], x, [x[-1], x[-1]]))
    grid = np.arange(-pad, time[-1] + pad, SEGMENT)
    p = np.interp(grid, t, x)
    v = np.diff(p) / SEGMENT
    a = np.diff(v) / SEGMENT
    j = (a[JERK_SEGMENTS:] - a[:-JERK_SEGMENTS]) / (JERK_SEGMENTS * SEGMENT)
    return [(grid, p), (grid[:-1] + SEGMENT / 2, v), (grid[1:-1], a),
            (grid[1:1 + len(j)] + JERK_SEGMENTS * SEGMENT / 2, j)]


def window(curve, start, end):
    t, y = curve
    use = (t >= start) & (t <= end)
    if not use.any():
        sys.exit('There is no motion between --from and --to')
    return t[use], y[use]


def extremes(y):
    low, high = y.min(), y.max()
    peaks = [v for v in (high, low) if abs(v) > 0.02 * max(abs(low), abs(high))]
    return ', '.join(f'{v:.4g}' if abs(v) < 1000 else f'{v:.0f}' for v in peaks) or '0'


def clean(ax):
    ax.grid(color=GRID, lw=.6)
    ax.set_axisbelow(True)
    ax.axhline(0, color='#bbbbbb', lw=1)
    for spine in ax.spines.values():
        spine.set_visible(False)


def panels(data, other, limits, names, title):
    fig, axs = plt.subplots(4, 1, figsize=(10, 10), sharex=True, dpi=160)
    for i, (ax, (name, unit, _)) in enumerate(zip(axs, CURVES)):
        clean(ax)
        if other:
            ax.plot(*other[i], color=OTHER, lw=1.5, label=names[1])
        ax.plot(*data[i], color='#257de0', lw=2, label=names[0])
        text = f'{name}, {unit}   (peak {extremes(data[i][1])})'
        if i in limits:
            number, value = limits[i]
            text += f'   dashed: ${number}={value:g}'
            for y in (-value, value):
                ax.axhline(y, color=INK, lw=1, ls=(0, (4, 3)))
        ax.set_title(text, loc='left', fontsize=10, color=INK)
    if other:
        axs[0].legend(frameon=False)
    axs[-1].set_xlabel('Time, s')
    fig.suptitle(title, x=.01, ha='left', fontweight='bold', fontsize=12)
    fig.tight_layout()
    return fig


def overlay(data, limits, title):
    fig, ax = plt.subplots(figsize=(12, 6), dpi=160)
    clean(ax)
    # Different heights, so that the curves do not cover each other
    for i, ((name, unit, color), (t, y), height) in enumerate(zip(CURVES, data, (.7, 1, .8, .6))):
        text = f'{name}, {unit} (peak {extremes(y)}'
        if i in limits:
            text += f', ${limits[i][0]}={limits[i][1]:g}'
        ax.plot(t, y / (abs(y).max() or 1) * height, color=color, lw=2, label=text + ')')
    ax.set_yticks([])
    ax.set_xlabel('Time, s')
    ax.legend(frameon=False, loc='upper center', bbox_to_anchor=(.5, -.1), ncol=2)
    ax.set_title(title + '   each curve at its own scale', loc='left', fontweight='bold', fontsize=12)
    fig.tight_layout()
    return fig


def main():
    parser = argparse.ArgumentParser(description='Plots the motion of an axis from the step pulses of the simulator')
    parser.add_argument('gcode', nargs='?', help='a G-code file, or G-code with ; between the lines')
    parser.add_argument('--sim', help='the simulator to run it on')
    parser.add_argument('--compare', metavar='SIM', help='a second simulator, drawn in gray')
    parser.add_argument('--set', action='append', default=[], metavar='N=VALUE', help='a setting, e.g. 120=500. The others have the defaults of the core')
    parser.add_argument('--log', help='plot a file written with --steps instead')
    parser.add_argument('--steps-per-mm', type=float, help='for --log')
    parser.add_argument('--axis', type=str.upper, choices=list(AXES), help='the one with the most steps by default')
    parser.add_argument('--overlay', action='store_true', help='all four in one chart')
    parser.add_argument('--from', dest='start', type=float, default=-1, help='s, 0 is the first step')
    parser.add_argument('--to', dest='end', type=float, default=1e9, help='s')
    parser.add_argument('-o', '--output', default='motion.png', help='motion.png by default')
    args = parser.parse_args()

    limits, other = {}, None
    if args.log:
        if not args.steps_per_mm or args.gcode or args.sim or args.compare or args.set:
            parser.error('--log needs --steps-per-mm, and no G-code, --sim, --compare or --set')
        log, scale = read_log(args.log), args.steps_per_mm
        axis = AXES.index(args.axis) if args.axis else busiest_axis(log)
        title = os.path.basename(args.log)
    else:
        if not args.gcode or not args.sim:
            parser.error('give G-code and --sim, or --log')
        if args.compare and args.overlay:
            parser.error('--compare does not work with --overlay')
        if os.path.exists(args.gcode):
            with open(args.gcode) as f:
                gcode = [line.strip() for line in f if line.strip()]
            title = os.path.basename(args.gcode)
        else:
            gcode = [line.strip() for line in args.gcode.split(';') if line.strip()]
            title = args.gcode
        settings = [s.lstrip('$').split('=', 1) for s in args.set]
        if any(len(s) != 2 for s in settings):
            parser.error('--set needs N=VALUE')
        log, values = simulate(args.sim, settings, gcode)
        axis = AXES.index(args.axis) if args.axis else busiest_axis(log)
        scale = values[100 + axis]
        limits = {i: (n + axis, values[n + axis]) for i, n in ((2, 120), (3, 800)) if n + axis in values}
        if args.compare:
            # A build without jerk control does not have $800 to $802
            jerk = [f'${n}={v}' for n, v in settings if n in ('800', '801', '802')]
            log2, _ = simulate(args.compare, settings, gcode, jerk)
            other = [window(c, args.start, args.end) for c in curves(log2, axis, scale)]

    data = [window(c, args.start, args.end) for c in curves(log, axis, scale)]
    title = f'{AXES[axis]} axis: {title}'
    print(f'{title}\n  Time: {log[0][-1]:.3f} s' + (f', {args.compare}: {log2[0][-1]:.3f} s' if other else ''))
    for (name, unit, _), (_, y) in zip(CURVES, data):
        print(f'  {name}: {y.min():.4g} to {y.max():.4g} {unit}')

    plt.rcParams.update({'text.color': INK, 'axes.labelcolor': MUTED, 'xtick.color': MUTED, 'ytick.color': MUTED})
    fig = overlay(data, limits, title) if args.overlay else panels(data, other, limits, (args.sim, args.compare), title)
    fig.savefig(args.output)
    print(f'  {args.output}')


if __name__ == '__main__':
    main()
