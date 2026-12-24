#!/bin/bash
# compare.sh <dir of the bro_gfx_* programs> <cases> [part]: every group of every part.
set -u
bin=$1; cases=${2:-60}; only=${3:-}
groups() {
    echo "paths convex polygon curves arcs evenodd stroke strokecurve dash affine persp big"
    echo "scenes rects rrects hard stroke turned gradient image clip blend layer shadow f-blur f-offset f-matrix f-linear f-dropshadow f-erode f-dilate f-noise f-tile f-displace f-diffuse f-specular f-arith f-backdrop"
    echo "texts plain full none bold skew turned scaled big emoji"
}
groups | while read -r part names; do
    [ -n "$only" ] && [ "$only" != "$part" ] && continue
    for n in $names; do echo "$part $n"; done
done | xargs -P 8 -L 1 bash -c '"$0/bro_gfx_$2" "$1" "$3"' "$bin" "$cases"
