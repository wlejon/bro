# Reading a chrono image

bro.chrono draws a motion over time three ways (docs/chrono-api.js).

**For an agent reader, use `bro.chrono.see`.** Each image answers one
question, is 1400 px wide and stays within the 4,784-patch budget that an
image is read at unscaled (docs/acuity.md), and draws every take it compares
at one zoom. The `trace` form shows the head, withers and hip paths, the hip
dotted at equal moments, flights and slides on the ground line, and a clock
of when each foot is down. The `back` form shows the back alone, enlarged,
turned level at eight moments of a stride.

Read from these, fresh readers given only the image and asked to describe the
motion:
- ranked bounce across takes in plain words (×2 "bounding and springy",
  ×0.5 "almost flat ... gliding", ×1 "in between"), and called three copies
  of one take identical;
- read speeding up, a hard stop ("dots bunch up and stop") and the flights
  while braking;
- gave footfall orders that match the recording, including the order
  changing between the first stride of a start and the settled gallop, a
  foot sliding while down, and a withers glitch (a 9 cm drop between two
  samples) as "a glitch rather than motion";
- found a walk whose trunk barely rises while its head nods ("gliding on
  rails");
- from the back form, one take alone with nothing to compare against: a
  flexing back as "sags, then arches ... a clear hump", a stiff one as "a
  rigid plank that never flexes".
At body scale (the strobe's film strip, or poses side by side) a back bending
19° each way read as "fairly flat, only bowing a little": a part's quality is
read when that part is enlarged alone, not in the whole body. Readers name a
footfall cycle's pattern less reliably than they read its order (a lateral
walk's correct order was called "diagonal"), and can swap two feet that land
close together.

Takes in separate bands compare coarsely: ×2 against ×0.5 against ×1 bounce
reads at once, ×1.25 against ×1 (6 px more rise in 25 px) was called
identical. On the clock, one hind foot landing 0.1 s later each stride was
found and named, with the body unchanged around it.

**To see a motion on one sheet, use `bro.chrono.strobe`.** It draws the body itself at true
scale with no numbers, and its own labels say how to read it. Hand a fresh
reader the image alone and ask them to describe the motion in plain words, as
if watching it. Then compare their description with what you meant the motion
to be. Don't judge it yourself if you made it: you'll see what you meant, not
what's there.

Read from images alone, fresh readers:
- named gaits and footfall orders: a four-beat walk's sequence, a trot on
  diagonal pairs, a pace, rotary or transverse gallops, a bound, and a
  six-legged walker's ripple and tripods;
- found flights and speeds (to within about 1 m/s), sizes against the person,
  speeding up and slowing down, and a quick start or stop from a gradual one;
- told a straight back from a bending one, and a bending back from a tilting
  one;
- called two copies of the same take identical.

Readers rank how much bodies rise and fall across takes (×0.5 against ×1
against ×2). For one take alone they read it against the jogging person
drawn beside it: a leopard's 1.3 cm as "less than a jogging person", a
horse's 12 cm as "one and a half to two times", and 24 cm as "about twice".
Without that reference their words ran mild ("barely moves" for 12 cm).
Stride rate reads only as a comparison between takes.

A reader describes the take it is given. Record several strides, and check
that the take is steady, before reading it as an animal's gait: a short take
can be one stride of a start-up.

**`bro.chrono.render` is the instrument.** It draws lanes of measured curves,
each scaled to fill its lane, so small motions look large. Use it to find
where a fault comes from in the rig, never to set how much something should
move. The rest of this page is how to read it. It is written to be handed,
with a render image, to a reader who has seen neither.

## Conventions
- Takes: an image holds one take or two (X and Y), drawn on the same scales so
  they compare directly. In the footfalls and curves, X is blue and Y orange.
- Body parts: in the side views, black = the head, blue = the withers
  (shoulders), orange = the hip. These colours mean body parts there, not
  takes.
- Time: below the side views, time runs left to right in every lane on one
  shared axis (seconds, labelled under the footfalls and at the bottom). In the
  side views left to right is distance, not time.
- Samples: the rig is sampled about every 4 ms (240 a second). Dots on trails
  and ticks on the footfalls are drawn every 17 ms, every fourth sample, to
  stay readable; the curves and the numbers use every sample.
- Zero: heights are relative to standing (0 = standing height). Head above
  withers and pitch are absolute; their axes start where the values are.

## Side view, one per take
The creature seen from its side as it moves forward (left to right) along the
ground line, with a 1 m bar at the lower right. Grey stick figures show its
pose now and then, each tagged "t=..." above it with its time; the far-side
legs are faint. Trails follow the head, withers and hip with a dot every
17 ms, so the spacing of the dots is speed: far apart = fast, bunched = slow or
still. Dashed lines: the withers' (blue) and hip's (orange) height when
standing.
- feet: fore feet are reds (LF dark red, RF pink), hind feet greens (LH dark
  green, RH teal). The point tracked is the last bone of the leg (a hoof's or
  paw's joint), so a planted foot sits a centimetre or so above the ground
  line, not on it. A thin line is the foot's path through the air; big dots
  are the samples the rig counts the foot as down. A planted, holding foot is
  a tight cluster of big dots; a smear, hook or arc of big dots is a foot
  moving while it should be planted (sliding).
- figures are drawn to a shared scale unless the panel says "drawn to its own
  size" (used when comparing animals of different sizes).
- at the right of each take's title: how fast it goes (its hip's way along the
  ground over the take), how often a stride comes (the mean time between one
  foot's touchdowns) and the ground it covers. Read speed here, not from the
  trails.
- other bodies: a six-legged body's middle feet are ambers (LM dark, RM
  light); a two-legged body's feet are greens (L dark, R light).

## Footfalls, one per take
A row per leg (LF, RF, LH, RH, or as the body has them): a bar while that foot
is on the ground. "slides N cm" on a bar: how far the foot moved along the
ground between touchdown and lift-off (net distance; a back-and-forth shows as
a hook in the side view). Grey bands: every foot off the ground (flight). A
hairline band, a sample or two (under 10 ms), is a real gap in the rig where
one foot lifts just before the next lands; the eye sees no flight there. Each
take is recorded for the same number of its own strides, so a faster take
ends sooner. At the right of each take's title, "feet come down:" gives the
order feet land over one stride, from the first touchdown in the window. A
stride is a cycle, so "LF RF RH LH" is the same gait as "RH LH LF RF". In a
gallop, the hinds then the fores landing in the same order (LH RH, LF RF) is
transverse, a horse's; landing around the body (RH LH, LF RF) is rotary, a
dog's or cat's. Feet down within a sample of each other are joined: "LF+RH".
Other marks on a bar:
- a jagged end, "cut": the window cut that stance off, so its slide is not
  measured.
- "touch": counted down for a single sample, a brush rather than a stance.
- an outline, "never within N cm of the ground" (the legend: "counted down but
  off the ground"): the rig counts the foot down, but it never came closer
  than that to where feet plant. It carries nothing: a foot that never reaches
  the ground.

## Curves, takes overlaid
Each lane plots one quantity over time, all takes on the same axis. The first
take (X) is drawn wide and pale underneath, so where the takes are identical
you see an orange line inside a blue band. Each take's flights are shaded
behind in its own colour (X's in the upper half of the lane, Y's in the lower).
At its right, a lane's title row may say: the dashed guide line's meaning, the
average over each take, and "identical in every take".
- withers / hip height above standing (cm): how each end of the body rises
  and falls. Its mean is the posture the animal runs in, which its kind
  decides: a horse runs let down several cm, while a hare crouched at rest
  runs higher. A mean above or below 0 is not by itself a fault; judge the
  swing about it.
- head above withers (cm): the head's own rise and fall on the shoulders.
- body pitch (deg): the slope of the line hip to withers; positive = nose up.
  0 is level, not the standing pose: an animal standing higher at the hip than
  the withers sits below 0 throughout. The trunk turns about its middle: the
  fores' push turns it toward nose up, the hinds' toward nose down. A push
  changes how fast it turns, not the angle itself, so the curve bends upward
  while the fores push and downward while the hinds do; its highs and lows
  come later, often in the next stance. As it turns, its ends rise and fall:
  a fore's push lifts the middle and the withers but can leave the hip still
  or sinking. In the air nothing turns it, so it keeps turning at a steady
  rate: the pitch, hip, withers and head need not trace an arc in a flight.
- back bend from standing (deg): how the back bends at its middle, the turn
  from the hip's segment to the shoulders' segment, against its bend standing.
  Positive = arched (rounded up, the feet drawn together), negative = hollowed
  (stretched out). A galloping dog or cat arches as its hinds swing under it
  and hollows as it stretches out; a horse's or a trotter's back barely bends.
- rig lanes, two of the parts the rig adds to the body's height: "bob", its
  gait's rise and fall; "dipped", how far it is let down so its standing feet
  reach the ground (shown negative, down). They are not all of it: a posture
  held at a pace (a crouched runner standing taller as it runs) moves the
  height too and has no lane, so heights need not add up from these two. The
  hip following "bob" is expected, not by itself a sign of scripting.
- body vertical acceleration (g): what the legs push. Measured at the trunk's
  middle, halfway from hip to withers, which stands in for the body's centre
  (a body with no withers is measured at its hip: "hip vertical
  acceleration"); the ends move with the turn as well, so only the middle
  shows the push. Positive = pushed up, negative = pulled down. Black dashes
  at -1 g during each take's flights. The lane is scaled to most of the
  values; a spike beyond it is a triangle at the edge, at the spike's peak,
  labelled with the peak's value in its take's colour. A spike means the
  height has a kink (a sudden change of speed). What the eye sees is the
  change of speed, the spike's height times its width: a sample is about
  4 ms, so a one-sample spike of 1 g changes the speed by 4 cm/s (unseen),
  one of 10 g by 40 cm/s (a pop).
- in the air: how far from falling freely (g): the same acceleration, only
  while airborne, plus 1 g, so 0 = falling freely. A flight's first and last
  samples are left out: their differences reach the ground on either side.
  Above 0 = falling slower than free fall (floats); below 0 = pulled down
  harder than gravity. In the air nothing can push the body, so a curve
  climbing above 0 means something in the rig is holding it up: often a foot
  that should be down (check the footfalls at that time).

## Physics you may need
A body in the air with nothing touching the ground falls freely: its vertical
acceleration is exactly -1 g the whole time, so its height traces a smooth
downward-curving arc peaking mid-flight. Over a whole stride the average
vertical acceleration is 0, so the legs, while on the ground, push upward
enough to make up for the time spent falling: the less of the stride some foot
is down, the harder the pushes must be. What counts is the time with any foot
down, not each foot's share: a stride a quarter in the air needs pushes
averaging only +1/3 g over the other three quarters (0.25 × 1 g = 0.75 × 1/3 g).
Planted feet carry the body and do not slide. Legs only push, never pull, so
the acceleration never goes below -1 g, feet down or not: below it, for longer
than a sample, something drags the body down. A foot's push fades to nothing
as it lifts, so the acceleration reaching -1 g in a stance's last few ms is
the push ending, not a dead foot.

## The text
`render` and `describe` give the same facts as text: the share of the take
airborne and each flight's span; for each foot, its share down and each stance
with its slide; for each curve, its range and mean. Read the image for how the
motion reads; read the text for the exact numbers.
