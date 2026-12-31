#!/usr/bin/env python3
"""Tool change tests for the virtual machine, with the macros of flexihal_atc.

    python3 flexihal/machine/test.py                   all tests
    python3 flexihal/machine/test.py fetch no_reply    some of them
    python3 flexihal/machine/test.py --macros <folder> with the macros of this folder

Every test starts a new Bill Mill, or AltMill where its name says so. Needs only Python 3.8.
"""
import argparse, base64, json, os, queue, shutil, socket, struct, subprocess, sys, tempfile, threading, time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
SPEED = 5               # times real time
X_SAFE = -80.71         # P200: from here the spindle does not touch the carousel
FAULT = {'none': 0, 'no reply': 1, 'stuck': 2, 'alarm': 3, 'late busy': 4}
SENSOR = {'drawbar closed': 5, 'tool present': 6}


class WebSocket:
    def __init__(self, port, path):
        self.s = socket.create_connection(('localhost', port))
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(f'GET {path} HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                       f'Sec-WebSocket-Key: {key}\r\nSec-WebSocket-Version: 13\r\n\r\n'.encode())
        self.buffer = b''
        while b'\r\n\r\n' not in self.buffer:
            self._more()
        self.buffer = self.buffer.split(b'\r\n\r\n', 1)[1]

    def _more(self):
        data = self.s.recv(65536)
        if not data:
            raise ConnectionError
        self.buffer += data

    def _take(self, n):
        while len(self.buffer) < n:
            self._more()
        data, self.buffer = self.buffer[:n], self.buffer[n:]
        return data

    def receive(self):
        n = self._take(2)[1] & 127
        if n > 125:
            n = int.from_bytes(self._take(2 if n == 126 else 8), 'big')
        return self._take(n).decode(errors='replace')

    def send(self, text):
        data = text.encode()
        assert len(data) < 126
        mask = os.urandom(4)
        self.s.sendall(bytes([0x81, 0x80 | len(data)]) + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(data)))


class Machine:
    def __init__(self, options, data, model):
        with socket.socket() as s:
            s.bind(('localhost', 0))
            port = s.getsockname()[1]
        self.model, self.output, self.events, self.crashes, self.answers = model, [], [], [], queue.Queue()
        self.state, self.max_x_low = None, -1e9
        self.process = subprocess.Popen([options.simulator, '--machine', model, '--data', data, '--web', str(port), '-t', str(SPEED)],
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL)
        for _ in range(200):
            try:
                self.page = WebSocket(port, '/machine')
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise RuntimeError('The simulator does not start')
        threading.Thread(target=self._read_page, daemon=True).start()
        self.wait(lambda s: True)
        self.sender = WebSocket(port, '/')
        threading.Thread(target=self._read_sender, daemon=True).start()
        # While the startup line runs P200, the controller drops what is sent
        for _ in range(30):
            self.sender.send('G4 P0\n')
            try:
                self.answers.get(timeout=1)
                break
            except queue.Empty:
                pass
        time.sleep(0.2)

    def close(self):
        self.process.terminate()
        self.process.wait()

    def _read_page(self):
        try:
            while True:
                m = json.loads(self.page.receive() or '{}') # empty before the first report
                if 'event' in m:
                    (self.crashes if m['crash'] else self.events).append(m['event'])
                elif 'p' in m:
                    self.state = m
                    if m['p'][2] < -40:
                        self.max_x_low = max(self.max_x_low, m['p'][0])
        except (ConnectionError, OSError):
            pass

    def _read_sender(self):
        rest = ''
        try:
            while True:
                *lines, rest = (rest + self.sender.receive()).split('\n')
                for line in filter(None, map(str.strip, lines)):
                    self.output.append(line)
                    if line == 'ok' or line.startswith(('error:', 'ALARM:')):
                        self.answers.put(line)
        except (ConnectionError, OSError):
            pass

    def wait(self, condition, seconds=60):
        end = time.time() + seconds
        while not (self.state and condition(self.state)):
            if time.time() > end or self.process.poll() is not None:
                raise AssertionError(f'timeout, last state {self.state}')
            time.sleep(0.02)

    def do(self, line, seconds=60):
        """Send a line and return its answer"""
        while not self.answers.empty():
            self.answers.get()
        self.sender.send(line + '\n')
        try:
            return self.answers.get(timeout=seconds)
        except queue.Empty:
            raise AssertionError(f'no answer to {line}')

    def ok(self, *lines):
        for line in lines:
            answer = self.do(line)
            assert answer == 'ok', f'{line}: {answer}'

    def change(self, tool, answer='ok'):
        """Tn M6, until the machine is idle"""
        before = len(self.output)
        result = self.do(f'T{tool} M6')
        time.sleep(0.2)
        self.wait(lambda s: s['state'] in ('Idle', 'Alarm'))
        if answer == 'ok':
            assert result == 'ok', f'T{tool} M6: {result}'
            assert self.state['tool'] == self.state['ctool'] == tool, f'T{tool} M6: T{self.state["tool"]} is in the spindle'
        else:
            # The plugin stops the controller with a reset, the ok is then of the startup line
            stopped = any('[MSG:Stop]' in line for line in self.output[before:])
            assert result != 'ok' or stopped, f'T{tool} M6 did not fail'
        return result

    def ready(self):
        """Home, then what the startup line does"""
        self.ok('$H', 'G65 P200', 'G4 P0')

    def fault(self, name):
        self.page.send(f'carousel {FAULT[name]}')
        self.wait(lambda s: s['carousel']['fault'] == FAULT[name])

    def said(self, text):
        assert any(text in line for line in self.output), f'the controller did not report "{text}"'

    def no_crash(self):
        assert not self.crashes, f'crash: {self.crashes}'

    def stayed_out(self):
        self.no_crash()
        assert self.max_x_low < X_SAFE + 1, f'the spindle went to X{self.max_x_low} at the height of the pockets'


# ── Tests ────────────────────────────────────────────────────────────────────
TESTS = {}


KNOWN = {}


def test(f):
    TESTS[f.__name__] = f
    return f


def known_problem(reason):
    """The test fails with the macros of flexihal_atc as they are, which is not counted as a failure"""
    def mark(f):
        KNOWN[f.__name__] = reason
        return f
    return mark


@test
def fetch(m):
    """Tools go from and to their pockets, and get a length offset"""
    m.ready()
    for tool in (1, 5, 99, 13, 0):
        m.change(tool)
    m.wait(lambda s: s['carousel']['slide'] == 0 and s['carousel']['idle'])
    assert m.state['at'] == START, f'the tools are not where they were: {m.state["at"]}'
    m.no_crash()


@test
def tool_present(m):
    """The tool present sensor only follows a holder in the spindle, not the drawbar"""
    m.ready()
    seen, sensor = [], SENSOR['tool present']
    done = threading.Event()

    def watch():
        last = None
        while not done.is_set():
            if m.state is not last:
                last = m.state
                seen.append((last['sensors'][sensor], last['tool'], last['drawbar'], last['p'][2]))
            time.sleep(0.001)
    thread = threading.Thread(target=watch)
    thread.start()
    try:
        for tool in (1, 5, 0):
            m.change(tool)
    finally:
        done.set()
        thread.join()
    bottom = min(z for *_, z in seen)
    assert any(d == 1 and not on for on, _, d, _ in seen), 'never off with the drawbar open'
    for on, tool, drawbar, z in seen:
        assert on or not tool, f'off with T{tool} in the spindle'
        assert not on or tool or z < bottom + 1.1, f'on with an empty spindle at Z{z}, drawbar {drawbar}'
    m.no_crash()


@test
def altmill_tool_present(m):
    """The same with the rack of the AltMill"""
    tool_present(m)


@test
def altmill_fetch(m):
    """The same with the rack of the AltMill"""
    m.ready()
    before = m.state['at']
    for tool in (1, 5, 99, 0):
        m.change(tool)
    assert m.state['at'] == before
    m.no_crash()


@test
def program(m):
    """demo.nc: three tools in one program"""
    m.ready()
    before = len(m.output) # without homing, the first line was refused
    assert m.do('$F=demo.nc') == 'ok'
    m.wait(lambda s: s['tool'] == 3 and s['rpm'], 200)
    m.wait(lambda s: s['state'] == 'Idle' and not s['rpm'], 200)
    assert not [line for line in m.output[before:] if line.startswith(('error', 'ALARM'))], m.output[-10:]
    m.no_crash()


@test
def hand_loaded(m):
    """A tool without a pocket: waits for the operator, and the other tool goes back first"""
    m.ready()
    m.change(1)
    m.sender.send('T12 M6\n')
    m.wait(lambda s: s['tool'] == 0 and s['state'] in ('Hold', 'Tool'), 60)
    m.page.send('button 1')
    m.wait(lambda s: s['drawbar'] == 1)
    m.page.send('tool 12 -1')
    m.wait(lambda s: s['tool'] == 12)
    m.page.send('button 0')
    m.wait(lambda s: s['drawbar'] == 0)
    m.page.send('control start')
    m.wait(lambda s: s['ctool'] == 12 and s['state'] == 'Idle')
    m.no_crash()


@test
def not_homed(m):
    """M6 without homing is refused"""
    x = m.state['p'][0]
    m.change(1, 'fails')
    assert m.state['p'][0] == x
    m.no_crash()


@test
def homing_required(m):
    """Jogs and $X are refused until the machine is homed, then a jog stops at the keepout"""
    x = m.state['p'][0]
    assert m.do('$J=G91 X10 F1000') == 'error:8'
    assert m.do('$X') == 'error:46'
    assert m.state['p'][0] == x and not m.state['carousel']['homed']
    m.ready()
    m.ok('$J=G91 X900 F8000')
    m.wait(lambda s: s['state'] == 'Idle' and abs(s['p'][0] + 60) < 0.1, 20)
    m.no_crash()


@test
def home(m):
    """X homes at the left, away from the carousel, and the startup line homes the carousel"""
    m.do('$H')
    m.wait(lambda s: s['state'] == 'Idle')
    assert abs(m.state['p'][0] + 618) < 0.1 and abs(m.state['p'][2] + 2) < 0.1, f'home is at {m.state["p"]}'
    m.ok('G53 G0 X-300 Z-10', 'G4 P0')
    m.wait(lambda s: abs(s['p'][0] + 300) < 0.1 and abs(s['p'][2] + 10) < 0.1, 10)
    assert m.state['carousel']['homed'], 'the carousel is not homed'


@test
def no_reply(m):
    """RS485 is disconnected"""
    m.ready()
    m.fault('no reply')
    m.change(1, 'fails')
    m.stayed_out()


@test
def carousel_stuck(m):
    """The carousel stops during a move and never reads idle"""
    m.ready()
    m.fault('stuck')
    m.change(1, 'fails')
    m.said('Timeout waiting for coil 1')
    m.stayed_out()


@test
def carousel_alarm(m):
    """The PicoHAL goes into alarm during a move"""
    m.ready()
    m.fault('alarm')
    start = time.time()
    m.change(1, 'fails')
    assert time.time() - start < 10, 'the alarm is only seen as a timeout'
    m.said('P201: carousel alarm')
    assert m.state['carousel']['alarm']
    m.stayed_out()


@test
def late_busy(m):
    """The PicoHAL still reads idle for 0.3 s after a command"""
    m.ready()
    m.fault('late busy')
    m.change(5)
    m.no_crash()


@test
def no_air(m):
    """The drawbar does not open. No tool may be picked up or reported"""
    m.ready()
    m.page.send('air 0')
    m.change(1, 'fails')
    assert m.state['tool'] == 0


@test
def no_air_return(m):
    """The drawbar does not open to return a tool, which stays in the spindle"""
    m.ready()
    m.change(1)
    m.page.send('air 0')
    m.change(5, 'fails')
    m.no_crash()
    assert m.state['tool'] == 1


def stuck_in_carousel(m):
    """The drawbar does not open to return T1, which stops the machine in the pocket. Then the air is back"""
    m.ready()
    m.change(1)
    m.ok('G53 G0 Y0', 'G4 P0') # at the limit of the keepout zone, which covers all of Y
    m.page.send('air 0')
    m.change(5, 'fails')
    m.said('spindle is in the carousel')
    m.page.send('air 1')


def leave_carousel(m):
    m.ok('G53 G1 X-80.71 F2000', 'G53 G0 Z0', 'G4 P0', 'G65 P200', 'G4 P0')
    m.change(5)
    m.change(1)
    m.no_crash()


@test
def recover(m):
    """After a stop in the carousel: out in X, up, and G65 P200"""
    stuck_in_carousel(m)
    leave_carousel(m)


@test
def refused_in_carousel(m):
    """M6 and $TCRETURN are refused in the carousel, and the steps of the message lead out"""
    stuck_in_carousel(m)
    m.change(5, 'fails')
    m.do('$TCRETURN')
    m.wait(lambda s: sum('[MSG:Error: ATC: the spindle is in the carousel' in line for line in m.output) == 2)
    m.no_crash()
    assert m.state['tool'] == 1
    m.ok('$X', 'M960 P0')
    leave_carousel(m)


@test
def keepout_stays_off(m):
    """$X and M960 P0 right after a refused M6 or $TCRETURN: the keepout stays off"""
    stuck_in_carousel(m)
    for command in ('T5 M6', '$TCRETURN') * 3:
        before = len(m.output)
        m.sender.send(command + '\n')
        m.wait(lambda s: 'error:253' in m.output[before:])
        m.sender.send('$X\nM960 P0\n') # at once, as a button of a sender does
        time.sleep(0.2)
        keepout = [line for line in m.output if 'ATCi keepout' in line][-1]
        assert 'disabled' in keepout, f'after {command}: {keepout}'
    m.ok('G4 P0')
    leave_carousel(m)


@test
def keepout_edge(m):
    """M6 and P200 work where the keepout stops a jog, and up to where it lets G-code go"""
    m.ready()
    m.do('$J=G53 G90 X-30 F5000')
    m.wait(lambda s: s['state'] == 'Idle' and abs(s['p'][0] + 60) < 0.6, 30)
    for x in (None, -59.6):
        if x:
            m.ok(f'G53 G0 X{x}')
        before = len(m.output)
        m.ok('G65 P200', 'G4 P0')
        assert not any('spindle is in the carousel' in line for line in m.output[before:]), f'P200 did not home the carousel at X{m.state["p"][0]}'
        m.change(1 if x else 5)
    m.no_crash()


@test
def keepout_diagonal(m):
    """A diagonal jog into the keepout also stops at the end of the other axes"""
    m.ready()
    for z in (-600, 50): # steep, to stop before the toolsetter
        m.ok('G53 G0 Z-50', 'G53 G0 X-300 Y-60', 'G4 P0', f'$J=G53 G90 X-30 Z{z} F5000')
        time.sleep(0.2)
        m.wait(lambda s: s['state'] == 'Idle')
        x, _, height = m.state['p']
        assert -160.1 < height < 0.1 and x < -59.4, f'the jog to Z{z} went to X{x} Z{height}'
    m.no_crash()


@test
def keepout_probe(m):
    """Probing with the keepout on and probe moves limited to the travel ($65=2)"""
    m.ready()
    m.ok('$65=2', 'G53 G0 X-100 Y-20', 'G53 G0 Z-50', 'G4 P0', 'G91 G38.3 Z-5 F500', 'G90')
    answer = m.do('G91 G38.3 X60 F500')
    assert answer == 'ALARM:2', f'a probe move into the keepout: {answer}'
    m.no_crash()


@test
def inside_zone(m):
    """M6 and carousel homing are refused inside the keepout zone, also in inches and with the limits swapped"""
    m.do('$684=0')
    m.do('$686=-60')
    m.ready()
    for unit, x in (('G21', '-58'), ('G20', '-2.2')):
        m.ok('M960 P0', unit, f'G53 G0 X{x}', 'G4 P0', 'G65 P200')
        m.said('spindle is in the carousel, which')
        m.output.clear()
        m.change(1, 'fails')
        m.said('the spindle is in the carousel')
        m.output.clear()
        m.ok('$X', 'G21', 'M960 P0', 'G53 G0 X-300', 'G4 P0')
    m.no_crash()


@test
def empty_pocket(m):
    """The tool is not in its pocket"""
    m.ready()
    m.page.send('tool 2 0')
    m.change(2, 'fails')
    m.said('no tool')
    m.no_crash()


@test
def drawbar_sensor_stuck(m):
    """The drawbar closed sensor stays off"""
    m.ready()
    m.page.send(f'force {SENSOR["drawbar closed"]} 0')
    m.change(1, 'fails')
    m.said('drawbar sensor still reads open')


@test
def motion_control(m):
    """Jerk control, G64 and the speed limit of arcs are on"""
    m.ready()
    m.ok('$800', '$801', '$802', 'G64 P0.05', '$G', 'G61')
    for text in ('$800=8000', '$801=8000', '$802=5000', ' G64 '):
        m.said(text)
    # At R2 the limit is 40 mm/s, without it 63 mm/s is reached
    m.ok('G53 G0 X-400 Y-160', 'G4 P0', 'G91', 'F6000')
    start = time.time()
    m.ok(*['G2 X0 Y0 I2 J0'] * 40, 'G4 P0', 'G90')
    seconds = (time.time() - start) * SPEED
    assert seconds > 40 * 2 * 3.1416 * 2 / 40, f'40 circles took only {seconds:.1f} s'
    m.no_crash()


# ── Run ──────────────────────────────────────────────────────────────────────
START = [1, 2, 3, 4, 5, 6, 7, 8, 0, 9, 0, 14]


def new_machine(options, folder, model):
    """Data of a machine that was only set up, to copy"""
    data = os.path.join(folder, model)
    m = Machine(options, data, model)
    m.close()
    if model == 'billmill' and options.macros:
        there = {name.lower(): name for name in os.listdir(os.path.join(data, 'sd'))}
        for name in os.listdir(options.macros):
            shutil.copy(os.path.join(options.macros, name), os.path.join(data, 'sd', there.get(name.lower(), name)))
    return data


def run(options, folder, templates, name):
    f = TESTS[name]
    data = os.path.join(folder, name)
    shutil.copytree(templates['altmill' if name.startswith('altmill') else 'billmill'], data)
    m, problem = None, None
    try:
        m = Machine(options, data, 'altmill' if name.startswith('altmill') else 'billmill')
        f(m)
    except AssertionError as e:
        problem = str(e) or 'failed'
    finally:
        if m:
            m.close()
    known = KNOWN.get(name)
    text = f'{"known" if problem and known else "FAIL " if problem else "ok   "} {name:22} {f.__doc__}'
    if problem:
        text += f'\n       {problem}'
    if known:
        text += f'\n       Known problem{"" if problem else ", which did not happen"}: {known}'
    if m and (problem and not known or options.verbose):
        text += ''.join(f'\n       | {line}' for line in m.output[-15:] + m.events + ['CRASH: ' + c for c in m.crashes])
    print(text, flush=True)
    return problem is None or known is not None


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('tests', nargs='*', help=', '.join(TESTS))
    parser.add_argument('--simulator', default=os.path.join(HERE, '../../build-flexihal/grblHAL_sim'))
    parser.add_argument('--macros', help='folder with macros to test in place of those of flexihal_atc')
    parser.add_argument('-j', type=int, default=max(1, (os.cpu_count() or 2) - 1), help='tests at the same time')
    parser.add_argument('-v', '--verbose', action='store_true', help='show the output of the controller')
    options = parser.parse_args()
    unknown = set(options.tests) - set(TESTS)
    if unknown:
        parser.error('no such test: ' + ', '.join(unknown))
    options.simulator = os.path.abspath(options.simulator)

    with tempfile.TemporaryDirectory(prefix='sim') as folder:
        templates = {model: new_machine(options, folder, model) for model in ('billmill', 'altmill')}
        with ThreadPoolExecutor(options.j) as pool:
            results = list(pool.map(lambda name: run(options, folder, templates, name), options.tests or TESTS))
    print(f'{sum(results)} of {len(results)} as expected')
    return 0 if all(results) else 1


if __name__ == '__main__':
    sys.exit(main())
