#!/usr/bin/env python3
"""Hardware test: sets the generator up over its USB drive, captures its composite output with an
oscilloscope and checks the signal. Prints PASS / FAIL per check; exit code 1 if anything fails.

  hwtest.py                 all tests (the board restarts a few times)
  hwtest.py --only ttx,std  only these tests (std = all the std-... ones)
  hwtest.py --self-check    puts known faults in with adv_regs: the test must notice every one
  hwtest.py --list

Needs: composite output into 75 ohm at the scope (Siglent SDS824X HD), the board's USB on this computer or
on one reachable by ssh, and the sds800-composite-capture scripts. Addresses go in hwtest.json next to this
file (not in the repository):
  {"capture_tool": "/path/to/composite-capture", "ssh": "user@host" or "", "uf2": "../build/pico5644.uf2",
   "setup": "how the signal gets to the scope, printed with the results"}

The expected values come from the standards, the PM5644 ROM data and tools/make_extra.py, never from
earlier captures of this generator. A pattern is chosen at power-up only, so for the pattern tests the
board is restarted by flashing `uf2` again. The board's own SETTINGS.TXT is saved first and put back
at the end, also after an error or Ctrl-C.
"""
import argparse, contextlib, io, json, os, re, subprocess, sys, tempfile, time
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
CONF = os.path.join(HERE, 'hwtest.json')
KEEP = os.path.join(HERE, '..', 'build', 'hwtest')          # settings backup, captures of failed tests

# ---------------------------------------------------------------- the board

REMOTE = r'''
set -u; LABEL=PICO5644
dev() { lsblk -rno NAME,LABEL | awk -v l="$1" '$2==l{print $1; exit}'; }
mnt() { local d m; d=$(dev "$1"); [ -n "$d" ] || return 1; m=$(lsblk -rno MOUNTPOINT /dev/$d | head -1)
  if [ -z "$m" ]; then m=$HOME/hwtest-mnt; mkdir -p "$m"; sudo -n mount -o uid=$(id -u),gid=$(id -g) /dev/$d "$m" >/dev/null 2>&1 ||
    m=$(udisksctl mount -b /dev/$d | sed 's/.* at //; s/\.$//'); fi; echo "$m"; }
unm() { sudo -n umount -l "$1" 2>/dev/null || true; }
wait_for() { for i in $(seq 60); do M=$(mnt "$1") && [ -n "$M" ] && return 0; sleep .5; done; echo "no $1 drive" >&2; exit 1; }
'''


class Board:
    def __init__(self, conf):
        self.ssh, self.uf2 = conf.get('ssh', ''), os.path.join(HERE, conf.get('uf2', '../build/pico5644.uf2'))
        os.makedirs(KEEP, exist_ok=True)
        self.backup = os.path.join(KEEP, 'SETTINGS.before.TXT')
        if os.path.exists(self.backup):                      # an earlier run was cut off: that one is the user's
            print('using the settings saved by an interrupted run')
        else:
            b = self.run('wait_for $LABEL; cat "$M/SETTINGS.TXT"')
            if not b.strip():
                sys.exit('SETTINGS.TXT is empty or missing on the board')
            open(self.backup, 'wb').write(b)
        self.orig = open(self.backup, 'rb').read()
        self.last, self.pattern = None, None

    def run(self, script, data=b'', timeout=90):
        cmd = ['ssh', '-o', 'BatchMode=yes', self.ssh, 'bash -c ' + "'" + (REMOTE + script).replace("'", "'\\''") + "'"] \
            if self.ssh else ['bash', '-c', REMOTE + script]
        p = subprocess.run(cmd, input=data, capture_output=True, timeout=timeout)
        if p.returncode:
            raise RuntimeError('board: ' + p.stderr.decode(errors='replace')[-300:])
        return p.stdout

    def text(self, change):
        t = self.orig.decode('utf-8')
        base = dict(standard='pal', start_pattern='0', snow='off', teletext='on', teletext_mode='serial', captions='on', cgms='copy-free',
                    cgms_aspect='4:3', wss='off', output='composite', standard_cycle='0', subcarrier_ppm='0', subcarrier_phase='0',
                    chroma_delay='0', h_shift='0', output_gain='0', adv_regs='', picture_field_lines_pal='312', picture_field_lines_ntsc='261')
        base.update({k: 'off' for k in re.findall(r'(?m)^(wss_\w+)=', t)})
        base.update(change)
        for k, v in base.items():
            t, n = re.subn(rf'(?m)^{k}=[^\r\n]*', lambda m: f'{k}={v}', t)
            if not n:
                t = t.rstrip('\r\n') + f'\r\n{k}={v}\r\n'
        return t.encode()

    def write(self, data):
        if data != self.last:
            self.run('T=$(mktemp); cat > $T; [ -s $T ] || exit 1; wait_for $LABEL; cp $T "$M/SETTINGS.TXT"; sync; cmp $T "$M/SETTINGS.TXT"; rm $T', data)
            self.last = data
            time.sleep(4)                                    # read 1.5 s after the last write; then the scope settles

    def set(self, pattern=0, **change):
        """Settings over a fixed base. Restarts the board when the pattern has to change."""
        data = self.text(dict(change, start_pattern=str(pattern)))
        restart = pattern != self.pattern
        self.write(data)
        if restart:
            self.restart()
            self.pattern = pattern

    def restart(self):
        self.run(r'''T=$(mktemp); cat > $T; [ -s $T ] || exit 1; wait_for $LABEL; printf 'BOOTSEL\r\n' > "$M/BOOTSEL.TXT"; sync; sleep 1; unm "$M"
                 wait_for RP2350; cp $T "$M/"; sync; sleep 1; unm "$M"; rm $T; wait_for $LABEL''', open(self.uf2, 'rb').read())
        time.sleep(4)

    def version(self):
        return self.run('wait_for $LABEL; cat "$M/VERSION.TXT"').decode()

    def busy(self):
        """Keep writing a file on the drive in the background for 25 s, then delete it."""
        s = 'wait_for $LABEL; F="$M/HWTEST.TMP"; [ -e "$F" ] && exit 1; end=$((SECONDS+25)); while [ $SECONDS -lt $end ]; do head -c 200000 /dev/urandom > "$F"; sync; done; rm "$F"; sync'
        return subprocess.Popen((['ssh', '-o', 'BatchMode=yes', self.ssh, "bash -c '" + (REMOTE + s).replace("'", "'\\''") + "'"]
                                 if self.ssh else ['bash', '-c', REMOTE + s]), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    def restore(self):
        self.last = None
        self.write(self.orig)
        if self.pattern is not None:
            self.restart()                                   # back to the user's own start pattern
        got = self.run('wait_for $LABEL; cat "$M/SETTINGS.TXT"')
        if got != self.orig:
            raise RuntimeError(f'SETTINGS.TXT was not restored; your copy is {self.backup}')
        os.remove(self.backup)
        print('board settings restored and checked')


# ---------------------------------------------------------------- one capture

class Shot:
    """An analysed capture. Levels are in mV from blanking."""
    def __init__(self, raw, meta, analyse):
        self.raw, self.meta = raw, meta
        self.v, self.dt = raw * meta['gain'] + meta['offset'], meta['dt']
        self.r, self.t = analyse.analyse(self.v, self.dt)
        self.pal625 = self.r['standard'].startswith('625')
        self.f = self.r.get('carrier_MHz', 4.43 if self.pal625 else 3.58) * 1e6

    def rows(self, field, lines):                           # line numbers run through both fields; the tool's own
        t = self.t                                           # field column counts fields as recorded, so it is not used
        ok = np.isin(t['line'], list(lines)) & np.isfinite(t['fall'])
        return np.flatnonzero(ok & (t['fall'] + 64e-6 / self.dt < len(self.v)))

    def level(self, t0, t1, where):
        """Mean luma t0..t1 us after 0H, over {field: lines}: whole carrier cycles, and the mean over lines
        (not the median) takes out what is left of the subcarrier, which repeats every 2 or 4 lines."""
        n = max(1, int((t1 - t0) * 1e-6 * self.f)) / self.f
        k = np.arange(int(round(n / self.dt))) + (t0 * 1e-6 / self.dt)
        out = [self.v[(self.t['fall'][i] + k).astype(int)].mean() - self.t['blank'][i] for f, l in where.items() for i in self.rows(f, l)]
        if not out:
            raise RuntimeError('none of the lines wanted are in the capture')
        blank = np.mean([self.v[(self.t['fall'][i] + np.arange(8.3e-6, 8.9e-6, self.dt) / self.dt).astype(int)].mean() - self.t['blank'][i]
                           for f, l in where.items() for i in self.rows(f, l)])
        return 1e3 * float(np.mean(out) - blank)

    def chroma(self, t0, t1, where):
        """Chroma against the burst: U + jV with the burst at 180 deg (NTSC) or +-135 deg (PAL), burst peak = 1."""
        def dem(i, a, b):
            k = np.arange(int((self.t['fall'][i] * self.dt + a * 1e-6) / self.dt), int((self.t['fall'][i] * self.dt + b * 1e-6) / self.dt))
            w = np.hanning(len(k)); x = self.v[k]
            return 2 * ((x - np.average(x, weights=w)) * w * np.exp(-2j * np.pi * self.f * k * self.dt)).sum() / w.sum()
        out = []
        for f, l in where.items():
            q = self.rows(f, l)
            for i, j in zip(q[:-1], q[1:]):
                if self.t['line'][j] != self.t['line'][i] + 1:
                    continue
                b, c = dem(i, 6.0, 7.6), dem(i, t0, t1)
                if self.r.get('pal'):
                    up = np.angle(dem(j, 6.0, 7.6) / b) > 0    # +135 now, 225 on the next line
                    z = c / b * np.exp(1j * np.radians(135 if up else -135))
                    out.append(z if up else np.conj(z))
                else:
                    out.append(-c / b)
        return complex(np.median(np.real(out)), np.median(np.imag(out)))

    def data(self, kind):
        return [d for d in self.r['data'] if d['kind'] == kind]


# ---------------------------------------------------------------- checks

class Results:
    def __init__(self):
        self.bad = self.n = 0
        self.name, self.failed = '', []

    def ok(self, what, good, got='', want=''):
        self.n += 1
        if not good:
            self.bad += 1; self.failed.append(f'{self.name}: {what}')
        print(f"  {'PASS' if good else 'FAIL'}  {what:44s} {got}" + (f'   (want {want})' if want else ''), flush=True)

    def near(self, what, got, want, tol, unit='', nd=1):
        self.ok(what, got is not None and abs(got - want) <= tol, f'{got:.{nd}f} {unit}' if got is not None else 'none', f'{want:.{nd}f} +-{tol:g}')


L525, L625 = 4.5e6 / 286, 15625.0
STD = {   # carrier, PAL switch, 625 lines, setup (IRE)
    'pal': (4433618.75, True, True, 0), 'pal-n': (3582056.25, True, True, 0), 'ntsc': (315e6 / 88, False, False, 7.5),
    'ntsc-j': (315e6 / 88, False, False, 0), 'ntsc-443': (4433618.75, False, False, 7.5),
    'pal-m': (3575611.49, True, False, 7.5), 'pal-60': (4433618.75, True, False, 0)}
MID = {True: {1: range(100, 160), 2: range(413, 473)}, False: {1: range(80, 130), 2: range(343, 393)}}
BOX = {True: {1: range(179, 196), 2: range(492, 509)}, False: {1: range(153, 167), 2: range(415, 429)}}     # PM5644 ROM: 177..197, 151..168
TTX_LINES = set(range(7, 23)) | set(range(320, 336))


def scale(std):
    """mV per IRE / percent of white above blanking, black level in mV."""
    k = 7.0 if STD[std][3] == 0 and std != 'ntsc-j' else 100 / 14 / 1.0
    return k, STD[std][3] * k


def sync_colour(s, R, std):
    f, pal, l625, setup = STD[std]
    r = s.r
    R.ok('lines / fields', r['standard'] == ('625/50' if l625 else '525/60') and r['interlaced'], r['standard'] + (' interlaced' if r['interlaced'] else ' not interlaced'))
    R.near('line period', r['H_us'], 1e6 / (L625 if l625 else L525), .004, 'us', 4)
    R.near('sync width', r['sync_us'], 4.7, .2, 'us', 2)
    R.near('subcarrier cycles per line', r.get('cycles_per_line'), f / (L625 if l625 else L525), .002, '', 4)
    R.near('burst swing', r.get('burst_swing_deg'), 90 if pal else 0, 4, 'deg')
    for w in r['warnings']:
        R.ok('capture warning', False, w)


def drawn(s, R, l625):
    want = {1: '23-310', 2: '336-623'} if l625 else {1: '22-263', 2: '284-525'}     # 525: 21 and 283 carry data
    for f in (1, 2):
        got = s.r['drawn'].get(f, {}).get('always', 'none')
        R.ok(f'picture lines, field {f}', got == want[f], got, want[f])


def half_lines(s, R, l625):
    """PM5644 ROM: PAL 23 right half, 623 left half; NTSC 263 left half (283 carries CGMS-A here)."""
    for f, n, right in ((1, 23, 1), (2, 623, 0)) if l625 else ((1, 263, 0),):
        q = s.rows(f, [n])
        pk = lambda a, b: 1e3 * np.median([np.ptp(np.convolve(s.v[int(s.t['fall'][i] + a * 1e-6 / s.dt):int(s.t['fall'][i] + b * 1e-6 / s.dt)], np.ones(12) / 12, 'valid')) for i in q])
        L, Rr = pk(12, 36), pk(45, 60)
        R.ok(f'line {n}: {"right" if right else "left"} half only', len(q) > 0 and (Rr if right else L) > 300 and (L if right else Rr) < 60, f'left {L:.0f}, right {Rr:.0f} mV p-p')


def levels(s, R, std):
    """PM5644: white is the bar below the upper text box, black the strip at the centre cross; box from the ROM."""
    k, black = scale(std); l625 = STD[std][2]
    a = 9.78 if l625 else 9.04
    lo = s.level(a + 346 / 13.5, a + 356 / 13.5, BOX[l625])
    # same columns, some lines higher: the black column above the cross (ROM: code 16)
    up = s.level(a + 346 / 13.5, a + 356 / 13.5, {1: range(140, 150), 2: range(453, 463)} if l625 else {1: range(119, 129), 2: range(381, 391)})
    R.near('black level', up, black, 9, 'mV')
    want = {True: -35.0, False: -(16 - 4.5) / 219 * (100 - STD[std][3]) * k}[l625]
    R.near('PM5644 box below the cross, from black', lo - up, want, 8, 'mV')


def ttx(s, R, when=''):
    d = s.data('teletext'); on = {x['line'] for x in d}
    R.ok('teletext on lines 7-22, 320-335' + when, on == TTX_LINES, f'{len(on & TTX_LINES)} of 32 lines')
    e = sum(x['errors'] > 0 for x in d)
    R.ok('teletext packets without errors' + when, d and not e, f'{len(d) - e} of {len(d)}')
    if d:
        R.near('teletext level' + when, float(np.median([x['level_mV'] for x in d])), 462, 90, 'mV', 0)
    return {m.group(1) for x in d if (m := re.match(r'page (\w+),.*header', x['title']))}


def no_data(s, R, kinds, when=''):
    for k in kinds:
        R.ok(f'no {k}{when}', not s.data(k), f'{len(s.data(k))} found')


def cap(R, s, line=21):
    d = [x for x in s.data('closed captions') if x['line'] == line]
    R.ok('captions on line 21, no errors', d and not any(x['errors'] for x in d), f'{len(d)} fields')


# ---------------------------------------------------------------- tests: name, pattern, function(board, shoot, R)

def t_standard(std):
    def f(b, shoot, R):
        b.set(standard=std); s = shoot(std)
        sync_colour(s, R, std); l625 = STD[std][2]
        drawn(s, R, l625); half_lines(s, R, l625); levels(s, R, std)
        if l625:
            ttx(s, R); no_data(s, R, ['closed captions', 'CGMS-A', 'WSS'])
        else:
            no_data(s, R, ['teletext', 'WSS']); cap(R, s)
            R.ok('CGMS-A on lines 20 and 283, checksum right', {x['line'] for x in s.data('CGMS-A')} == {20, 283} and not any(x['errors'] for x in s.data('CGMS-A')),
                 str(sorted({x['line'] for x in s.data('CGMS-A')})))
    return f


# EN 300 294 table 1, b0..b3 in the order they are sent
WSS = {'4:3': '0001', '14:9-letterbox': '1000', '14:9-letterbox-top': '0100', '16:9-letterbox': '1101', '16:9-letterbox-top': '0010',
       '>16:9-letterbox': '1011', '14:9-full': '0111', '16:9-full': '1110'}


def t_wss(b, shoot, R):
    for name, bits in WSS.items():
        flags = name == '16:9-full'                          # with this one also film (b4), surround (b11), copyright (b12)
        b.set(standard='pal', wss=name, **(dict(wss_film='on', wss_surround='on', wss_copyright='on') if flags else {}))
        d = shoot('wss').data('WSS'); want = bits + ('1000000110' if flags else '0' * 10)
        got = d[0]['title'].split()[-1] if d else 'none'
        R.ok(f'wss={name}' + (' + film, surround, copyright' if flags else ''), d and got == want and not any(x['errors'] for x in d), got, want)


def t_cgms(b, shoot, R):
    for asp, copy, want in (('4:3', 'copy-free', '00000000'), ('16:9', 'copy-never', '10000011')):
        b.set(standard='ntsc', cgms=copy, cgms_aspect=asp)
        d = shoot('cgms').data('CGMS-A'); got = d[0]['title'].split()[-1][:8] if d else 'none'
        R.ok(f'CGMS-A {asp} {copy}, checksum right', d and got == want and not any(x['errors'] for x in d), got, want)


def t_ttx(b, shoot, R):
    """Teletext must survive every switch, and stay away where it does not belong."""
    b.set(standard='pal'); p1 = ttx(shoot('ttx'), R, ', start'); time.sleep(3)
    p2 = ttx(shoot('ttx'), R, ', later')
    R.ok('pages move on', p1 and p2 and p1 != p2, f'{sorted(p1)} then {sorted(p2)}')
    b.set(standard='ntsc'); no_data(shoot('ttx'), R, ['teletext'], ' in NTSC')
    b.set(standard='pal'); ttx(shoot('ttx'), R, ', back from NTSC')
    b.set(standard='pal', teletext='off'); no_data(shoot('ttx'), R, ['teletext'], ' with teletext=off')
    b.set(standard='pal', teletext='on'); ttx(shoot('ttx'), R, ', on again')
    b.set(standard='pal', snow='on'); s = shoot('ttx')
    R.ok('snow: no burst', s.r.get('colour') == 'no burst', str(s.r.get('colour')))
    b.set(standard='pal'); ttx(shoot('ttx'), R, ', after snow')
    b.set(standard='pal', teletext_mode='parallel'); ttx(shoot('ttx'), R, ', parallel mode')


def t_drive(b, shoot, R):
    """Video while the computer writes to the drive, and teletext after it."""
    b.set(standard='pal'); p = b.busy(); time.sleep(1.5)
    s = shoot('drive'); going = p.poll() is None
    err = p.communicate(timeout=120)[1]
    R.ok('the drive was busy during the capture', going and p.returncode == 0,
         'still writing' if going else 'finished too early ' + err.decode(errors='replace')[-100:])
    sync_colour(s, R, 'pal'); drawn(s, R, True)
    time.sleep(6); ttx(shoot('drive'), R, ', after the copy')


def t_pluge(b, shoot, R):
    for std in ('pal', 'ntsc'):
        b.set(6, standard=std); s = shoot('pluge'); l625 = std == 'pal'; k, black = scale(std)
        t0, t1 = (10.5, 62.5) if l625 else (9.4, 62.05)      # make_extra.py: 7 equal parts, -d, +d, white in parts 2, 4, 6
        w = (t1 - t0) / 7; L = {1: range(278, 304), 2: range(591, 617)} if l625 else {1: range(236, 256), 2: range(499, 519)}
        v = [s.level(t0 + (i + .25) * w, t0 + (i + .75) * w, L) for i in range(7)]
        d = 14.0 if l625 else 4 * k
        R.near(f'{std}: black', v[2], black, 9, 'mV')
        R.near(f'{std}: bar below black', v[1] - (v[0] + v[2]) / 2, -d, 5, 'mV')
        R.near(f'{std}: bar above black', v[3] - (v[2] + v[4]) / 2, d, 5, 'mV')
        R.near(f'{std}: white', v[5], 100 * k, 50, 'mV', 0)


def t_bars(b, shoot, R):
    """Pattern 5, 100/0/75/0. Chroma is taken against the burst, so cable and scope losses drop out."""
    rgb = dict(yellow=(1, 1, 0), cyan=(0, 1, 1), green=(0, 1, 0), magenta=(1, 0, 1), red=(1, 0, 0), blue=(0, 0, 1))
    for std in ('pal', 'ntsc', 'pal-n', 'pal-m'):
        b.set(5, standard=std); s = shoot('bars'); l625 = STD[std][2]; k, black = scale(std)
        t0, t1 = (10.5, 62.5) if l625 else (9.4, 62.05); w = (t1 - t0) / 8
        burst = 150.0 if l625 else 20 * k                    # peak
        for i, (n, c) in enumerate(rgb.items(), 1):
            y = .299 * c[0] + .587 * c[1] + .114 * c[2]
            want = .75 * (100 - STD[std][3]) * k * complex(.493 * (c[2] - y), .877 * (c[0] - y)) / burst
            got = s.chroma(t0 + (i + .3) * w, t0 + (i + .7) * w, MID[l625])
            amp, hue = abs(got) / abs(want), np.degrees(np.angle(got / want))
            R.ok(f'{std}: {n}', abs(amp - 1) <= .04 and abs(hue) <= 3, f'saturation {100 * amp:.1f} %, hue {hue:+.1f} deg', '100 +-4 %, 0 +-3 deg')


def t_picture(b, shoot, R):
    """Pattern 16 is not interlaced: 312 / 261 lines per field."""
    for std, n in (('pal', 312), ('ntsc', 261)):
        b.set(16, standard=std); s = shoot('picture')
        R.ok(f'{std}: not interlaced', not s.r['interlaced'])
        R.near(f'{std}: lines per field', float(np.median(s.r['lines_per_field'])), n, .01, '', 2)
    b.set(16, standard='pal')
    d = shoot('picture').data('teletext')
    R.ok('teletext on the picture page', d and not any(x['errors'] for x in d), f'{len(d)} packets, {len({x["line"] for x in d})} lines')


TESTS = [(f'std-{x}', t_standard(x)) for x in STD] + [('wss', t_wss), ('cgms', t_cgms), ('ttx', t_ttx), ('drive', t_drive),
         ('pluge', t_pluge), ('bars', t_bars), ('picture', t_picture)]

# Faults put in with adv_regs, and a word from the check that has to fail
FAULTS = [('luma clipped at black', dict(standard='ntsc', adv_regs='0x82|0x80'), lambda s, R: levels(s, R, 'ntsc'), 'box'),
          ('luma clipped at black', dict(standard='pal', adv_regs='0x82|0x80'), lambda s, R: levels(s, R, 'pal'), 'box'),
          ("encoder's own PAL N mode", dict(standard='pal-n', adv_regs='0x80|0x02'), lambda s, R: sync_colour(s, R, 'pal-n'), 'swing'),
          ('subcarrier 60 ppm off', dict(standard='pal', subcarrier_ppm='60'), lambda s, R: sync_colour(s, R, 'pal'), 'subcarrier'),
          ('teletext gone', dict(standard='pal', adv_regs='0xC9=0x00'), lambda s, R: ttx(s, R), 'teletext on lines'),
          ('one teletext line gone', dict(standard='pal', adv_regs='0xCC&0xFE'), lambda s, R: ttx(s, R), 'teletext on lines'),
          ('no setup in NTSC', dict(standard='ntsc', adv_regs='0x82&0xF7'), lambda s, R: levels(s, R, 'ntsc'), 'black level')]


def self_check(b, shoot, R):
    missed = 0
    for name, change, check, word in FAULTS:
        for fault in (False, True):
            b.set(**(change if fault else {k: v for k, v in change.items() if k == 'standard'}))
            q = Results(); q.name = name
            with contextlib.redirect_stdout(io.StringIO()):
                check(shoot('fault'), q)
            seen = any(word in x for x in q.failed)
            good = seen if fault else not q.bad
            missed += not good
            print(f"  {'PASS' if good else 'FAIL'}  {name} ({change['standard']}), {'with' if fault else 'without'} the fault: "
                  + (f'noticed: {q.failed}' if q.bad else 'nothing found'), flush=True)
    return missed


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--only', default=''); ap.add_argument('--self-check', action='store_true'); ap.add_argument('--list', action='store_true')
    a = ap.parse_args()
    if a.list:
        print('\n'.join(n for n, _ in TESTS)); return 0
    if not os.path.exists(CONF):
        sys.exit(f'{CONF} is missing; see the top of this script')
    conf = json.load(open(CONF)); sys.path.insert(0, conf['capture_tool'])
    import analyse, scope
    host = conf.get('scope') or json.load(open(os.path.join(conf['capture_tool'], 'settings.json')))['host']
    R, t0, last = Results(), time.time(), {}
    want = [x for x in a.only.split(',') if x]
    todo = [(n, f) for n, f in TESTS if not want or n in want or n.split('-')[0] in want]
    if not todo:
        sys.exit('no such test; see --list')
    b = Board(conf); sc = scope.Scope(host)

    def shoot(name):
        log = io.StringIO()
        with contextlib.redirect_stdout(log):
            raw, meta = scope.capture_frames(sc, conf.get('channel', 1), 'free')
        if 'NOT RESTORED' in log.getvalue():
            print('  scope: ' + log.getvalue().strip())
        last.update(raw=raw, meta=meta)
        s = Shot(raw, meta, analyse); return s
    try:
        print(b.version().splitlines()[0])
        if conf.get('setup'):
            print('setup: ' + conf['setup'])
        if a.self_check:
            return 1 if self_check(b, shoot, R) else 0
        for n, f in todo:
            R.name, before, t = n, R.bad, time.time()
            print(f'\n{n}', flush=True)
            try:
                f(b, shoot, R)
            except (RuntimeError, OSError, subprocess.TimeoutExpired, analyse.NoVideo) as e:
                R.ok('test ran', False, f'{type(e).__name__}: {e}')
            if R.bad > before and last:                      # the last capture of a failed test, to look at
                np.savez_compressed(os.path.join(KEEP, n + '.npz'), raw=last['raw'], meta=json.dumps(dict(last['meta'], source=n)))
            print(f'  {time.time() - t:.0f} s')
    finally:
        sc.close()
        b.restore()
    print(f'\n{R.n - R.bad} of {R.n} checks passed in {(time.time() - t0) / 60:.1f} min')
    for x in R.failed:
        print('  FAIL ' + x)
    return 1 if R.bad else 0


if __name__ == '__main__':
    sys.exit(main())
