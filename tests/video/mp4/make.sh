#!/usr/bin/env bash
# Makes the files bro_mp4_test reads, and what ffprobe says is in each: a line
# a packet of track, pts in microseconds, bytes, K for a key frame, CRC-32.
# Needs ffmpeg with libx264, libx265 and libopus, and for one macOS's afconvert. The files are in git; this is
# how to add to them.
set -euo pipefail
cd "$(dirname "$0")"
ff() { ffmpeg -v error -y -fflags +bitexact "$@"; }
SRC=(-f lavfi -i testsrc2=s=128x72:r=25:d=2 -f lavfi -i "sine=440:d=2:r=48000")
X264=(-c:v libx264 -crf 40 -g 20 -bf 3 -flags +bitexact)
AAC=(-c:a aac -b:a 24k -flags +bitexact)
ff "${SRC[@]}" "${X264[@]}" "${AAC[@]}" whole.mp4
ff "${SRC[@]}" -c:v libx265 -crf 40 -x265-params log-level=error -tag:v hvc1 -c:a libopus -b:a 16k -strict -2 hevc_opus.mp4
ff "${SRC[@]}" "${X264[@]}" "${AAC[@]}" -movflags frag_keyframe+empty_moov+default_base_moof fragments.mp4
ff "${SRC[@]}" "${X264[@]}" "${AAC[@]}" -movflags frag_keyframe fragments_after.mp4
ff -display_rotation 90 -i whole.mp4 -c copy turned.mov
ff -ss 1 -i whole.mp4 -c copy cut.mp4
ff -itsoffset 0.5 -i whole.mp4 -i whole.mp4 -map 0:v -map 1:a -c copy waits.mp4
ff "${SRC[@]}" -vf setparams=color_primaries=bt2020:color_trc=smpte2084:colorspace=bt2020nc:range=tv -c:v libx265 -crf 40 -pix_fmt yuv420p10le -x265-params "log-level=error:colorprim=bt2020:transfer=smpte2084:colormatrix=bt2020nc" \
    -color_primaries bt2020 -color_trc smpte2084 -colorspace bt2020nc -tag:v hvc1 -an -movflags write_colr wide.mp4
# An encoder that writes its padding in a remark. Its sound is looked at, not its packets.
if command -v afconvert > /dev/null; then
    ff -f lavfi -i "sine=440:d=2:r=48000" -ac 2 padded.wav
    afconvert -f m4af -d aach -b 40000 padded.wav padded_he.m4a
    rm padded.wav
fi
for f in *.mp4 *.mov; do
    : > "$f.packets"
    n=0
    for id in $(ffprobe -v error -show_entries stream=id -of csv=p=0 "$f"); do
        ffprobe -v error -select_streams $n -show_data_hash CRC32 -show_entries packet=pts,size,flags,data_hash:stream=time_base \
            -of csv "$f" | tr -d '\r' | awk -F, -v id=$((id)) '
            $1=="packet" { p[++n]=$2; s[n]=$3; k[n]=substr($4,1,1)=="K"?"K":"_"; h[n]=substr($5,7) }
            $1=="stream" { split($2,b,"/") }
            END { for (i=1;i<=n;++i) printf "%d %.0f %d %s %s\n", id, p[i]*1000000/b[2], s[i], k[i], h[i] }' >> "$f.packets"
        n=$((n+1))
    done
done
