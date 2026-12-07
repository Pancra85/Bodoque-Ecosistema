"""
Simulador del motor de voz del Modonje (src/formant.cpp + src/speech.cpp).

Reproduce en la computadora el mismo cálculo que hace el RP2040 (en punto
flotante en vez de enteros, pero con las mismas escalas y ganancias), para
escuchar y medir las sílabas sin cargar el firmware.

Uso:
    python tools/voz_sim.py            -> genera tools/wav/viejo.wav, nuevo.wav
                                          y una .wav por sílaba de cada versión,
                                          e imprime los niveles medidos.

"viejo" = consonantes como estaban antes del rediseño.
"nuevo" = consonantes con banco de filtros de ruido, ruido a pulsos y
          transiciones lineales (lo que tiene el firmware ahora).
"""
import math
import os
import sys
import wave

import numpy as np

FS = 44100.0
BLOCK = 64
BMS = BLOCK * 1000.0 / FS

# ---------------------------------------------------------------------
# Constantes compartidas con el firmware
# ---------------------------------------------------------------------
F4_HZ, B4_HZ = 3300.0, 250.0
VOICE_GAIN = 17000.0
FRIC_GAIN_OLD = 150000.0
OUTPUT_BOOST = 2.5
PITCH_GLIDE_MS = 15.0
COMP_F1_LOW, COMP_F1_HIGH, COMP_MAX_DB = 300.0, 700.0, 5.0
OPEN_QUOTIENT = 0.6
HP_A = 31847 / 32768.0
SOFT_KNEE, SOFT_RANGE = 22000.0, 32767.0 - 22000.0

B1_HZ, B2_HZ, B3_HZ = 80.0, 90.0, 150.0
MIN_VOWEL_MS, RELEASE_MS = 80.0, 40.0

# ---- Nuevo: banco de filtros del ruido y ruido a pulsos ----
# (estos valores son los que se copian a formant.cpp)
FRIC_GAIN_NEW = 60000.0
LO_BW = 300.0               # banda grave: sigue al F2 del tramo (locus)
MID_HZ, MID_BW = 2700.0, 500.0  # banda media: sh
HI_HZ, HI_BW = 5500.0, 1800.0   # banda aguda: s, t
PULSE_DEPTH = 0.7           # cuánto baja el ruido con la glotis cerrada (si hay voz)
# Normalización: con amplitud 1 cada banda da el mismo nivel que la aguda
# (medido con ruido blanco; depende del ancho de banda, no del centro).
LO_NORM, MID_NORM, BY_NORM = 2.44, 1.88, 0.354

# ---- Nasales ----
# AN = cantidad de nasalidad (0..1, se desliza como los formantes):
#  - par nasal (Klatt): resonancia en FNP y anti-resonancia que va de FNP
#    (AN = 0, se anulan) a FNZ_ON (AN = 1): da el murmullo grave.
#  - muesca de lugar: anti-resonancia angosta + resonancia del mismo centro;
#    el ancho de la anti-resonancia va de NOTCH_BW_OFF (AN = 0, se anulan)
#    a NOTCH_BW_ON (AN = 1). Centro: ~1000 Hz en la m, ~2000 Hz en la n.
# Con AN = 0 el firmware no calcula ninguno de los cuatro filtros.
FNP, BNP = 270.0, 200.0
FNZ_ON, BNZ = 450.0, 100.0
NOTCH_BW_ON, NOTCH_BW_OFF = 100.0, 500.0


class AntiRes:
    """Anti-resonador (el inverso de Res.set): y = A'·x + B'·x1 + C'·x2"""

    def __init__(self):
        self.a, self.b, self.c = 1.0, 0.0, 0.0
        self.x1 = self.x2 = 0.0

    def set(self, f, bw):
        r = math.exp(-math.pi * bw / FS)
        C = -r * r
        B = 2 * r * math.cos(2 * math.pi * f / FS)
        A = 1 - B - C
        self.a, self.b, self.c = 1 / A, -B / A, -C / A

    def run(self, x):
        a, b, c, x1, x2 = self.a, self.b, self.c, self.x1, self.x2
        y = np.empty_like(x)
        for n in range(len(x)):
            y[n] = a * x[n] + b * x1 + c * x2
            x2 = x1
            x1 = x[n]
        self.x1, self.x2 = x1, x2
        return y


def glide_coef(ms):
    return 1.0 if ms <= 0 else 1.0 - math.exp(-BMS / ms)


class Res:
    """Resonador de 2 polos: y = a·x + b·y1 + c·y2"""

    def __init__(self):
        self.a = self.b = self.c = 0.0
        self.y1 = self.y2 = 0.0

    def set(self, f, bw):
        r = math.exp(-math.pi * bw / FS)
        C = -r * r
        B = 2 * r * math.cos(2 * math.pi * f / FS)
        self.a, self.b, self.c = 1 - B - C, B, C

    def set_peak(self, f, bw):
        r = math.exp(-math.pi * bw / FS)
        C = -r * r
        w = 2 * math.pi * f / FS
        B = 2 * r * math.cos(w)
        re = 1 - B * math.cos(w) - C * math.cos(2 * w)
        im = B * math.sin(w) + C * math.sin(2 * w)
        self.a, self.b, self.c = math.sqrt(re * re + im * im), B, C

    def run(self, x):
        a, b, c, y1, y2 = self.a, self.b, self.c, self.y1, self.y2
        y = np.empty_like(x)
        for n in range(len(x)):
            v = a * x[n] + b * y1 + c * y2
            y2 = y1
            y1 = v
            y[n] = v
        self.y1, self.y2 = y1, y2
        return y


FREQ_KEYS = ("F1", "F2", "F3", "B1", "B2", "B3", "AN")


class Synth:
    def __init__(self, new, seed=1):
        self.new = new
        self.cur = dict(f0=120, F1=700, F2=1300, F3=2500, B1=80, B2=90, B3=150,
                        AV=0, AH=0, AF=0, FF=5000, BF=2000,
                        ALo=0, AMid=0, AHi=0, ABy=0, AN=0, FNotch=1000)
        self.tgt = dict(self.cur)
        self.rNP, self.rNZ = Res(), AntiRes()
        self.rNP.set(FNP, BNP)
        self.rNotchP, self.rNotchZ = Res(), AntiRes()
        self.notchF = 1000.0
        self.nasalOn = False
        self.kFreq = self.kAmp = 1.0
        self.r = [Res() for _ in range(4)]
        self.r[3].set(F4_HZ, B4_HZ)
        self.rFric = Res()
        self.rLo, self.rMid, self.rHi = Res(), Res(), Res()
        self.phase = 0
        self.tilt = 0.0
        self.lastNoise = 0.0
        self.rng = np.random.default_rng(seed)
        self.avQ = self.ahQ = self.afQ = 0.0
        self.tick = 0
        self.comp = 1.0
        # rampa lineal de formantes (nuevo)
        self.rampLeft = 0
        self.rampStep = {k: 0.0 for k in FREQ_KEYS}
        self.rampTgt = {k: 0.0 for k in FREQ_KEYS}
        self.rampMs = -1.0

    def set_target(self, p, freq_ms, amp_ms):
        self.tgt = dict(p)
        self.kAmp = glide_coef(amp_ms)
        if not self.new:
            self.kFreq = glide_coef(freq_ms)
            return
        # Rampa lineal: si el objetivo cambió, se recalcula el paso para
        # llegar en freq_ms (o en lo que quedaba, si es un ajuste chico de
        # la misma rampa: así las perillas no la frenan).
        changed = any(abs(p[k] - self.rampTgt[k]) > 0.5 for k in FREQ_KEYS)
        if not changed:
            return
        if self.rampLeft > 0 and freq_ms == self.rampMs:
            n = self.rampLeft
        else:
            n = max(1, int(round(freq_ms / BMS)))
        self.rampMs = freq_ms
        for k in FREQ_KEYS:
            self.rampTgt[k] = p[k]
            self.rampStep[k] = (p[k] - self.cur[k]) / n
        self.rampLeft = n

    def render(self):
        cur, tgt = self.cur, self.tgt
        cur["f0"] += (tgt["f0"] - cur["f0"]) * glide_coef(PITCH_GLIDE_MS)
        if self.new:
            if self.rampLeft > 0:
                self.rampLeft -= 1
                for k in FREQ_KEYS:
                    cur[k] = self.rampTgt[k] if self.rampLeft == 0 else cur[k] + self.rampStep[k]
        else:
            for k in FREQ_KEYS:
                cur[k] += (tgt[k] - cur[k]) * self.kFreq
        for k in ("AV", "AH", "AF"):
            cur[k] += (tgt[k] - cur[k]) * self.kAmp
        for k in ("FF", "BF", "ALo", "AMid", "AHi", "ABy"):
            cur[k] = tgt[k]

        self.tick += 1
        if self.tick % 2 == 0 or self.tick == 1:
            self.r[0].set(cur["F1"], cur["B1"])
            self.r[1].set(cur["F2"], cur["B2"])
            self.r[2].set(cur["F3"], cur["B3"])
            if self.new:
                self.rLo.set_peak(tgt["F2"], LO_BW)
                self.rMid.set_peak(MID_HZ, MID_BW)
                self.rHi.set_peak(HI_HZ, HI_BW)
            elif tgt["AF"] > 0 or self.afQ > 0:
                self.rFric.set_peak(cur["FF"], cur["BF"])
            t = min(1, max(0, (COMP_F1_HIGH - cur["F1"]) / (COMP_F1_HIGH - COMP_F1_LOW)))
            self.comp = 10 ** (COMP_MAX_DB * t / 20)

        n = np.arange(1, BLOCK + 1)
        av1, ah1, af1 = (min(1, max(0, cur[k])) for k in ("AV", "AH", "AF"))
        av = self.avQ + (av1 - self.avQ) * n / BLOCK
        ah = self.ahQ + (ah1 - self.ahQ) * n / BLOCK
        af = self.afQ + (af1 - self.afQ) * n / BLOCK
        self.avQ, self.ahQ, self.afQ = av1, ah1, af1

        inc = int(cur["f0"] * 4294967296.0 / FS)
        ph = (self.phase + inc * n) % 4294967296
        self.phase = int(ph[-1])
        t = (ph / 4294967296.0) / OPEN_QUOTIENT
        g = np.where(t < 1, 32768.0 * (2 * t - 3 * t * t), 0.0)
        tilt = np.empty(BLOCK)
        tl = self.tilt
        for i in range(BLOCK):
            tl += (g[i] - tl) * 0.5
            tilt[i] = tl
        self.tilt = tl

        noise = self.rng.integers(-16384, 16384, BLOCK).astype(float)
        if self.new:
            closed = t >= 1
            noise = noise * (1 - PULSE_DEPTH * np.minimum(1, av) * closed)

        src = tilt * av + noise * ah
        v = src
        if self.new:
            # Nasalidad: solo se calcula mientras AN > 0.
            an = cur["AN"]
            if tgt["AN"] > 0:
                self.notchF = tgt["FNotch"]  # el centro de la muesca se mantiene al salir
            on = an > 0.001
            if on:
                if not self.nasalOn:
                    for r in (self.rNP, self.rNotchP):
                        r.y1 = r.y2 = 0.0
                    for r in (self.rNZ, self.rNotchZ):
                        r.x1 = r.x2 = 0.0
                self.rNZ.set(FNP + an * (FNZ_ON - FNP), BNP + an * (BNZ - BNP))  # con AN = 0 se anula con la resonancia
                self.rNotchP.set(self.notchF, NOTCH_BW_OFF)
                self.rNotchZ.set(self.notchF, NOTCH_BW_OFF + an * (NOTCH_BW_ON - NOTCH_BW_OFF))
                v = self.rNotchZ.run(self.rNotchP.run(self.rNZ.run(self.rNP.run(v))))
            self.nasalOn = on
        for r in self.r:
            v = r.run(v)

        if self.new:
            # Banco en paralelo alimentado con ruido blanco parejo; cada banda
            # normalizada para que con amplitud 1 todas den el mismo nivel.
            x = noise * af
            f = (cur["ALo"] * LO_NORM * self.rLo.run(x) + cur["AMid"] * MID_NORM * self.rMid.run(x)
                 + cur["AHi"] * self.rHi.run(x) + cur["ABy"] * BY_NORM * x)
            fg = FRIC_GAIN_NEW * OUTPUT_BOOST
        else:
            nd = np.diff(np.concatenate(([self.lastNoise], noise)))
            self.lastNoise = noise[-1]
            x = nd * af
            f = self.rFric.run(x) if (tgt["AF"] > 0 or af1 > 0) else np.zeros(BLOCK)
            fg = FRIC_GAIN_OLD * OUTPUT_BOOST
        vg = VOICE_GAIN * OUTPUT_BOOST * self.comp
        return v * vg / 65536 + f * fg / 65536


# ---------------------------------------------------------------------
# Consonantes
# Viejo: F1 F2 F3 bwScale AV AH AF FF BF dur fGlide aGlide
# Nuevo: F1 F2 F3 bwScale AV AH AF ALo AMid AHi ABy dur fGlide aGlide
#        (la banda grave se centra en el F2 del tramo; F2 < 0 = el de la vocal)
# ---------------------------------------------------------------------
OLD = {
    "p": ([(250, 800, 2200, 1, 0, 0, 0, 1500, 3000, 70, 8, 6),
           (250, 800, 2200, 1, 0, 0, .5, 1500, 3000, 6, 8, 1),
           (250, 800, 2200, 1, 0, .15, 0, 1500, 3000, 10, 8, 3)], 40, 8),
    "t": ([(300, 1750, 2650, 1, 0, 0, 0, 4200, 2000, 70, 8, 6),
           (300, 1750, 2650, 1, 0, 0, .6, 4200, 2000, 8, 8, 1),
           (300, 1750, 2650, 1, 0, .15, 0, 4200, 2000, 12, 8, 3)], 40, 8),
    "k": ([(280, -1, -1, 1, 0, 0, 0, -1, 700, 70, 8, 6),
           (280, -1, -1, 1, 0, 0, .6, -1, 700, 15, 8, 1),
           (280, -1, -1, 1, 0, .2, 0, -1, 700, 20, 8, 3)], 40, 8),
    "s": ([(300, 1700, 2600, 1, 0, 0, .5, 5500, 2500, 140, 10, 20)], 30, 10),
    "m": ([(250, 1000, 2200, 3, .35, 0, 0, 0, 1000, 80, 10, 10)], 25, 10),
    "l": ([(360, 1500, 2800, 1.5, .6, 0, 0, 0, 1000, 60, 15, 10)], 35, 12),
    "n": ([(250, 1700, 2650, 3, .35, 0, 0, 0, 1000, 70, 10, 10)], 25, 10),
    "r": ([(400, 1300, 1700, 1, .6, 0, 0, 0, 1000, 40, 15, 8)], 30, 10),
    "b": ([(250, 700, 2200, 1, .3, 0, 0, 1000, 2000, 60, 8, 6),
           (250, 700, 2200, 1, .3, 0, .5, 1000, 2000, 6, 8, 1)], 40, 8),
    "d": ([(300, 1750, 2650, 1, .3, 0, 0, 4200, 2000, 60, 8, 6),
           (300, 1750, 2650, 1, .3, 0, .6, 4200, 2000, 8, 8, 1)], 40, 8),
    "g": ([(280, -1, -1, 1, .3, 0, 0, -1, 700, 60, 8, 6),
           (280, -1, -1, 1, .3, 0, .6, -1, 700, 12, 8, 1)], 40, 8),
    "f": ([(-1, -1, -1, 1, 0, 0, .35, 3000, 3000, 110, 10, 15)], 30, 10),
    "sh": ([(-1, -1, -1, 1, 0, 0, .5, 2600, 1800, 130, 10, 20)], 30, 10),
    "z": ([(300, 1700, 2600, 1, .5, 0, .3, 5500, 2500, 120, 10, 20)], 30, 10),
    "h": ([(-1, -1, -1, 1, 0, .5, 0, 0, 3000, 90, 10, 15)], 25, 10),
    "w": ([(300, 610, 2200, 1, .6, 0, 0, 0, 1000, 70, 15, 10)], 25, 10),
}

NEW = {
    # Oclusivas sordas: oclusión, explosión (espectro según el punto de
    # articulación), aspiración breve; después la transición a la vocal.
    "p": ([(250, 800, 2200, 1, 0, 0, 0, 0, 0, 0, 0, 70, 8, 6),
           (250, 800, 2200, 1, 0, 0, 1.0, 1.4, 0, 0, .35, 10, 8, 1),   # grave y difusa
           (250, 800, 2200, 1, 0, .35, 0, 0, 0, 0, 0, 15, 8, 3)], 45, 6),
    "t": ([(300, 1750, 2650, 1, 0, 0, 0, 0, 0, 0, 0, 70, 8, 6),
           (300, 1750, 2650, 1, 0, 0, 1.0, 0, .4, 1.0, .3, 12, 8, 1),  # aguda
           (300, 1750, 2650, 1, 0, .35, 0, 0, 0, 0, 0, 15, 8, 3)], 45, 6),
    "k": ([(280, -1, -1, 1, 0, 0, 0, 0, 0, 0, 0, 70, 8, 6),
           (280, -1, -1, 1, 0, 0, 1.0, 1.0, .3, 0, 0, 18, 8, 1),       # compacta en F2
           (280, -1, -1, 1, 0, .4, 0, 0, 0, 0, 0, 20, 8, 3)], 50, 6),
    # Fricativas sordas: la forma del ruido es lo que las distingue.
    "s": ([(300, 1700, 2600, 1, 0, 0, 1.0, 0, .1, 1.0, 0, 130, 10, 15)], 40, 8),
    "sh": ([(300, 1900, 2400, 1, 0, 0, 1.0, 0, 1.0, .4, 0, 140, 10, 15)], 40, 8),
    "f": ([(300, 900, 2200, 1, 0, 0, .5, 0, 0, .2, 1.0, 120, 10, 15)], 40, 8),
    "h": ([(-1, -1, -1, 1, 0, .6, 0, 0, 0, 0, 0, 90, 10, 15)], 25, 10),
    # Sonoras: barra de voz en la oclusión; el ruido va a pulsos.
    "b": ([(200, 700, 2200, 1, .25, 0, 0, 0, 0, 0, 0, 60, 8, 6),
           (250, 700, 2200, 1, .25, 0, 1.0, 1.0, 0, 0, .8, 10, 8, 1)], 45, 6),
    "d": ([(200, 1750, 2650, 1, .25, 0, 0, 0, 0, 0, 0, 60, 8, 6),
           (300, 1750, 2650, 1, .25, 0, 1.0, 0, .4, 1.0, .3, 10, 8, 1)], 45, 6),
    "g": ([(200, -1, -1, 1, .25, 0, 0, 0, 0, 0, 0, 60, 8, 6),
           (280, -1, -1, 1, .25, 0, .8, 1.0, .3, 0, 0, 12, 8, 1)], 50, 6),
    "z": ([(300, 1700, 2600, 1, .5, 0, .8, 0, .1, 1.0, 0, 110, 10, 15)], 40, 8),
    # Nasales: resonancia nasal + anti-resonancia (última columna, Hz).
    "m": ([(450, 1000, 2200, 1.5, .65, 0, 0, 0, 0, 0, 0, 80, 10, 10, 1000)], 15, 6),
    "n": ([(450, 1700, 2650, 1.5, .65, 0, 0, 0, 0, 0, 0, 70, 10, 10, 2000)], 15, 6),
    # Líquidas

    "l": ([(360, 1500, 2800, 1.5, .6, 0, 0, 0, 0, 0, 0, 70, 15, 10)], 30, 10),
    # r: vocal breve, golpe de la lengua (la voz casi se corta), vocal.
    "r": ([(450, 1400, 1800, 1, .7, 0, 0, 0, 0, 0, 0, 30, 15, 8),
           (350, 1500, 1700, 1, .08, 0, 0, 0, 0, 0, 0, 22, 6, 3)], 25, 4),
    "w": ([(300, 610, 2200, 1, .6, 0, 0, 0, 0, 0, 0, 70, 15, 10)], 50, 10),
}

SYLLABLES = ["p", "t", "k", "s", "sh", "f", "h", "b", "d", "g", "z", "m", "n", "l", "r", "w"]


class Speech:
    def __init__(self, table, new):
        self.table, self.new = table, new
        self.state = "OFF"
        self.pitch = 120.0
        self.v = (700, 1300, 2500)
        self.breath = 0.0

    def set_vowel(self, open_, front):
        def lerp(a, b, t):
            return a + (b - a) * t
        CF, CB, OF, OB = (280, 2250, 2900), (310, 800, 2300), (750, 1550, 2600), (700, 1100, 2500)
        self.v = tuple(lerp(lerp(CB[i], CF[i], front), lerp(OB[i], OF[i], front), open_) for i in range(3))

    def start(self, syl):
        self.snap = self.state == "OFF"
        self.syl = syl
        self.released = False
        self.seg = 0
        self.segMs = self.vowMs = 0.0
        self.state = "CONS" if syl in self.table else "VOWEL"

    def release(self):
        self.released = True

    def update(self, synth):
        vF1, vF2, vF3 = self.v
        p = dict(f0=self.pitch, F1=vF1, F2=vF2, F3=vF3, B1=B1_HZ, B2=B2_HZ, B3=B3_HZ,
                 AV=0, AH=0, AF=0, FF=5000, BF=2000, ALo=0, AMid=0, AHi=0, ABy=0,
                 AN=0, FNotch=1000)
        fg, ag = 20.0, RELEASE_MS
        segs, vfg, vag = self.table.get(self.syl, ([], 20, 25))
        if self.state == "CONS":
            s = segs[self.seg]
            p["F1"] = vF1 if s[0] < 0 else s[0]
            p["F2"] = vF2 if s[1] < 0 else s[1]
            p["F3"] = vF3 if s[2] < 0 else s[2]
            p["B2"] = B2_HZ * s[3]
            p["B3"] = B3_HZ * s[3]
            p["AV"], p["AH"], p["AF"] = s[4], s[5], s[6]
            if self.new:
                p["ALo"], p["AMid"], p["AHi"], p["ABy"] = s[7], s[8], s[9], s[10]
                dur, fg, ag = s[11], s[12], s[13]
                if len(s) > 14 and s[14] > 0:  # nasal: centro de la muesca de lugar
                    p["AN"] = 1.0
                    p["FNotch"] = s[14]
            else:
                p["FF"] = vF2 if s[7] < 0 else s[7]
                p["BF"] = s[8]
                dur, fg, ag = s[9], s[10], s[11]
            self.segMs += BMS
            if self.segMs >= dur:
                self.segMs = 0
                self.seg += 1
                if self.seg >= len(segs):
                    self.state = "VOWEL"
        elif self.state == "VOWEL":
            p["AV"] = 1.0
            p["AH"] = self.breath
            fg, ag = vfg, vag
            self.vowMs += BMS
            if self.released and self.vowMs >= MIN_VOWEL_MS:
                self.state = "FADING"
                self.fadeMs = 0
        elif self.state == "FADING":
            self.fadeMs += BMS
            if self.fadeMs > 4 * RELEASE_MS:
                self.state = "OFF"
        if self.snap:
            fg = 0
            self.snap = False
        synth.set_target(p, fg, ag)


class Mixer:
    def __init__(self):
        self.x1 = self.y1 = 0.0

    def run(self, s):
        out = np.empty_like(s)
        x1, y1 = self.x1, self.y1
        for i, v in enumerate(s):
            y = v - x1 + y1 * HP_A
            x1, y1 = v, y
            a = abs(y)
            if a > SOFT_KNEE:
                d = a - SOFT_KNEE
                a = SOFT_KNEE + d * SOFT_RANGE / (d + SOFT_RANGE)
                y = math.copysign(a, y)
            out[i] = y
        self.x1, self.y1 = x1, y1
        return out


def render_syllable(syl, new, open_=1.0, front=0.5, hold_ms=320, gap_ms=220, seed=1):
    """Devuelve (audio, muestra donde empieza la vocal)."""
    table = NEW if new else OLD
    synth, speech, mix = Synth(new, seed), Speech(table, new), Mixer()
    speech.set_vowel(open_, front)
    speech.start(syl)
    out = []
    vowel_start = None
    nblocks = int(round(hold_ms / BMS))
    for b in range(nblocks + int(round(gap_ms / BMS))):
        if b == nblocks:
            speech.release()
        if vowel_start is None and speech.state == "VOWEL":
            vowel_start = b * BLOCK
        speech.update(synth)
        out.append(mix.run(synth.render()))
    return np.concatenate(out), vowel_start or 0


def db(x):
    return 20 * math.log10(max(1e-9, x))


def rms(x):
    return math.sqrt(float(np.mean(x * x))) if len(x) else 0.0


def measure(audio, vowel_start):
    """Nivel de la consonante (ventana de 10 ms más fuerte) y de la vocal estable."""
    cons = audio[:vowel_start]
    win = int(0.010 * FS)
    peak = max((rms(cons[i:i + win]) for i in range(0, max(1, len(cons) - win), win // 2)), default=0)
    vstart = vowel_start + int(0.12 * FS)
    vowel = audio[vstart:vstart + int(0.08 * FS)]
    return db(peak) - db(rms(vowel)), db(rms(vowel))


def write_wav(path, audio):
    data = np.clip(audio, -32768, 32767).astype("<i2")
    with wave.open(path, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(int(FS))
        w.writeframes(data.tobytes())


def main():
    outdir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "wav")
    os.makedirs(outdir, exist_ok=True)
    only = sys.argv[1:] or SYLLABLES
    print("sílaba   consonante vs vocal (dB, pico de 10 ms)   [vocal dBFS]")
    for new in (False, True):
        name = "nuevo" if new else "viejo"
        full = []
        for syl in only:
            audio, vs = render_syllable(syl, new)
            rel, vdb = measure(audio, vs)
            print(f"  {name:5s} {syl+'a':4s} {rel:6.1f} dB   [{vdb - db(32767):5.1f}]")
            write_wav(os.path.join(outdir, f"{name}_{syl}a.wav"), audio)
            full.append(audio)
        write_wav(os.path.join(outdir, f"{name}.wav"), np.concatenate(full))
    print("wav en", outdir)


if __name__ == "__main__":
    main()
