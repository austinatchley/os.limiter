"""Test signals: float arrays of shape [n, 2]."""
import numpy as np

FS = 48000


def times(seconds, fs=FS):
    return np.arange(int(round(seconds * fs))) / fs


def stereo(left, right=None):
    return np.stack([left, left if right is None else right], axis=1)


def sine(hz, seconds, amplitude=1.0, fs=FS, phase=0.0):
    """The same sine on both channels."""
    return stereo(amplitude * np.sin(2 * np.pi * hz * times(seconds, fs) + phase))


def silence(seconds, fs=FS):
    return np.zeros((int(round(seconds * fs)), 2))


def faded(x, ramp):
    """`x` with `ramp` (0..1) applied to its start and, mirrored, to its end."""
    x = x.copy()
    x[:len(ramp)] *= ramp[:, None]
    x[-len(ramp):] *= ramp[::-1, None]
    return x


def sine_squared_ramp(seconds, fs=FS):
    return np.sin(np.linspace(0, np.pi / 2, int(seconds * fs))) ** 2


def cosine_ramp(seconds, fs=FS):
    n = int(seconds * fs)
    return 0.5 - 0.5 * np.cos(np.pi * np.arange(n) / n)


def linear_ramp(seconds, fs=FS):
    return np.linspace(0, 1, int(seconds * fs))


def as_float32(x):
    """`x` rounded to what a 32-bit float file holds."""
    return x.astype(np.float32).astype(np.float64)
