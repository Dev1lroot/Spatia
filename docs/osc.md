# Spatia OSC: body trackers

Spatia hears body trackers over **OSC** (Open Sound Control 1.0, UDP), the way VRChat does, but by **bone**: a
tracker program can turn any bone of your avatar (its hips, legs, feet, chest, head, arms, hands, and also a tail
or the ears), not only eight fixed trackers. [CustomBodyTracking](../../CustomBodyTracking)'s client speaks it; so
can any program or script.

It is **off** until you turn it on.

## Turning it on

**Settings > OSC**:

- **Hear body trackers (Spatia OSC).**
- **From**: *this computer only* (it listens on `127.0.0.1`), or *this computer and the local network* (every
  address of this computer, and it hears only private ones: `10.x`, `172.16-31.x`, `192.168.x`, `169.254.x` and
  this computer; never the internet).
- **UDP port**: `9100` unless you change it.

The window shows the bones being tracked.

## What it hears

| Address | Arguments | Means |
|---|---|---|
| `/spatia/body/bone` | `s f f f f`: bone, x y z w | the bone's **turn from the T-pose** |
| `/spatia/body/bone/<bone>` | `f f f f`: x y z w | the same, the bone's name in the address |
| `/spatia/body/hips` | `f` | how high the hips are, of their height standing: 1 standing, about 0.5 sitting on a chair, 0.1 sitting on the floor |
| `/spatia/body/clear` | | every bone back to the game's own posing |
| `/spatia/avatar/query` | | which avatar is worn: answered to the sender (see below) |

Messages may come one per packet or many in a bundle (`#bundle`; the time tag is ignored: everything is applied as
it arrives). Other addresses are ignored.

- **The bone**: its name in the avatar (as Forma or the FBX names it: `UpperLeg.L`, `Tail.003`), or its humanoid
  name: `Hips`, `Spine`, `Chest`, `Neck`, `Head`, `LeftShoulder`, `LeftUpperArm`, `LeftLowerArm`, `LeftHand`,
  `LeftUpperLeg`, `LeftLowerLeg`, `LeftFoot`, `LeftToes` (and `Right...`), the fingers' names. Use the string form
  for names with spaces.
- **The turn** is a unit quaternion (x, y, z, w) in the **body's frame**: x to the avatar's right, y up, z backward
  (the avatar faces -z). It turns the bone from where it is in the **T-pose**: standing, legs straight down, arms
  straight out to the sides, palms down. (An avatar made in an A-pose is straightened for this: whatever pose it
  was made in, the identity turn is the T-pose.) The body's own turn about the vertical (where you face) comes from
  the game: the headset, or the desktop's view.
- **Hips height** is used on the desktop only; in VR the headset already says how low your body is.

A bone not heard of for **one second** goes back to the game's own posing, so a tracker that stops or a program
that quits leaves nothing stuck.

## Which avatar is worn

A tracker program can ask, with `/spatia/avatar/query`, which avatar the character being played wears. Spatia
answers to the address and port the query came from, at most once a second, with one bundle:

| Address | Arguments | Means |
|---|---|---|
| `/spatia/avatar` | `s i f f f`: name, n, eyes x y z | the avatar's name (`""` when no character is being played), its number of bones, its eyes at rest |
| `/spatia/avatar/bone` | `s s s f f f f f f`: name, parent, humanoid, head x y z, tail x y z | n times, parents first: the bone's own name, its parent's (`""` for a root), its humanoid name (`""` if it has none), and where it is **in the T-pose** the turns above start from |

Positions are in the model's frame (x right, y up, z back, metres). At most 256 bones, names cut to 48 bytes.

With it, the tracker program poses the very skeleton Spatia does and sends each bone by its **own name**: every
tracker is bound to its bone one to one, with nothing to calibrate in the game (the turns are from the T-pose,
so the program's own calibration is all there is). [CustomBodyTracking](../../CustomBodyTracking) does this.

## In the game

- A tracked bone takes the turn it is sent; the bones under it follow it (an untracked shin follows a tracked
  thigh). The rest move as they always do.
- A tracked leg is no longer placed by the walking steps or by crouching; a tracked arm no longer reaches for the
  controller (the hand then follows the forearm).
- With the legs or hips tracked, the posture menu's poses (sit, lie down ...) are left aside: the trackers say
  how you hold yourself.
- Everyone in the world sees it: the tracked bones travel in your pose (protocol 10, `POSE_BODY`), at most 64
  bones.

## Example

Python, no library needed:

```python
import socket, struct
def osc(address, *args):
    def pad(b): return b + b"\0" * (4 - len(b) % 4)
    tags = "," + "".join("s" if isinstance(a, str) else "f" for a in args)
    out = pad(address.encode()) + pad(tags.encode())
    for a in args:
        out += pad(a.encode()) if isinstance(a, str) else struct.pack(">f", a)
    return out

s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
# the left thigh lifted forward 45 degrees: a turn of +45 about x (right)
s.sendto(osc("/spatia/body/bone", "LeftUpperLeg", 0.38268, 0, 0, 0.92388), ("127.0.0.1", 9100))
```

Send each bone 20 to 100 times a second; it is shown eased, as the rest of a pose is.
