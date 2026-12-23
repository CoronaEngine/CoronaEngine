"""Fit the two validation thresholds from Mob-FGSR section 4 on synthetic patches.

Inputs are aligned intensities and depths, *after* motion compensation. This
small independent experiment isolates the decision boundaries from the LUT.
The paper does not specify the surrogate gradient of the hard predicates.
Here each predicate uses an annealed sigmoid during training. Scores and
production inference always use hard comparisons. Does not edit engine defaults.
"""
import argparse
import json
from pathlib import Path

import torch
import torch.nn.functional as F
from train_lut import ssim


def patches(batch):
    n = 24
    def per_image():
        return torch.rand(batch, 1, 1)

    x = torch.linspace(-1, 1, n)
    y = x.view(-1, 1)
    # Contrast and spatial bandwidth independent of the evaluation scenes.
    texture = .43 + .16*torch.sin(x*(2+per_image()*12)+y*(3+per_image()*9))
    texture += .12*torch.cos(x*13+y*6+per_image()*6)
    texture += .045*torch.randn_like(texture)
    texture = texture.clamp(.05,.76)
    phase = per_image()*.8+.1
    illumination = (per_image()-.5)*.84*(.86+.14*x)
    before = texture
    after = (texture+illumination).clamp(0,1)
    target = before.lerp(after,phase)
    # Aligned colors can contain residual texture shimmer. A foreground object
    # reveals a patch that was hidden in just one of the two endpoint frames.
    err0, err1 = (.046*torch.randn_like(texture) for _ in range(2))
    a = (before+err0).clamp(0,1)
    b = (after+err1).clamp(0,1)
    mask = ((x-per_image()+.45).square()+(y-per_image()+.45).square()) < (.09+.46*per_image())
    in0 = mask & (per_image()>.5)
    in1 = mask & ~in0
    # Random ranges and camera motion create a distribution of depth residuals.
    z = 2+per_image()*34+.65*x+.45*y
    d0 = z/(z+1)
    z1 = z*(1+(per_image()-.5)*.035)
    d1 = z1/(z1+1)
    offset = z*(.02+.73*per_image())
    z_near = z-offset
    near = z_near/(z_near+1)
    fg = (.15+per_image()*.7+.09*torch.sin(5*x-4*y)).clamp(0,1)
    c0, c1 = torch.where(in0,fg,a), torch.where(in1,fg,b)
    depth0, depth1 = torch.where(in0,near,d0), torch.where(in1,near,d1)

    # A second task is history validation in SR. History can be occluded at
    # either endpoint. The current-frame estimate is already normalized.
    truth_sr = torch.where(in1,fg,after)
    current = (.5*c1+.5*truth_sr).clamp(0,1)
    history = torch.where(in0,fg,before)
    lo = -F.max_pool2d(-current[:,None],3,1,1)[:,0]
    hi = F.max_pool2d(current[:,None],3,1,1)[:,0]
    return (c0,c1,depth0-depth1,phase,target,current,history,lo,hi,truth_sr)


def score(data, td, tb, width=None):
    c0,c1,d,phase,target,current,hist,lo,hi,truth_sr = data

    def decision(value, threshold, k):
        if width is None:
            return (value > threshold).float()
        return torch.sigmoid((value-threshold)/(width*k))

    foreground = decision(d.abs(),td,.001)
    brighter = decision((c0-c1).abs(),tb,.04)
    closest = torch.where(phase<=.5,c0,c1)
    farther = torch.where(d>0,c0,c1)
    blended = closest.lerp(c0.lerp(c1,phase),brighter)
    interp = blended.lerp(farther,foreground)
    lighting = decision((hist-current).abs(),tb,.04)
    valid = hist.lerp(hist.clamp(lo,hi),lighting)
    sr = valid.lerp(current,.34).lerp(current,foreground)
    return torch.stack((ssim(interp,target),ssim(sr,truth_sr)))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output",type=Path)
    parser.add_argument("--steps",type=int,default=3000)
    parser.add_argument("--seed",type=int,default=7424)
    parser.add_argument("--threads",type=int,default=2)
    args = parser.parse_args()
    torch.set_num_threads(args.threads)
    torch.manual_seed(args.seed)
    # Optimize in scaled coordinates with the same optimizer as the LUT fit.
    scales = torch.tensor([.01,.5])
    params = torch.nn.Parameter(torch.tensor([.9,.65]))
    optimizer = torch.optim.Adam([params],lr=1e-3,betas=(.9,.999),eps=1e-4)
    for i in range(args.steps):
        tau = .15+.85*(1-i/args.steps)
        loss = 1-score(patches(16),*(params*scales),tau).mean()
        optimizer.zero_grad()
        loss.backward()
        optimizer.step()
        with torch.no_grad():
            params.clamp_(.001,2)
        if i%500==0:
            print(i,loss.item(),(params*scales).tolist(),flush=True)
    torch.manual_seed(args.seed+1)
    report = {"seed":args.seed,"steps":args.steps,"test_seed":args.seed+1,"validation_patches":1024}
    learned = tuple((params*scales).detach().tolist())
    with torch.no_grad():
        test = [patches(32) for _ in range(32)]
        for label, (td,tb) in (("initial",(.009,.325)),("paper",(.0028,.13)),("fitted",learned)):
            scores = torch.stack([score(batch,td,tb) for batch in test]).mean(0)
            if not torch.isfinite(scores).all():
                raise RuntimeError("Invalid calibration scores")
            result = {"td":td,"tb":tb,"interp_ssim":scores[0].item(),"sr_ssim":scores[1].item()}
            report[label] = result
            print(label,result)
    args.output.parent.mkdir(parents=True,exist_ok=True)
    args.output.write_text(json.dumps(report,indent=2)+"\n",encoding="utf-8")


if __name__ == "__main__":
    main()
