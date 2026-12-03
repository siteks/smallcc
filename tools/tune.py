#!/usr/bin/env python3
"""Sweep the optimiser's register-pressure budgets (-Oparam) for one ISA.

Each evaluation compiles and runs the workloads with a set of -Oparam
values and measures cycles (sim_c; cycles equal instructions on the barrel
core, so this is the whole cost model), checking every result:

  corpus     every tests/cases program with EXPECT_R0 (r0 checked), scored
             as the geometric mean of per-program cycle ratios to the
             baseline, so each program counts equally
  coremark   CRCs checked
  raytracer  frame checked against the baseline frame (skipped when its
             source is missing; SMALLCC_RAYTRACER names another path)
  jpeg       r0 checked against the case's EXPECT_R0

The score is the geometric mean of the workload ratios (lower is better). The
search is coordinate descent from the target's defaults: each parameter in
turn over its range, keeping a value only if it lowers the score and makes
no workload worse than --tolerance; rounds repeat until nothing changes.

  tools/tune.py --arch cpu5
  tools/tune.py --arch cpu4 --rounds 1 --only licm_reserve,lsr_reserve
"""
import argparse, concurrent.futures as cf, hashlib, math, os, subprocess, sys, tempfile
import harness
from harness import ROOT, SMALLCC
sys.path.insert(0, ROOT)
from isatool import model

PARAMS = ['lc_reserve', 'lc_reserve_large', 'lc_large_body', 'lc_cap_reserve', 'lc_max_hoist',
          'lc_min_uses', 'licm_reserve', 'licm_max', 'licm_dense_hi', 'licm_dense_lo', 'lsr_reserve',
          'ipra', 'ipra_reserve', 'inline_cf_nodes', 'frame_promote', 'spill_cost', 'spill_slots',
          'jt_min_cases', 'jt_density']


def ranges(K):
    return {
        'lc_reserve': range(0, K), 'lc_reserve_large': range(0, K), 'lc_cap_reserve': range(0, K),
        'lc_large_body': [8, 12, 16, 24, 32, 48, 64], 'lc_max_hoist': range(0, 9),
        'lc_min_uses': range(0, 4), 'licm_reserve': range(1, K), 'licm_max': range(0, 9),
        'licm_dense_hi': [4, 6, 8, 10, 12, 16, 20, 30, 1000], 'licm_dense_lo': [2, 3, 4, 6, 8, 10, 14, 20, 1000],
        'lsr_reserve': range(1, K), 'ipra': range(0, 2), 'ipra_reserve': range(0, K // 2 + 1),
        'inline_cf_nodes': [0, 40, 80, 120, 160, 200, 240],
        'frame_promote': range(0, 2), 'spill_cost': range(0, 2), 'spill_slots': range(0, 2),
        'jt_min_cases': [4, 6, 8, 10, 12, 16], 'jt_density': [5, 10, 20, 35, 50],
    }


def corpus():
    # jpeg_test.c is a workload of its own
    return [(os.path.relpath(p, ROOT), srcs, cflags, target, int(meta['EXPECT_R0']))
            for p, meta, srcs, cflags, target, _ in
            harness.corpus(skip_compile_fail=False, skip_sim_args=True, exclude=('jpeg_test.c',))]


def run_one(arch, params, srcs, cflags, target, maxsteps, fb=False):
    """(cycles, r0, frame hash, putchar output), or (None, None, None, why)."""
    with tempfile.TemporaryDirectory() as tmp:
        asm = os.path.join(tmp, 'p.s')
        p = harness.compile(arch, srcs, asm, [*cflags, *[f'-Oparam={k}={v}' for k, v in params]], target, timeout=120)
        if p.returncode:
            return None, None, None, 'compile: ' + p.stderr[:200]
        fbp = os.path.join(tmp, 'f.ppm')
        s = harness.run_sim(arch, asm, ['-fb', fbp] if fb else [], maxsteps, timeout=300)
        if s.cycles is None:
            return None, None, None, 'no result'
        frame = hashlib.md5(open(fbp, 'rb').read()).hexdigest() if fb and os.path.exists(fbp) else None
        return s.cycles, s.r0, frame, s.stderr


class Evaluator:
    def __init__(self, arch, jobs):
        self.arch, self.jobs = arch, jobs
        self.corpus = corpus()
        self.workloads = harness.workloads()
        self.names = ['corpus', *self.workloads]          # what is scored
        self.jpeg_r0 = int(harness.parse_meta(harness.JPEG)['EXPECT_R0'])
        self.cache = {}
        self.base = None

    def evaluate(self, params):
        key = tuple(sorted(params.items()))
        if key in self.cache:
            return self.cache[key]
        pl = sorted(params.items())
        res, bad = {}, []
        with cf.ThreadPoolExecutor(self.jobs) as ex:
            futs = {ex.submit(run_one, self.arch, pl, srcs, cf_, tg, 10_000_000): (name, want)
                    for name, srcs, cf_, tg, want in self.corpus}
            runs = {n: ex.submit(run_one, self.arch, pl, w.sources, [], 'sim', w.maxsteps, n == 'raytracer')
                    for n, w in self.workloads.items()}
            corpus_cycles = {}
            for f, (name, want) in futs.items():
                cyc, r0, _, err = f.result()
                if cyc is None or r0 != want:
                    bad.append(f'{name}: {err if cyc is None else f"r0 {r0} != {want}"}')
                else:
                    corpus_cycles[name] = cyc
            cyc, _, _, err = runs['coremark'].result()
            if cyc is None or not all(c in (err or '') for c in ('0xe9f5', '0xe714', '0x1fd7', '0x8e3a')):
                bad.append('coremark: CRC mismatch or no result')
            res['coremark'] = cyc
            res['_frame'] = None
            if 'raytracer' in runs:
                res['raytracer'], _, res['_frame'], _ = runs['raytracer'].result()
            cyc, r0, _, _ = runs['jpeg'].result()
            if cyc is None:
                bad.append('jpeg: no result')
            elif r0 != self.jpeg_r0:
                bad.append(f'jpeg: r0 {r0} != {self.jpeg_r0}')
            res['jpeg'] = cyc
            res['_corpus'] = corpus_cycles
        if self.base and res['_frame'] != self.base['_frame']:
            bad.append('raytracer: frame differs')
        res['_bad'] = bad
        self.cache[key] = res
        return res

    def ratios(self, res):
        b = self.base
        cr = [res['_corpus'][n] / b['_corpus'][n] for n in b['_corpus'] if n in res['_corpus']]
        r = {'corpus': math.exp(sum(math.log(x) for x in cr) / len(cr)) if cr else 9.9}
        for w in self.names[1:]:
            r[w] = res[w] / b[w] if res[w] and b[w] else 9.9
        r['score'] = math.exp(sum(math.log(r[w]) for w in self.names) / len(self.names))
        return r


def fmt(r):
    return ' '.join(f'{w} {100 * (v - 1):+.2f}%' for w, v in r.items())


def cycles(ev, res):
    return '  '.join(f'{w} {res[w]:,}' if res[w] else f'{w} no result' for w in ev.names[1:])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--arch', default='cpu4')
    ap.add_argument('--rounds', type=int, default=3)
    ap.add_argument('--only', help='comma-separated parameters to sweep (default all)')
    ap.add_argument('--tolerance', type=float, default=0.5, help='max %% regression on any workload')
    ap.add_argument('-j', '--jobs', type=int, default=os.cpu_count() or 4)
    a = ap.parse_args()
    listing = subprocess.run([SMALLCC, '-arch', a.arch, '-Oparam=list', 'x'], capture_output=True, text=True).stderr
    defaults = {k: int(v) for k, v in (l.split('=') for l in listing.split())}
    K = model.load(a.arch).ngpr
    ev = Evaluator(a.arch, a.jobs)
    base = ev.evaluate(defaults)
    if base['_bad']:
        sys.exit('baseline fails: ' + '; '.join(base['_bad'][:5]))
    ev.base = base
    print(f'{a.arch} baseline: {cycles(ev, base)}  corpus {len(base["_corpus"])} programs', flush=True)
    cur = dict(defaults)
    cur_r = ev.ratios(base)
    names = a.only.split(',') if a.only else PARAMS
    rng = ranges(K)
    for rnd in range(a.rounds):
        changed = False
        for p in names:
            best_v, best_r = cur[p], cur_r
            for v in rng[p]:
                if v == cur[p]:
                    continue
                trial = dict(cur, **{p: v})
                res = ev.evaluate(trial)
                if res['_bad']:
                    print(f'  {p}={v}: INCORRECT: {res["_bad"][0]}', flush=True)
                    continue
                r = ev.ratios(res)
                worst = max(r[w] for w in ev.names)
                ok = worst <= 1 + a.tolerance / 100 and r['score'] < best_r['score'] - 1e-6
                print(f'  {p}={v}: {fmt(r)}{"  *" if ok else ""}', flush=True)
                if ok:
                    best_v, best_r = v, r
            if best_v != cur[p]:
                print(f'round {rnd + 1}: {p} {cur[p]} -> {best_v}: {fmt(best_r)}', flush=True)
                cur[p], cur_r, changed = best_v, best_r, True
        if not changed:
            break
    print(f'\n{a.arch} result: ' + ' '.join(f'{k}={v}' for k, v in cur.items() if v != defaults[k])
          + f'\n  {fmt(cur_r)}')
    res = ev.evaluate(cur)
    print('  ' + cycles(ev, res))


if __name__ == '__main__':
    main()
