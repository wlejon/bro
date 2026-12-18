# What an agent sees in an image

Measured facts about what Claude (Opus 5.5) sees in an image opened with the
Read tool, for anyone drawing images an agent will read: `bro.chrono`,
`bro.eye` critics, screenshots, render checks. Every number here comes from
generated test images with a known answer, read by fresh agents that were
given only the image (about 60 readings, December 2026). One or two readers
per condition; the boundaries are rough to a step either side.

Units are pixels of the image as drawn. A patch is 28 x 28 px.

## The budget
An image over 4,784 patches (`ceil(w/28) * ceil(h/28)`) is resampled
before it is seen: 1600 x 2372 arrives as 1568 x 2325. Images within the
budget (1932 x 1932, 2576 x 1449, 1600 x 2240, anything smaller) are seen
as drawn. Resampling, even by 2%, turns 5 px text into confidently wrong
characters ("23NU" read as "23HJ"); bars and lines survive it. Blank space
costs nothing; a big image costs about twice the tokens of a small one.

## Seen to the pixel
When marks are simple and stand apart, readers find:
- a bar 1 px taller, thicker or lifted off its line, among 32, at either end
  of a row or in a corner of a large page;
- a bar tilted 1 degree;
- two heights 1 px apart, side by side or 700 px apart;
- a bump or kink of 1-2 px on a line, and a 4 px bump on one of 8 tangled
  crossing curves;
- a dot 3 px off a smooth path among 12;
- text at 6 px font size, every character;
- up to 45 separate dots, counted exactly;
- a speed profile from dot spacing: even, speeding up steadily, speeding up
  then holding, holding then speeding up, slowing. A 30 -> 60 px ramp is
  plain; 38 -> 42 px is "nearly steady, maybe a faint speed-up".

Readers notice these without being told anything differs: asked only to
describe an image, they name the odd item by number and kind.

Readers also measure by eye: asked how spacing changes, one quoted the gaps
in pixels, right to about 1 px. An image that invites measuring gets measured.

## What costs sight
Worst first:
1. **Like on like.** One thin stroke lying on top of another hides a lift
   of 8 px that is seen at 2 px when they stand apart. In a first test, thick
   bodies piled on each other, as in a strobe, hid feet lifted 6-12 px.
   Thin lines that merely cross cost nothing.
2. **Separate images.** Heights in two separate images compare only to
   about 20% (in one image, 5%). A motion shown as 12 separate frames is
   judged by remembering positions, to 4-7 px, against 3 px when the same
   moments share one image, overlaid or side by side.
3. **Small parts in a figure.** Inside a figure, a turn at a joint is seen
   when the moved part's end travels about 3-4 px: a back 60 px long
   pitched 2 degrees is seen, a 22 px lower leg turned 6 degrees is not.
4. **Spacing in a regular row.** A mark moved sideways is seen at about
   3 px, as an uneven gap.
5. **Grey and hue.** A step under about 20 of 255 in grey, or under about
   10 degrees in hue, is not seen on a thin bar.
6. **Clutter around text.** Dense shapes around 6 px labels lose some
   characters. Clutter around shapes costs nothing measurable.
7. **A part's quality in the whole.** A quality of one part (a back that
   flexes) is judged by comparison when the whole body is drawn, and is lost
   when that body is alone: a back bending 19 degrees each way, in a whole
   leopard at 150 px/m, read as "fairly flat, only bowing a little". The same
   back drawn alone at twice the zoom, turned level, read alone as "sags,
   then arches ... a clear hump", and a stiff one as "a rigid plank".
8. **Two axes in one band.** Marks placed by distance drawn over a strip
   placed by time are read as one: a reader built a false footfall order
   from them. Give each axis its own band and say which it is.
9. **A ruler invites counting.** Given a labelled scale bar, readers
   measure it in pixels and report sizes, sometimes wrongly, instead of
   describing the motion.

## Drawing for an agent
- Keep the image within 4,784 patches.
- Put everything that is to be compared in one image.
- Never draw a thing on top of a like thing. Give feet, contacts and other
  small parts their own marks (bars, footprints) instead of reading them off
  overlapping bodies.
- Make the difference that matters at least 3-4 px where it shows (the moved
  end, the gap, the bump). Enlarge the part, not the page: draw the part
  alone, enlarged, when its quality is the question. Zoom uniformly; never
  stretch one axis.
- Name takes so the names do not say which is which.
- Use shape and position for fine differences. Use colour for categories,
  well apart (far more than 10 degrees of hue or 20 of 255 grey).
- Labels are cheap: 7 px and up is safe even if the image is resampled.
  Numbers under marks let a reader point.
