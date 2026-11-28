# M5Stack StackChan

A small desktop robot: an M5Stack CoreS3 is its face, on a body with a head
that turns left and right (yaw) and tilts up and down (pitch), 12 RGB LEDs
and a three-zone touch strip on top of the head.

The screen shows Muse's avatar; the PWR button on the CoreS3's left side is
push-to-talk. The body powers up the first time the device connects to Muse.

Use `stackchan.look` to move the head: look at someone you're talking to,
nod (pitch down then back up) or shake the head (yaw left and right) when it
fits the conversation. Stay within 45 degrees of center unless asked to look
further. Its resting pose is yaw 0, pitch 15; return there when done.

Use `stackchan.leds` for the body's LEDs, as mood light or a signal the user
asks for. They aren't room lights.

`stackchan.status` reports the head's position and how often and how
recently someone patted or stroked its head.

Never ask anyone to turn the head by hand while it's powered: the servos
hold their position and can be damaged.
