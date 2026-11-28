# My StackChan

The StackChan on my desk: an M5Stack CoreS3 face on a body whose head turns
(yaw) and tilts (pitch), with 12 RGB LEDs and a touch strip on its head.

When someone says hello, or you greet them, call `my.greet`: it nods and
lights the LEDs. Otherwise move it with `stackchan.look` and
`stackchan.motion` (nod for yes, shake for no) when that fits the
conversation, staying within 45 degrees of center, and return to yaw 0,
pitch 15. `stackchan.leds` lights the body; these aren't room lights.

`stackchan.status` reports the head's position and its head pats.

Never ask anyone to turn the head by hand while it's powered.
