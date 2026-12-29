"""从真实窗口变化日志绘制阶梯图，无需安装绘图库。"""
import csv
from collections import Counter
from pathlib import Path
import sys


def plot(path):
    with path.open() as f:
        rows = list(csv.DictReader(f))
    assert rows and rows[0]['event']=='INIT'
    times = [int(r['time_us'])/1e6 for r in rows]
    assert times==sorted(times)
    windows = [int(r['cwnd']) for r in rows]
    counts = Counter(r['event'] for r in rows)
    print('cwnd min=%d max=%d' % (min(windows), max(windows)), dict(counts))
    xmax = max(times[-1], 0.001)
    ymax = max(5, ((max(windows)+4)//5)*5)
    def x(t):
        return 70+980*t/xmax
    def y(v):
        return 445-380*v/ymax
    svg = ['<svg xmlns="http://www.w3.org/2000/svg" width="1100" height="510" viewBox="0 0 1100 510">',
           '<rect width="1100" height="510" fill="white"/>',
           '<g font-family="sans-serif" font-size="16" fill="#172b40">',
           '<text x="22" y="32">cwnd (segments)</text>',
           '<text x="510" y="498">Time (s)</text>',
           '<text x="725" y="32" fill="#c53824">● Fast retransmit</text>',
           '<text x="935" y="32" fill="#7443bb">■ RTO</text>']
    for i in range(6):
        v = ymax*i//5
        svg.append(f'<path d="M70 {y(v)}H1050" stroke="#d8e0e8"/><text x="55" y="{y(v)+5}" text-anchor="end">{v}</text>')
    for i in range(11):
        t = xmax*i/10
        svg.append(f'<text x="{x(t)}" y="469" text-anchor="middle">{t:.3f}</text>')
    d = f'M70 {y(windows[0])}'
    markers = []
    for t,v,r in zip(times, windows, rows):
        xx, yy = x(t), y(v)
        d += f' H{xx:.3f} V{yy:.3f}'
        if r['event']=='FAST':
            markers.append(f'<circle cx="{xx}" cy="{yy}" r="4" fill="#c53824"/>')
        if r['event']=='RTO':
            markers.append(f'<rect x="{xx-4}" y="{yy-4}" width="8" height="8" fill="#7443bb"/>')
    svg.append(f'<path d="{d}" stroke="#1165a6" stroke-width="2" fill="none"/>')
    path.with_suffix('.svg').write_text(''.join(svg+markers+['</g></svg>']), encoding='utf8')


if __name__=='__main__':
    plot(Path(sys.argv[1]))
