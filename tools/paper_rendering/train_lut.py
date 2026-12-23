"""Train a 2x Mob-FGSR subpixel filter on procedural, band-limited patches.

This is an independent training run, with no dependency on third-party weights.
The phase convention matches mob_fgsr.slang: taps at [-1,0,1,2] around floor(p).
"""
import argparse
from pathlib import Path

import numpy as np
import torch
from torch import nn

SIZE = 32
TAPS = torch.arange(-1, 3, dtype=torch.float32)
GRID = torch.linspace(0, 1, 32)
XY = torch.stack(torch.meshgrid(GRID, GRID, indexing="xy"), -1).reshape(-1, 2)


def network():
    layers = []
    for a, b in zip([2, 16, 32, 64], [16, 32, 64, 16]):
        layers.extend([nn.Linear(a, b), nn.Tanh()])
    return nn.Sequential(*layers)


def predict(net, offsets):
    # Enforce partition of unity and reflection symmetry on the learned 4x4 stencil.
    dx, dy = offsets.flatten(0, -2).unbind(-1)
    xy = torch.stack([torch.stack((u, v), -1) for u, v in
                      [(dx, dy), (1-dx, dy), (dx, 1-dy), (1-dx, 1-dy)]])
    a, b, c, d = net(xy).reshape(4, -1, 4, 4).unbind()
    w = (a + b.flip(2) + c.flip(1) + d.flip(1, 2)) / 4
    w = w - w.mean((1, 2), keepdim=True) + 1 / 16
    return w.reshape(*offsets.shape[:-1], 16)


def separable(offsets, cubic):
    d = (offsets[..., None] - TAPS).abs()
    if cubic:
        w = torch.where(d < 1, (1.5*d - 2.5)*d*d + 1, ((-0.5*d + 2.5)*d - 4)*d + 2)
    else:
        w = (1 - d).clamp(min=0)
    return (w[..., 1, :, None] * w[..., 0, None, :]).flatten(-2)


def frequencies():
    k = torch.fft.fftfreq(SIZE) * (2 * torch.pi)
    fy, fx = torch.meshgrid(k, k, indexing="ij")
    tx, ty = torch.meshgrid(TAPS, TAPS, indexing="xy")
    phase = tx.flatten()[:, None, None] * fx + ty.flatten()[:, None, None] * fy
    return fx, fy, torch.exp(1j*phase).flatten(1)


FX, FY, BASIS = frequencies()


def make_batch(batch, repeats):
    # A continuous reference via the Fourier shift theorem. Periodic patches
    # avoid training the network to learn a particular frame-edge padding rule.
    shape = (batch, SIZE, SIZE)
    rgb = torch.randn(shape)
    slope = 0.5 + torch.rand(batch, 1, 1) * 1.5
    spectrum = torch.fft.fft2(rgb) / (0.1 + FX.square() + FY.square())**slope
    smooth = torch.fft.ifft2(spectrum).real
    smooth = smooth / (smooth.std((-2, -1), keepdim=True) + 1e-6)
    clean = 0.5 + 0.45 * torch.tanh(smooth * (0.35 + 6 * torch.rand(batch, 1, 1)))
    # 2x reconstruction mixes base-band detail and aliased edges. Vary cutoff.
    cutoff = torch.pi * (0.53 + 0.45 * torch.rand(batch, 1, 1))
    low_pass = torch.exp(-((FX.square()+FY.square())/cutoff.square())**4)
    low_pass[FX.abs().expand_as(low_pass) >= torch.pi] = 0
    low_pass[FY.abs().expand_as(low_pass) >= torch.pi] = 0
    src = torch.fft.fft2(clean) * low_pass
    offsets = torch.randint(0, 32, (batch, repeats, 2)) / 31.0
    dx, dy = offsets.sum(1).unbind(1)
    ref = torch.fft.ifft2(src * torch.exp(1j*(FX*dx[:, None, None] + FY*dy[:, None, None]))).real
    return src, offsets, ref


def repeated_warp(src, weights):
    # Circular convolution in the spatial domain is multiplication in Fourier
    # space. Each of the recurrent warps has its own 4x4 learned filter.
    response = (weights.to(BASIS.dtype) @ BASIS).prod(dim=1).reshape_as(src)
    return torch.fft.ifft2(src * response).real


def ssim(x, y):
    def mean(z):
        return nn.functional.avg_pool2d(z[:, None], 7, 1).squeeze(1)
    a, b = mean(x), mean(y)
    vx, vy = mean(x*x)-a*a, mean(y*y)-b*b
    cov = mean(x*y)-a*b
    return (((2*a*b+0.01**2)*(2*cov+0.03**2)) /
            ((a*a+b*b+0.01**2)*(vx+vy+0.03**2))).mean()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    parser.add_argument("--steps", type=int, default=5000)
    parser.add_argument("--threads", type=int, default=2)
    parser.add_argument("--seed", type=int, default=3657424)
    args = parser.parse_args()
    torch.set_num_threads(args.threads)
    torch.manual_seed(args.seed)
    net = network()
    optim = torch.optim.Adam(net.parameters(), lr=1e-3, betas=(0.9, 0.999), eps=1e-4)
    # Warm start avoids the all-low-pass stationary point of recurrent warping.
    for i in range(900):
        xy = torch.rand(96, 2)
        loss = (predict(net, xy) - separable(xy, True)).square().sum(1).mean()
        optim.zero_grad()
        loss.backward()
        optim.step()
    print(f"warm start stencil mse {loss.item():.6g}", flush=True)
    optim = torch.optim.Adam(net.parameters(), lr=1e-3, betas=(0.9, 0.999), eps=1e-4)
    for i in range(args.steps):
        src, offsets, ref = make_batch(16, (1, 2, 4, 6)[i % 4])
        loss = 1 - ssim(repeated_warp(src, predict(net, offsets)), ref)
        optim.zero_grad()
        loss.backward()
        optim.step()
        if i % 500 == 0:
            print(f"{i}: 1-SSIM {loss.item():.6g}", flush=True)
    with torch.no_grad():
        weights = predict(net, XY).reshape(32, 32, 4, 4)
        weights = (weights + weights.permute(1, 0, 3, 2)) / 2
        # Exact interpolation at coincident samples prevents drift of static pixels.
        for y in (0, 31):
            for x in (0, 31):
                weights[y, x] = 0
                weights[y, x, 1+y//31, 1+x//31] = 1
        if not torch.isfinite(weights).all() or (weights.sum((-1, -2))-1).abs().max() > 1e-5:
            raise RuntimeError("invalid learned kernel")
        args.output.parent.mkdir(parents=True, exist_ok=True)
        weights.numpy().astype("<f4").tofile(args.output)
        torch.manual_seed(13455)
        for n in (1, 4, 8):
            src, offsets, ref = make_batch(128, n)
            ix, iy = (offsets * 31).round().long().unbind(-1)
            filters = [separable(offsets, False), separable(offsets, True), weights[iy, ix].flatten(-2)]
            scores = [ssim(repeated_warp(src, w), ref).item() for w in filters]
            print(f"held-out {n} warp(s) SSIM, bilinear / cubic / learned", np.round(scores, 6))


if __name__ == "__main__":
    main()
