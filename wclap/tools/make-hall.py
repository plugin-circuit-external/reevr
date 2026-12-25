# make-hall.py <out.wav>: the default impulse response, made from noise and nothing else, so it carries no licence but the port's.
# A 4 channel "true stereo" hall (left to left, left to right, right to left, right to right), 44.1 kHz, 24 bit, 2.5 s.
# uv run --with numpy wclap/tools/make-hall.py hall.wav && flac -8 --channel-map=none -o "resources/impulses/Hall Quad.flac" hall.wav
import sys
import wave

import numpy as np

RATE, LENGTH = 44100, int(2.5 * 44100)
BANDS = [(20, 125, 2.6, 7), (125, 250, 2.3, 7), (250, 500, 1.9, 6), (500, 1000, 1.7, 5), (1000, 2000, 1.55, 4),
         (2000, 4000, 1.4, 2), (4000, 8000, 1.15, 0), (8000, 16000, 0.75, -2)]  # Hz, Hz, seconds to -60 dB, dB
random = np.random.default_rng(1)
time = np.arange(LENGTH) / RATE


def tail():
    out, frequency = np.zeros(LENGTH), np.fft.rfftfreq(LENGTH, 1 / RATE)
    octave = np.log2(np.maximum(frequency, 1e-3))
    for low, high, seconds, level in BANDS:
        spectrum = np.fft.rfft(random.standard_normal(LENGTH))
        # raised cosines over the borders, so the bands add up to flat noise
        rise, fall = (np.clip((octave - np.log2(f)) * 2 + 0.5, 0, 1) for f in (low, high))
        weight = np.sin(np.pi / 2 * rise) * np.cos(np.pi / 2 * fall)
        out += np.fft.irfft(spectrum * weight, LENGTH) * 10 ** (level / 20 - 3 * time / seconds)
    return out


def channel(direct, delay, level):
    start = int(delay * RATE)
    out = np.zeros(LENGTH)
    out[start:] = (tail() * (1 - np.exp(-time / 0.012)))[:LENGTH - start] * level
    out[start] += direct
    # early reflections: sparse at first, ever denser
    at = np.cumsum(random.exponential(0.0045, 40) * np.linspace(1.4, 0.4, 40))
    for t in at[at < 0.12]:
        i = start + int(t * RATE)
        out[i:i + 24] += random.choice([-1, 1]) * 0.35 * np.exp(-t / 0.05) * np.hanning(26)[1:-1] * random.uniform(0.3, 1)
    fade = int(0.1 * RATE)
    out[-fade:] *= np.cos(np.linspace(0, np.pi / 2, fade)) ** 2
    return out


channels = np.stack([channel(0.95, 0.007, 0.11), channel(0.0, 0.0095, 0.09), channel(0.0, 0.0097, 0.09), channel(0.95, 0.0072, 0.11)], 1)
channels *= 0.97 / np.abs(channels).max()
samples = np.round(channels * (2 ** 23 - 1)).astype("<i4")
with wave.open(sys.argv[1], "wb") as file:
    file.setnchannels(4)
    file.setsampwidth(3)
    file.setframerate(RATE)
    file.writeframes(samples.reshape(-1, 1).view("u1").reshape(-1, 4)[:, :3].tobytes())
