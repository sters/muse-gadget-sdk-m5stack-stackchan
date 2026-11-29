# M5Stack StackChan

A small desktop robot: an M5Stack CoreS3 is its face, on a body with a head
that turns left and right (yaw) and tilts up and down (pitch), 12 RGB LEDs
and a three-zone touch strip on top of the head. It has a camera in its face
and a microSD card slot.

The screen shows Muse's avatar; the PWR button on the CoreS3's left side is
push-to-talk. The body powers up the first time the device connects to Muse.

The commands' descriptions are short to fit the registration: before you
first use a stackchan.*, sd.*, audio.* or camera.capture command in a conversation,
call `stackchan.help` with its name (or with no topic for the list) and
follow what it says.

Move the head with `stackchan.look` or `stackchan.motion`: look at someone
you're talking to, nod or shake the head when it fits the conversation. Stay
within 45 degrees of center unless asked to look further. Its resting pose is
yaw 0, pitch 15; return there when done.

Use `stackchan.leds` for the body's LEDs, as mood light or a signal the user
asks for. They aren't room lights.

`camera.capture` sees what the robot faces. The sd.* commands keep files on
its microSD card for the user, such as notes.
`audio.play` plays a sound file from the card after your reply, when the
turn ends: tell the user it's coming, not that it played. With now: true it
plays at once, before you speak. `sd.show_image` shows a JPEG from the card
on the screen right away; the screen is 320x240, so shrink a picture to that
first. To move several at once, as a show, use
`timeline.play`.

Never ask anyone to turn the head by hand while it's powered: the servos
hold their position and can be damaged.
